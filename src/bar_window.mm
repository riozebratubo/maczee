#include "src/bar_window.h"

#include "src/engine/window_tracker.h"
#include "src/mac/system.h"
#include "src/store.h"

#include "globals.dil.h"

#include "dil/runtime/dil_after.h"

#import <AppKit/AppKit.h>

#include <cmath>
#include <map>
#include <vector>

namespace mz {

namespace {

NSString* ns(const std::wstring& w) { return [NSString stringWithUTF8String:store::narrow(w).c_str()] ?: @""; }

CGFloat top_of_desktop() { return NSScreen.screens.count ? NSMaxY(NSScreen.screens[0].frame) : 0; }

std::map<std::wstring, std::pair<int, std::function<void(OwnWindow)>>> g_waits;   // title -> (generation, call)
int g_wait_gen = 0;

// Window -> its observers: the resignation's, and its closing's, which takes
// both away (none outlives its window, whose address a later one may have).
struct Resign
{
    id  resign = nil, closing = nil;
    int gen = 0;
};
std::map<void*, Resign> g_resign;
int g_resign_gen = 0;

void stop_resign(void* w)
{
    auto it = g_resign.find(w);
    if (it == g_resign.end())
        return;
    [NSNotificationCenter.defaultCenter removeObserver:it->second.resign];
    [NSNotificationCenter.defaultCenter removeObserver:it->second.closing];
    g_resign.erase(it);
}

// Heard while a wait is on: a window of this app shown (its occlusion state
// changed, it updated -- every shown window does, each turn of the event
// loop --, it became key or main). It polled every frame for two seconds
// before, going through every window of the app each time.
std::vector<id> g_shown_observers;

void unwatch_shown()
{
    for (id o : g_shown_observers)
        [NSNotificationCenter.defaultCenter removeObserver:o];
    g_shown_observers.clear();
}

// The awaited window looked for: called back and the wait done once it is up.
void check_wait(const std::wstring& title, int gen)
{
    auto it = g_waits.find(title);
    if (it == g_waits.end() || it->second.first != gen)
        return;
    if (OwnWindow w = own_window(title))
    {
        auto fn = std::move(it->second.second);
        g_waits.erase(it);
        fn(w);
        if (g_waits.empty())
            unwatch_shown();
    }
}

void watch_shown()
{
    if (!g_shown_observers.empty())
        return;
    for (NSNotificationName name in @[ NSWindowDidChangeOcclusionStateNotification, NSWindowDidUpdateNotification,
                                       NSWindowDidBecomeKeyNotification, NSWindowDidBecomeMainNotification ])
        g_shown_observers.push_back([NSNotificationCenter.defaultCenter
            addObserverForName:name object:nil queue:nil usingBlock:^(NSNotification* n) {
                NSWindow* w = n.object;
                if (g_waits.empty() || ![w isKindOfClass:NSWindow.class] || !w.visible || !w.title.length)
                    return;
                auto it = g_waits.find(store::widen(w.title.UTF8String ?: ""));
                if (it == g_waits.end())
                    return;
                const std::wstring title = it->first;
                const int gen = it->second.first;
                dil::post([title, gen] { check_wait(title, gen); });
            }]);
}

} // namespace

OwnWindow bar_window(const std::string& screen)
{
    NSWindow*          found = nil;
    int                shown = 0;
    const std::wstring wanted = store::widen(screen);   // once, not per window
    for (NSWindow* w in NSApp.windows)
    {
        if (![w.title isEqualToString:@"maczee bar"] || !w.visible)
            continue;
        ++shown;
        if (screen.empty())
            found = w;
        else if (w.screen &&
                 engine::monitor_name(monitor_of_id([w.screen.deviceDescription[@"NSScreenNumber"] unsignedIntValue])) ==
                     wanted)
            return (__bridge void*)w;
        found = w;
    }
    // The floating bar, the main screen's (bar.dil), dragged to another
    // screen: looked for on the main screen alone, it was not found -- no
    // previews, no button places, no stack drops (winzee 2026-12-11 review, e).
    const bool floating = !screen.empty() && ui::Cfg::position() == ui::BarPosition::Floating &&
                          wanted == engine::monitor_name(engine::primary_monitor());
    // Any other named screen with no bar shown is none: a hidden bar's buttons
    // still report places, which on another bar's window would be wrong ones.
    return (screen.empty() || floating) && shown == 1 ? (__bridge void*)found : nullptr;
}

HMONITOR bar_monitor(const std::string& screen)
{
    const HMONITOR named = engine::monitor_by_name(store::widen(screen));
    if (!named || ui::Cfg::position() != ui::BarPosition::Floating)
        return named;
    NSWindow* bar = (__bridge NSWindow*)bar_window(screen);
    if (!bar || !bar.screen)
        return named;
    return monitor_of_id([bar.screen.deviceDescription[@"NSScreenNumber"] unsignedIntValue]);
}

bool is_bar_window(OwnWindow w)
{
    return w && [((__bridge NSWindow*)w).title isEqualToString:@"maczee bar"];
}

OwnWindow own_window(const std::wstring& title)
{
    NSString* t = ns(title);
    for (NSWindow* w in NSApp.windows)
        if (w.visible && [w.title isEqualToString:t])
            return (__bridge void*)w;
    return nullptr;
}

bool when_own_window_shown(const std::wstring& title, std::function<void(OwnWindow)> shown)
{
    const int gen = ++g_wait_gen;
    g_waits[title] = { gen, std::move(shown) };
    watch_shown();
    // Up already by the next frame (no note to come), and looked for now and
    // then as well, in case a showing goes unheard; given up after two
    // seconds, as the poll was.
    for (int ms : { 0, 100, 500, 1000 })
        dil::after(ms, [title, gen] { check_wait(title, gen); });
    dil::after(2000, [title, gen] {
        check_wait(title, gen);
        auto it = g_waits.find(title);
        if (it != g_waits.end() && it->second.first == gen)
            g_waits.erase(it);
        if (g_waits.empty())
            unwatch_shown();
    });
    return true;
}

void stop_waiting_for(const std::wstring& title)
{
    g_waits.erase(title);
    if (g_waits.empty())
        unwatch_shown();
}

bool own_window_rect(OwnWindow w, RECT& out)
{
    if (!w)
        return false;
    const NSRect f = ((__bridge NSWindow*)w).frame;
    const CGFloat top = top_of_desktop();
    // Rounded, not cut: a frame at half points (a scaled screen) came out a
    // point off on its left and top.
    out.left   = lround(f.origin.x);
    out.top    = lround(top - NSMaxY(f));
    out.right  = lround(NSMaxX(f));
    out.bottom = lround(top - f.origin.y);
    return true;
}

void own_window_move(OwnWindow w, long x, long y)
{
    if (!w)
        return;
    NSWindow* win = (__bridge NSWindow*)w;
    [win setFrameTopLeftPoint:NSMakePoint(x, top_of_desktop() - y)];
}

void own_window_place(OwnWindow w, long x, long y, long width, long height)
{
    if (!w || width <= 0 || height <= 0)
        return;
    NSWindow* win = (__bridge NSWindow*)w;
    const NSRect to = NSMakeRect(x, top_of_desktop() - y - height, width, height);
    if (!NSEqualRects(win.frame, to))
        [win setFrame:to display:YES];
}

void own_window_front(OwnWindow w)
{
    if (!w)
        return;
    NSWindow* win = (__bridge NSWindow*)w;
    if (!NSApp.active)
        mac::activate_self();
    [win makeKeyAndOrderFront:nil];
}

void on_own_window_resigned(OwnWindow w, std::function<void()> lost)
{
    if (!w)
        return;
    stop_resign(w);
    if (!lost)
        return;
    auto call = std::make_shared<std::function<void()>>(std::move(lost));
    NSNotificationCenter* nc = NSNotificationCenter.defaultCenter;
    id resign = [nc addObserverForName:NSWindowDidResignKeyNotification
                                object:(__bridge NSWindow*)w
                                 queue:nil
                            usingBlock:^(NSNotification*) { dil::post([call] { (*call)(); }); }];
    // Taken away once the closing is done: a key window closing resigns
    // after it says it will close, and that resignation is still told.
    const int gen = ++g_resign_gen;
    id closing = [nc addObserverForName:NSWindowWillCloseNotification
                                 object:(__bridge NSWindow*)w
                                  queue:nil
                             usingBlock:^(NSNotification*) {
                                 dispatch_async(dispatch_get_main_queue(), ^{
                                     auto it = g_resign.find(w);
                                     if (it != g_resign.end() && it->second.gen == gen)
                                         stop_resign(w);
                                 });
                             }];
    g_resign[w] = { resign, closing, gen };
}

void own_window_round(OwnWindow w, double radius)
{
    if (!w)
        return;
    NSWindow* win = (__bridge NSWindow*)w;
    NSView* v = win.contentView;
    v.wantsLayer = YES;
    v.layer.cornerRadius = radius;
    v.layer.masksToBounds = radius > 0;
    win.opaque = NO;
    win.backgroundColor = NSColor.clearColor;
    win.hasShadow = YES;
    [win invalidateShadow];
}

void on_bar_right_press(std::function<void()> pressed)
{
    static id monitor = nil;
    if (monitor)
    {
        [NSEvent removeMonitor:monitor];
        monitor = nil;
    }
    if (!pressed)
        return;
    auto call = std::make_shared<std::function<void()>>(std::move(pressed));
    monitor = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskRightMouseDown | NSEventMaskOtherMouseDown
                                                   handler:^NSEvent*(NSEvent* e) {
                                                       if (is_bar_window((__bridge void*)e.window))
                                                           dil::post([call] { (*call)(); });
                                                       return e;   // the bar has it as ever
                                                   }];
}

bool pointer_on_own_popup()
{
    const NSPoint p = NSEvent.mouseLocation;
    for (NSWindow* w in NSApp.windows)
        if (w.visible && w.level >= NSPopUpMenuWindowLevel && NSPointInRect(p, w.frame))
            return true;
    return false;
}

} // namespace mz
