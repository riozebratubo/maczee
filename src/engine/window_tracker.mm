// WindowTracker for macOS: see window_tracker.h.
#include "src/engine/window_tracker.h"

#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"
#include "src/log_file.h"
#include "src/mac/system.h"

#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>   // ProcessSerialNumber

#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <signal.h>
#include <unistd.h>

#include <cerrno>
#include <cmath>
#include <cstring>

#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

// The window server's number of an Accessibility window: private, and what
// every window manager for the Mac (yabai, AltTab, Rectangle) maps with.
// Looked up at run time, as the other private calls are: linked by name, a
// macOS without it would not start Maczee at all. Missing, the tracker keeps
// to the window server's list (ax_usable).
using AXGetWindow = AXError (*)(AXUIElementRef element, CGWindowID* out);
static const AXGetWindow g_ax_get_window = (AXGetWindow)dlsym(RTLD_DEFAULT, "_AXUIElementGetWindow");

static AXError MzAXGetWindow(AXUIElementRef element, CGWindowID* out)
{
    return g_ax_get_window ? g_ax_get_window(element, out) : kAXErrorFailure;
}

namespace mz {
namespace engine {
// What the two observers below tell (main thread).
void screen_lock_told(bool locked);
void app_became_regular(NSRunningApplication* app);
} // namespace engine
} // namespace mz

// The screen locked and unlocked, heard at once: a block observer of the
// distributed centre has no say on delivery, and Maczee is hardly ever the
// active app -- the centre may hold a note back for one that is not.
@interface MzLockObserver : NSObject
@end

