// The apps menu's apps: see app_scanner.h.
#include "src/engine/app_scanner.h"

#import <AppKit/AppKit.h>
#import <CoreServices/CoreServices.h>   // MDQuery

#include <strings.h>   // strcasecmp
#include <sys/stat.h>

#include <algorithm>
#include <functional>
#include <set>
#include <unordered_map>

namespace mz {
namespace engine {

namespace {

const std::string kCoreServicesApps = "/System/Library/CoreServices/Applications";

std::string utf8(NSString* s) { return s ? std::string(s.UTF8String ?: "") : std::string(); }

int64_t plist_mtime(NSString* app)
{
    struct stat st{};
    NSString* p = [app stringByAppendingPathComponent:@"Contents/Info.plist"];
    if (stat(p.fileSystemRepresentation, &st) != 0 && stat(app.fileSystemRepresentation, &st) != 0)
        return 0;
    return (int64_t)st.st_mtimespec.tv_sec * 1000 + st.st_mtimespec.tv_nsec / 1000000;
}

// The name Finder and Launchpad show: the localized display name, without ".app".
std::string display_name(NSString* app)
{
    NSString* n = [NSFileManager.defaultManager displayNameAtPath:app];
    if ([n.pathExtension.lowercaseString isEqualToString:@"app"])
        n = n.stringByDeletingPathExtension;
    return utf8(n);
}

// One app bundle at `full`, listed in `folder`: taken from the last scan
// while its Info.plist is unchanged, read otherwise. Background-only apps
// (LSBackgroundOnly) are no apps to start from a menu; agents (LSUIElement:
// a menu-bar app) stay -- Launchpad lists them too, and starting one is how
// it comes up.
void add_app(NSString* full, NSString* folder, int64_t pass,
             const std::unordered_map<std::string, const mz::db::App*>& before, std::set<std::string>& seen,
             std::vector<mz::db::App>& out)
{
    // The same app reached twice (a symlink, /Applications/Safari.app and the Cryptex): once.
    NSString* real = full.stringByResolvingSymlinksInPath;
    if (!seen.insert(utf8(real)).second)
        return;
    const std::string path = utf8(full);
    const int64_t mtime = plist_mtime(full);
    // Nothing there: a symbolic link to an app since deleted, left in an app
    // folder. Listed, it started nothing and drew the generic icon.
    if (!mtime)
        return;
    auto it = before.find(path);
    if (it != before.end() && it->second->mtime == mtime)
    {
        mz::db::App a = *it->second;
        a.folder = utf8(folder);
        a.scan   = pass;
        out.push_back(std::move(a));
        return;
    }
    // Its Info.plist read, no NSBundle made: one is kept for the life
    // of the process -- every app's, with what it said before an update.
    NSDictionary* info = CFBridgingRelease(
        CFBundleCopyInfoDictionaryInDirectory((__bridge CFURLRef)[NSURL fileURLWithPath:full]));
    id background = info[@"LSBackgroundOnly"];
    if ([background respondsToSelector:@selector(boolValue)] && [background boolValue])
        return;
    NSString* ident = [info[@"CFBundleIdentifier"] isKindOfClass:NSString.class] ? info[@"CFBundleIdentifier"] : nil;
    mz::db::App a;
    a.path   = path;
    a.name   = display_name(full);
    a.folder = utf8(folder);
    a.aumid  = utf8(ident);
    a.mtime  = mtime;
    a.scan   = pass;
    out.push_back(std::move(a));
}

// What a folder's listing is asked for with it (folder_entries): each
// entry's kind read with the listing, not asked of the disk -- and of
// LaunchServices, for a package -- once more for every entry. Made at each
// call, not kept in a static: the build has no thread-safe statics, and the
// app folders' scan and the disk's may run at once.
NSArray<NSURLResourceKey>* entry_keys()
{
    return @[ NSURLIsDirectoryKey, NSURLIsPackageKey, NSURLIsSymbolicLinkKey ];
}

NSArray<NSURL*>* folder_entries(NSString* root)
{
    return [NSFileManager.defaultManager contentsOfDirectoryAtURL:[NSURL fileURLWithPath:root isDirectory:YES]
                                       includingPropertiesForKeys:entry_keys()
                                                          options:0
                                                            error:nil];
}

// An entry of folder_entries: a folder, a package, a symbolic link.
struct EntryKind
{
    bool dir = false, package = false, link = false;
};

EntryKind kind_of(NSURL* u)
{
    NSDictionary<NSURLResourceKey, id>* v = [u resourceValuesForKeys:entry_keys() error:nil];
    EntryKind k;
    k.dir     = [v[NSURLIsDirectoryKey] boolValue];
    k.package = [v[NSURLIsPackageKey] boolValue];
    k.link    = [v[NSURLIsSymbolicLinkKey] boolValue];
    return k;
}

void walk(NSString* root, NSString* folder, int depth, int64_t pass,
          const std::unordered_map<std::string, const mz::db::App*>& before, std::set<std::string>& seen,
          std::vector<mz::db::App>& out)
{
    // A pool a folder: the scan's one pool kept every listing, URL and
    // Info.plist read of every folder until the whole scan was done.
    @autoreleasepool
    {
    for (NSURL* u in folder_entries(root))
    {
        NSString* name = u.lastPathComponent;
        if ([name hasPrefix:@"."])
            continue;
        NSString* full = [root stringByAppendingPathComponent:name];
        if ([name.pathExtension.lowercaseString isEqualToString:@"app"])
        {
            add_app(full, folder, pass, before, seen, out);
            continue;
        }
        // Folders four deep (a vendor's folder, its suite's, a Utilities in
        // it): two left out apps an installer put further down. Never into
        // a package (a .bundle, a .framework: no apps of the menu's in it).
        if (depth >= 4)
            continue;
        EntryKind k = kind_of(u);
        if (k.link)
        {
            // A link to a folder is followed, as it always was: its own
            // values are the link's, asked of what it points at.
            BOOL dir = NO;
            k.dir     = [NSFileManager.defaultManager fileExistsAtPath:full isDirectory:&dir] && dir;
            k.package = k.dir && [NSWorkspace.sharedWorkspace isFilePackageAtPath:full];
        }
        if (k.dir && !k.package)
            walk(full, folder.length ? [folder stringByAppendingPathComponent:name] : name, depth + 1, pass, before,
                 seen, out);
    }
    }
}

// ---- Apps elsewhere on the disk ("Scan disk for new unregistered apps")

// A path with its symlinks -- and a Finder alias, which an installer may
// leave in ~/Applications for an app kept elsewhere (Qt's "Qt Maintenance
// Tool.app" for ~/Qt/MaintenanceTool.app) -- resolved ("" for "").
std::string resolved(const std::string& p)
{
    if (p.empty())
        return p;
    NSString* s = [NSString stringWithUTF8String:p.c_str()];
    if (!s)
        return p;
    NSURL* u = [NSURL URLByResolvingAliasFileAtURL:[NSURL fileURLWithPath:s]
                                           options:NSURLBookmarkResolutionWithoutUI | NSURLBookmarkResolutionWithoutMounting
                                             error:nil];
    return utf8((u ? u.path : s).stringByResolvingSymlinksInPath);
}

// The menu's folder for an app found elsewhere: the top folder it is in --
// under the home folder when it is there ("Qt" for ~/Qt/6.11/macos/bin/
// Designer.app), else under "/" -- "" when it sits right in either.
NSString* top_folder_of(NSString* app)
{
    NSString* home = NSHomeDirectory();
    NSString* rest = app;
    if ([app hasPrefix:[home stringByAppendingString:@"/"]])
        rest = [app substringFromIndex:home.length + 1];
    NSArray<NSString*>* parts = [rest componentsSeparatedByString:@"/"];
    NSMutableArray<NSString*>* dirs = [NSMutableArray array];
    for (NSString* c in parts)
        if (c.length)
            [dirs addObject:c];
    return dirs.count >= 2 ? dirs[0] : @"";
}

// Folders that hold what a build or a tool made, not what was installed:
// a project's own outputs (DIL's out/ and build/, Xcode's
// DerivedData) were each taken for an app.
bool build_folder(NSString* name)
{
    // Made once with dispatch_once: the build has no thread-safe statics
    // (entry_keys), and this runs on the disk search's worker.
    static NSSet<NSString*>* names = nil;
    static dispatch_once_t   once;
    dispatch_once(&once, ^{
        names = [NSSet setWithArray:@[
            @"build", @"builds", @"out", @"dist", @"deriveddata", @"products", @"node_modules", @"target",
            @"debug", @"release", @"intermediates", @"archives"
        ]];
    });
    NSString* lower = name.lowercaseString;   // once, not for each test
    return [names containsObject:lower] || [lower hasPrefix:@"build-"] || [lower hasPrefix:@"cmake-build"];
}

// Whether an app bundle found on the disk belongs in the menu: a Mac app
// someone installed, not a system helper, a bundle inside another, a copy
// on another volume, one in the Trash or a library folder, a build's
// output (in a source tree: a folder with .git above it), or an iOS one.
// `has_git`: each folder's answer, kept for the whole search -- the apps
// Spotlight names share most of their folders, and each was asked of the
// disk again for every app under it.
bool worth_listing(NSString* path, std::unordered_map<std::string, bool>& has_git)
{
    NSFileManager* fm = NSFileManager.defaultManager;
    NSString* home = NSHomeDirectory();
    for (NSString* skip in @[ @"/System/", @"/Library/", @"/usr/", @"/bin/", @"/sbin/", @"/private/", @"/Volumes/",
                              @"/cores/", @"/dev/", @"/nix/" ])
        if ([path hasPrefix:skip])
            return false;
    for (NSString* skip in @[ @"/Library/", @"/.Trash/" ])
        if ([path hasPrefix:[home stringByAppendingString:skip]])
            return false;
    NSArray<NSString*>* parts = path.stringByDeletingLastPathComponent.pathComponents;
    NSString* dir = @"/";
    for (NSString* c in parts)
    {
        if ([c isEqualToString:@"/"])
            continue;
        if ([c hasPrefix:@"."] || build_folder(c))
            return false;
        // Inside another bundle (a helper app, a framework's, an installer's).
        NSString* ext = c.pathExtension.lowercaseString;
        if (ext.length && [@[ @"app", @"framework", @"bundle", @"appex", @"xpc", @"plugin", @"kext", @"prefpane",
                              @"systemextension", @"pkg", @"mpkg", @"xcarchive" ] containsObject:ext])
            return false;
        dir = [dir stringByAppendingPathComponent:c];
        const std::string key = utf8(dir);
        auto              git = has_git.find(key);
        if (git == has_git.end())
            git = has_git.emplace(key, [fm fileExistsAtPath:[dir stringByAppendingPathComponent:@".git"]]).first;
        if (git->second)
            return false;   // a source tree: what it holds was built, not installed
    }
    NSDictionary* info = CFBridgingRelease(
        CFBundleCopyInfoDictionaryInDirectory((__bridge CFURLRef)[NSURL fileURLWithPath:path]));
    if (!info)
        return false;
    NSString* type = info[@"CFBundlePackageType"];
    if ([type isKindOfClass:NSString.class] && ![type isEqualToString:@"APPL"])
        return false;
    id background = info[@"LSBackgroundOnly"];
    if ([background respondsToSelector:@selector(boolValue)] && [background boolValue])
        return false;
    id ios = info[@"LSRequiresIPhoneOS"];
    if ([ios respondsToSelector:@selector(boolValue)] && [ios boolValue])
        return false;
    NSArray* platforms = info[@"CFBundleSupportedPlatforms"];
    if ([platforms isKindOfClass:NSArray.class] && platforms.count && ![platforms containsObject:@"MacOSX"])
        return false;
    // Something to run: its program there.
    NSString* exe = info[@"CFBundleExecutable"];
    if (![exe isKindOfClass:NSString.class] || !exe.length)
        return false;
    return [fm isExecutableFileAtPath:[path stringByAppendingPathComponent:[@"Contents/MacOS" stringByAppendingPathComponent:exe]]];
}

// Without Spotlight: the home folder walked for app bundles, six folders
// deep, never into a package, a hidden folder, ~/Library, a build's
// folder or a source tree.
void walk_home(NSString* root, int depth, const std::function<void(NSString*)>& found)
{
    NSFileManager* fm = NSFileManager.defaultManager;
    if (depth > 6 || [fm fileExistsAtPath:[root stringByAppendingPathComponent:@".git"]])
        return;
    @autoreleasepool   // a pool a folder, as walk()'s: the whole home folder's listings piled up in one
    {
    for (NSURL* u in folder_entries(root))
    {
        NSString* name = u.lastPathComponent;
        if ([name hasPrefix:@"."] || build_folder(name) || (depth == 0 && [name isEqualToString:@"Library"]))
            continue;
        NSString* full = [root stringByAppendingPathComponent:name];
        if ([name.pathExtension.lowercaseString isEqualToString:@"app"])
        {
            found(full);
            continue;
        }
        // Read with the listing (kind_of): three questions a folder were
        // asked of the disk and of LaunchServices, over the whole home
        // folder. Never through a link (no loops), never into a package.
        const EntryKind k = kind_of(u);
        if (k.dir && !k.package && !k.link)
            walk_home(full, depth + 1, found);
    }
    }
}

} // namespace

std::vector<std::string> app_roots()
{
    return { "/Applications", "/System/Applications", utf8([NSHomeDirectory() stringByAppendingPathComponent:@"Applications"]),
             "/System/Volumes/Preboot/Cryptexes/App/System/Applications", kCoreServicesApps };
}

std::string name_languages()
{
    @autoreleasepool
    {
        return utf8([NSLocale.preferredLanguages componentsJoinedByString:@","]);
    }
}

std::vector<mz::db::App> scan_apps(int64_t pass, const std::vector<mz::db::App>& previous,
                                   const std::vector<std::string>& extra)
{
    @autoreleasepool
    {
        std::unordered_map<std::string, const mz::db::App*> before;
        for (const mz::db::App& a : previous)
            before[a.path] = &a;
        std::vector<mz::db::App> out;
        std::set<std::string> seen;
        for (const std::string& r : app_roots())
        {
            // The system's own utilities kept out of /Applications (Keychain
            // Access, Archive Utility, Directory Utility...): with the
            // Utilities they used to be with.
            NSString* folder = r == kCoreServicesApps ? @"Utilities" : @"";
            walk([NSString stringWithUTF8String:r.c_str()], folder, 0, pass, before, seen, out);
        }
        // Finder: in no app folder, yet the app a Mac is used through.
        add_app(@"/System/Library/CoreServices/Finder.app", @"", pass, before, seen, out);
        // Apps found elsewhere on the disk (find_unregistered_apps), each
        // in a folder named after the top folder it is in ("Qt" for
        // ~/Qt/Qt Creator.app). One gone since is left out.
        for (const std::string& e : extra)
        {
            NSString* path = [NSString stringWithUTF8String:e.c_str()];
            if (!path || ![NSFileManager.defaultManager fileExistsAtPath:path])
                continue;
            add_app(path, top_folder_of(path), pass, before, seen, out);
        }
        std::sort(out.begin(), out.end(), [](const mz::db::App& a, const mz::db::App& b) {
            if (a.folder != b.folder)
                return a.folder < b.folder;
            return strcasecmp(a.name.c_str(), b.name.c_str()) < 0;
        });
        return out;
    }
}

std::vector<std::string> find_unregistered_apps(const std::vector<std::string>& known)
{
    @autoreleasepool
    {
        std::set<std::string> have;
        for (const std::string& k : known)
            have.insert(resolved(k));
        std::vector<std::string> roots;
        for (const std::string& r : app_roots())
            roots.push_back(resolved(r) + "/");
        std::set<std::string> found;
        std::vector<std::string> out;
        std::unordered_map<std::string, bool> has_git;   // worth_listing's, for every app of the search
        auto consider = [&](NSString* path) {
            const std::string real = resolved(utf8(path));
            if (real.empty() || have.count(real) || found.count(real))
                return;
            for (const std::string& r : roots)
                if (real.compare(0, r.size(), r) == 0)
                    return;   // the scan's own folders have it
            if (!worth_listing(path, has_git))
                return;
            found.insert(real);
            out.push_back(utf8(path));
        };
        // Spotlight's index first: every app bundle on the disk, at once.
        bool    asked  = false;
        CFIndex listed = 0;   // the apps Spotlight named, known ones included
        MDQueryRef q = MDQueryCreate(kCFAllocatorDefault, CFSTR("kMDItemContentType == 'com.apple.application-bundle'"),
                                     nullptr, nullptr);
        if (q)
        {
            if (MDQueryExecute(q, kMDQuerySynchronous))
            {
                asked = true;
                const CFIndex n = MDQueryGetResultCount(q);
                listed          = n;
                for (CFIndex i = 0; i < n; ++i)
                    @autoreleasepool   // each app's checks (worth_listing) let go as it is done
                    {
                        MDItemRef item = (MDItemRef)MDQueryGetResultAtIndex(q, i);
                        NSString* path = item ? CFBridgingRelease(MDItemCopyAttribute(item, kMDItemPath)) : nil;
                        if (path)
                            consider(path);
                    }
            }
            CFRelease(q);
        }
        // Spotlight off (or this disk left out of it: it names no app at
        // all): the home folder walked. Not when it merely found nothing
        // new -- every search after the first then walked the whole home
        // folder, Desktop, Documents and Downloads with it (slow, and macOS
        // may ask the user to allow each).
        if (!asked || listed == 0)
            walk_home(NSHomeDirectory(), 0, consider);
        std::sort(out.begin(), out.end());
        return out;
    }
}

} // namespace engine
} // namespace mz
