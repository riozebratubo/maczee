// Window previews over task buttons (showThumbnails): see thumbs.h.
//
// winzee asked DWM for a live thumbnail; macOS has none to borrow, so the
// window is captured once as the preview opens (ScreenCaptureKit's
// SCScreenshotManager, macOS 14 and later) and shown in a small panel of
// maczee's own by the button, with the window's title. The capture needs the
// Screen Recording permission: asked once, the first time a preview is
// wanted. A minimized window has nothing on screen to capture: none then.
#include "src/thumbs.h"

#include "src/app.h"   // dp_points

#include "src/engine/window_tracker.h"
#include "src/mac/system.h"
#include "src/store.h"
#include "src/tasks.h"

#include "globals.dil.h"

#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"

#import <AppKit/AppKit.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include <algorithm>
#include <cmath>

namespace mz {
namespace thumbs {

namespace {

constexpr int     kOpenDelayMs = 450;   // a pointer passing over the buttons opens none
constexpr CGFloat kTitleH      = 26;
constexpr CGFloat kPad         = 8;
constexpr CGFloat kGap         = 6;     // from the bar

NSPanel*     g_panel = nil;
NSImageView* g_image = nil;
NSTextField* g_title = nil;
std::string  g_key;      // the button hovered
std::string  g_screen;   // ...on this bar
int          g_gen = 0;  // bumped by every hover, unhover and hide: a capture for an older one is dropped
bool         g_asked = false;

// The shareable windows, as last listed (main thread): a pointer going
// along the buttons asked for every window on the Mac at each one. Listed
// again past a couple of seconds, or when the window wanted is not in it.
id           g_content = nil;   // SCShareableContent (macOS 14+)
double       g_content_at = 0;

// Whether Screen Recording is allowed, as last asked (a few seconds): refused,
// a hover asked macOS for every window on the Mac for nothing.
bool capture_granted()
{
    static bool   granted = false;
    static double at      = -100;
    const double  now     = CFAbsoluteTimeGetCurrent();
    if (now - at > 3.0)
    {
        granted = mac::screen_capture_granted_now();
        at      = now;
    }
    return granted;
}

void make_panel()
{
    if (g_panel)
        return;
    g_panel = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, 200, 150)
                                         styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel
                                           backing:NSBackingStoreBuffered
                                             defer:NO];
    g_panel.level              = NSStatusWindowLevel + 1;   // over the bars
    g_panel.opaque             = NO;
    g_panel.backgroundColor    = NSColor.clearColor;
    g_panel.hasShadow          = YES;
    g_panel.ignoresMouseEvents = YES;   // the button under it keeps the pointer
    g_panel.hidesOnDeactivate  = NO;
    g_panel.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorTransient |
                                 NSWindowCollectionBehaviorIgnoresCycle;
    NSVisualEffectView* back = [[NSVisualEffectView alloc] initWithFrame:g_panel.contentView.bounds];
    back.material         = NSVisualEffectMaterialHUDWindow;
    back.state            = NSVisualEffectStateActive;
    back.wantsLayer       = YES;
    back.layer.cornerRadius = 10;
    back.layer.masksToBounds = YES;
    back.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    g_panel.contentView   = back;
    g_title = [NSTextField labelWithString:@""];
    g_title.font = [NSFont systemFontOfSize:13];
    g_title.lineBreakMode = NSLineBreakByTruncatingTail;
    [back addSubview:g_title];
    g_image = [NSImageView new];
    g_image.imageScaling = NSImageScaleProportionallyUpOrDown;
    g_image.wantsLayer = YES;
    g_image.layer.cornerRadius = 4;
    g_image.layer.masksToBounds = YES;
    [back addSubview:g_image];
}

void hide_panel()
{
    if (g_panel)
        [g_panel orderOut:nil];
}

// The preview by the button (`at`: the button, desktop points), on the bar's
// inner side: above a bottom bar, below a top one, beside a left or right one.
void present(CGImageRef img, const std::string& title, const RECT& at)
{
    make_panel();
    const CGFloat w     = mz::app::dp_points(ui::Cfg::thumbnailWidth().value);   // as big as the bar's scale
    const CGFloat iw    = CGImageGetWidth(img), ih = CGImageGetHeight(img);
    const CGFloat imgH  = iw > 0 ? std::min(w * ih / iw, w * 1.2) : w * 0.6;
    const CGFloat pw    = w + 2 * kPad, ph = imgH + kTitleH + 2 * kPad;
    g_title.stringValue = [NSString stringWithUTF8String:title.c_str()] ?: @"";
    g_title.frame       = NSMakeRect(kPad, ph - kPad - kTitleH + 4, w, kTitleH - 6);
    g_image.frame       = NSMakeRect(kPad, kPad, w, imgH);
    g_image.image       = [[NSImage alloc] initWithCGImage:img size:NSMakeSize(iw, ih)];

    using P = ui::BarPosition;
    const P       pos = ui::Cfg::position();
    const CGFloat cx  = (at.left + at.right) / 2.0, cy = (at.top + at.bottom) / 2.0;
    CGFloat x = cx - pw / 2, y = at.top - kGap - ph;   // desktop, top-left
    if (pos == P::Top)
        y = at.bottom + kGap;
    else if (pos == P::Left)
        x = at.right + kGap, y = cy - ph / 2;
    else if (pos == P::Right)
        x = at.left - kGap - pw, y = cy - ph / 2;
    // Kept on the button's screen.
    NSArray<NSScreen*>* screens = NSScreen.screens;
    const CGFloat top = screens.count ? NSMaxY(screens[0].frame) : 0;
    const NSPoint mid = NSMakePoint(cx, top - cy);
    for (NSScreen* s in screens)
        if (NSPointInRect(mid, s.frame))
        {
            const NSRect f = s.frame;
            const CGFloat l = f.origin.x, r = NSMaxX(f), t = top - NSMaxY(f), b = top - f.origin.y;
            x = std::max(l, std::min(x, r - pw));
            y = std::max(t, std::min(y, b - ph));
            break;   // one screen holds a point
        }
    [g_panel setFrame:NSMakeRect(x, top - y - ph, pw, ph) display:YES];
    [g_panel orderFront:nil];
}

void capture_and_show(const std::string& key, const std::string& screen, int gen)
{
    const HWND                   h = tasks::window_of(key);
    const engine::TrackedWindow* w = engine::WindowTracker::instance().find(h);
    RECT at{};
    if (!w || w->minimized || !tasks::button_rect(key, screen, at))
        return;
    // No capture before macOS 14 (SCScreenshotManager, below): nothing asked
    // for either -- the Screen Recording permission was asked for there, for
    // previews that could never come.
    if (@available(macOS 14.0, *))
    {
    }
    else
        return;
    // Asked of the window server (screen_capture_granted_now), not of
    // CGPreflightScreenCaptureAccess, which answers as it did when the
    // process started: a grant since counts at once. Not granted: asked
    // once, and nothing captured until it is.
    if (!capture_granted())
    {
        if (!g_asked)
        {
            g_asked = true;
            dil::log_info("maczee", "thumbs: previews need the Screen Recording permission: asked");
            mac::screen_capture_allowed(true);
        }
        return;
    }
    const CGWindowID  id    = id_of_hwnd(h);
    const std::string title = store::narrow(w->title);
    // Sharp on the button's screen: as many pixels as it shows the preview with.
    CGFloat scale = 1;
    {
        NSArray<NSScreen*>* screens = NSScreen.screens;
        const CGFloat top = screens.count ? NSMaxY(screens[0].frame) : 0;
        const NSPoint mid = NSMakePoint((at.left + at.right) / 2.0, top - (at.top + at.bottom) / 2.0);
        for (NSScreen* s in screens)
            if (NSPointInRect(mid, s.frame))
            {
                scale = s.backingScaleFactor;
                break;
            }
    }
    const CGFloat     want  = mz::app::dp_points(ui::Cfg::thumbnailWidth().value) * scale;
    // The window's size as the tracker last read it: the listing below may
    // be kept for a couple of seconds, and its frame be from before a resize.
    const CGFloat tracked_w = w->w, tracked_h = w->h;
    if (@available(macOS 14.0, *))
    {
        void (^capture)(SCWindow*) = ^(SCWindow* win) {
            SCContentFilter*       filter = [[SCContentFilter alloc] initWithDesktopIndependentWindow:win];
            SCStreamConfiguration* cfg    = [SCStreamConfiguration new];
            const CGFloat          fw = std::max<CGFloat>(tracked_w > 0 ? tracked_w : win.frame.size.width, 1);
            const CGFloat          fh = std::max<CGFloat>(tracked_h > 0 ? tracked_h : win.frame.size.height, 1);
            // No more pixels than the preview shows: it is `want` wide and at
            // most 1.2 times that tall (present), and a tall narrow window
            // was captured at many times the height it was shown at.
            const CGFloat k = std::min(want / fw, want * 1.2 / fh);
            cfg.width       = (size_t)std::max<CGFloat>(1, std::round(fw * k));
            cfg.height      = (size_t)std::max<CGFloat>(1, std::round(fh * k));
            cfg.showsCursor = NO;
            // The window alone: with its shadow the picture had a margin
            // around it, and the window drawn smaller than the preview's
            // width (the size above is the frame's, without the shadow).
            cfg.ignoreShadowsSingleWindow = YES;
            [SCScreenshotManager captureImageWithFilter:filter configuration:cfg
                                      completionHandler:^(CGImageRef img, NSError*) {
                if (!img)
                    return;
                CGImageRetain(img);
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (gen == g_gen)
                        present(img, title, at);
                    CGImageRelease(img);
                });
            }];
        };
        auto find = [](SCShareableContent* content, CGWindowID wid) -> SCWindow* {
            for (SCWindow* each in content.windows)
                if (each.windowID == wid)
                    return each;
            return nil;
        };
        if (g_content && CFAbsoluteTimeGetCurrent() - g_content_at < 2.0)
            if (SCWindow* win = find((SCShareableContent*)g_content, id))
            {
                capture(win);
                return;
            }
        // On screen only: a preview is of a window with a button and not
        // minimized (above) -- every window of every Space, the minimized
        // ones' too, was listed for it at each hover.
        [SCShareableContent getShareableContentExcludingDesktopWindows:YES onScreenWindowsOnly:YES
                                                     completionHandler:^(SCShareableContent* content, NSError*) {
            dispatch_async(dispatch_get_main_queue(), ^{
                if (!content)
                    return;   // no permission (yet), or refused
                g_content    = content;
                g_content_at = CFAbsoluteTimeGetCurrent();
                if (gen != g_gen)
                    return;
                if (SCWindow* win = find(content, id))
                    capture(win);
            });
        }];
    }
}

} // namespace