@implementation MzLockObserver
- (instancetype)init
{
    if ((self = [super init]))
    {
        NSDistributedNotificationCenter* dc = NSDistributedNotificationCenter.defaultCenter;
        [dc addObserver:self selector:@selector(locked:) name:@"com.apple.screenIsLocked" object:nil
            suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
        [dc addObserver:self selector:@selector(unlocked:) name:@"com.apple.screenIsUnlocked" object:nil
            suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
    }
    return self;
}
- (void)tell:(BOOL)locked
{
    if (NSThread.isMainThread)
        mz::engine::screen_lock_told(locked);
    else
        dispatch_async(dispatch_get_main_queue(), ^{ mz::engine::screen_lock_told(locked); });
}
- (void)locked:(NSNotification*)n
{
    (void)n;
    [self tell:YES];
}
- (void)unlocked:(NSNotification*)n
{
    (void)n;
    [self tell:NO];
}
@end

// The apps that are not regular ones (agents, background-only): each watched
// for becoming one -- an app that takes its Dock icon as it opens its first
// window. It was followed only once it was activated, and its window had no
// button until then. NSWorkspace's launch note names regular apps only, so
// its list of running apps is watched for the others (both key-value
// observable, changed on the main run loop).
@interface MzAppWatcher : NSObject
@end

@implementation MzAppWatcher
{
    NSMutableSet<NSRunningApplication*>* _watched;
}
- (instancetype)init
{
    if ((self = [super init]))
    {
        _watched = [NSMutableSet new];
        // With the apps that came and went: each launch and each quit made
        // a set of every running app and went through all of them (sync).
        [NSWorkspace.sharedWorkspace addObserver:self forKeyPath:@"runningApplications"
                                         options:NSKeyValueObservingOptionNew | NSKeyValueObservingOptionOld
                                         context:nullptr];
        [self sync];
    }
    return self;
}
- (void)watch:(NSRunningApplication*)app
{
    if (app.terminated || app.processIdentifier == getpid() || [_watched containsObject:app] ||
        app.activationPolicy == NSApplicationActivationPolicyRegular)
        return;
    [_watched addObject:app];
    [app addObserver:self forKeyPath:@"activationPolicy" options:0 context:nullptr];
}
- (void)unwatch:(NSRunningApplication*)app
{
    // The one registered on (the set's own member: another object may be equal to it).
    NSRunningApplication* mine = [_watched member:app];
    if (!mine)
        return;
    [mine removeObserver:self forKeyPath:@"activationPolicy"];
    [_watched removeObject:mine];
}
- (void)sync
{
    NSSet<NSRunningApplication*>* now = [NSSet setWithArray:NSWorkspace.sharedWorkspace.runningApplications];
    for (NSRunningApplication* app in _watched.allObjects)
        if (app.terminated || ![now containsObject:app])
            [self unwatch:app];
    for (NSRunningApplication* app in now)
        [self watch:app];
}
- (void)changed:(id)object change:(NSDictionary*)change
{
    if (![object isKindOfClass:NSRunningApplication.class])
    {
        // The list of running apps: only the ones that came or went, as the
        // change names them; anything else (the list set whole) read again.
        const NSKeyValueChange kind = (NSKeyValueChange)[change[NSKeyValueChangeKindKey] unsignedIntegerValue];
        NSArray* came = change[NSKeyValueChangeNewKey];
        NSArray* went = change[NSKeyValueChangeOldKey];
        if (kind == NSKeyValueChangeInsertion && [came isKindOfClass:NSArray.class])
        {
            for (NSRunningApplication* app in came)
                if ([app isKindOfClass:NSRunningApplication.class])
                    [self watch:app];
        }
        else if (kind == NSKeyValueChangeRemoval && [went isKindOfClass:NSArray.class])
        {
            for (NSRunningApplication* app in went)
                if ([app isKindOfClass:NSRunningApplication.class])
                    [self unwatch:app];
        }
        else
            [self sync];
        return;
    }
    NSRunningApplication* app = object;
    if (app.activationPolicy != NSApplicationActivationPolicyRegular)
        return;
    [self unwatch:app];
    mz::engine::app_became_regular(app);
}
- (void)observeValueForKeyPath:(NSString*)keyPath ofObject:(id)object change:(NSDictionary*)change context:(void*)context
{
    (void)keyPath, (void)context;
    if (NSThread.isMainThread)
        [self changed:object change:change];
    else
        dispatch_async(dispatch_get_main_queue(), ^{ [self changed:object change:change]; });
}
@end

namespace mz {
namespace engine {

namespace {

// Straight into the string's own buffer: an NSData was made for every title
// read, and copied again. UTF-32 has at most as many units as UTF-16 has.
std::wstring wide(NSString* s)
{
    std::wstring w;
    const NSUInteger n = s.length;
    if (!n)
        return w;
    w.resize(n);
    NSUInteger used = 0;
    if (![s getBytes:w.data() maxLength:n * sizeof(wchar_t) usedLength:&used encoding:NSUTF32LittleEndianStringEncoding
              options:NSStringEncodingConversionAllowLossy range:NSMakeRange(0, n) remainingRange:nullptr])
        return std::wstring();
    w.resize(used / sizeof(wchar_t));
    return w;
}

// ---- The screens, as the frame thread last read them (any thread reads)

struct Screen
{
    uint32_t     id = 0;
    std::wstring name;
    // Its own across reconnects: vendor-model-serial -- or, with no serial
    // number (many monitors' EDID has none, and a screen with no EDID at all
    // -- AirPlay, Sidecar, a virtual one -- has neither), or one another
    // screen has too, vendor-model-u<macOS' own UUID for the display>: two
    // alike shared one id, and so one list of pins.
    std::wstring stable;
    std::wstring legacy;   // vendor-model-serial, what `stable` was for all: lists kept under it move (pins.cpp)
    // vendor-model-u<UUID> whether `stable` is it or not: one of two alike
    // has it as `stable` only while the other is there too (pins.cpp).
    std::wstring by_uuid;
    CGRect       full{}, visible{};   // points, desktop top-left
};

std::mutex          g_screens_mu;
std::vector<Screen> g_screens;   // NSScreen.screens' order: the main one first

std::wstring plain_name(NSScreen* s)
{
    if (@available(macOS 10.15, *))
        return wide(s.localizedName);
    return std::wstring();
}

// vendor-model-u<UUID>: the display's UUID as macOS keeps its own settings
// by; `legacy` when it has none.
std::wstring uuid_id(uint32_t display, const std::wstring& legacy)
{
    CFUUIDRef u = CGDisplayCreateUUIDFromDisplayID(display);
    if (!u)
        return legacy;
    CFStringRef str = CFUUIDCreateString(nullptr, u);
    CFRelease(u);
    if (!str)
        return legacy;
    const std::wstring id = legacy.substr(0, legacy.rfind(L'-') + 1) + L"u" + wide((__bridge NSString*)str);
    CFRelease(str);
    return id;
}

void read_screens()
{
    std::vector<Screen> list;
    NSArray<NSScreen*>* all = NSScreen.screens;
    const CGFloat top = all.count ? NSMaxY(all[0].frame) : 0;
    // Each screen's localized name read once: it was read again for every
    // screen before it, for each screen.
    std::vector<std::wstring> names;
    names.reserve(all.count);
    for (NSScreen* s in all)
        names.push_back(plain_name(s));
    for (NSUInteger k = 0; k < all.count; ++k)
    {
        NSScreen* s = all[k];
        Screen sc;
        NSNumber* n = s.deviceDescription[@"NSScreenNumber"];
        sc.id = n ? n.unsignedIntValue : 0;
        // DIL's Screen.name (dil_desktop_cocoa.mm screen_name): " (2)" after a second alike.
        const std::wstring& base = names[k];
        int before = 0;
        for (NSUInteger o = 0; o < k; ++o)
            if (names[o] == base)
                ++before;
        sc.name = before ? base + L" (" + std::to_wstring(before + 1) + L")" : base;
        const uint32_t serial = CGDisplaySerialNumber(sc.id);
        sc.legacy = std::to_wstring(CGDisplayVendorNumber(sc.id)) + L"-" + std::to_wstring(CGDisplayModelNumber(sc.id)) +
                    L"-" + std::to_wstring(serial);
        sc.by_uuid = uuid_id(sc.id, sc.legacy);
        sc.stable  = serial ? sc.legacy : sc.by_uuid;
        const NSRect f = s.frame, v = s.visibleFrame;
        sc.full    = CGRectMake(f.origin.x, top - NSMaxY(f), f.size.width, f.size.height);
        sc.visible = CGRectMake(v.origin.x, top - NSMaxY(v), v.size.width, v.size.height);
        list.push_back(sc);
    }
    // Two with one serial number (a maker that gives every unit the same).
    for (Screen& a : list)
        for (const Screen& b : list)
            if (&a != &b && a.legacy == b.legacy && a.stable == a.legacy)
            {
                a.stable = a.by_uuid;
                break;
            }
    std::lock_guard<std::mutex> lock(g_screens_mu);
    g_screens = std::move(list);
}

// The screen holding most of `r` (desktop points); the main one when none.
uint32_t screen_of(CGRect r)
{
    std::lock_guard<std::mutex> lock(g_screens_mu);
    uint32_t best = g_screens.empty() ? 0 : g_screens[0].id;
    CGFloat  most = 0;
    for (const Screen& s : g_screens)
    {
        const CGRect i = CGRectIntersection(s.full, r);
        const CGFloat a = CGRectIsNull(i) ? 0 : i.size.width * i.size.height;
        if (a > most)
        {
            most = a;
            best = s.id;
        }
    }
    return best;
}

// ---- The Accessibility thread

CFRunLoopRef            g_loop = nullptr;
std::atomic<bool>       g_trusted{ false };
std::atomic<int>        g_front_pid{ 0 };
// Nobody sees the desktop (the Mac asleep or going to sleep, its screens
// asleep, the screen locked, another user in front): what the apps and the
// window server say of the windows then is not what is there (scan_app).
std::atomic<bool>       g_unseen{ false };
const int               g_self = getpid();

void on_ax(void (^block)())
{
    if (!g_loop)
        return;
    CFRunLoopPerformBlock(g_loop, kCFRunLoopDefaultMode, block);
    CFRunLoopWakeUp(g_loop);
}

struct Win
{
    AXUIElementRef el = nullptr;   // retained
    std::wstring   title;
    bool           minimized = false;
    bool           fullscreen = false;
    CGRect         frame{};
    uint64_t       seen = 0;       // the order windows were first seen in
    double         missing_since = 0;   // gone from the app's list since (scan_app's grace); 0: listed
    bool           unread = false;      // a read of it went unanswered: read again at the next scan, full or not
    bool           noted = false;       // its notifications are registered (not while its app takes none: App::polled)
    int            note_tries = 0;      // registrations of them that failed: given up after a few
    bool           frame_due = false;   // moved or resized since its frame was read: read at the next publish
};

struct App
{
    int                               pid = 0;
    AXUIElementRef                    el  = nullptr;   // retained
    AXObserverRef                     obs = nullptr;   // retained
    std::wstring                      path;
    bool                              hidden = false;
    bool                              observing = false;
    // Its own notifications (kAppNotes, a bit each): `notes_on` registered,
    // `notes_done` those and the ones it says it has not got. One it gave
    // no answer about (busy, launching) is asked for again at the next scan.
    unsigned                          notes_on = 0, notes_done = 0;
    // Windows of its list that get no button, for good as far as their kind
    // tells (a panel, a dialog, no window at all), and when each was last
    // asked (CFAbsoluteTime): not asked again at every scan (scan_app).
    std::unordered_map<CGWindowID, double> rejected;
    // Windows of its list with no kind yet (no subrole: some apps name it a
    // moment after they list the window), and how often each was asked
    // again: looked at once more shortly, a few times (scan_app).
    std::unordered_map<CGWindowID, int> unsettled;
    // It takes no notification at all (not "not ready yet": it says it has
    // none): its windows are read all the same, and again every few seconds.
    bool                              polled = false;
    int                               tries = 0;
    // One rescan waiting at most (scan_later): every reason to look again
    // joins it, so a busy app's retries never pile up into many chains --
    // brought forward when one is wanted sooner than it is due.
    CFRunLoopTimerRef                 rescan = nullptr;   // retained; null: none waiting
    double                            rescan_at = 0;      // when it fires (CFAbsoluteTime)
    double                            backoff = 0;   // the wait after an unanswered read; 0 after an answer
    // Its focused and main windows, as its notifications last said (or
    // read_front): publish() asks no app, so a hung front app never holds
    // up every list (front_window).
    CGWindowID                        focused = 0, main = 0;
    std::map<CGWindowID, Win>         wins;
    // Its process's exit (watch_exit), and which record of that pid it is:
    // a late exit event never removes a later app given the same pid.
    dispatch_source_t                 exit_watch = nullptr;
    uint64_t                          gen = 0;
};

// AX thread only.
std::map<int, App>  g_apps;
uint64_t            g_seq = 0;
// The order number (Win::seen) of each window dropped from its app's list
// while its app runs: one on a Space not in front is left out of that list,
// and back in it, it was numbered anew -- without reorderTaskButtons (the
// bars in the tracker's order) its button came back at another place after
// every Space switch. Kept while the window server knows the window
// (prune_away).
std::unordered_map<CGWindowID, uint64_t> g_away_seen;
bool                g_publish_due = false;
bool                g_displays_due = false;

void publish_soon(bool displays = false);
void scan_app(App& a, bool full = true);

const CFStringRef kAppNotes[] = { kAXWindowCreatedNotification, kAXFocusedWindowChangedNotification,
                                  kAXMainWindowChangedNotification, kAXApplicationHiddenNotification,
                                  kAXApplicationShownNotification };
const CFStringRef kWinNotes[] = { kAXUIElementDestroyedNotification, kAXWindowMiniaturizedNotification,
                                  kAXWindowDeminiaturizedNotification, kAXTitleChangedNotification,
                                  kAXWindowMovedNotification, kAXWindowResizedNotification };

// A window's record dropped: its notifications taken back from the app, so a
// window the app keeps (hidden, for good) is not observed for nothing.
void forget_window(App& a, Win& w);

// g_away_seen without the windows the window server no longer knows (closed).
void prune_away()
{
    if (g_away_seen.empty())
        return;
    std::vector<const void*> values;
    values.reserve(g_away_seen.size());
    for (const auto& [id, seen] : g_away_seen)
        values.push_back((const void*)(uintptr_t)id);
    std::unordered_map<CGWindowID, uint64_t> known;
    CFArrayRef ids = CFArrayCreate(nullptr, values.data(), (CFIndex)values.size(), nullptr);
    if (!ids)
        return;   // nothing asked: all kept until the next time (CFRelease(null) crashes)
    if (CFArrayRef info = CGWindowListCreateDescriptionFromArray(ids))
    {
        for (NSDictionary* d in (__bridge NSArray*)info)
        {
            const CGWindowID id = [d[(__bridge ::id)kCGWindowNumber] unsignedIntValue];
            if (auto it = g_away_seen.find(id); it != g_away_seen.end())
                known.emplace(id, it->second);
        }
        CFRelease(info);
    }
    CFRelease(ids);
    g_away_seen = std::move(known);
}

void forget_window(App& a, Win& w)
{
    if (!w.el)
        return;
    if (a.obs && w.noted)
        for (CFStringRef note : kWinNotes)
            AXObserverRemoveNotification(a.obs, w.el, note);
    w.noted = false;
    CFRelease(w.el);
    w.el = nullptr;
}

// The app's windows read again (all of them, scan_app's full read) in
// `delay` seconds -- unless a rescan is waiting already, which this one
// joins: moved earlier when this one is sooner (a minimizing window's 0.6 s
// look was lost behind a busy app's 10 s wait). True when the rescan is now
// due at `delay`, false when one already due sooner stands.
bool scan_later(App& a, double delay)
{
    const double at = CFAbsoluteTimeGetCurrent() + delay;
    if (a.rescan)
    {
        if (at >= a.rescan_at)
            return false;
        a.rescan_at = at;
        CFRunLoopTimerSetNextFireDate(a.rescan, at);
        return true;
    }
    const int pid = a.pid;
    a.rescan_at = at;
    a.rescan = CFRunLoopTimerCreateWithHandler(nullptr, at, 0, 0, 0, ^(CFRunLoopTimerRef) {
        auto it = g_apps.find(pid);
        if (it == g_apps.end())
            return;
        App& app = it->second;
        if (app.rescan)
        {
            CFRelease(app.rescan);   // the run loop holds it while it fires
            app.rescan = nullptr;
        }
        scan_app(app);
    });
    CFRunLoopAddTimer(g_loop, a.rescan, kCFRunLoopDefaultMode);
    return true;
}

// An unanswered read: looked at again later, each time later while it stays
// unanswered (0.5 s doubling to 10 s). The wait grows only when it is the
// one the rescan now waits for -- not at every unanswered read a sooner
// rescan already covers.
void back_off(App& a)
{
    const double next = std::min(10.0, a.backoff > 0 ? a.backoff * 2 : 0.5);
    if (scan_later(a, next))
        a.backoff = next;
}

void release_app(App& a)
{
    if (a.exit_watch)
    {
        dispatch_source_cancel(a.exit_watch);
#if !__has_feature(objc_arc)
        dispatch_release(a.exit_watch);
#endif
        a.exit_watch = nullptr;
    }
    if (a.rescan)
    {
        CFRunLoopTimerInvalidate(a.rescan);
        CFRelease(a.rescan);
        a.rescan = nullptr;
    }
    // The windows' notifications not taken back one by one (six messages a
    // window, each a wait on an app that hangs as it is force-quit): the
    // observer goes below, and with it every registration made through it.
    for (auto& [id, w] : a.wins)
    {
        w.noted = false;
        forget_window(a, w);
    }
    a.wins.clear();
    if (a.obs)
    {
        CFRunLoopRemoveSource(g_loop, AXObserverGetRunLoopSource(a.obs), kCFRunLoopDefaultMode);
        CFRelease(a.obs);
        a.obs = nullptr;
    }
    if (a.el)
    {
        CFRelease(a.el);
        a.el = nullptr;
    }
}

// The Accessibility permission granted again after it was taken away: every
// app's observer made anew (observe) and every window's notifications
// registered again (scan_app). The ones made before the permission went are
// dead, yet each app counted as observed and each window as registered, so
// nothing was heard of any of them -- titles, minimizing, closing, new
// windows -- until Maczee restarted. The windows' own elements stay good.
void reset_observers()
{
    for (auto& [pid, a] : g_apps)
    {
        for (auto& [id, w] : a.wins)
        {
            w.noted      = false;   // their registrations go with the observer below
            w.note_tries = 0;
        }
        if (a.obs)
        {
            CFRunLoopRemoveSource(g_loop, AXObserverGetRunLoopSource(a.obs), kCFRunLoopDefaultMode);
            CFRelease(a.obs);
            a.obs = nullptr;
        }
        a.notes_on = a.notes_done = 0;
        a.observing = a.polled = false;
        a.tries                = 0;
    }
}

// Whether the app answered a read: a value, or "it has none". A timeout (a
// busy or hung app) or an element gone says nothing about the value, and
// the caller keeps what it had: read as "no", a busy app's windows dimmed
// (taken for minimizing), lost their titles and jumped to the main screen
// (a zero frame).
bool answered(AXError e)
{
    return e == kAXErrorSuccess || e == kAXErrorNoValue || e == kAXErrorAttributeUnsupported;
}

// `out` set only when the app answered (false: left as it was).
bool read_string(AXUIElementRef el, CFStringRef attr, std::wstring& out)
{
    CFTypeRef v = nullptr;
    if (!answered(AXUIElementCopyAttributeValue(el, attr, &v)))
        return false;
    out.clear();
    if (v)
    {
        if (CFGetTypeID(v) == CFStringGetTypeID())
            out = wide((__bridge NSString*)v);
        CFRelease(v);
    }
    return true;
}

bool read_bool(AXUIElementRef el, CFStringRef attr, bool& out)
{
    CFTypeRef v = nullptr;
    if (!answered(AXUIElementCopyAttributeValue(el, attr, &v)))
        return false;
    out = false;
    if (v)
    {
        if (CFGetTypeID(v) == CFBooleanGetTypeID())
            out = CFBooleanGetValue((CFBooleanRef)v);
        CFRelease(v);
    }
    return true;
}

// Several attributes of an element in one message to its app (each read
// alone is a message, and a wait while the app is busy): a window's title,
// state and frame cost four or five, a menu item up to five.
struct Values
{
    CFArrayRef list = nullptr;
    AXError    err  = kAXErrorFailure;

    Values(AXUIElementRef el, std::initializer_list<CFStringRef> attrs)
    {
        CFArrayRef names = CFArrayCreate(nullptr, (const void**)attrs.begin(), (CFIndex)attrs.size(), &kCFTypeArrayCallBacks);
        if (!names || !el)
        {
            if (names)
                CFRelease(names);
            return;   // nothing asked: err stays a failure (CFRelease(null) crashes)
        }
        err = AXUIElementCopyMultipleAttributeValues(el, names, 0, &list);
        CFRelease(names);
        if (err == kAXErrorSuccess && (!list || CFGetTypeID(list) != CFArrayGetTypeID()))
            err = kAXErrorFailure;
    }
    ~Values()
    {
        if (list)
            CFRelease(list);
    }
    Values(const Values&) = delete;
    Values& operator=(const Values&) = delete;

    // The app gave no answer in time (busy, hung): asking it more now only waits again.
    bool hung() const { return err == kAXErrorCannotComplete; }

    // Whether attribute `i` was answered (answered()); `v` its value
    // (borrowed), null when it has none. One that failed comes back as an
    // AXValue holding its error.
    bool at(CFIndex i, CFTypeRef& v) const
    {
        v = nullptr;
        if (err != kAXErrorSuccess || i >= CFArrayGetCount(list))
            return false;
        CFTypeRef x = CFArrayGetValueAtIndex(list, i);
        if (!x || x == kCFNull)
            return true;
        if (CFGetTypeID(x) == AXValueGetTypeID() && AXValueGetType((AXValueRef)x) == (AXValueType)kAXValueAXErrorType)
        {
            AXError e = kAXErrorFailure;
            AXValueGetValue((AXValueRef)x, (AXValueType)kAXValueAXErrorType, &e);
            return answered(e);
        }
        v = x;
        return true;
    }
    // As read_string and read_bool: `out` set only when answered.
    bool string_at(CFIndex i, std::wstring& out) const
    {
        CFTypeRef v = nullptr;
        if (!at(i, v))
            return false;
        out = v && CFGetTypeID(v) == CFStringGetTypeID() ? wide((__bridge NSString*)v) : std::wstring();
        return true;
    }
    bool bool_at(CFIndex i, bool& out) const
    {
        CFTypeRef v = nullptr;
        if (!at(i, v))
            return false;
        out = v && CFGetTypeID(v) == CFBooleanGetTypeID() && CFBooleanGetValue((CFBooleanRef)v);
        return true;
    }
    // A place and a size (attributes `pos` and `size`), both there, or false.
    bool frame_at(CFIndex pos, CFIndex size, CGRect& out) const
    {
        CFTypeRef pv = nullptr, sv = nullptr;
        CGPoint   p{};
        CGSize    s{};
        if (!at(pos, pv) || !at(size, sv) || !pv || !sv || CFGetTypeID(pv) != AXValueGetTypeID() ||
            CFGetTypeID(sv) != AXValueGetTypeID() ||
            !AXValueGetValue((AXValueRef)pv, (AXValueType)kAXValueCGPointType, &p) ||
            !AXValueGetValue((AXValueRef)sv, (AXValueType)kAXValueCGSizeType, &s))
            return false;
        out = CGRectMake(p.x, p.y, s.width, s.height);
        return true;
    }
};


const CFStringRef kFullScreenAttr = CFSTR("AXFullScreen");

// Whether `r` (desktop points) may be a window in full screen: within a
// screen and down to its bottom edge. Only then is a window asked whether it
// is. Not "covers the whole screen", as it was: under a MacBook's camera
// housing a full-screen window starts below the top, and a Split View tile
// has half the width -- neither was asked, and the work-area nudge resized
// them. (A window that merely reaches the bottom is asked too: one call.)
bool may_be_full_screen(CGRect r)
{
    std::lock_guard<std::mutex> lock(g_screens_mu);
    for (const Screen& s : g_screens)
        if (std::fabs(CGRectGetMaxY(r) - CGRectGetMaxY(s.full)) < 1.0 && r.origin.x > s.full.origin.x - 1.0 &&
            CGRectGetMaxX(r) < CGRectGetMaxX(s.full) + 1.0 && r.origin.y > s.full.origin.y - 1.0)
            return true;
    return false;
}

// A frame read for the window: kept while it is minimized (the place it
// comes back to). `fs`: what its AXFullScreen said, when `fs_answered` --
// counted only for a frame that may be a full-screen one.
void set_frame(Win& w, CGRect f, bool fs_answered, bool fs)
{
    if (!w.minimized || CGRectIsEmpty(w.frame))
        w.frame = f;
    if (!may_be_full_screen(f))
        w.fullscreen = false;
    else if (fs_answered)
        w.fullscreen = fs;
}

// The window's frame read again, AXFullScreen with it: one message (Values)
// -- its place, its size and then AXFullScreen were up to three, for every
// step of a drag. False when the app did not answer; `hung` set when it gave
// no answer in time.
bool reread_frame(Win& w, AXUIElementRef el, bool* hung = nullptr)
{
    const Values v(el, { kAXPositionAttribute, kAXSizeAttribute, kFullScreenAttr });
    if (hung)
        *hung = v.hung();
    CGRect f;
    if (!v.frame_at(0, 1, f))
        return false;
    bool       fs  = false;
    const bool ans = v.bool_at(2, fs);
    set_frame(w, f, ans, fs);
    return true;
}

// The record of the window `el` is (no call to the app), or null.
Win* win_of(App& a, AXUIElementRef el)
{
    CGWindowID id = 0;
    if (MzAXGetWindow(el, &id) != kAXErrorSuccess || !id)
        return nullptr;
    auto it = a.wins.find(id);
    return it == a.wins.end() ? nullptr : &it->second;
}

// The app's focused and main windows read (one message, Values: two calls
// before): as it comes to the front, and when a notification of them names
// no window. Each kept as it was when unanswered.
void read_front(App& a)
{
    const Values v(a.el, { kAXFocusedWindowAttribute, kAXMainWindowAttribute });
    auto read = [&](CFIndex i, CGWindowID& out) {
        CFTypeRef el = nullptr;
        if (!v.at(i, el))
            return;
        CGWindowID id = 0;
        if (el && CFGetTypeID(el) == AXUIElementGetTypeID())
            MzAXGetWindow((AXUIElementRef)el, &id);
        out = id;
    };
    read(0, a.focused);
    read(1, a.main);
}

void ax_note(AXObserverRef, AXUIElementRef el, CFStringRef note, void* refcon)
{
    const int pid = (int)(intptr_t)refcon;
    auto it = g_apps.find(pid);
    if (it == g_apps.end())
        return;
    App& a = it->second;
    // Focus moved: the window the note names kept for publish(). One the app
    // has a record of needs nothing more; another (new, or a panel) has the
    // app's windows read again, as every focus change did before.
    const bool focus = CFEqual(note, kAXFocusedWindowChangedNotification);
    if (focus || CFEqual(note, kAXMainWindowChangedNotification))
    {
        CGWindowID id = 0;
        if (MzAXGetWindow(el, &id) == kAXErrorSuccess && id)
            (focus ? a.focused : a.main) = id;
        else
            read_front(a);
        if (id && a.wins.count(id))
        {
            publish_soon();
            return;
        }
        scan_app(a, false);
        return;
    }
    // One window's own change: only that window read again (a call or two),
    // not the whole app (four or more a window) -- a drag sends a move per
    // step, and a terminal or a browser retitles its window all the time.
    Win* const rec = win_of(a, el);
    if (Win* w = rec)
    {
        if (CFEqual(note, kAXWindowMovedNotification) || CFEqual(note, kAXWindowResizedNotification))
        {
            // Read once, as the list is next made (publish), not at every
            // step of a drag: each read is a message to the app, and a drag
            // sends many steps between two lists.
            w->frame_due = true;
            publish_soon();
            return;
        }
        // The window itself, not an element inside it that its registration
        // hears of too (a tab's title).
        if (w->el && CFEqual(el, w->el))
        {
            if (CFEqual(note, kAXWindowMiniaturizedNotification))
            {
                w->minimized = true;
                publish_soon();
                return;
            }
            if (CFEqual(note, kAXWindowDeminiaturizedNotification))
            {
                w->minimized = false;
                reread_frame(*w, el);
                publish_soon();
                return;
            }
        }
    }
    // A title changed: the window's own, or one inside it (a tab's, a
    // document's) that its registration hears of too. Only notes registered
    // on the windows recorded tell of titles, so it is one of theirs -- its
    // title read again (one call), not the whole app read again as a
    // browser's tabs retitle themselves. Its window not found (dropped
    // since): nothing to show.
    if (CFEqual(note, kAXTitleChangedNotification))
    {
        Win* w = rec;
        if (!w)
        {
            CFTypeRef v = nullptr;
            if (AXUIElementCopyAttributeValue(el, kAXWindowAttribute, &v) == kAXErrorSuccess && v)
            {
                if (CFGetTypeID(v) == AXUIElementGetTypeID())
                    w = win_of(a, (AXUIElementRef)v);
                CFRelease(v);
            }
        }
        if (!w || !w->el)
            return;
        if (read_string(w->el, kAXTitleAttribute, w->title))
            publish_soon();
        else
        {
            w->unread = true;   // busy: read again with the rest, later
            back_off(a);
        }
        return;
    }
    // A window gone: the app's list read (what drops it, with the grace a
    // minimizing window has), not every other window of the app with it.
    if (CFEqual(note, kAXUIElementDestroyedNotification))
    {
        scan_app(a, false);
        return;
    }
    // A window recorded, its note not handled above: all of them read again,
    // as before. Otherwise (a window created, the app hidden or shown, a
    // window gone): its list, and only the windows new to it.
    scan_app(a, rec != nullptr);
}

// The app's observer, its notifications registered. False while the app is
// not ready to answer (just launched): tried again a little later.
bool observe(App& a)
{
    // Every one settled, some registered: nothing left to ask. With one
    // registered and another unanswered (the app busy as it launched), the
    // app counted as observed and the other was never asked for again: its
    // new windows, say, went unheard of until it was next activated.
    const unsigned all = (1u << (sizeof kAppNotes / sizeof kAppNotes[0])) - 1;
    if (a.notes_on && a.notes_done == all)
        return true;
    if (!a.obs)
    {
        if (AXObserverCreate(a.pid, &ax_note, &a.obs) != kAXErrorSuccess)
            return false;
        // Once, as it is made: this ran again at every retry of an app slow
        // to answer.
        CFRunLoopAddSource(g_loop, AXObserverGetRunLoopSource(a.obs), kCFRunLoopDefaultMode);
    }
    // None registered yet: every one asked for again, the refused too.
    if (!a.notes_on)
        a.notes_done = 0;
    unsigned bit = 1;
    for (CFStringRef n : kAppNotes)
    {
        const unsigned b = bit;
        bit <<= 1;
        if (a.notes_done & b)
            continue;
        const AXError e = AXObserverAddNotification(a.obs, a.el, n, (void*)(intptr_t)a.pid);
        // No answer in time: the rest not asked in this try -- each waited
        // its timeout out too, five of them on the one Accessibility thread
        // for every app not answering, at every scan.
        if (e == kAXErrorCannotComplete)
            break;
        if (e == kAXErrorSuccess || e == kAXErrorNotificationAlreadyRegistered)
            a.notes_on |= b, a.notes_done |= b;
        // Refused for good, as far as this try tells: the app answered, and
        // has no such notification. No answer (launching, busy), its element
        // not there yet or the permission gone are tried again instead.
        else if (e == kAXErrorNotificationUnsupported || e == kAXErrorNotImplemented ||
                 e == kAXErrorActionUnsupported || e == kAXErrorAttributeUnsupported)
            a.notes_done |= b;
    }
    a.observing = a.notes_on != 0;
    a.polled    = !a.observing && a.notes_done == all;
    return a.observing;
}

// Whether a window not seen before gets a button: an app's standard window,
// as the Dock's window list and ⌘` count them (not its panels, sheets or
// popovers) -- or any window minimized: Finder's says it is an AXDialog
// while it is in the Dock, and its button went as it was minimized
// (2026-12-02). A dialog cannot be minimized, so nothing else comes in by
// it. 1 yes, 0 no, -1 the app did not answer (asked again at the next scan).
// One message (Values). `hung`: set when the app gave no answer in time.
// `settled`: set with a "no" its kind makes final -- no window, or a dialog
// or a floating panel; a window with no subrole yet (some apps name it a
// moment after they list it) may still become a standard one.
int wanted(AXUIElementRef w, bool& hung, bool& settled)
{
    const Values v(w, { kAXRoleAttribute, kAXSubroleAttribute, kAXMinimizedAttribute });
    hung = hung || v.hung();
    std::wstring role, sub;
    if (!v.string_at(0, role))
        return -1;
    if (role != L"AXWindow")
    {
        settled = !role.empty();
        return 0;
    }
    if (!v.string_at(1, sub))
        return -1;
    if (sub == L"AXStandardWindow")
        return 1;
    bool mini = false;
    if (!v.bool_at(2, mini))
        return -1;
    if (mini)
        return 1;
    settled = sub == L"AXDialog" || sub == L"AXSystemDialog" || sub == L"AXFloatingWindow" ||
              sub == L"AXSystemFloatingWindow";
    return 0;
}

// A listed window's title, state and frame read, each kept as it was when
// the app did not answer it. False when one went unanswered. One message
// for all of it (Values), AXFullScreen included -- four or five before.
// `hung`: set when the app gave no answer in time.
bool read_window(Win& rec, AXUIElementRef w, bool& hung)
{
    const Values v(w, { kAXTitleAttribute, kAXMinimizedAttribute, kAXPositionAttribute, kAXSizeAttribute,
                        kFullScreenAttr });
    hung    = hung || v.hung();
    bool ok = v.string_at(0, rec.title);
    ok      = v.bool_at(1, rec.minimized) && ok;
    CGRect f;
    if (v.frame_at(2, 3, f))
    {
        bool       fs  = false;
        const bool ans = v.bool_at(4, fs);
        set_frame(rec, f, ans, fs);
    }
    else
        ok = false;
    return ok;
}

// The app's windows read again: the ones gone dropped, new ones observed.
// `full`: every window's title, state and frame read again too -- after a
// Space switch, a screen change, the permission granted, and every rescan
// scan_later waited for (a busy app answering again). Not full (the app
// activated, a window created, the focus on a window it has no record of):
// only the windows new to it (or back in its list, or not answered last
// time) are read; its own notifications keep the others' up to date, and
// reading them all cost four calls a window at every app switch.
void scan_app(App& a, bool full)
{
    // Without the permission every read is refused (kAXErrorAPIDisabled),
    // which looked like a busy app: every app asked again every 10 s for
    // nothing. The window server's list stands in (publish); rescan_all
    // follows the grant.
    if (!g_trusted.load())
    {
        publish_soon();
        return;
    }
    if (!observe(a) && !a.polled)
    {
        // Not ready (launching): soon, a few times -- then, for an app slow
        // to start or one that never answers, every 10 s growing to a
        // minute: before, it went unfollowed until it was activated, and a
        // background app's windows never got a button. Without the
        // permission nothing is waited for: rescan_all follows its grant.
        ++a.tries;
        scan_later(a, a.tries <= 6 ? 0.5 * a.tries : std::min(60.0, 10.0 * (a.tries - 6)));
        return;
    }
    a.tries = 0;   // ready: should it be unready again, its retries start short, not at a minute
    CFTypeRef list = nullptr;
    std::unordered_set<CGWindowID> now;
    const AXError err = AXUIElementCopyAttributeValue(a.el, kAXWindowsAttribute, &list);
    // Not answered (busy past the 0.25 s timeout, launching): no news, not
    // "no windows" -- read so, a busy app's buttons went, and a window came
    // back only at the app's next notification (2026-12-03). Asked again,
    // later each time it stays unanswered (0.5 s doubling to 10 s): a hung
    // app costs the thread a timeout now and then, not half its time.
    if (err != kAXErrorSuccess && err != kAXErrorNoValue)
    {
        back_off(a);
        return;
    }
    // A window the app answered nothing about (no role yet, its title not
    // read): the same, the list read again later.
    // The app stopped answering part-way (`hung`): nothing more is asked of
    // it in this scan -- each further read waited its 0.25 s out, four a
    // window, for every app at a Space switch. What was not read is marked
    // (unread) and read at the rescan back_off sets.
    bool unanswered = false, hung = false;
    // The windows listed that get no button, as last asked (App::rejected):
    // a panel, a dialog or a popover was asked what it is at every scan -- a
    // message each, at every app switch and every move of the focus onto
    // one. Kept while it is listed, and asked again after a few seconds all
    // the same (a kind that is not what it seemed costs a late button, not a
    // missing one).
    constexpr double kRejectedFor = 5.0;
    const double     asked_at     = CFAbsoluteTimeGetCurrent();
    std::unordered_map<CGWindowID, double> rejected;
    // The windows with no kind yet (App::unsettled): nothing told of the
    // subrole an app gave one a moment after it listed it, and the window
    // had no button until something else had the app read again.
    constexpr int kUnsettledTries = 6;
    std::unordered_map<CGWindowID, int> unsettled;
    bool look_again = false;
    if (err == kAXErrorSuccess && list)
    {
        const CFIndex n = CFGetTypeID(list) == CFArrayGetTypeID() ? CFArrayGetCount((CFArrayRef)list) : 0;
        for (CFIndex i = 0; i < n; ++i)
        {
            AXUIElementRef w = (AXUIElementRef)CFArrayGetValueAtIndex((CFArrayRef)list, i);
            CGWindowID id = 0;
            if (MzAXGetWindow(w, &id) != kAXErrorSuccess || !id)
                continue;
            // Only a window not seen before is asked whether it gets a
            // button: its role and subrole stay what they were.
            if (!a.wins.count(id))
            {
                if (auto r = a.rejected.find(id); r != a.rejected.end() && asked_at - r->second < kRejectedFor)
                {
                    rejected.emplace(id, r->second);
                    continue;
                }
                if (hung)
                {
                    unanswered = true;
                    continue;
                }
                bool      settled = false;
                const int want    = wanted(w, hung, settled);
                if (want < 0)
                    unanswered = true;
                if (want == 0 && settled)
                    rejected.emplace(id, asked_at);
                else if (want == 0)
                {
                    auto was = a.unsettled.find(id);
                    const int tries = was != a.unsettled.end() ? was->second : 0;
                    unsettled.emplace(id, tries + 1);
                    if (tries < kUnsettledTries)
                        look_again = true;
                }
                if (want <= 0)
                    continue;
            }
            now.insert(id);
            Win& rec = a.wins[id];
            // Back in the list after its grace (below): marked minimized
            // then, so read again whatever the scan.
            bool read = full || rec.unread || rec.missing_since != 0;
            rec.missing_since = 0;
            if (!rec.el)
            {
                rec.el   = (AXUIElementRef)CFRetain(w);
                // Back from another Space: the place it had (g_away_seen).
                if (auto was = g_away_seen.find(id); was != g_away_seen.end())
                {
                    rec.seen = was->second;
                    g_away_seen.erase(was);
                }
                else
                    rec.seen = ++g_seq;
                read = true;
            }
            // Registered only once the app took every one: unanswered (the
            // app busy as it made the window), the window counted as
            // registered all the same and never told of its title, its
            // minimizing or its end. Asked again at the next scan (already
            // registered is fine); not of an app that stopped answering in
            // this one -- six more waits a window.
            if (a.observing && !rec.noted && !hung)
            {
                bool all = true;
                for (CFStringRef note : kWinNotes)
                {
                    const AXError e = AXObserverAddNotification(a.obs, w, note, (void*)(intptr_t)a.pid);
                    if (e == kAXErrorCannotComplete)
                    {
                        hung = true;
                        all  = false;
                        break;
                    }
                    // One the app has not got is settled too: asking again changes nothing.
                    if (e != kAXErrorSuccess && e != kAXErrorNotificationAlreadyRegistered &&
                        e != kAXErrorNotificationUnsupported && e != kAXErrorNotImplemented)
                        all = false;
                }
                // Given up after a few tries: a window that refuses them for
                // good is not asked every ten seconds for as long as it is open.
                rec.noted = all || ++rec.note_tries >= 5;
                if (!rec.noted)
                    unanswered = true;   // the rescan back_off sets asks again
            }
            else if (a.observing && !rec.noted)
                unanswered = true;
            if (read)
            {
                rec.unread = hung || !read_window(rec, w, hung);
                if (rec.unread)
                    unanswered = true;
            }
        }
        CFRelease(list);
    }
    a.rejected  = std::move(rejected);    // those no longer listed forgotten
    a.unsettled = std::move(unsettled);   // likewise
    // Gone from the app's list -- but a window minimizing is missing from it
    // for the animation's length (Finder's), and dropping it then took its
    // button away and brought it back at another place (2026-12-03): kept
    // while the window server still shows a window by its number on screen,
    // for a few seconds at most (an app may keep a closed window, hidden, for
    // good). Not on screen -- a window on another Space, which the app's list
    // leaves out once that Space is not in front -- it goes at once, rather
    // than its button dimming for the grace's length at every Space switch.
    // Nothing dropped while nobody sees the desktop (g_unseen): asleep or
    // locked, an app lists no window at all and the window server has none
    // on screen, so every scan then (the screens changing as they sleep and
    // wake) took the app's buttons away -- and nothing brought them back
    // after the wake but the app's next activation (2026-12-07). Kept as
    // they were; the scan that follows the wake drops the ones really gone
    // (a moment after it: g_unseen holds until then, set_unseen).
    std::vector<CGWindowID> missing;
    if (!g_unseen.load())
        for (const auto& [id, w] : a.wins)
            if (!now.count(id))
                missing.push_back(id);
    std::unordered_set<CGWindowID> alive;
    if (!missing.empty())
    {
        // The numbers as the array's values themselves (no callbacks): one
        // pointer-sized value each, not the vector's 4-byte ones read 8 at a time.
        std::vector<const void*> values;
        values.reserve(missing.size());
        for (CGWindowID id : missing)
            values.push_back((const void*)(uintptr_t)id);
        if (CFArrayRef ids = CFArrayCreate(nullptr, values.data(), (CFIndex)values.size(), nullptr))
        {
            if (CFArrayRef info = CGWindowListCreateDescriptionFromArray(ids))
            {
                for (NSDictionary* d in (__bridge NSArray*)info)
                    if ([d[(__bridge ::id)kCGWindowIsOnscreen] boolValue])
                        alive.insert([d[(__bridge ::id)kCGWindowNumber] unsignedIntValue]);
                CFRelease(info);
            }
            CFRelease(ids);
        }
    }
    const double now_s = CFAbsoluteTimeGetCurrent();
    for (CGWindowID id : missing)
    {
        Win& rec = a.wins[id];
        if (!rec.missing_since)
            rec.missing_since = now_s;
        if (alive.count(id) && now_s - rec.missing_since < 3.0)
        {
            rec.minimized = true;   // what takes it off the list for a moment: its button dims at once
            continue;
        }
        alive.erase(id);
        if (rec.seen)
            g_away_seen[id] = rec.seen;   // on another Space, maybe: its place kept
        forget_window(a, rec);
        a.wins.erase(id);
    }
    // Closed ones forgotten: at every Space switch (rescan_all), and here
    // once many are kept.
    if (g_away_seen.size() > 64)
        prune_away();
    // Still there: looked at again shortly, when it is back in the list
    // (scan_later keeps the sooner of this and a backoff).
    if (!alive.empty())
        scan_later(a, 0.6);
    if (look_again)
        scan_later(a, 0.5);
    if (unanswered)
        back_off(a);
    else
        a.backoff = 0;
    // No notifications from it (observe): looked at again, all of it.
    if (a.polled)
        scan_later(a, 3.0);
    publish_soon();
}

void remove_app(int pid);

// The app's process watched for its exit, not only heard of: an app that
// makes itself background-only on its way out (Clock: activation policy
// "prohibited" as it quits) gets no NSWorkspaceDidTerminateApplication-
// Notification, and its windows stayed for good -- every read of a dead
// process fails as a busy app's does, which keeps what it had (2026-12-04).
void watch_exit(App& a)
{
    static uint64_t gens = 0;
    a.gen                = ++gens;
    a.exit_watch = dispatch_source_create(DISPATCH_SOURCE_TYPE_PROC, (uintptr_t)a.pid, DISPATCH_PROC_EXIT,
                                          dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
    if (!a.exit_watch)
        return;
    const int      pid = a.pid;
    const uint64_t gen = a.gen;
    dispatch_source_set_event_handler(a.exit_watch, ^{
        on_ax(^{
            auto it = g_apps.find(pid);
            if (it != g_apps.end() && it->second.gen == gen)
                remove_app(pid);
        });
    });
    dispatch_resume(a.exit_watch);
}

void add_app(int pid, const std::wstring& path, bool hidden)
{
    if (pid == g_self || pid <= 0 || g_apps.count(pid))
        return;
    // Gone already (a late launch or activation heard of): no record that
    // nothing would ever remove.
    if (kill(pid, 0) != 0 && errno == ESRCH)
        return;
    App& a   = g_apps[pid];
    a.pid    = pid;
    a.path   = path;
    a.hidden = hidden;
    watch_exit(a);
    a.el     = AXUIElementCreateApplication(pid);
    AXUIElementSetMessagingTimeout(a.el, 0.25f);
    scan_app(a);
    if (pid == g_front_pid.load())
        read_front(a);
}

void remove_app(int pid)
{
    auto it = g_apps.find(pid);
    if (it == g_apps.end())
        return;
    release_app(it->second);
    g_apps.erase(it);
    publish_soon();
}

AXUIElementRef element_of(CGWindowID id, int* pid = nullptr)
{
    for (auto& [p, a] : g_apps)
    {
        auto it = a.wins.find(id);
        if (it != a.wins.end())
        {
            if (pid)
                *pid = p;
            return it->second.el;
        }
    }
    return nullptr;
}

// The window in front: the frontmost app's focused window -- or, while a
// panel of it has the focus (Find, an inspector: no button of its own), its
// main window, the one the panel works on. As its notifications last said
// (App::focused, main): no call to the app, which before cost two at every
// list -- every 30 ms of a drag -- and half a second each while it hung.
CGWindowID front_window()
{
    auto it = g_apps.find(g_front_pid.load());
    if (it == g_apps.end())
        return 0;
    const App& a = it->second;
    if (a.focused && a.wins.count(a.focused))
        return a.focused;
    return a.main ? a.main : a.focused;
}

// ---- Without the Accessibility permission: the window server's list

std::map<CGWindowID, uint64_t> g_cg_seen;

std::vector<TrackedWindow> cg_list()
{
    std::vector<std::pair<uint64_t, TrackedWindow>> out;
    CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements,
                                                 kCGNullWindowID);
    std::unordered_set<CGWindowID> now;
    // The front app's topmost window is the one in front (the list runs top
    // down). Not "the topmost window, if it is the front app's": another
    // app's window above it (one ordered front without its app activating)
    // left no button lit at all.
    const int front_pid  = g_front_pid.load();
    bool      front_seen = false;
    if (list)
    {
        for (NSDictionary* d in (__bridge NSArray*)list)
        {
            const int pid = [d[(__bridge ::id)kCGWindowOwnerPID] intValue];
            if ([d[(__bridge ::id)kCGWindowLayer] intValue] != 0 || pid == g_self)
                continue;
            auto app = g_apps.find(pid);
            if (app == g_apps.end())
                continue;
            CGRect b;
            if (!CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)d[(__bridge ::id)kCGWindowBounds], &b) ||
                b.size.width < 60 || b.size.height < 40 || [d[(__bridge ::id)kCGWindowAlpha] doubleValue] <= 0)
                continue;
            const CGWindowID id = [d[(__bridge ::id)kCGWindowNumber] unsignedIntValue];
            now.insert(id);
            uint64_t& seen = g_cg_seen[id];
            if (!seen)
                seen = ++g_seq;
            TrackedWindow t;
            t.hwnd = hwnd_of_id(id);
            NSString* name = d[(__bridge ::id)kCGWindowName];
            t.title = name.length ? wide(name) : wide(d[(__bridge ::id)kCGWindowOwnerName]);
            t.exe = app->second.path;
            t.pid = pid;
            t.active   = !front_seen && pid == front_pid;
            front_seen = front_seen || t.active;
            t.x = b.origin.x, t.y = b.origin.y, t.w = b.size.width, t.h = b.size.height;
            t.monitor = monitor_of_id(screen_of(b));
            out.emplace_back(seen, t);
        }
        CFRelease(list);
    }
    for (auto it = g_cg_seen.begin(); it != g_cg_seen.end();)
        it = now.count(it->first) ? std::next(it) : g_cg_seen.erase(it);
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<TrackedWindow> r;
    for (auto& p : out)
        r.push_back(std::move(p.second));
    return r;
}

// ---- Handing the list to the frame thread

void publish()
{
    g_publish_due = false;
    const bool displays = g_displays_due;
    g_displays_due = false;
    std::vector<TrackedWindow> list;
    if (!g_trusted.load())
        list = cg_list();
    else
    {
        // The front app's front window (0: none): a window number is one
        // window's alone, so matching it is matching the front app too.
        const CGWindowID front = front_window();
        std::vector<std::pair<uint64_t, TrackedWindow>> all;
        for (auto& [pid, a] : g_apps)
        {
            // An app that gave no answer in time is asked nothing more in
            // this list: each window of it waited its own 0.25 s out.
            bool hung = false;
            for (auto& [id, w] : a.wins)
            {
                if (w.frame_due)   // moved or resized since the last list (ax_note)
                {
                    w.frame_due = false;
                    // Unanswered: read again with the rest (unread, at the
                    // rescan back_off sets). Dropped, the window kept the
                    // frame it had before the move until its next note, and
                    // the work-area nudge went by that one.
                    if (!w.minimized && w.el && (hung || !reread_frame(w, w.el, &hung)))
                    {
                        w.unread = true;
                        back_off(a);
                    }
                }
                TrackedWindow t;
                t.hwnd      = hwnd_of_id(id);
                t.title     = w.title;
                t.exe       = a.path;
                t.pid       = pid;
                t.minimized = w.minimized || a.hidden;
                t.fullscreen = w.fullscreen;
                t.active    = front && id == front && !t.minimized;
                t.x = w.frame.origin.x, t.y = w.frame.origin.y, t.w = w.frame.size.width, t.h = w.frame.size.height;
                t.monitor   = monitor_of_id(screen_of(w.frame));
                all.emplace_back(w.seen, std::move(t));
            }
        }
        std::sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (auto& p : all)
            list.push_back(std::move(p.second));
    }
    dil::post([list = std::move(list), displays]() mutable { WindowTracker::instance().apply(std::move(list), displays); });
}

void publish_soon(bool displays)
{
    g_displays_due = g_displays_due || displays;
    if (g_publish_due)
        return;
    g_publish_due = true;
    // Gathered: an app's window and its focus come as two notifications.
    CFRunLoopTimerRef t = CFRunLoopTimerCreateWithHandler(nullptr, CFAbsoluteTimeGetCurrent() + 0.03, 0, 0, 0,
                                                          ^(CFRunLoopTimerRef) { publish(); });
    CFRunLoopAddTimer(g_loop, t, kCFRunLoopDefaultMode);
    CFRelease(t);
}

void rescan_all(bool displays)
{
    prune_away();
    for (auto& [pid, a] : g_apps)
        scan_app(a);
    publish_soon(displays);
}

std::wstring path_of(NSRunningApplication* app)
{
    NSURL* u = app.bundleURL ?: app.executableURL;
    return u ? wide(u.path) : std::wstring();
}

bool regular(NSRunningApplication* app)
{
    return app.activationPolicy == NSApplicationActivationPolicyRegular && app.processIdentifier != g_self;
}

// Main thread: an app to follow.
void follow(NSRunningApplication* app)
{
    if (!regular(app))
        return;
    const int pid = app.processIdentifier;
    const std::wstring path = path_of(app);
    const bool hidden = app.hidden;
    on_ax(^{ add_app(pid, path, hidden); });
}

// Maczee's own windows with a button, as winzee gave its settings window one:
// titled, normal-level windows that are up (the settings window, an Options
// or name window) -- not the bars, the menus or the apps menu (panels and
// borderless windows). Main thread. The Accessibility thread never asks this
// process about itself: it answers on the main thread, which may be the one
// waiting.
NSWindow* own_window_of(CGWindowID id)
{
    // AppKit's own look-up by number, not every window of the app compared.
    return id ? [NSApp windowWithWindowNumber:(NSInteger)id] : nil;
}

// The kind of window that has a button while it is up: not a bar, a menu,
// a popup or the preview panel.
bool own_may_have_button(NSWindow* w)
{
    return (w.styleMask & NSWindowStyleMaskTitled) && ![w isKindOfClass:NSPanel.class] &&
           w.level == NSNormalWindowLevel;
}

bool own_has_button(NSWindow* w)
{
    return own_may_have_button(w) && (w.visible || w.miniaturized) && w.windowNumber > 0;
}

void add_own_windows(std::vector<TrackedWindow>& list)
{
    // The order they were first seen in, as g_seq's for the others (after
    // which they come): NSApp.windows' own order is not theirs to keep.
    static std::map<CGWindowID, uint64_t> seen;
    static uint64_t next = 1;
    std::vector<std::pair<uint64_t, TrackedWindow>> own;
    const CGFloat top = NSScreen.screens.count ? NSMaxY(NSScreen.screens[0].frame) : 0;
    const std::wstring exe = wide(NSBundle.mainBundle.bundlePath);
    for (NSWindow* w in NSApp.windows)
    {
        if (!own_has_button(w))
            continue;
        const CGWindowID id = (CGWindowID)w.windowNumber;
        uint64_t& order = seen[id];
        if (!order)
            order = next++;
        TrackedWindow t;
        t.hwnd      = hwnd_of_id(id);
        t.title     = wide(w.title);
        t.exe       = exe;
        t.pid       = g_self;
        t.minimized = w.miniaturized;
        t.active    = w.keyWindow && NSApp.active;
        const NSRect f = w.frame;
        t.x = f.origin.x, t.y = top - NSMaxY(f), t.w = f.size.width, t.h = f.size.height;
        t.monitor = monitor_of_id(screen_of(CGRectMake(t.x, t.y, t.w, t.h)));
        own.emplace_back(order, std::move(t));
    }
    // Their order kept only for the ones still up.
    std::unordered_set<CGWindowID> up;
    for (const auto& o : own)
        up.insert(id_of_hwnd(o.second.hwnd));
    for (auto it = seen.begin(); it != seen.end();)
        it = up.count(it->first) ? std::next(it) : seen.erase(it);
    std::sort(own.begin(), own.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (auto& o : own)
        list.push_back(std::move(o.second));
    // Maczee in front: no other app's window is (the tracker's front app
    // may not have heard of the switch yet).
    if (NSApp.active)
        for (TrackedWindow& t : list)
            if (t.pid != g_self)
                t.active = false;
}

// SkyLight's way to bring a window's app to the front with that window key,
// which works from an app that is not active itself (the public
// activateWithOptions: is refused then on macOS 14 and later).
using SetFront = CGError (*)(ProcessSerialNumber*, uint32_t, uint32_t);
SetFront set_front()
{
    static SetFront fn = (SetFront)dlsym(RTLD_DEFAULT, "_SLPSSetFrontProcessWithOptions");
    return fn;
}

// A process's serial number, which the call above takes. Found by name as
// the others are (deprecated since macOS 10.9: linked, its going would keep
// Maczee from starting); false without it, and the callers activate the app
// the public way. Main thread.
bool psn_of(pid_t pid, ProcessSerialNumber& psn)
{
    using Fn = OSStatus (*)(pid_t, ProcessSerialNumber*);
    static Fn fn = (Fn)dlsym(RTLD_DEFAULT, "GetProcessForPID");
    return fn && fn(pid, &psn) == noErr;
}

// ...and the window made the app's key window, as a click on it would: two
// event records posted to the app (AltTab's way). Without it the app came
// forward with whichever window it had made key last.
using PostRecord = CGError (*)(ProcessSerialNumber*, uint8_t*);
void make_key(ProcessSerialNumber& psn, CGWindowID wid)
{
    static PostRecord post = (PostRecord)dlsym(RTLD_DEFAULT, "SLPSPostEventRecordTo");
    if (!post)
        return;
    uint8_t bytes[0xf8] = {};
    bytes[0x04] = 0xf8;
    bytes[0x3a] = 0x10;
    memcpy(bytes + 0x3c, &wid, sizeof wid);
    memset(bytes + 0x20, 0xff, 0x10);
    bytes[0x08] = 0x01;
    post(&psn, bytes);
    bytes[0x08] = 0x02;
    post(&psn, bytes);
}

// ---- Nobody sees the bars (main thread): another user switched to, the
// screen locked (which the session notifications never told: ⌃⌘Q, a hot
// corner, the lid), the displays asleep, or the Mac itself going to sleep --
// unseen while any of the four holds (the displays wake to the lock screen).
bool g_switched = false, g_locked = false, g_asleep = false, g_sleeping = false;
// Bumped each time the desktop is seen again: the rescans a wake set (below)
// belong to it. Without it, a lock and unlock twice in a few seconds had the
// first wake's rescans clear g_unseen a moment after the second -- the
// early scan that dropped every button (2026-12-07).
uint64_t g_seen_again = 0;

bool nobody_sees() { return g_switched || g_locked || g_asleep || g_sleeping; }

void set_unseen(bool& flag, bool on)
{
    const bool was = nobody_sees();
    flag           = on;
    const bool now = nobody_sees();
    if (now == was)
        return;
    WindowTracker::instance().session_changed(now);
    if (now)
    {
        g_unseen = true;
        return;
    }
    // Seen again: every app's windows read again -- what closed or opened
    // meanwhile, and whatever a scan lost on the way down (before g_unseen
    // was set). Not at once: an app just woken may not list its windows yet,
    // nor the window server show them, and a scan then dropped them as the
    // ones before the sleep did. g_unseen holds (scan_app drops nothing)
    // until the first of these, a moment on; then twice more, for an app
    // slow to wake. Only this wake's: an earlier one's still waiting are let go.
    const uint64_t wake = ++g_seen_again;
    for (double delay : { 1.5, 3.5, 7.5 })
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(delay * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
            if (nobody_sees() || wake != g_seen_again)
                return;
            g_unseen = false;
            on_ax(^{ rescan_all(false); });
        });
}

// Whether the screen is locked, as the session says: 1 yes, 0 no, -1 it
// cannot say.
int session_locked()
{
    CFDictionaryRef d = CGSessionCopyCurrentDictionary();
    if (!d)
        return -1;
    CFTypeRef  v      = CFDictionaryGetValue(d, CFSTR("CGSSessionScreenIsLocked"));
    const bool locked = v && CFGetTypeID(v) == CFBooleanGetTypeID() && CFBooleanGetValue((CFBooleanRef)v);
    CFRelease(d);
    return locked ? 1 : 0;
}

// The lock as the notes left it, held against the session's own word (the
// tracker's timer, every 10 s): a note that never came -- they are not
// promised -- left the bars "unseen" for good, the clock stopped and no
// closed window's button ever dropped. Taken from the session only when it
// says otherwise twice running: its word and the note change a moment apart.
void reconcile_lock()
{
    static int differs = 0;
    const int  locked  = session_locked();
    if (locked < 0 || (locked != 0) == g_locked)
    {
        differs = 0;
        return;
    }
    if (++differs < 2)
        return;
    differs = 0;
    dil::log_info("maczee", "tracker: the screen is %s, and no note said so", locked ? "locked" : "unlocked");
    set_unseen(g_locked, locked != 0);
}

} // namespace

void screen_lock_told(bool locked) { set_unseen(g_locked, locked); }

void app_became_regular(NSRunningApplication* app) { follow(app); }

// ---- The frame thread's side

WindowTracker& WindowTracker::instance()
{
    static WindowTracker t;
    return t;
}

void WindowTracker::colors_changed()
{
    // Each note sets the wait again: the theme worked out and every icon's
    // appearance asked once per change, not once per note. AppKit's own
    // note (NSSystemColorsDidChange) comes after the distributed ones, and
    // the accent is read after it too.
    const int gen = ++colors_gen_;
    dil::after(150, [this, gen] {
        if (gen == colors_gen_ && colors_)
            colors_();
    });
}

const TrackedWindow* WindowTracker::find(HWND hwnd) const
{
    auto it = index_.find(hwnd);
    return it == index_.end() ? nullptr : &windows_[it->second];
}

void WindowTracker::apply(std::vector<TrackedWindow> list, bool displays_changed)
{
    add_own_windows(list);
    std::vector<HWND> gone;
    std::unordered_set<HWND> live;
    for (TrackedWindow& w : list)
    {
        live.insert(w.hwnd);
        uint32_t& g = gens_[w.hwnd];
        if (!g)
            g = next_gen_++;
        w.iconGen = g;
    }
    for (const TrackedWindow& w : windows_)
        if (!live.count(w.hwnd))
        {
            gone.push_back(w.hwnd);
            gens_.erase(w.hwnd);
        }
    // Only titles changed: one row each, not every bar refreshed.
    bool same = list.size() == windows_.size();
    std::vector<HWND> retitled;
    for (size_t i = 0; same && i < list.size(); ++i)
    {
        const TrackedWindow &a = list[i], &b = windows_[i];
        same = a.hwnd == b.hwnd && a.active == b.active && a.minimized == b.minimized && a.monitor == b.monitor &&
               a.exe == b.exe;
        if (same && a.title != b.title)
            retitled.push_back(a.hwnd);
    }
    if (same && retitled.empty() && !displays_changed)
    {
        // Moved within its screen: nothing a bar shows.
        windows_ = std::move(list);
        notify_any();
        return;
    }
    windows_ = std::move(list);
    index_.clear();
    for (size_t i = 0; i < windows_.size(); ++i)
        index_[windows_[i].hwnd] = i;
    if (displays_changed && displays_)
        displays_();
    for (HWND h : gone)
        if (destroyed_)
            destroyed_(h);
    if (same && !displays_changed && row_changed_)
    {
        for (HWND h : retitled)
            row_changed_(h);
        notify_any();
        return;
    }
    if (changed_)
        changed_();
    notify_any();
}

bool WindowTracker::start(std::function<void()> changed)
{
    changed_ = std::move(changed);
    read_screens();
    // Every Accessibility call of this process answered within 0.25 s or
    // given up: set on the system-wide element it is the default for every
    // element -- the windows read from an app's list included, which an
    // app element's own timeout does not reach (they waited the default
    // 6 s each on a hung app).
    {
        AXUIElementRef sys = AXUIElementCreateSystemWide();
        AXUIElementSetMessagingTimeout(sys, 0.25f);
        CFRelease(sys);
    }
    // Without the call that numbers a window, no Accessibility window can
    // be told from another: the window server's list then, as without the
    // permission.
    if (!g_ax_get_window)
        dil::log_warning("maczee", "tracker: this macOS has no _AXUIElementGetWindow: the window server's list");
    g_trusted = accessibility_trusted(false) && g_ax_get_window;
    dil::log_info("maczee", "tracker: the Accessibility permission is %s",
                  g_trusted.load() ? "granted: a button per window" : "not granted: the window server's list");
    g_front_pid = NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;

    // The Accessibility thread: a run loop of its own for the observers.
    __block bool ready = false;
    NSCondition* cond = [NSCondition new];
    NSThread* t = [[NSThread alloc] initWithBlock:^{
        [cond lock];
        g_loop = CFRunLoopGetCurrent();
        CFRetain(g_loop);
        ready = true;
        [cond signal];
        [cond unlock];
        // A source that never fires: the loop runs with no observer yet.
        CFRunLoopSourceContext ctx{};
        CFRunLoopSourceRef keep = CFRunLoopSourceCreate(nullptr, 0, &ctx);
        CFRunLoopAddSource(CFRunLoopGetCurrent(), keep, kCFRunLoopDefaultMode);
        CFRunLoopRun();
    }];
    t.name = @"maczee.ax";
    t.qualityOfService = NSQualityOfServiceUserInteractive;
    [t start];
    [cond lock];
    while (!ready)
        [cond wait];
    [cond unlock];

    NSNotificationCenter* wc = NSWorkspace.sharedWorkspace.notificationCenter;
    [wc addObserverForName:NSWorkspaceDidLaunchApplicationNotification object:nil queue:nil usingBlock:^(NSNotification* n) {
        follow(n.userInfo[NSWorkspaceApplicationKey]);
    }];
    [wc addObserverForName:NSWorkspaceDidTerminateApplicationNotification object:nil queue:nil usingBlock:^(NSNotification* n) {
        const int pid = ((NSRunningApplication*)n.userInfo[NSWorkspaceApplicationKey]).processIdentifier;
        on_ax(^{ remove_app(pid); });
    }];
    // The apps running now, once the launches are heard: one started between
    // the list and the observer went unfollowed. One both listed and heard
    // of is added once (add_app).
    for (NSRunningApplication* app in NSWorkspace.sharedWorkspace.runningApplications)
        follow(app);
    // ...and the ones that are no regular apps yet, for when they become one.
    static MzAppWatcher* app_watcher = nil;
    if (!app_watcher)
        app_watcher = [MzAppWatcher new];
    [wc addObserverForName:NSWorkspaceDidActivateApplicationNotification object:nil queue:nil usingBlock:^(NSNotification* n) {
        NSRunningApplication* app = n.userInfo[NSWorkspaceApplicationKey];
        g_front_pid = app.processIdentifier;
        // An app made regular after it started (it opened its first window) is followed now.
        follow(app);
        const int pid = app.processIdentifier;
        on_ax(^{
            auto it = g_apps.find(pid);
            if (it != g_apps.end())
            {
                read_front(it->second);
                scan_app(it->second, false);
            }
            else
                publish_soon();
        });
        WindowTracker::instance().language_changed(true);
    }];
    for (NSNotificationName name in @[ NSWorkspaceDidHideApplicationNotification, NSWorkspaceDidUnhideApplicationNotification ])
        [wc addObserverForName:name object:nil queue:nil usingBlock:^(NSNotification* n) {
            NSRunningApplication* app = n.userInfo[NSWorkspaceApplicationKey];
            const int  pid    = app.processIdentifier;
            const bool hidden = app.hidden;
            on_ax(^{
                auto it = g_apps.find(pid);
                if (it == g_apps.end())
                    return;
                it->second.hidden = hidden;
                scan_app(it->second, false);   // its windows' own state as it was: hiding changes none
            });
        }];
    [wc addObserverForName:NSWorkspaceActiveSpaceDidChangeNotification object:nil queue:nil usingBlock:^(NSNotification*) {
        on_ax(^{ rescan_all(false); });
    }];
    // Nobody sees the bars (set_unseen). Main thread.
    {
        [wc addObserverForName:NSWorkspaceSessionDidResignActiveNotification object:nil queue:nil
                    usingBlock:^(NSNotification*) { set_unseen(g_switched, true); }];
        [wc addObserverForName:NSWorkspaceSessionDidBecomeActiveNotification object:nil queue:nil
                    usingBlock:^(NSNotification*) { set_unseen(g_switched, false); }];
        [wc addObserverForName:NSWorkspaceScreensDidSleepNotification object:nil queue:nil
                    usingBlock:^(NSNotification*) { set_unseen(g_asleep, true); }];
        [wc addObserverForName:NSWorkspaceScreensDidWakeNotification object:nil queue:nil
                    usingBlock:^(NSNotification*) { set_unseen(g_asleep, false); }];
        // The Mac itself awake (a sleep the screens' notes may not frame, as
        // `pmset sleepnow` or a closed lid with the screens already off):
        // the clock read at once rather than at the tick it waited for
        // before the sleep.
        [wc addObserverForName:NSWorkspaceWillSleepNotification object:nil queue:nil
                    usingBlock:^(NSNotification*) { set_unseen(g_sleeping, true); }];
        [wc addObserverForName:NSWorkspaceDidWakeNotification object:nil queue:nil usingBlock:^(NSNotification*) {
            // The input source first, the clock still paused (clock::nudge
            // only reads it then); seen again, the clock reads the time once
            // (clock::set_locked). The other way round, every bar's clock was
            // read twice at each wake.
            WindowTracker::instance().language_changed(false);
            set_unseen(g_sleeping, false);
        }];
        // The lock, delivered at once (MzLockObserver); locked already as
        // maczee starts (it never is at login, but a restart may be).
        static MzLockObserver* lock_observer = nil;
        if (!lock_observer)
            lock_observer = [MzLockObserver new];
        if (session_locked() == 1)
            set_unseen(g_locked, true);
    }
    [NSNotificationCenter.defaultCenter addObserverForName:NSApplicationDidChangeScreenParametersNotification object:nil
                                                     queue:nil usingBlock:^(NSNotification*) {
        read_screens();
        on_ax(^{ rescan_all(true); });
    }];
    // Maczee's own windows (add_own_windows): shown, closed, minimized, in
    // front -- the Accessibility thread hears nothing of this process. Only
    // the kind with a button (own_may_have_button; whether it is up or not,
    // so one going away counts): the bars, their menus and the preview
    // panel moving or showing had every list made and applied again.
    for (NSNotificationName name in @[ NSWindowDidBecomeKeyNotification, NSWindowDidResignKeyNotification,
                                       NSWindowDidMiniaturizeNotification, NSWindowDidDeminiaturizeNotification,
                                       NSWindowWillCloseNotification, NSWindowDidChangeOcclusionStateNotification,
                                       NSWindowDidMoveNotification ])
        [NSNotificationCenter.defaultCenter addObserverForName:name object:nil queue:nil usingBlock:^(NSNotification* n) {
            NSWindow* w = n.object;
            if (![w isKindOfClass:NSWindow.class] || !own_may_have_button(w))
                return;
            on_ax(^{ publish_soon(); });
        }];

    // Light or dark, the accent colour.
    [NSDistributedNotificationCenter.defaultCenter addObserverForName:@"AppleInterfaceThemeChangedNotification" object:nil
                                                               queue:nil usingBlock:^(NSNotification*) {
        WindowTracker::instance().colors_changed();
    }];
    [NSDistributedNotificationCenter.defaultCenter addObserverForName:@"AppleColorPreferencesChangedNotification" object:nil
                                                               queue:nil usingBlock:^(NSNotification*) {
        WindowTracker::instance().colors_changed();
    }];
    // The accent colour as AppKit has it: the distributed note above may come
    // before NSColor.controlAccentColor changed; this one comes after.
    [NSNotificationCenter.defaultCenter addObserverForName:NSSystemColorsDidChangeNotification object:nil queue:nil
                                                usingBlock:^(NSNotification*) {
        WindowTracker::instance().colors_changed();
    }];
    // The input source (the language indicator).
    [NSDistributedNotificationCenter.defaultCenter
        addObserverForName:(__bridge NSString*)kTISNotifySelectedKeyboardInputSourceChanged object:nil queue:nil
                usingBlock:^(NSNotification*) { WindowTracker::instance().language_changed(false); }];

    // The permission granted or taken away (System Settings): then the
    // Accessibility lists take over, or the window server's. Main thread.
    void (^check_access)() = ^{
        const bool now = accessibility_trusted(false) && g_ax_get_window;
        if (now == g_trusted.load())
            return;
        g_trusted = now;
        dil::log_info("maczee", "tracker: the Accessibility permission is %s now", now ? "granted" : "gone");
        on_ax(^{
            if (now)
                reset_observers();   // those made before it went hear nothing now
            rescan_all(false);
        });
        WindowTracker::instance().access_changed(now);
    };
    // Told at once: the Accessibility list changed -- but the answer of
    // AXIsProcessTrusted changes a moment after the note, so asked shortly.
    [NSDistributedNotificationCenter.defaultCenter addObserverForName:@"com.apple.accessibility.api" object:nil
                                                               queue:NSOperationQueue.mainQueue
                                                          usingBlock:^(NSNotification*) {
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.5 * NSEC_PER_SEC)), dispatch_get_main_queue(), check_access);
    }];
    // And polled, in case the note never comes: every 2 s without the
    // permission -- when the window server's list is read again as often
    // too (nothing tells of a change in it) -- and every 10 s with it. The
    // lock held against the session's word every 10 s too (reconcile_lock).
    // Half a second's tolerance: macOS may fire it with its other timers.
    // In the common modes: in the default one alone it stopped while any
    // modal panel was up (a picker, an alert) or a menu tracked the mouse.
    __block int ticks = 0;
    NSTimer* poll = [NSTimer timerWithTimeInterval:2.0 repeats:YES block:^(NSTimer*) {
        const bool tenth = ++ticks % 5 == 0;
        if (tenth)
            reconcile_lock();
        if (g_trusted.load() && !tenth)
            return;
        check_access();
        if (!g_trusted.load())
            on_ax(^{ publish_soon(); });
    }];
    poll.tolerance = 0.5;
    [NSRunLoop.mainRunLoop addTimer:poll forMode:NSRunLoopCommonModes];
    on_ax(^{ publish_soon(true); });
    return true;
}

