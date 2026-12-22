// Icons: see win_icons.h.
#include "src/engine/win_icons.h"

#include "src/engine/window_tracker.h"
#include "src/mac/paths.h"
#include "src/mac/system.h"
#include "src/store.h"

#include "dil/runtime/dil.h"

#import <AppKit/AppKit.h>

#include <sys/stat.h>
#include <sys/time.h>

#include <dispatch/dispatch.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <string>
#include <vector>

// The global preferences that say macOS 26's icon style (read_icon_style,
// and watched by MzIconStyleObserver).
static NSString* const kIconStyleKeys[] = { @"AppleIconAppearanceTheme", @"AppleIconAppearanceTintColor",
                                            @"AppleIconAppearanceCustomTintColor" };

// The icon style's preferences watched (start_window_icons): a change told
// to the tracker's listener of the system's colours, on the main thread.
@interface MzIconStyleObserver : NSObject
@end

@implementation MzIconStyleObserver
- (instancetype)init
{
    if ((self = [super init]))
        for (NSString* key : kIconStyleKeys)
            [NSUserDefaults.standardUserDefaults addObserver:self forKeyPath:key options:0 context:nullptr];
    return self;
}
- (void)observeValueForKeyPath:(NSString*)keyPath ofObject:(id)object change:(NSDictionary*)change context:(void*)context
{
    (void)keyPath, (void)object, (void)change, (void)context;
    dispatch_async(dispatch_get_main_queue(), ^{ mz::engine::WindowTracker::instance().colors_changed(); });
}
@end