void hover(const std::string& key, const std::string& screen)
{
    if (!ui::Cfg::showThumbnails())
        return;
    g_key         = key;
    g_screen      = screen;
    const int gen = ++g_gen;
    hide_panel();   // another button's, until this one's comes
    dil::after(kOpenDelayMs, [key, screen, gen] {
        if (gen == g_gen)
            capture_and_show(key, screen, gen);
    });
}

void unhover(const std::string& key)
{
    if (key != g_key)
        return;
    hide();
}

void hide()
{
    ++g_gen;
    g_key.clear();
    hide_panel();
}

// The window gone, minimized or its app hidden: the preview showed what is
// no longer on screen.
void windows_changed()
{
    if (g_key.empty())
        return;
    const engine::TrackedWindow* w = engine::WindowTracker::instance().find(tasks::window_of(g_key));
    // Or its button alone left the bar, the window still open: gone into a
    // stack, or to another screen's bar. The button went without saying the
    // pointer left it, and the preview stayed up over whatever came there
    // (winzee 2026-12-11 review, h). (tasks.cpp drops a button's place as
    // its row goes, before this.)
    RECT at{};
    if (!w || w->minimized   // minimized: the app's hiding too (TrackedWindow)
        || !tasks::button_rect(g_key, g_screen, at))
    {
        hide();
        return;
    }
    // Up: its title as it is now (a browser's tab changed under the pointer).
    if (g_panel && g_panel.visible && g_title)
    {
        NSString* t = [NSString stringWithUTF8String:store::narrow(w->title).c_str()] ?: @"";
        if (![g_title.stringValue isEqualToString:t])
            g_title.stringValue = t;
    }
}

} // namespace thumbs
} // namespace mz