// ---- Screens

std::wstring monitor_name(HMONITOR m)
{
    std::lock_guard<std::mutex> lock(g_screens_mu);
    for (const Screen& s : g_screens)
        if (s.id == id_of_monitor(m))
            return s.name;
    return std::wstring();
}

HMONITOR monitor_by_name(const std::wstring& name)
{
    std::lock_guard<std::mutex> lock(g_screens_mu);
    for (const Screen& s : g_screens)
        if (s.name == name)
            return monitor_of_id(s.id);
    return nullptr;
}

std::wstring monitor_id(const std::wstring& name)
{
    std::lock_guard<std::mutex> lock(g_screens_mu);
    for (const Screen& s : g_screens)
        if (s.name == name)
            return s.stable;
    return std::wstring();
}

std::wstring monitor_legacy_id(const std::wstring& name)
{
    std::lock_guard<std::mutex> lock(g_screens_mu);
    for (const Screen& s : g_screens)
        if (s.name == name)
            return s.legacy;
    return std::wstring();
}

std::wstring monitor_uuid_id(const std::wstring& name)
{
    std::lock_guard<std::mutex> lock(g_screens_mu);
    for (const Screen& s : g_screens)
        if (s.name == name)
            return s.by_uuid;
    return std::wstring();
}

bool monitor_frame(HMONITOR m, RECT& full, RECT& visible)
{
    std::lock_guard<std::mutex> lock(g_screens_mu);
    for (const Screen& s : g_screens)
        if (s.id == id_of_monitor(m))
        {
            // Rounded, not cut, as own_window_rect rounds the bars' frames:
            // a frame at half points (a scaled screen) was a point off on
            // its left and top, and the two disagreed by it.
            auto rect = [](CGRect r) {
                RECT o;
                o.left = std::lround(r.origin.x), o.top = std::lround(r.origin.y);
                o.right = std::lround(r.origin.x + r.size.width), o.bottom = std::lround(r.origin.y + r.size.height);
                return o;
            };
            full    = rect(s.full);
            visible = rect(s.visible);
            return true;
        }
    return false;
}

