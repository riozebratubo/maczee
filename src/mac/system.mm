// What maczee asks of macOS: see system.h.
#include "src/mac/system.h"

#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"

#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>
#import <ServiceManagement/ServiceManagement.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <crt_externs.h>   // _NSGetEnviron
#include <dlfcn.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <unistd.h>
#include <sys/sysctl.h>
#include <sys/wait.h>

#include <cerrno>
#include <cstring>
#include <ctime>

#include <algorithm>
#include <map>
#include <memory>

namespace mz {
namespace mac {

namespace {

NSString* ns(const std::string& s) { return [NSString stringWithUTF8String:s.c_str()] ?: @""; }
std::string utf8(NSString* s) { return s ? std::string(s.UTF8String ?: "") : std::string(); }

uint32_t rgb_of(NSColor* c)
{
    NSColor* s = [c colorUsingColorSpace:NSColorSpace.sRGBColorSpace];
    if (!s)
        return 0x0A84FF;
    auto ch = [](CGFloat v) { return (uint32_t)std::clamp((int)lround(v * 255.0), 0, 255); };
    return (ch(s.redComponent) << 16) | (ch(s.greenComponent) << 8) | ch(s.blueComponent);
}

void run(NSString* tool, NSArray<NSString*>* args)
{
    NSTask* t = [NSTask new];
    t.executableURL = [NSURL fileURLWithPath:tool];
    t.arguments = args;
    NSError* e = nil;
    if (![t launchAndReturnError:&e])
        dil::log_warning("maczee", "%s: %s", tool.UTF8String, e.localizedDescription.UTF8String);
}

// A key pressed and let go with `flags` held, posted to the system. An event
// that could not be made (no memory, no window server) is skipped: it was
// handed to CFRelease as null, which crashes.
void type_keys(CGEventSourceRef src, CGKeyCode key, CGEventFlags flags)
{
    for (bool down : { true, false })
        if (CGEventRef e = CGEventCreateKeyboardEvent(src, key, down))
        {
            CGEventSetFlags(e, flags);
            CGEventPost(kCGHIDEventTap, e);
            CFRelease(e);
        }
}

// Apple's QA1134: an Apple Event to the login window -- restart, shut down,
// log out -- as the Apple menu's own items send it.
// A refusal is logged: the power menu's item did nothing, and why.
bool tell_loginwindow(AEEventID what, const char* name)
{
    static const ProcessSerialNumber kSystem = { 0, kSystemProcess };
    AEAddressDesc target{};
    OSStatus st = AECreateDesc(typeProcessSerialNumber, &kSystem, sizeof kSystem, &target);
    if (st == noErr)
    {
        AppleEvent ev{}, reply{};
        st = AECreateAppleEvent(kCoreEventClass, what, &target, kAutoGenerateReturnID, kAnyTransactionID, &ev);
        AEDisposeDesc(&target);
        if (st == noErr)
        {
            st = AESendMessage(&ev, &reply, kAENoReply, kAEDefaultTimeout);
            AEDisposeDesc(&ev);
            AEDisposeDesc(&reply);
        }
    }
    if (st == errAEEventNotPermitted)   // -1743
        dil::log_warning("maczee", "%s: refused -- Maczee is not allowed to send it (System Settings > Privacy & "
                                   "Security > Automation)", name);
    else if (st != noErr)
        dil::log_warning("maczee", "%s: the login window was not told (error %d)", name, (int)st);
    return st == noErr;
}

// ---- The hotkey

// One per slot (set_hotkey): the apps menu's, the Dock's.
struct Hotkey
{
    EventHotKeyRef        ref = nullptr;
    UInt32                key = 0, mods = 0;   // what `ref` holds (put back when a new one is refused)
    std::function<void()> fn;
    std::string           combo;   // registered again when the keyboard layout changes
};
std::map<int, Hotkey> g_hotkeys;
EventHandlerRef       g_hotkey_handler = nullptr;

OSStatus on_hotkey(EventHandlerCallRef, EventRef event, void*)
{
    EventHotKeyID hid{};
    if (GetEventParameter(event, kEventParamDirectObject, typeEventHotKeyID, nullptr, sizeof hid, nullptr, &hid) !=
        noErr)
        return noErr;
    const int slot = (int)hid.id;
    dil::post([slot] {
        auto it = g_hotkeys.find(slot);
        if (it != g_hotkeys.end() && it->second.fn)
            it->second.fn();
    });
    return noErr;
}

const std::map<std::string, UInt32> kKeys = {
    { "space", kVK_Space }, { "return", kVK_Return }, { "enter", kVK_Return }, { "tab", kVK_Tab },
    { "escape", kVK_Escape }, { "esc", kVK_Escape }, { "f1", kVK_F1 }, { "f2", kVK_F2 }, { "f3", kVK_F3 },
    { "f4", kVK_F4 }, { "f5", kVK_F5 }, { "f6", kVK_F6 }, { "f7", kVK_F7 }, { "f8", kVK_F8 }, { "f9", kVK_F9 },
    { "f10", kVK_F10 }, { "f11", kVK_F11 }, { "f12", kVK_F12 }, { "f13", kVK_F13 }, { "f14", kVK_F14 },
    { "f15", kVK_F15 }, { "f16", kVK_F16 }, { "f17", kVK_F17 }, { "f18", kVK_F18 }, { "f19", kVK_F19 },
    { "a", kVK_ANSI_A }, { "b", kVK_ANSI_B }, { "c", kVK_ANSI_C }, { "d", kVK_ANSI_D }, { "e", kVK_ANSI_E },
    { "f", kVK_ANSI_F }, { "g", kVK_ANSI_G }, { "h", kVK_ANSI_H }, { "i", kVK_ANSI_I }, { "j", kVK_ANSI_J },
    { "k", kVK_ANSI_K }, { "l", kVK_ANSI_L }, { "m", kVK_ANSI_M }, { "n", kVK_ANSI_N }, { "o", kVK_ANSI_O },
    { "p", kVK_ANSI_P }, { "q", kVK_ANSI_Q }, { "r", kVK_ANSI_R }, { "s", kVK_ANSI_S }, { "t", kVK_ANSI_T },
    { "u", kVK_ANSI_U }, { "v", kVK_ANSI_V }, { "w", kVK_ANSI_W }, { "x", kVK_ANSI_X }, { "y", kVK_ANSI_Y },
    { "z", kVK_ANSI_Z }, { "0", kVK_ANSI_0 }, { "1", kVK_ANSI_1 }, { "2", kVK_ANSI_2 }, { "3", kVK_ANSI_3 },
    { "4", kVK_ANSI_4 }, { "5", kVK_ANSI_5 }, { "6", kVK_ANSI_6 }, { "7", kVK_ANSI_7 }, { "8", kVK_ANSI_8 },
    { "9", kVK_ANSI_9 },
};

// The key that types `c` on the layout `src` (released here); UINT32_MAX none.
UInt32 key_typing_on(TISInputSourceRef src, char c)
{
    if (!src)
        return UINT32_MAX;
    UInt32 found = UINT32_MAX;
    CFDataRef data = (CFDataRef)TISGetInputSourceProperty(src, kTISPropertyUnicodeKeyLayoutData);
    if (data)
    {
        const UCKeyboardLayout* layout = (const UCKeyboardLayout*)CFDataGetBytePtr(data);
        for (UInt16 code = 0; code < 128 && found == UINT32_MAX; ++code)
        {
            // Not the numeric keypad's keys (kVK_ANSIKeypadDecimal to
            // kVK_ANSIKeypad9; the few others in between type nothing): on a
            // layout whose top row types its digits only with Shift (AZERTY)
            // a digit was found there, and "opt+1" was the keypad's 1 -- a
            // key a laptop has not got. None found, the caller takes the US
            // place of the digit, the top row's.
            if (code >= kVK_ANSI_KeypadDecimal && code <= kVK_ANSI_Keypad9)
                continue;
            UInt32     dead = 0;
            UniChar    out[4];
            UniCharCount len = 0;
            if (UCKeyTranslate(layout, code, kUCKeyActionDisplay, 0, LMGetKbdType(), kUCKeyTranslateNoDeadKeysBit,
                               &dead, 4, &len, out) == noErr &&
                len == 1 && out[0] < 128 && tolower((int)out[0]) == c)
                found = code;
        }
    }
    CFRelease(src);
    return found;
}

// The key that types `c` (a letter or a digit) on the keyboard layout in
// use: on AZERTY "a" is where QWERTY has Q. A layout with no such key (a
// non-Latin one: Russian, Greek): on the Latin layout the user has beside it
// (the one macOS itself types shortcuts with). UINT32_MAX when neither has
// one: the caller falls back to the US position.
UInt32 key_typing(char c)
{
    UInt32 key = key_typing_on(TISCopyCurrentKeyboardLayoutInputSource(), c);
    if (key == UINT32_MAX)
        key = key_typing_on(TISCopyCurrentASCIICapableKeyboardLayoutInputSource(), c);
    return key;
}

// ---- Input sources

NSArray* keyboard_sources()
{
    NSDictionary* filter = @{ (__bridge NSString*)kTISPropertyInputSourceCategory :
                                  (__bridge NSString*)kTISCategoryKeyboardInputSource,
                              (__bridge NSString*)kTISPropertyInputSourceIsSelectCapable : @YES };
    return CFBridgingRelease(TISCreateInputSourceList((__bridge CFDictionaryRef)filter, false));
}

std::string short_of(TISInputSourceRef src)
{
    NSArray* langs = (__bridge NSArray*)TISGetInputSourceProperty(src, kTISPropertyInputSourceLanguages);
    NSString* l = langs.count ? langs[0] : @"";
    NSString* base = [[l componentsSeparatedByString:@"-"].firstObject uppercaseString];
    return utf8(base);
}

} // namespace

// ---- Look

bool system_dark()
{
    // macOS' mode, not the app's own (set_app_dark sets that): the global
    // AppleInterfaceStyle is "Dark" while dark (Auto included). That key
    // alone read, not the whole global domain copied to read it; synchronized
    // first, as the change is another process' (the note that brings us here).
    CFPreferencesAppSynchronize(kCFPreferencesAnyApplication);
    NSString* style = CFBridgingRelease(CFPreferencesCopyAppValue(CFSTR("AppleInterfaceStyle"), kCFPreferencesAnyApplication));
    return [style isKindOfClass:NSString.class] && [style isEqualToString:@"Dark"];
}

void set_app_dark(bool dark)
{
    NSApp.appearance = [NSAppearance appearanceNamed:dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
}

uint32_t system_accent()
{
    if (@available(macOS 10.14, *))
        return rgb_of(NSColor.controlAccentColor);
    return 0x0A84FF;
}

// ---- Starting things

bool open_path(const std::string& path, const std::vector<std::string>& files, bool new_instance,
               const std::vector<std::string>& args)
{
    // No path, no URL: fileURLWithPath: "must not be an empty path" (its
    // documentation), and nothing says what it makes of one.
    if (path.empty())
        return false;
    NSURL* url = [NSURL fileURLWithPath:ns(path)];
    if (!url)
        return false;
    // How it went comes later, off the frame thread: a refusal logged (an
    // app damaged or blocked, a file nothing opens), never silently lost.
    NSString* what = ns(path);
    void (^done)(NSRunningApplication*, NSError*) = ^(NSRunningApplication*, NSError* e) {
        if (e)
            dil::log_warning("maczee", "open %s: %s", what.UTF8String, e.localizedDescription.UTF8String);
    };
    NSWorkspaceOpenConfiguration* cfg = [NSWorkspaceOpenConfiguration configuration];
    cfg.activates = YES;
    cfg.createsNewApplicationInstance = new_instance;
    if (is_app(path))
    {
        if (!args.empty())
        {
            NSMutableArray<NSString*>* list = [NSMutableArray array];
            for (const std::string& a : args)
                [list addObject:ns(a)];
            cfg.arguments = list;
        }
        if (files.empty())
            [NSWorkspace.sharedWorkspace openApplicationAtURL:url configuration:cfg completionHandler:done];
        else
        {
            NSMutableArray<NSURL*>* urls = [NSMutableArray array];
            for (const std::string& f : files)
                [urls addObject:[NSURL fileURLWithPath:ns(f)]];
            [NSWorkspace.sharedWorkspace openURLs:urls withApplicationAtURL:url configuration:cfg completionHandler:done];
        }
        return true;
    }
    [NSWorkspace.sharedWorkspace openURL:url configuration:cfg completionHandler:done];
    return true;
}

bool open_url(const std::string& u)
{
    // As open_path: off the frame thread, a refusal logged (openURL: waited
    // for LaunchServices on the frame thread and said nothing of a failure).
    NSURL* url = [NSURL URLWithString:ns(u)];
    if (!url)
        return false;
    NSString* what = ns(u);
    [NSWorkspace.sharedWorkspace openURL:url configuration:[NSWorkspaceOpenConfiguration configuration]
                       completionHandler:^(NSRunningApplication*, NSError* e) {
                           if (e)
                               dil::log_warning("maczee", "open %s: %s", what.UTF8String,
                                                e.localizedDescription.UTF8String);
                       }];
    return true;
}

std::string app_for_bundle_id(const std::string& id)
{
    return utf8([NSWorkspace.sharedWorkspace URLForApplicationWithBundleIdentifier:ns(id)].path);
}

std::string bundle_id(const std::string& path)
{
    // Its Info.plist read, no NSBundle made: one is kept for the life of the
    // process, with the identifier it had before the app was updated.
    if (path.empty())
        return {};
    NSDictionary* info =
        CFBridgingRelease(CFBundleCopyInfoDictionaryInDirectory((__bridge CFURLRef)[NSURL fileURLWithPath:ns(path)]));
    NSString* ident = info[@"CFBundleIdentifier"];
    return [ident isKindOfClass:NSString.class] ? utf8(ident) : std::string();
}

std::string display_name(const std::string& path)
{
    NSString* n = [NSFileManager.defaultManager displayNameAtPath:ns(path)];
    if ([n.pathExtension.lowercaseString isEqualToString:@"app"])
        n = n.stringByDeletingPathExtension;
    return utf8(n);
}

bool is_app(const std::string& path) { return [ns(path).pathExtension.lowercaseString isEqualToString:@"app"]; }

bool is_folder(const std::string& path)
{
    BOOL dir = NO;
    return [NSFileManager.defaultManager fileExistsAtPath:ns(path) isDirectory:&dir] && dir && !is_app(path);
}

bool exists(const std::string& path) { return [NSFileManager.defaultManager fileExistsAtPath:ns(path)]; }

// ---- Pickers

namespace {

// The panel offers (and a save gives) only files of `extension`'s type.
void only_type(NSSavePanel* p, const std::string& extension)
{
    if (extension.empty())
        return;
    if (@available(macOS 11.0, *))
        if (UTType* t = [UTType typeWithFilenameExtension:ns(extension)])
            p.allowedContentTypes = @[ t ];
}

} // namespace

std::vector<std::string> pick_files(const std::string& title, bool apps_only, bool many, const std::string& start,
                                    const std::string& extension)
{
    NSOpenPanel* p = [NSOpenPanel openPanel];
    p.message = ns(title);
    p.canChooseFiles = YES;
    p.canChooseDirectories = !apps_only;
    p.allowsMultipleSelection = many;
    p.treatsFilePackagesAsDirectories = NO;
    if (apps_only)
    {
        if (@available(macOS 11.0, *))
            p.allowedContentTypes = @[ UTTypeApplication ];
        p.directoryURL = [NSURL fileURLWithPath:@"/Applications"];
    }
    only_type(p, extension);
    if (!start.empty())
        p.directoryURL = [NSURL fileURLWithPath:ns(start)];
    activate_self();
    std::vector<std::string> out;
    if ([p runModal] == NSModalResponseOK)
        for (NSURL* u in p.URLs)
            out.push_back(utf8(u.path));
    return out;
}

std::string pick_folder(const std::string& title, const std::string& start)
{
    NSOpenPanel* p = [NSOpenPanel openPanel];
    p.message = ns(title);
    p.canChooseFiles = NO;
    p.canChooseDirectories = YES;
    p.canCreateDirectories = YES;
    if (!start.empty())
        p.directoryURL = [NSURL fileURLWithPath:ns(start)];
    activate_self();
    return [p runModal] == NSModalResponseOK ? utf8(p.URL.path) : std::string();
}

std::string pick_save(const std::string& title, const std::string& name, const std::string& extension)
{
    NSSavePanel* p = [NSSavePanel savePanel];
    p.message = ns(title);
    only_type(p, extension);
    p.nameFieldStringValue = ns(name);
    activate_self();
    return [p runModal] == NSModalResponseOK ? utf8(p.URL.path) : std::string();
}

int ask(const std::string& title, const std::string& text, const std::vector<std::string>& buttons, bool destructive)
{
    NSAlert* a = [NSAlert new];
    a.messageText = ns(title);
    a.informativeText = ns(text);
    for (const std::string& b : buttons)
        [a addButtonWithTitle:ns(b)];
    // Escape on the last (Cancel, in any language): AppKit gives it only to a
    // button titled "Cancel" in English, and a translated alert had none.
    if (a.buttons.count > 1)
        a.buttons.lastObject.keyEquivalent = @"\033";
    if (destructive)
    {
        a.alertStyle = NSAlertStyleCritical;
        if (@available(macOS 11.0, *))
            a.buttons.firstObject.hasDestructiveAction = YES;
        // Not Return's: the first button is the default one, and a Return
        // typed a moment too soon uninstalled Maczee. Clicked, as macOS' own
        // destructive choices are.
        if (a.buttons.count > 1)
            a.buttons.firstObject.keyEquivalent = @"";
    }
    activate_self();
    const NSModalResponse r = [a runModal];
    return (int)(r - NSAlertFirstButtonReturn);
}

// ---- Power

void lock_screen()
{
    // The login framework's own lock, as the Apple menu's Lock Screen does it.
    static void (*lock)() = [] {
        void* h = dlopen("/System/Library/PrivateFrameworks/login.framework/Versions/Current/login", RTLD_LAZY);
        return h ? (void (*)())dlsym(h, "SACLockScreenImmediate") : nullptr;
    }();
    if (lock)
    {
        lock();
        return;
    }
    // ⌃⌘Q, the same.
    type_keys(nullptr, kVK_ANSI_Q, kCGEventFlagMaskControl | kCGEventFlagMaskCommand);
}

void sleep_now() { run(@"/usr/bin/pmset", @[ @"sleepnow" ]); }
// The "show the dialog" events (QA1134): macOS asks, with its countdown, as
// the Apple menu does -- the plain kAERestart / kAEShutDown /
// kAEReallyLogOut act at once, one stray click away from ending the session.
void restart() { tell_loginwindow(kAEShowRestartDialog, "restart"); }
void shut_down() { tell_loginwindow(kAEShowShutdownDialog, "shut down"); }
void log_out() { tell_loginwindow(kAELogOut, "log out"); }

// ---- The Dock

namespace {

CFStringRef const kDock = CFSTR("com.apple.dock");

id dock_value(NSString* key)
{
    return CFBridgingRelease(CFPreferencesCopyAppValue((__bridge CFStringRef)key, kDock));
}

void set_dock_value(NSString* key, id value)
{
    CFPreferencesSetAppValue((__bridge CFStringRef)key, (__bridge CFPropertyListRef)value, kDock);
}

void restart_dock()
{
    CFPreferencesAppSynchronize(kDock);
    run(@"/usr/bin/killall", @[ @"Dock" ]);
}

// The edge the Dock is on: "" (no orientation set) is the bottom.
std::string edge_of(const std::string& orientation) { return orientation.empty() ? "bottom" : orientation; }

} // namespace

DockState dock_state()
{
    // Read afresh: the Dock writes these too (its auto-hide switch,
    // set_dock_autohide_now), and a copy cached here could be old.
    CFPreferencesAppSynchronize(kDock);
    DockState s;
    s.autohide = [dock_value(@"autohide") boolValue];
    id d = dock_value(@"autohide-delay");
    s.delay = d ? [d doubleValue] : -1;
    // "" when the user never chose an edge: put back so (dock_restore), not
    // as an explicit "bottom" the Dock's preferences never had.
    id o = dock_value(@"orientation");
    s.orientation = [o isKindOfClass:NSString.class] ? utf8(o) : std::string();
    return s;
}

void dock_hide(double delay, const std::string& orientation)
{
    const DockState now = dock_state();
    if (now.autohide && now.delay == delay && (orientation.empty() || edge_of(orientation) == edge_of(now.orientation)))
        return;
    set_dock_value(@"autohide", @YES);
    set_dock_value(@"autohide-delay", @(delay));
    if (!orientation.empty())
        set_dock_value(@"orientation", ns(orientation));
    restart_dock();
}

void dock_restore(const DockState& was)
{
    set_dock_value(@"autohide", @(was.autohide));
    set_dock_value(@"autohide-delay", was.delay < 0 ? nil : @(was.delay));
    // None set before: taken off again (the bottom), not left on the edge
    // dock_hide moved it to.
    set_dock_value(@"orientation", was.orientation.empty() ? nil : ns(was.orientation));
    restart_dock();
}

namespace {

// The Dock's own switch for auto-hide (HIServices, private): what System
// Settings and the Dock's menu use, applied at once, no restart.
using CoreDockGet = Boolean (*)();
using CoreDockSet = void (*)(Boolean);
CoreDockGet core_dock_get()
{
    static CoreDockGet f = (CoreDockGet)dlsym(RTLD_DEFAULT, "CoreDockGetAutoHideEnabled");
    return f;
}
CoreDockSet core_dock_set()
{
    static CoreDockSet f = (CoreDockSet)dlsym(RTLD_DEFAULT, "CoreDockSetAutoHideEnabled");
    return f;
}

// macOS' own shortcut for it, opt+cmd+D, typed (needs Accessibility).
void type_dock_shortcut()
{
    CGEventSourceRef src = CGEventSourceCreate(kCGEventSourceStateHIDSystemState);
    type_keys(src, kVK_ANSI_D, kCGEventFlagMaskCommand | kCGEventFlagMaskAlternate);
    if (src)
        CFRelease(src);
}

} // namespace

bool dock_autohide_now()
{
    if (CoreDockGet get = core_dock_get())
        return get();
    CFPreferencesAppSynchronize(kDock);
    return [dock_value(@"autohide") boolValue];
}

void set_dock_autohide_now(bool on)
{
    if (dock_autohide_now() == on)
        return;
    if (CoreDockSet set = core_dock_set())
        set(on);
    else
        type_dock_shortcut();
}

// ---- Login item
//
// macOS 13 and later: SMAppService, the app itself a login item (System
// Settings > General > Login Items). macOS 12 has no such service: a launch
// agent of the user's that opens the app at login -- there, every call here
// answered "no" and did nothing, and Maczee never started at login on a
// macOS it says it runs on.

namespace {

NSString* const kLoginAgent = @"br.com.maczee.login";

NSString* login_agent_path()
{
    return [NSHomeDirectory()
        stringByAppendingPathComponent:[NSString stringWithFormat:@"Library/LaunchAgents/%@.plist", kLoginAgent]];
}

// The agent as it stands: the app it opens ("" none, or not ours to read).
NSString* login_agent_app()
{
    NSDictionary* d = [NSDictionary dictionaryWithContentsOfFile:login_agent_path()];
    NSArray* args = [d[@"ProgramArguments"] isKindOfClass:NSArray.class] ? d[@"ProgramArguments"] : nil;
    id last = args.lastObject;
    return d && [last isKindOfClass:NSString.class] ? last : nil;
}

bool write_login_agent()
{
    NSString* path = login_agent_path();
    NSError*  e    = nil;
    [NSFileManager.defaultManager createDirectoryAtPath:path.stringByDeletingLastPathComponent
                            withIntermediateDirectories:YES attributes:nil error:nil];
    NSDictionary* d = @{
        @"Label" : kLoginAgent,
        @"ProgramArguments" : @[ @"/usr/bin/open", NSBundle.mainBundle.bundlePath ],
        @"RunAtLoad" : @YES,
        @"LimitLoadToSessionType" : @"Aqua",
    };
    if ([d writeToURL:[NSURL fileURLWithPath:path] error:&e])
        return true;
    dil::log_warning("maczee", "login item: %s", e.localizedDescription.UTF8String);
    return false;
}

bool remove_login_agent()
{
    NSString* path = login_agent_path();
    if (![NSFileManager.defaultManager fileExistsAtPath:path])
        return true;
    NSError* e = nil;
    if ([NSFileManager.defaultManager removeItemAtPath:path error:&e])
        return true;
    dil::log_warning("maczee", "login item: %s", e.localizedDescription.UTF8String);
    return false;
}

// macOS 12's: there, and opening this copy of the app (moved since, it is
// written again for where the app is now).
bool login_agent_enabled()
{
    NSString* app = login_agent_app();
    if (!app)
        return false;
    if (![app isEqualToString:NSBundle.mainBundle.bundlePath])
        return write_login_agent();
    return true;
}

} // namespace

bool login_item_enabled()
{
    if (@available(macOS 13.0, *))
        return SMAppService.mainAppService.status == SMAppServiceStatusEnabled;
    return login_agent_enabled();
}

int login_item_status()
{
    if (@available(macOS 13.0, *))
    {
        switch (SMAppService.mainAppService.status)
        {
        case SMAppServiceStatusNotRegistered:    return 0;
        case SMAppServiceStatusEnabled:          return 1;
        case SMAppServiceStatusRequiresApproval: return 2;
        default:                                 return 3;
        }
    }
    return login_agent_enabled() ? 1 : 0;
}

bool set_login_item(bool on)
{
    if (@available(macOS 13.0, *))
    {
        // An agent left by this app on macOS 12, before the Mac was updated:
        // taken away, or Maczee was opened twice at login.
        remove_login_agent();
        NSError* e = nil;
        const bool ok = on ? [SMAppService.mainAppService registerAndReturnError:&e]
                           : [SMAppService.mainAppService unregisterAndReturnError:&e];
        if (!ok)
            dil::log_warning("maczee", "login item: %s", e.localizedDescription.UTF8String);
        return ok;
    }
    return on ? write_login_agent() : remove_login_agent();
}

// ---- Permissions

bool screen_capture_allowed(bool prompt)
{
    if (@available(macOS 10.15, *))
    {
        if (CGPreflightScreenCaptureAccess())
            return true;
        return prompt && CGRequestScreenCaptureAccess();
    }
    return true;
}

bool screen_capture_granted_now()
{
    if (@available(macOS 10.15, *))
    {
        if (CGPreflightScreenCaptureAccess())
            return true;
        // Without the permission the window server leaves out the titles of
        // other processes' windows (the Dock's and its own aside, which it
        // always gives): one titled window of another app tells it is on.
        const pid_t self = getpid();
        CFArrayRef  list = CGWindowListCopyWindowInfo(
            kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID);
        if (!list)
            return false;
        bool granted = false;
        for (NSDictionary* w in (__bridge NSArray*)list)
        {
            NSNumber* pid   = w[(__bridge NSString*)kCGWindowOwnerPID];
            NSString* owner = w[(__bridge NSString*)kCGWindowOwnerName];
            if (!pid || pid.intValue == self || [owner isEqualToString:@"Dock"] ||
                [owner isEqualToString:@"Window Server"])
                continue;
            if (w[(__bridge NSString*)kCGWindowName])
            {
                granted = true;
                break;
            }
        }
        CFRelease(list);
        return granted;
    }
    return true;
}

void open_privacy_pane(const std::string& which)
{
    if (which == "login")
    {
        // macOS 12 has no Login Items pane of its own: Users & Groups' tab.
        if (@available(macOS 13.0, *))
            open_url("x-apple.systempreferences:com.apple.LoginItems-Settings.extension");
        else
            open_url("x-apple.systempreferences:com.apple.preferences.users?startupItemsPref");
        return;
    }
    const std::string anchor = which == "screen" ? "Privacy_ScreenCapture" : "Privacy_Accessibility";
    open_url("x-apple.systempreferences:com.apple.preference.security?" + anchor);
}

// ---- The hotkey

namespace {

// The combo's key and modifiers; false when it names no key, names two, or
// names a key other than f1..f19 with no modifier: a hotkey holds its keys
// from every other app, and "a" or "space" alone (a modifier left out by a
// slip) took that key from all typing until the setting was mended.
bool parse_hotkey(const std::string& combo, UInt32& key, UInt32& mods)
{
    mods = 0;
    key  = UINT32_MAX;
    bool        fkey = false;   // the key is one of f1..f19
    std::string part;
    std::string text = combo + "+";
    for (char c : text)
    {
        if (c != '+')
        {
            part += (char)tolower((unsigned char)c);
            continue;
        }
        if (part == "ctrl" || part == "control")
            mods |= controlKey;
        else if (part == "opt" || part == "alt" || part == "option")
            mods |= optionKey;
        else if (part == "shift")
            mods |= shiftKey;
        else if (part == "cmd" || part == "command")
            mods |= cmdKey;
        else if (!part.empty())
        {
            UInt32 k = part.size() == 1 && isalnum((unsigned char)part[0]) ? key_typing(part[0]) : UINT32_MAX;
            bool   f = false;
            if (k == UINT32_MAX)
                if (auto it = kKeys.find(part); it != kKeys.end())
                {
                    k = it->second;
                    f = part.size() >= 2 && part[0] == 'f' && isdigit((unsigned char)part[1]);
                }
            if (k == UINT32_MAX || key != UINT32_MAX)
                return false;   // no such key, or a second one ("a+b": the last was taken)
            key  = k;
            fkey = f;
        }
        part.clear();
    }
    return key != UINT32_MAX && (mods != 0 || fkey);
}

bool register_hotkey(int slot, const std::string& combo)
{
    Hotkey& hk = g_hotkeys[slot];
    // Read before the one set before is let go: a text that names no key (a
    // typo) left no hotkey at all; the working one stays until a good one
    // replaces it.
    UInt32 key = UINT32_MAX, mods = 0;
    if (!combo.empty() && !parse_hotkey(combo, key, mods))
        return false;
    // The same keys already held (the layout changed, and the key with it
    // did not): nothing to do.
    if (hk.ref && !combo.empty() && key == hk.key && mods == hk.mods)
        return true;
    const bool   had      = hk.ref != nullptr;
    const UInt32 old_key  = hk.key, old_mods = hk.mods;
    if (hk.ref)
    {
        UnregisterEventHotKey(hk.ref);
        hk.ref = nullptr;
    }
    if (combo.empty())
        return true;
    if (!g_hotkey_handler)
    {
        EventTypeSpec spec = { kEventClassKeyboard, kEventHotKeyPressed };
        InstallApplicationEventHandler(&on_hotkey, 1, &spec, nullptr, &g_hotkey_handler);
    }
    const EventHotKeyID hid = { 'MzHk', (UInt32)slot };
    if (RegisterEventHotKey(key, mods, hid, GetApplicationEventTarget(), 0, &hk.ref) == noErr)
    {
        hk.key  = key;
        hk.mods = mods;
        return true;
    }
    hk.ref = nullptr;
    dil::log_warning("maczee", "hotkey %s: taken", combo.c_str());
    // Refused (another app holds those keys): the working one put back, as
    // for a typo -- it was let go first, and the user was left with none.
    if (had && RegisterEventHotKey(old_key, old_mods, hid, GetApplicationEventTarget(), 0, &hk.ref) != noErr)
        hk.ref = nullptr;
    return false;
}

} // namespace

bool set_hotkey(const std::string& combo, std::function<void()> pressed, int slot)
{
    g_hotkeys[slot].fn    = std::move(pressed);
    g_hotkeys[slot].combo = combo;
    // A letter's key is where the layout in use has it (key_typing): another
    // layout chosen, the hotkey follows it.
    static bool watching = false;
    if (!watching)
    {
        watching = true;
        [NSDistributedNotificationCenter.defaultCenter
            addObserverForName:(__bridge NSString*)kTISNotifySelectedKeyboardInputSourceChanged object:nil queue:nil
                    usingBlock:^(NSNotification*) {
                        dil::post([] {
                            for (auto& [slot, k] : g_hotkeys)
                                if (!k.combo.empty())
                                    register_hotkey(slot, k.combo);
                        });
                    }];
    }
    return register_hotkey(slot, combo);
}

// ---- Keyboard state

bool shift_held() { return (NSEvent.modifierFlags & NSEventModifierFlagShift) != 0; }

std::string input_source_short()
{
    TISInputSourceRef src = TISCopyCurrentKeyboardInputSource();
    if (!src)
        return {};
    std::string s = short_of(src);
    CFRelease(src);
    return s;
}

std::vector<std::string> input_sources()
{
    std::vector<std::string> out;
    for (id s in keyboard_sources())
        out.push_back(utf8((__bridge NSString*)TISGetInputSourceProperty((__bridge TISInputSourceRef)s,
                                                                          kTISPropertyLocalizedName)));
    return out;
}

int input_source_index()
{
    TISInputSourceRef cur = TISCopyCurrentKeyboardInputSource();
    NSString* id_ = cur ? (__bridge NSString*)TISGetInputSourceProperty(cur, kTISPropertyInputSourceID) : nil;
    int i = 0, at = -1;
    for (id s in keyboard_sources())
    {
        if ([id_ isEqualToString:(__bridge NSString*)TISGetInputSourceProperty((__bridge TISInputSourceRef)s,
                                                                                kTISPropertyInputSourceID)])
            at = i;
        ++i;
    }
    if (cur)
        CFRelease(cur);
    return at;
}

void select_input_source(int index)
{
    NSArray* all = keyboard_sources();
    if (index >= 0 && index < (int)all.count)
        TISSelectInputSource((__bridge TISInputSourceRef)all[(NSUInteger)index]);
}

// ---- Processes

uint64_t process_started(int pid)
{
    kinfo_proc info{};
    size_t     size = sizeof info;
    int        mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, pid };
    if (sysctl(mib, 4, &info, &size, nullptr, 0) != 0 || size == 0)
        return 0;
    const timeval& t = info.kp_proc.p_starttime;
    return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_usec;
}

// ---- The pointer

void pointer_at(double& x, double& y)
{
    const NSPoint p = NSEvent.mouseLocation;
    const CGFloat top = NSScreen.screens.count ? NSMaxY(NSScreen.screens[0].frame) : 0;
    x = p.x;
    y = top - p.y;
}

bool mouse_button_down() { return (NSEvent.pressedMouseButtons & 1) != 0; }

// ---- The app itself

std::string app_version()
{
    return utf8(NSBundle.mainBundle.infoDictionary[@"CFBundleShortVersionString"]);
}

namespace {

// Moved to the Trash; a refusal logged (one not there is no refusal: the
// uninstall trashes folders that may never have been made).
void trash_url(NSURL* url)
{
    if (!url || ![NSFileManager.defaultManager fileExistsAtPath:url.path])
        return;
    NSError* e = nil;
    if (![NSFileManager.defaultManager trashItemAtURL:url resultingItemURL:nil error:&e])
        dil::log_warning("maczee", "trash %s: %s", url.path.UTF8String, e.localizedDescription.UTF8String);
}

} // namespace

void trash_self() { trash_url(NSBundle.mainBundle.bundleURL); }

void trash_path(const std::string& path)
{
    if (!path.empty())   // "" is no file, and no path fileURLWithPath: takes (open_path)
        trash_url([NSURL fileURLWithPath:ns(path)]);
}

bool other_instance_running()
{
    NSString* me = NSBundle.mainBundle.bundleIdentifier;
    if (!me)
        return false;
    const pid_t self = NSProcessInfo.processInfo.processIdentifier;
    for (NSRunningApplication* a in [NSRunningApplication runningApplicationsWithBundleIdentifier:me])
        if (a.processIdentifier != self)
            return true;
    return false;
}

void ask_other_instance_for_settings()
{
    // Heard by the running one's on_reopen(): it shows its settings.
    [NSDistributedNotificationCenter.defaultCenter postNotificationName:@"br.com.maczee.reopen" object:nil userInfo:nil
                                                     deliverImmediately:YES];
    // The caller ends this process next (_exit): the note is handed to the
    // system on a queue of its own, and given a moment to leave.
    usleep(250 * 1000);
}

namespace {
std::function<void()> g_reopen;
}

void on_reopen(std::function<void()> fn)
{
    g_reopen = std::move(fn);
    // An agent app has no Dock icon to click, and a second one started ends
    // at once (app.cpp only_one): it posts this, heard here.
    static id token = nil;   // the observer, kept for the life of the app
    if (!token)
        token = [NSDistributedNotificationCenter.defaultCenter
            addObserverForName:@"br.com.maczee.reopen" object:nil queue:nil
                    usingBlock:^(NSNotification*) {
                        dil::post([] {
                            if (g_reopen)
                                g_reopen();
                        });
                    }];
}

namespace {
std::function<void(int)> g_activated;
}

void on_app_activated(std::function<void(int pid)> fn)
{
    g_activated = std::move(fn);
    static id token = nil;
    if (!token)
        token = [NSWorkspace.sharedWorkspace.notificationCenter
            addObserverForName:NSWorkspaceDidActivateApplicationNotification object:nil queue:nil
                    usingBlock:^(NSNotification* n) {
                        NSRunningApplication* a = n.userInfo[NSWorkspaceApplicationKey];
                        const int pid = a ? (int)a.processIdentifier : 0;
                        dil::post([pid] {
                            if (g_activated)
                                g_activated(pid);
                        });
                    }];
}

void relaunch()
{
    // A shell that waits for this process to end, then opens the app again.
    // The pid and the path are its arguments ($1, $2), never pasted into the
    // script: a path with a quote, a $ or a backtick stays a path.
    // Not at the instant it ended: LaunchServices still holds the ended
    // process for a moment, and `open` then fails (-600) or brings forward
    // an app that is gone -- waited for, and tried once more, as the crash
    // watcher does (watch_for_crash).
    NSString* script = @"while kill -0 \"$1\" 2>/dev/null; do sleep 0.2; done; sleep 1; "
                       @"open \"$2\" || { sleep 2; open \"$2\"; }";
    run(@"/bin/sh", @[ @"-c", script, @"maczee-relaunch",
                       [NSString stringWithFormat:@"%d", NSProcessInfo.processInfo.processIdentifier],
                       NSBundle.mainBundle.bundlePath ]);
}

void activate_self()
{
    if (@available(macOS 14.0, *))
    {
        // macOS 14's activation is cooperative: [NSApp activate] is refused
        // while another app is active and maczee was not just clicked -- a
        // picker or a message opened from the hotkey came up behind the app
        // in front. SkyLight's front-process call (window_tracker.mm's way
        // for other apps) is not; the public one after, for its bookkeeping.
        using SetFront = CGError (*)(ProcessSerialNumber*, uint32_t, uint32_t);
        static SetFront set_front = (SetFront)dlsym(RTLD_DEFAULT, "_SLPSSetFrontProcessWithOptions");
        // Found by name as the call above is: deprecated since macOS 10.9,
        // and linked, its going would keep Maczee from starting at all.
        using PsnOf = OSStatus (*)(pid_t, ProcessSerialNumber*);
        static PsnOf psn_of = (PsnOf)dlsym(RTLD_DEFAULT, "GetProcessForPID");
        ProcessSerialNumber psn{};
        if (set_front && psn_of && !NSApp.active && psn_of(getpid(), &psn) == noErr)
            set_front(&psn, 0, 0x200);   // kCPSUserGenerated
        [NSApp activate];
    }
    else
    {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        [NSApp activateIgnoringOtherApps:YES];
#pragma clang diagnostic pop
    }
}

void on_will_terminate(std::function<void()> fn)
{
    // Posted on the main thread (the frame thread) as Cocoa ends the
    // process: run here and now, since nothing posted would run after it.
    auto call = std::make_shared<std::function<void()>>(std::move(fn));
    [NSNotificationCenter.defaultCenter addObserverForName:NSApplicationWillTerminateNotification object:nil queue:nil
                                                usingBlock:^(NSNotification*) {
                                                    if (*call)
                                                        (*call)();
                                                }];
}

void on_terminate_signal(std::function<void()> fn)
{
    static std::function<void()> g_fn;
    static dispatch_source_t     g_sources[3];
    g_fn = std::move(fn);
    const int sigs[3] = { SIGTERM, SIGINT, SIGHUP };
    for (int i = 0; i < 3; ++i)
    {
        if (g_sources[i])
            continue;
        // The default action off, so the source hears it instead.
        signal(sigs[i], SIG_IGN);
        g_sources[i] = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, (uintptr_t)sigs[i], 0, dispatch_get_main_queue());
        dispatch_source_set_event_handler(g_sources[i], ^{
            dil::post([] {
                if (g_fn)
                    g_fn();
            });
        });
        dispatch_resume(g_sources[i]);
    }
}

namespace {
double g_power_off_at = 0;   // when will-power-off was last heard (CFAbsoluteTime); 0 never
}

bool powering_off()
{
    static id token = nil;
    if (!token)
        token = [NSWorkspace.sharedWorkspace.notificationCenter
            addObserverForName:NSWorkspaceWillPowerOffNotification object:nil queue:nil
                    usingBlock:^(NSNotification*) { g_power_off_at = CFAbsoluteTimeGetCurrent(); }];
    return g_power_off_at > 0 && CFAbsoluteTimeGetCurrent() - g_power_off_at < 120;
}

void watch_for_crash(const std::string& marker)
{
    // What the watcher runs once this process ended, with the marker there:
    // $1 the marker, $2 the app, $3 when this process started (seconds).
    static const char* kScript =
        // Waits for this process to end: its stdin is a pipe only this
        // process writes to, closed by the kernel as it ends, however.
        "while read -r _; do :; done\n"
        "m=\"$1\"; app=\"$2\"; started=\"$3\"\n"
        // Ended for a logout, the Dock kept hidden (app.cpp wind_down): the
        // session ending, this shell ends with it. Still here, the logout
        // was cancelled -- Maczee opened again, tried for ten minutes (macOS
        // opens no app while a logout waits on another app's question).
        "if [ -f \"$m.logout\" ]; then\n"
        "  rm -f \"$m.logout\"\n"
        "  i=0\n"
        "  while [ $i -lt 30 ]; do sleep 20; open \"$app\" && exit 0; i=$((i+1)); done\n"
        "  exit 0\n"
        "fi\n"
        "[ -f \"$m\" ] || exit 0\n"
        "dock() {\n"
        "  IFS='|' read -r a d o < \"$m\"\n"
        "  rm -f \"$m\"\n"
        "  [ -n \"$a\" ] || return 0\n"
        "  if [ \"$a\" = 1 ]; then defaults write com.apple.dock autohide -bool true;\n"
        "  else defaults write com.apple.dock autohide -bool false; fi\n"
        "  case \"$d\" in -*|'') defaults delete com.apple.dock autohide-delay 2>/dev/null ;;\n"
        "  *) defaults write com.apple.dock autohide-delay -float \"$(echo \"$d\" | tr , .)\" ;; esac\n"
        "  if [ -n \"$o\" ]; then defaults write com.apple.dock orientation -string \"$o\";\n"
        "  else defaults delete com.apple.dock orientation 2>/dev/null; fi\n"
        "  killall Dock\n"
        "}\n"
        "if [ $(( $(date +%s) - started )) -ge 60 ]; then\n"
        "  sleep 1\n"   // LaunchServices lets go of the ended process (rebuild.sh: -600)
        "  open \"$app\" || { sleep 2; open \"$app\"; } && exit 0\n"
        "fi\n"
        "dock\n";
    // The shell started now (posix_spawn), waiting on a pipe: a fork of
    // this process kept every page of it it had then -- a second copy of all
    // the process changed since -- until it ended.
    const std::string app     = utf8(NSBundle.mainBundle.bundlePath);
    const std::string started = std::to_string((long long)time(nullptr));
    const char* argv[] = { "/bin/sh", "-c", kScript, "maczee-watch", marker.c_str(), app.c_str(), started.c_str(),
                           nullptr };
    int fds[2];
    if (pipe(fds) != 0)
    {
        dil::log_warning("maczee", "crash watcher: no pipe (%s)", strerror(errno));
        return;
    }
    // The write end this process's alone: closed at every exec, so no other
    // program it starts holds it open past its end.
    fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    posix_spawn_file_actions_t acts;
    posix_spawn_file_actions_init(&acts);
    posix_spawn_file_actions_adddup2(&acts, fds[0], 0);
    posix_spawn_file_actions_addopen(&acts, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&acts, 2, "/dev/null", O_WRONLY, 0);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    // Nothing else of this process's open files (Apple's), its signals as
    // a new program has them: SIGTERM and the rest end it, none blocked.
    sigset_t dfl, none;
    sigemptyset(&dfl);
    for (int sig : { SIGTERM, SIGINT, SIGHUP, SIGPIPE })
        sigaddset(&dfl, sig);
    sigemptyset(&none);
    posix_spawnattr_setsigdefault(&attr, &dfl);
    posix_spawnattr_setsigmask(&attr, &none);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK);
    pid_t      child = 0;
    const int  err   = posix_spawn(&child, "/bin/sh", &acts, &attr, (char* const*)argv, *_NSGetEnviron());
    posix_spawn_file_actions_destroy(&acts);
    posix_spawnattr_destroy(&attr);
    close(fds[0]);
    if (err != 0)
    {
        close(fds[1]);
        dil::log_warning("maczee", "crash watcher: not started (%s)", strerror(err));
        return;
    }
    // fds[1] stays open for the life of the process: its end is the signal.
    // The watcher not left a zombie should it end first.
    dispatch_source_t s = dispatch_source_create(DISPATCH_SOURCE_TYPE_PROC, (uintptr_t)child, DISPATCH_PROC_EXIT,
                                                 dispatch_get_main_queue());
    dispatch_source_set_event_handler(s, ^{
        waitpid(child, nullptr, WNOHANG);
        dispatch_source_cancel(s);
    });
    dispatch_resume(s);
    dil::log_info("maczee", "crash watcher: pid %d", (int)child);
}

} // namespace mac
} // namespace mz