namespace mz {
namespace engine {

namespace {

std::atomic<uint32_t> g_gen{ 1 };
// The system's appearance icons are drawn in (icons_follow_system_appearance):
// set on the frame thread, read by DIL's picture workers.
std::atomic<bool> g_dark{ false };
// macOS 26's icon style (System Settings > Appearance > Icon & widget style:
// default, dark, clear, tinted -- and the tint), as a number: 0 the default,
// or none set. Kept apart on disk as light and dark are (picture's key), and
// a change of it makes every source another (icons_follow_system_appearance).
std::atomic<uint32_t> g_style{ 0 };
// Each picture written under a name of its own before it takes its place
// (write_disk).
std::atomic<uint32_t> g_tmp{ 0 };

uint32_t read_icon_style()
{
    @autoreleasepool
    {
        NSMutableString* all = [NSMutableString string];
        for (NSString* key : kIconStyleKeys)
        {
            id v = CFBridgingRelease(CFPreferencesCopyAppValue((__bridge CFStringRef)key, kCFPreferencesAnyApplication));
            if (v)
                [all appendFormat:@"%@=%@;", key, v];
        }
        if (!all.length)
            return 0;
        uint32_t h = 2166136261u;   // FNV-1a
        for (const char* p = all.UTF8String; p && *p; ++p)
            h = (h ^ (unsigned char)*p) * 16777619u;
        return h ? h : 1;
    }
}

struct Picture
{
    int                  w = 0, h = 0;
    std::vector<uint8_t> rgba;
};

// No memory cache of our own: DIL keeps the pictures it was handed, by id and
// size, under its own byte budget (dil.h, set_image_cache_budget), and the
// disk cache below makes the next start cheap.

// The disk cache's folder, made (and pruned) once: dispatch_once, since the
// first to ask may be any of DIL's decode workers and the build has no
// thread-safe statics.
dispatch_once_t g_dir_once;
std::string     g_dir;

NSString* ns(const std::string& s) { return [NSString stringWithUTF8String:s.c_str()] ?: @""; }

// What says the icon changed: an app's Info.plist (its icon file is named
// there and ships with it), else the file itself.
long long stamp_of(const std::string& path)
{
    struct stat st{};
    std::string probe = path + "/Contents/Info.plist";
    if (stat(probe.c_str(), &st) != 0 && stat(path.c_str(), &st) != 0)
        return 0;
    return (long long)st.st_mtimespec.tv_sec * 1000 + st.st_mtimespec.tv_nsec / 1000000;
}

uint64_t fnv(const std::string& s)
{
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s)
    {
        h ^= c;
        h *= 1099511628211ull;
    }
    return h;
}

void make_cache_dir()
{
    @autoreleasepool
    {
        // The folder the uninstall takes away too (paths::caches).
        NSString* d = [ns(paths::caches()) stringByAppendingPathComponent:@"icons"];
        NSFileManager* fm = NSFileManager.defaultManager;
        [fm createDirectoryAtPath:d withIntermediateDirectories:YES attributes:nil error:nil];
        // Pictures not used for 60 days go: an app updated leaves its old
        // picture behind (the key holds its Info.plist's time), and nothing
        // else ever took them away. A file used is touched (read_disk).
        // Each file's time read with the listing (one pass over the folder),
        // not asked of the disk again file by file.
        NSDate* before = [NSDate dateWithTimeIntervalSinceNow:-60.0 * 24 * 3600];
        for (NSURL* u in [fm contentsOfDirectoryAtURL:[NSURL fileURLWithPath:d isDirectory:YES]
                           includingPropertiesForKeys:@[ NSURLContentModificationDateKey ]
                                              options:NSDirectoryEnumerationSkipsHiddenFiles
                                                error:nil])
        {
            NSDate* when = nil;
            [u getResourceValue:&when forKey:NSURLContentModificationDateKey error:nil];
            if (when && [when compare:before] == NSOrderedAscending)
                [fm removeItemAtURL:u error:nil];
        }
        g_dir = d.UTF8String ?: "";
    }
}

const std::string& cache_dir()
{
    dispatch_once(&g_dir_once, ^{ make_cache_dir(); });
    return g_dir;
}

std::string disk_path(const std::string& key)
{
    char name[32];
    snprintf(name, sizeof name, "/%016llx.rgba", (unsigned long long)fnv(key));
    return cache_dir() + name;
}

bool read_disk(const std::string& key, Picture& p)
{
    const std::string path = disk_path(key);
    FILE* f = fopen(path.c_str(), "rb");
    if (!f)
        return false;
    uint32_t hdr[3] = {};
    bool ok = fread(hdr, sizeof hdr, 1, f) == 1 && hdr[0] == 0x4d5a4943 && hdr[1] > 0 && hdr[2] > 0 &&
              hdr[1] <= 1024 && hdr[2] <= 1024;
    if (ok)
    {
        p.w = (int)hdr[1], p.h = (int)hdr[2];
        p.rgba.resize((size_t)p.w * p.h * 4);
        ok = fread(p.rgba.data(), p.rgba.size(), 1, f) == 1;
    }
    fclose(f);
    if (ok)
        utimes(path.c_str(), nullptr);   // used: kept by cache_dir's pruning
    return ok;
}

void write_disk(const std::string& key, const Picture& p)
{
    // A name no other worker writes: two drawing the same picture at once (a
    // pin and a task button of one app) wrote one ".tmp", and the first to
    // finish put a file the other was still writing in its place.
    const std::string path = disk_path(key), tmp = path + "." + std::to_string(++g_tmp) + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f)
        return;
    const uint32_t hdr[3] = { 0x4d5a4943, (uint32_t)p.w, (uint32_t)p.h };
    const bool ok = fwrite(hdr, sizeof hdr, 1, f) == 1 && fwrite(p.rgba.data(), p.rgba.size(), 1, f) == 1;
    fclose(f);
    if (ok)
        rename(tmp.c_str(), path.c_str());
    else
        remove(tmp.c_str());
}

bool draw(const std::string& path, int side, bool dark, Picture& p)
{
    @autoreleasepool
    {
        NSImage* img = [NSWorkspace.sharedWorkspace iconForFile:ns(path)];
        if (!img)
            return false;
        p.w = p.h = side;
        p.rgba.assign((size_t)side * side * 4, 0);
        CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGContextRef cg = CGBitmapContextCreate(p.rgba.data(), side, side, 8, (size_t)side * 4, cs,
                                                kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
        CGColorSpaceRelease(cs);
        if (!cg)
            return false;
        CGContextSetInterpolationQuality(cg, kCGInterpolationHigh);
        NSGraphicsContext* ctx = [NSGraphicsContext graphicsContextWithCGContext:cg flipped:NO];
        [NSGraphicsContext saveGraphicsState];
        NSGraphicsContext.currentContext = ctx;
        // The representation nearest the size asked for, drawn into it -- as
        // the system's appearance has it, not whatever this worker thread
        // would draw in (the key on disk says which: picture()).
        void (^paint)() = ^{
            [img drawInRect:NSMakeRect(0, 0, side, side) fromRect:NSZeroRect operation:NSCompositingOperationCopy
                  fraction:1.0 respectFlipped:YES hints:@{ NSImageHintInterpolation : @(NSImageInterpolationHigh) }];
        };
        if (@available(macOS 11.0, *))
            [[NSAppearance appearanceNamed:dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua]
                performAsCurrentDrawingAppearance:paint];
        else
            paint();
        [NSGraphicsContext restoreGraphicsState];
        CGContextRelease(cg);
        // Premultiplied -> straight.
        for (size_t i = 0; i < p.rgba.size(); i += 4)
        {
            const unsigned a = p.rgba[i + 3];
            if (a && a < 255)
                for (int c = 0; c < 3; ++c)
                    p.rgba[i + c] = (uint8_t)std::min(255u, (p.rgba[i + c] * 255u + a / 2) / a);
        }
        return true;
    }
}

bool picture(const std::string& path, int side, Picture& out)
{
    side = std::max(8, std::min(side, 512));
    // Asked for only on a miss in DIL's cache, so the stat() here is not paid
    // for every icon shown; the key holds the time, so an app updated gets a
    // picture of its own.
    const bool        dark  = g_dark.load();   // once: the key and the drawing agree
    const uint32_t    style = g_style.load();
    const std::string key   = path + "|" + std::to_string(side) + "|" + std::to_string(stamp_of(path)) +
                              (dark ? "|d" : "") +   // light keeps the key it had
                              (style ? "|i" + std::to_string(style) : std::string());   // ...and the default style
    if (read_disk(key, out))
        return true;
    if (!draw(path, side, dark, out))
        return false;
    write_disk(key, out);
    return true;
}

// "<gen>/<path>" -> path.
std::string path_in(const char* id)
{
    const char* slash = strchr(id, '/');
    return slash ? std::string(slash + 1) : std::string(id);
}

bool provide_file(const char* id, int want_w, int want_h, std::vector<uint8_t>& rgba, int& width, int& height)
{
    Picture p;
    const int side = std::max(want_w, want_h) > 0 ? std::max(want_w, want_h) : 64;
    if (!picture(path_in(id), side, p))
        return false;
    rgba   = std::move(p.rgba);
    width  = p.w;
    height = p.h;
    return true;
}

std::string utf8(const std::wstring& w) { return store::narrow(w); }

} // namespace

void start_window_icons()
{
    cache_dir();   // made and pruned here, on the UI thread, before any worker asks
    g_dark  = mac::system_dark();
    g_style = read_icon_style();
    // The icon style changed (another process' write to the global
    // preferences, which NSUserDefaults tells its observers of): heard as a
    // change of the system's colours is, whose listener asks
    // icons_follow_system_appearance.
    static MzIconStyleObserver* style_observer = nil;
    if (!style_observer)
        style_observer = [MzIconStyleObserver new];
    dil::add_image_sized_provider("mzfile", &provide_file);
    dil::add_image_sized_provider("mzwin", &provide_file);
}

std::string file_icon_source(const std::string& path_utf8)
{
    return "image://mzfile/" + std::to_string(g_gen.load()) + "/" + path_utf8;
}

std::string window_icon_source(HWND hwnd, uint32_t gen)
{
    (void)gen;   // the app's icon: one picture for all its windows
    const TrackedWindow* w = WindowTracker::instance().find(hwnd);
    if (!w || w->exe.empty())
        return std::string();
    return "image://mzwin/" + std::to_string(g_gen.load()) + "/" + utf8(w->exe);
}

std::string ghost_icon_source(HWND hwnd, int ghost)
{
    (void)ghost;
    return window_icon_source(hwnd, 0);
}

void bump_icon_generation()
{
    ++g_gen;
    NSString* dir = ns(cache_dir());
    for (NSString* f in [NSFileManager.defaultManager contentsOfDirectoryAtPath:dir error:nil])
        [NSFileManager.defaultManager removeItemAtPath:[dir stringByAppendingPathComponent:f] error:nil];
}

bool icons_follow_system_appearance()
{
    const bool     dark  = mac::system_dark();
    const uint32_t style = read_icon_style();
    if (dark == g_dark.load() && style == g_style.load())
        return false;
    g_dark  = dark;
    g_style = style;
    ++g_gen;   // every source another: DIL's pictures in memory are the other appearance's
    return true;
}

} // namespace engine
} // namespace mz