HMONITOR primary_monitor()
{
    std::lock_guard<std::mutex> lock(g_screens_mu);
    return g_screens.empty() ? nullptr : monitor_of_id(g_screens[0].id);
}

std::vector<HMONITOR> monitors()
{
    std::lock_guard<std::mutex> lock(g_screens_mu);
    std::vector<HMONITOR> r;
    for (const Screen& s : g_screens)
        r.push_back(monitor_of_id(s.id));
    return r;
}

HMONITOR monitor_at(double x, double y)
{
    std::lock_guard<std::mutex> lock(g_screens_mu);
    for (const Screen& s : g_screens)
        if (CGRectContainsPoint(s.full, CGPointMake(x, y)))
            return monitor_of_id(s.id);
    return nullptr;
}

// ---- Actions

bool accessibility_trusted(bool prompt)
{
    NSDictionary* opts = @{ (__bridge NSString*)kAXTrustedCheckOptionPrompt : @(prompt) };
    return AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef)opts);
}

namespace {

// The app of `pid` brought to the front with window `id` its key one: the
// window server's own call (no message to the app, so a busy one is no
// wait), unhidden first when `hidden`. Main thread.
void bring_front(int pid, CGWindowID id, bool hidden)
{
    NSRunningApplication* ra = [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
    if (!ra)
        return;
    if (hidden)
        [ra unhide];
    ProcessSerialNumber psn{};
    const bool have_psn = psn_of(pid, psn);
    if (SetFront fn = set_front(); fn && have_psn)
    {
        fn(&psn, id, 0x200);   // kCPSUserGenerated
        make_key(psn, id);
    }
    else
        [ra activateWithOptions:NSApplicationActivateAllWindows];
}

// The window made its app's main one and raised over its other windows
// (Accessibility thread): what the front call leaves to the app.
void raise_window(CGWindowID id)
{
    if (AXUIElementRef w = element_of(id))
    {
        // Out of the Dock too, should it be there: the tracker's "not
        // minimized" may be old (an app that tells of nothing, read every few
        // seconds), and the click brought the app forward with its window
        // left minimized. False on one that is not changes nothing.
        AXUIElementSetAttributeValue(w, kAXMinimizedAttribute, kCFBooleanFalse);
        AXUIElementSetAttributeValue(w, kAXMainAttribute, kCFBooleanTrue);
        AXUIElementPerformAction(w, kAXRaiseAction);
    }
}

} // namespace

void window_activate(HWND hwnd)
{
    const CGWindowID id = id_of_hwnd(hwnd);
    if (NSWindow* own = own_window_of(id))
    {
        if (own.miniaturized)
            [own deminiaturize:nil];
        mac::activate_self();
        [own makeKeyAndOrderFront:nil];
        return;
    }
    // A window on screen (not minimized, its app not hidden): in front at
    // once, from here -- the window server needs no answer from the app.
    // Queued behind the Accessibility thread before, a click waited for
    // whatever it was doing (a Space switch's reads, a busy app's quarter-
    // second timeouts) and then for three messages to the app. The raise
    // among the app's own windows follows there, as AltTab orders it.
    // (Frame thread: the tracker's list is this thread's.)
    if (const TrackedWindow* t = WindowTracker::instance().find(hwnd); t && t->pid > 0 && !t->minimized)
    {
        bring_front(t->pid, id, false);
        on_ax(^{ raise_window(id); });
        return;
    }
    // Minimized, or its app hidden: un-minimized first (a message to the
    // app), then in front.
    on_ax(^{
        int pid = 0;
        AXUIElementRef w = element_of(id, &pid);
        if (!w)
        {
            // Not known by Accessibility (no permission): its app, at least.
            const void* value = (const void*)(uintptr_t)id;
            CFArrayRef  ids   = CFArrayCreate(nullptr, &value, 1, nullptr);
            CFArrayRef  info  = ids ? CGWindowListCreateDescriptionFromArray(ids) : nullptr;
            if (ids)
                CFRelease(ids);
            if (info && CFArrayGetCount(info))
                pid = [((__bridge NSArray*)info)[0][(__bridge ::id)kCGWindowOwnerPID] intValue];
            if (info)
                CFRelease(info);
        }
        auto app = g_apps.find(pid);
        const bool hidden = app != g_apps.end() && app->second.hidden;
        if (w)
        {
            // Set without asking first: false on a window that is not
            // minimized changes nothing, and the read was one more message
            // (a quarter second on a busy app) before every activation.
            AXUIElementSetAttributeValue(w, kAXMinimizedAttribute, kCFBooleanFalse);
            AXUIElementSetAttributeValue(w, kAXMainAttribute, kCFBooleanTrue);
            AXUIElementPerformAction(w, kAXRaiseAction);
        }
        dispatch_async(dispatch_get_main_queue(), ^{
            bring_front(pid, id, hidden);
            on_ax(^{
                if (AXUIElementRef again = element_of(id))
                    AXUIElementPerformAction(again, kAXRaiseAction);
            });
        });
    });
}

void window_minimize(HWND hwnd)
{
    const CGWindowID id = id_of_hwnd(hwnd);
    if (NSWindow* own = own_window_of(id))
    {
        [own miniaturize:nil];
        return;
    }
    on_ax(^{
        if (AXUIElementRef w = element_of(id))
            AXUIElementSetAttributeValue(w, kAXMinimizedAttribute, kCFBooleanTrue);
    });
}

void window_close(HWND hwnd)
{
    const CGWindowID id = id_of_hwnd(hwnd);
    if (NSWindow* own = own_window_of(id))
    {
        [own performClose:nil];
        return;
    }
    on_ax(^{
        AXUIElementRef w = element_of(id);
        if (!w)
            return;
        CFTypeRef b = nullptr;
        if (AXUIElementCopyAttributeValue(w, kAXCloseButtonAttribute, &b) == kAXErrorSuccess && b)
        {
            AXUIElementPerformAction((AXUIElementRef)b, kAXPressAction);
            CFRelease(b);
        }
    });
}

void window_set_frame(HWND hwnd, double x, double y, double w, double h)
{
    const CGWindowID id = id_of_hwnd(hwnd);
    // Maczee's own (its settings window): through AppKit -- the
    // Accessibility thread knows none of this process's windows, and the
    // work-area nudge left one over the bar, asked for nothing.
    if (NSWindow* own = own_window_of(id))
    {
        const CGFloat top = NSScreen.screens.count ? NSMaxY(NSScreen.screens[0].frame) : 0;
        [own setFrame:NSMakeRect(x, top - y - h, w, h) display:YES];
        return;
    }
    on_ax(^{
        int pid = 0;
        AXUIElementRef el = element_of(id, &pid);
        if (!el)
            return;
        // An app with AXEnhancedUserInterface on (VoiceOver running, some
        // Chromium and Electron apps turn it on themselves) animates every
        // change asked of it, and the second lands before the first is done:
        // off while the frame is set, back after (as Rectangle and yabai do).
        static const CFStringRef kEnhanced = CFSTR("AXEnhancedUserInterface");
        auto app = g_apps.find(pid);
        AXUIElementRef app_el = app != g_apps.end() ? app->second.el : nullptr;
        bool enhanced = false;
        if (app_el && read_bool(app_el, kEnhanced, enhanced) && enhanced)
            AXUIElementSetAttributeValue(app_el, kEnhanced, kCFBooleanFalse);
        CGPoint p = CGPointMake(x, y);
        CGSize  s = CGSizeMake(w, h);
        AXValueRef pv = AXValueCreate((AXValueType)kAXValueCGPointType, &p);
        AXValueRef sv = AXValueCreate((AXValueType)kAXValueCGSizeType, &s);
        // Size, place, size again: a window kept on its screen by its app
        // resizes only once it has room (as Rectangle does it). A value that
        // could not be made is not set (nor released: CFRelease(null) crashes).
        if (pv && sv)
        {
            AXUIElementSetAttributeValue(el, kAXSizeAttribute, sv);
            AXUIElementSetAttributeValue(el, kAXPositionAttribute, pv);
            AXUIElementSetAttributeValue(el, kAXSizeAttribute, sv);
        }
        if (pv)
            CFRelease(pv);
        if (sv)
            CFRelease(sv);
        if (enhanced)
            AXUIElementSetAttributeValue(app_el, kEnhanced, kCFBooleanTrue);
    });
}

namespace {

// Whether a menu item's title says it makes a window: "New Window", "Nova
// janela", "Neues Fenster"... -- the word for a window in the languages
// macOS offers most, any case. Lowered by Foundation, every script's
// capitals: towlower in the C locale this process runs in lowers A to Z
// alone, and "Новое окно" in capitals, "ΝΈΟ ΠΑΡΆΘΥΡΟ" or "NOUVELLE FENÊTRE"
// never said so.
bool says_window(const std::wstring& title)
{
    static const wchar_t* kWords[] = { L"window", L"janela", L"fenster", L"fenêtre", L"ventana", L"finestra",
                                       L"venster", L"fönster", L"vindue", L"vindu", L"ikkuna", L"okno", L"окно",
                                       L"pencere", L"ablak", L"παράθυρο", L"ウインドウ", L"ウィンドウ", L"窗口",
                                       L"視窗", L"창" };
    std::wstring t;
    @autoreleasepool
    {
        NSString* s = [[NSString alloc] initWithBytes:title.data() length:title.size() * sizeof(wchar_t)
                                             encoding:NSUTF32LittleEndianStringEncoding];
        t = wide(s.lowercaseString);
    }
    for (const wchar_t* w : kWords)
        if (t.find(w) != std::wstring::npos)
            return true;
    return false;
}

// The menu bar searched for the item that makes a new window. ⌘N alone is
// "New Message" in Mail, "New Note" in Notes, "New File" in Xcode: an
// enabled item keyed N whose title says it makes a window is taken first --
// ⌘N alone before other modifiers (the first such ends the search: Safari's
// ⇧⌘N "New Private Window", met first, was taken over its ⌘N "New Window"
// in an app listing them so); the first enabled ⌘N item is kept for when
// none says so. Within `deadline`: a big app's menu bar is hundreds of
// items, three calls each, on the thread every window list waits for.
struct MenuSearch
{
    CFAbsoluteTime deadline = 0;
    AXUIElementRef best     = nullptr;   // retained: titled as a window's, ⌘N alone
    AXUIElementRef window   = nullptr;   // retained: titled as a window's, other modifiers
    AXUIElementRef cmd_n    = nullptr;   // retained: ⌘N alone

