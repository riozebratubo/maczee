#include "src/workarea.h"

#include "src/bar_window.h"
#include "src/engine/window_tracker.h"
#include "src/mac/system.h"
#include "src/store.h"

#include "globals.dil.h"

#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"

#include <chrono>
#include <cmath>
#include <unordered_map>

namespace mz {
namespace workarea {

namespace {

bool g_on = false;

// What was last asked of each window, and how often for the same frame of
// it: an app that puts its window back (a fixed-size one, one that keeps
// itself on its screen) is asked twice at most, never fought.
//
// Kept while the window is tracked, for kFightFor after the last ask --
// not only while it is over the bar: dropped as soon as the move made it
// fit, the note was gone by the time the app put the window back, and the
// two were at it at every list. Forgotten after kFightFor, so the same
// frame met again later (the window zoomed once more) is moved again.
using Clock = std::chrono::steady_clock;
constexpr auto kFightFor = std::chrono::seconds(5);

struct Asked
{
    double            x = 0, y = 0, w = 0, h = 0;   // the frame it had
    int               times = 0;
    Clock::time_point at{};                          // when it was last asked
};
std::unordered_map<HWND, Asked> g_asked;

bool same(double a, double b) { return std::fabs(a - b) < 1.0; }

bool g_recheck_due = false;   // a check waiting for the mouse button to come up

void check_all()
{
    if (!g_on)
        return;
    // A window being dragged (or resized) over the bar is left alone until
    // the button comes up: moved mid-drag, it jumped under the user's
    // pointer at every step. Looked at again shortly, once, until then.
    if (mac::mouse_button_down())
    {
        if (!g_recheck_due)
        {
            g_recheck_due = true;
            dil::after(150, [] {
                g_recheck_due = false;
                check_all();
            });
        }
        return;
    }
    using P = ui::BarPosition;
    const P pos = ui::Cfg::position();
    if (pos == P::Floating)
        return;
    std::unordered_map<HWND, Asked> keep;
    // Each screen's bar found once (false: none shown there), not once a
    // window: every look goes through all of the app's windows.
    std::unordered_map<HMONITOR, std::pair<bool, RECT>> bars;
    auto bar_of = [&bars](HMONITOR m, RECT& out) {
        auto it = bars.find(m);
        if (it == bars.end())
        {
            RECT r{};
            OwnWindow b = bar_window(store::narrow(engine::monitor_name(m)));
            const bool has = b && own_window_rect(b, r);
            it = bars.emplace(m, std::make_pair(has, r)).first;
        }
        out = it->second.second;
        return it->second.first;
    };
    const Clock::time_point now = Clock::now();
    for (const engine::TrackedWindow& w : engine::WindowTracker::instance().windows())
    {
        // Its note kept while it is recent, whatever follows (g_asked).
        if (const auto was = g_asked.find(w.hwnd); was != g_asked.end() && now - was->second.at < kFightFor)
            keep.emplace(w.hwnd, was->second);
        // A full-screen window (a Space of its own) has no bar over it --
        // as the window says (AXFullScreen), not guessed from a frame that
        // covers the screen, which one sized so by hand has too.
        if (w.minimized || w.fullscreen || w.w <= 0 || w.h <= 0)
            continue;
        RECT full{}, vis{}, bar{};
        if (!engine::monitor_frame(w.monitor, full, vis))
            continue;
        if (!bar_of(w.monitor, bar))
            continue;
        double x = w.x, y = w.y, ww = w.w, hh = w.h;
        switch (pos)
        {
        case P::Bottom:
            if (y + hh > bar.top + 0.5)
            {
                y  = std::max<double>(vis.top, std::min(y, bar.top - hh));
                hh = std::min(hh, bar.top - y);
            }
            break;
        // Within the screen's visible frame, as at the bottom: the full
        // frame's edges put a window under the menu bar, or under a Dock
        // left visible on that side.
        case P::Top:
            if (y < bar.bottom - 0.5)
            {
                y  = bar.bottom;
                hh = std::min(hh, (double)vis.bottom - y);
            }
            break;
        case P::Left:
            if (x < bar.right - 0.5)
            {
                x  = bar.right;
                ww = std::min(ww, (double)vis.right - x);
            }
            break;
        case P::Right:
            if (x + ww > bar.left + 0.5)
            {
                x  = std::max<double>(vis.left, std::min(x, bar.left - ww));
                ww = std::min(ww, bar.left - x);
            }
            break;
        default: break;
        }
        if (same(x, w.x) && same(y, w.y) && same(ww, w.w) && same(hh, w.h))
            continue;
        const auto kept = keep.find(w.hwnd);
        Asked      a    = kept != keep.end() ? kept->second : Asked{};
        if (kept != keep.end() && same(a.x, w.x) && same(a.y, w.y) && same(a.w, w.w) && same(a.h, w.h))
        {
            if (a.times >= 2)
                continue;   // put back twice: left where its app wants it
            ++a.times;
        }
        else
            a = Asked{ w.x, w.y, w.w, w.h, 1, {} };
        a.at         = now;
        keep[w.hwnd] = a;
        engine::window_set_frame(w.hwnd, x, y, ww, hh);
    }
    g_asked = std::move(keep);
}

} // namespace

void start()
{
    engine::WindowTracker::instance().on_any([] { check_all(); });
}

void set_enabled(bool on)
{
    g_on = on;
    g_asked.clear();
    check_all();
}

void bars_changed()
{
    g_asked.clear();
    check_all();
    // And once the bars are where they go: a bar just made is shown a frame
    // or more later, one moved to another edge or given another thickness is
    // placed over the next frames -- looked at now alone, the bar was not
    // there yet (or still where it was), and the windows under it stayed
    // there until the tracker next had news.
    static int gen = 0;
    const int  mine = ++gen;
    for (int ms : { 300, 1200 })
        dil::after(ms, [mine] {
            if (mine != gen)
                return;
            g_asked.clear();
            check_all();
        });
}

} // namespace workarea
} // namespace mz