    ~MenuSearch()
    {
        for (AXUIElementRef r : { best, window, cmd_n })
            if (r)
                CFRelease(r);
    }
    bool late() const { return CFAbsoluteTimeGetCurrent() > deadline; }
    bool done() const { return best || late(); }

    // Depths: 1 a menu of the bar, 2 its menu, 3 an item's submenu, 4 that
    // submenu's items -- Terminal's ⌘N is "Shell > New Window > (a
    // profile)", and stopping at 3 it was never seen: a second Terminal was
    // started instead.
    void walk(AXUIElementRef el, int depth)
    {
        if (depth > 4 || done())
            return;
        CFTypeRef kids = nullptr;
        if (AXUIElementCopyAttributeValue(el, kAXChildrenAttribute, &kids) != kAXErrorSuccess || !kids)
            return;
        const CFIndex n = CFGetTypeID(kids) == CFArrayGetTypeID() ? CFArrayGetCount((CFArrayRef)kids) : 0;
        for (CFIndex i = 0; i < n && !done(); ++i)
        {
            AXUIElementRef k = (AXUIElementRef)CFArrayGetValueAtIndex((CFArrayRef)kids, i);
            // All that is asked of an item, in one message (Values): its
            // role and key were two, an ⌘N item's five.
            const Values v(k, { kAXRoleAttribute, kAXMenuItemCmdCharAttribute, kAXEnabledAttribute, kAXTitleAttribute,
                                kAXMenuItemCmdModifiersAttribute });
            std::wstring role, key, title;
            bool         enabled = false;
            v.string_at(0, role);
            v.string_at(1, key);
            v.bool_at(2, enabled);
            // The key as the app gives it: "N" as a rule, "n" by some.
            if (role == L"AXMenuItem" && (key == L"N" || key == L"n") && enabled)
            {
                // Its modifiers besides ⌘ (kAXMenuItemModifierNone, 0: ⌘ alone).
                CFTypeRef mods = nullptr;
                int       m    = -1;
                if (v.at(4, mods) && mods && CFGetTypeID(mods) == CFNumberGetTypeID())
                    CFNumberGetValue((CFNumberRef)mods, kCFNumberIntType, &m);
                v.string_at(3, title);
                if (says_window(title))
                {
                    if (m == 0)
                    {
                        best = (AXUIElementRef)CFRetain(k);
                        break;
                    }
                    if (!window)
                        window = (AXUIElementRef)CFRetain(k);
                }
                else if (!cmd_n && m == 0)
                    cmd_n = (AXUIElementRef)CFRetain(k);
                continue;   // an item with a key has no submenu
            }
            // Only menus and items that may open one: a plain item keyed
            // otherwise, or a separator, has nothing under it. Not past the
            // depth walk stops at: an item's children were asked for there
            // (a call each) only to be looked at no further.
            if (depth < 4 && (role == L"AXMenu" || role == L"AXMenuBarItem" || role == L"AXMenuItem"))
                walk(k, depth + 1);
        }
        CFRelease(kids);
    }

    // The item to press (retained), or null.
    AXUIElementRef take()
    {
        AXUIElementRef r = best ? best : window ? window : cmd_n;
        if (r)
            CFRetain(r);
        return r;
    }
};

} // namespace

void app_new_window(int pid, std::function<void()> none)
{
    auto fallback = std::make_shared<std::function<void()>>(std::move(none));
    on_ax(^{
        AXUIElementRef app = AXUIElementCreateApplication(pid);
        AXUIElementSetMessagingTimeout(app, 0.5f);
        AXUIElementRef item = nullptr;
        // Whether the whole menu bar was looked through: an app that gave no
        // answer, or not all of it in time, is not one "with no such
        // command" -- a second copy of a merely busy app was started.
        bool searched = false;
        CFTypeRef bar = nullptr;
        const AXError bar_err = AXUIElementCopyAttributeValue(app, kAXMenuBarAttribute, &bar);
        // An app with no menu bar (it answered: none) has no such command.
        if (bar_err == kAXErrorNoValue || bar_err == kAXErrorAttributeUnsupported)
            searched = true;
        if (bar_err == kAXErrorSuccess && bar)
        {
            // The File menu first (the bar's third: Apple, the app's, File),
            // then the app's own, then the rest.
            CFTypeRef menus = nullptr;
            if (AXUIElementCopyAttributeValue((AXUIElementRef)bar, kAXChildrenAttribute, &menus) == kAXErrorSuccess &&
                menus)
            {
                const CFIndex n = CFGetTypeID(menus) == CFArrayGetTypeID() ? CFArrayGetCount((CFArrayRef)menus) : 0;
                std::vector<CFIndex> order;
                for (CFIndex i : { (CFIndex)2, (CFIndex)1 })
                    if (i < n)
                        order.push_back(i);
                for (CFIndex i = 0; i < n; ++i)
                    if (i != 1 && i != 2)
                        order.push_back(i);
                MenuSearch search;
                search.deadline = CFAbsoluteTimeGetCurrent() + 1.5;
                for (CFIndex i : order)
                {
                    search.walk((AXUIElementRef)CFArrayGetValueAtIndex((CFArrayRef)menus, i), 1);
                    // A window's item with other modifiers: the rest of its
                    // menu was looked through for one with ⌘N alone, not
                    // every other menu too.
                    if (search.done() || search.window)
                        break;
                }
                item     = search.take();
                searched = !search.late();
                CFRelease(menus);
            }
            CFRelease(bar);
        }
        CFRelease(app);
        if (!item)
        {
            if (searched)
                dil::post([fallback] { if (*fallback) (*fallback)(); });
            else
            {
                // Busy: the app in front, at least, and no second copy of it.
                dil::log_info("maczee", "new window: pid %d gave no answer in time", pid);
                dispatch_async(dispatch_get_main_queue(), ^{
                    [[NSRunningApplication runningApplicationWithProcessIdentifier:pid]
                        activateWithOptions:NSApplicationActivateAllWindows];
                });
            }
            return;
        }
        AXUIElementPerformAction(item, kAXPressAction);
        CFRelease(item);
        // The app in front with its key window -- the new one, which the app
        // makes key as it opens it (no window named: the app's own choice).
        dispatch_async(dispatch_get_main_queue(), ^{
            ProcessSerialNumber psn{};
            const bool have_psn = psn_of(pid, psn);
            if (SetFront fn = set_front(); fn && have_psn)
                fn(&psn, 0, 0x200);
            else
                [[NSRunningApplication runningApplicationWithProcessIdentifier:pid]
                    activateWithOptions:NSApplicationActivateAllWindows];
        });
    });
}

int app_pid(const std::wstring& bundle_path)
{
    NSString* want = [[NSString alloc] initWithBytes:bundle_path.data() length:bundle_path.size() * sizeof(wchar_t)
                                            encoding:NSUTF32LittleEndianStringEncoding];
    // Its Info.plist read, no NSBundle made: one is kept for the life of the
    // process, with the identifier it had then.
    NSString* id_ = nil;
    if (want.length)
    {
        NSDictionary* info = CFBridgingRelease(
            CFBundleCopyInfoDictionaryInDirectory((__bridge CFURLRef)[NSURL fileURLWithPath:want]));
        id_ = [info[@"CFBundleIdentifier"] isKindOfClass:NSString.class] ? info[@"CFBundleIdentifier"] : nil;
    }
    // Not one that has just quit: the list holds it a moment longer, and its
    // New Window was looked for in a process that was gone.
    auto usable = [](NSRunningApplication* a) { return a.processIdentifier != g_self && !a.terminated; };
    // By its identifier first: AppKit's own look-up, not every process of
    // the session compared by path.
    if (id_)
        for (NSRunningApplication* a in [NSRunningApplication runningApplicationsWithBundleIdentifier:id_])
            if (usable(a))
                return a.processIdentifier;
    // Then by its path (an app with no identifier, or one not read).
    NSString* const wanted = want.stringByStandardizingPath ?: @"";   // once, not per running app
    if (!wanted.length)
        return 0;
    for (NSRunningApplication* a in NSWorkspace.sharedWorkspace.runningApplications)
    {
        if (!usable(a))
            continue;
        // A program with no bundle has no path to compare: asked of nil, the
        // comparison answers 0, "the same", and it was taken for every app.
        NSString* at = a.bundleURL.path.stringByStandardizingPath;
        if (at.length && [at caseInsensitiveCompare:wanted] == NSOrderedSame)
            return a.processIdentifier;
    }
    return 0;
}

void app_hide(int pid)
{
    dispatch_async(dispatch_get_main_queue(), ^{
        [[NSRunningApplication runningApplicationWithProcessIdentifier:pid] hide];
    });
}

void app_quit(int pid, bool force)
{
    dispatch_async(dispatch_get_main_queue(), ^{
        NSRunningApplication* ra = [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
        if (force)
            [ra forceTerminate];
        else
            [ra terminate];
    });
}

} // namespace engine
} // namespace mz
