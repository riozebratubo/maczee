#include "src/tasks.h"

#include "src/app.h"   // dp_points
#include "src/apps.h"
#include "src/bar_window.h"
#include "src/clock.h"
#include "src/mac/system.h"
#include "src/thumbs.h"
#include "src/window_server.h"

#include "src/pins.h"
#include "src/saved_order.h"

#include "src/engine/win_icons.h"
#include "src/engine/window_tracker.h"
#include "src/model_sync.h"
#include "src/settings.h"
#include "src/store.h"

#include "dil/runtime/dil.h"
#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"

#include <libproc.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cwctype>
#include <map>
#include <memory>
#include <unordered_map>
#include <unordered_set>

namespace mz {
namespace tasks {

namespace {

using engine::TrackedWindow;
using engine::WindowTracker;

struct Bar
{
    std::string                              screen;
    std::unique_ptr<dil::VecModel<ui::TaskRow>> rows;
    bool                                     shownNone = false;   // logged: it shows none of the windows
    // Buttons coming and going, drawn (animateButtonOpenClose): only once the
    // bar has had buttons -- its first ones (the shell starting, a monitor
    // plugged in) just appear. `arrivals`: the last batch of rows that came,
    // growing in (TaskArrival). `ghosts`: the last batch that went, shrinking
    // away where they were (TaskGhost).
    bool                                            filled = false;
    std::unique_ptr<dil::VecModel<ui::TaskArrival>> arrivals;
    std::unique_ptr<dil::VecModel<ui::TaskGhost>>   ghosts;
    // The ghosts' copies of their buttons' pictures (engine::ghost_icon_source),
    // let go with the ghosts.
    std::vector<int>                              ghostIcons;
};

std::map<std::string, Bar> g_bars;
bool                       g_started = false;
bool                       g_unseen  = false;   // the session locked or the displays asleep (on_session_lock)

std::string key_of(HWND hwnd) { return std::to_string((unsigned long long)(uintptr_t)hwnd); }

HWND hwnd_of(const std::string& key)
{
    return (HWND)(uintptr_t)strtoull(key.c_str(), nullptr, 10);
}

// The button Win+T is on (its key), "" none.
std::string g_chosen;

// ---- A click's timing, to shell.log (2026-11-26: a click on a button looked
// more than half a second late to light). activate() notes the click, how
// old its input was when the handler ran (GetMessageTime) and how long the
// call took; refresh_all() notes when the button shows the result (lit, or
// minimized). Switched off once the cause was found; 1 logs it again.
//
// The lines it writes:
//   "tasks: click on X (bring forward | minimize): input N ms old at the
//   handler, the call took N ms, the button lit | dimmed N ms after the call
//   began" -- "input" is approximate (the thread's last message time);
//   "the call" is SwitchToThisWindow or the SC_MINIMIZE post; "lit" is when
//   the tracker's state reached the rows (refresh_all).
//   "tasks: click on X: not in front when SwitchToThisWindow returned (Y is)"
//   -- normal: the switch is asynchronous, the foreground follows ~20 ms on.
//
// What it found (2026-11-26, 23:02): handler to lit 20-34 ms, the call
// ~1 ms, no ForegroundStaging (a click is no Alt+Tab). The half second was
// the button's colour: hover took precedence over active, so a clicked
// button looked unlit until the pointer left it (fixed in taskbutton.dil and
// stackitem.dil).
#ifndef WZ_SWITCH_DIAGNOSTICS
#define WZ_SWITCH_DIAGNOSTICS 0
#endif
#if WZ_SWITCH_DIAGNOSTICS
struct ClickTrace
{
    HWND                                  hwnd     = nullptr;
    bool                                  minimize = false;
    bool                                  pending  = false;
    long                                  input_ms = 0;
    double                                call_ms  = 0;
    std::chrono::steady_clock::time_point t0;
};
ClickTrace g_click;

double ms_since(std::chrono::steady_clock::time_point t)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
}

void check_click()
{
    if (!g_click.pending)
        return;
    const TrackedWindow* w       = WindowTracker::instance().find(g_click.hwnd);
    const double         elapsed = ms_since(g_click.t0);
    if (!w)
    {
        g_click.pending = false;
        return;
    }
    const bool done = g_click.minimize ? w->minimized : w->active;
    if (done || elapsed > 5000.0)
    {
        dil::log_info("maczee",
                      "tasks: click on %p (%s): input %ld ms old at the handler, the call took %.1f ms, the button %s "
                      "%.0f ms after the call began",
                      (void*)g_click.hwnd, g_click.minimize ? "minimize" : "bring forward", g_click.input_ms,
                      g_click.call_ms, done ? (g_click.minimize ? "dimmed" : "lit") : "still not showing it",
                      elapsed);
        g_click.pending = false;
    }
}
#endif // WZ_SWITCH_DIAGNOSTICS

ui::TaskRow row_of(const TrackedWindow& w)
{
    ui::TaskRow r;
    r.key       = key_of(w.hwnd);
    r.title     = store::narrow(w.title);
    r.icon      = engine::window_icon_source(w.hwnd, w.iconGen);
    r.active    = w.active;
    r.minimized = w.minimized;
    r.flashing  = w.flashing;
    r.chosen    = !g_chosen.empty() && r.key == g_chosen;
    // No progress and no overlay: macOS lets no app read another's Dock
    // tile (its badge and progress are drawn into it by the app itself).
    return r;
}

// Each button's place on a bar (dp within the bar window, its ratio):
// key -> screen -> place. A bar's entries for windows it
// no longer shows are dropped as its rows are made (refresh_bar): a closed
// window's, or one moved to another monitor's -- else they piled up for the
// life of the shell, and a reused HWND or a moved window took a stale place.
struct Place
{
    double x = 0, y = 0, w = 0, h = 0, ratio = 1;
};
std::map<std::string, std::map<std::string, Place>> g_places;

// Monitor names (Screen.name) by handle, for one refresh: GetMonitorInfo once
// per monitor, not once per window per bar.
using MonitorNames = std::map<HMONITOR, std::string>;

const std::string& name_of(MonitorNames& names, HMONITOR m)
{
    auto it = names.find(m);
    if (it == names.end())
        it = names.emplace(m, store::narrow(engine::monitor_name(m))).first;
    return it->second;
}

// ---- The buttons' order (reorderTaskButtons, keepAppOrder)
//
// With reorderTaskButtons the bars show the windows in g_order, not in the
// tracker's order: a window the tracker lists again elsewhere (Maczee
// restarted, a window hidden and shown) keeps its button's place. One order
// for every bar; each shows its own windows of it.
std::vector<HWND> g_order;

// Each window's app: its bundle's path in lower case (an app's windows are
// its own process's on macOS: no helper processes, no app IDs set on
// windows later), kept for the window's life -- while it is on another
// Space too (out of the tracker's list, still in g_order).
std::unordered_map<HWND, std::string> g_apps;

// The windows minimized when last in the tracker's list: one away is kept
// while the window server knows it, on a Space or not (update_order).
std::unordered_set<HWND> g_last_minimized;

// The windows the bar asked to close (Close window, Close all, a middle
// click), and when: one of them gone from the tracker's list is closed, not
// "minimized, kept while it is known" -- an app that keeps its closed
// windows left such a button's place, and its stack, behind (update_order).
std::unordered_map<HWND, std::chrono::steady_clock::time_point> g_close_asked;

void ask_close(HWND h)
{
    g_close_asked[h] = std::chrono::steady_clock::now();
    engine::window_close(h);
}

void refresh_soon();

// Bumped whenever a window's app (app_of's answer) is new: what the pins'
// stepping aside and the saved order depend on (refresh_all).
uint32_t g_app_gen = 0;

std::string app_of(const TrackedWindow& w)
{
    auto it = g_apps.find(w.hwnd);
    if (it != g_apps.end())
        return it->second;
    std::wstring exe = w.exe;
    for (auto& c : exe)
        c = (wchar_t)towlower(c);
    ++g_app_gen;
    return g_apps[w.hwnd] = store::narrow(exe);
}

std::string app_of(HWND hwnd)
{
    if (auto it = g_apps.find(hwnd); it != g_apps.end())
        return it->second;
    const TrackedWindow* w = WindowTracker::instance().find(hwnd);
    return w ? app_of(*w) : std::string();
}

// The saved order of apps (store::task_order) as ranks, read once.
std::unordered_map<std::string, int> g_ranks;
bool                                 g_ranks_read = false;

int rank_of(const std::string& app)
{
    if (!g_ranks_read)
    {
        g_ranks_read = true;
        g_ranks.clear();
        int r = 0;
        for (const auto& k : store::task_order())
            g_ranks.emplace(k, r++);
    }
    auto it = g_ranks.find(app);
    return it == g_ranks.end() ? -1 : it->second;
}

// A window new to g_order: at the end; with keepAppOrder, after its app's
// last button, else (its app saved) before the first button of an app saved
// after it. `ranks`: each window's in g_order, its app's saved rank -- read
// once for the windows coming in one refresh, not again for every window
// each one passes (kept in step here).
void place_new(const TrackedWindow& w, std::vector<int>& ranks)
{
    if (ui::Cfg::keepAppOrder())
    {
        const std::string app  = app_of(w);
        const int         r    = rank_of(app);
        auto              put  = [&](size_t i) {
            g_order.insert(g_order.begin() + (ptrdiff_t)i, w.hwnd);
            ranks.insert(ranks.begin() + (ptrdiff_t)i, r);
        };
        for (size_t i = g_order.size(); i-- > 0;)
            if (auto a = g_apps.find(g_order[i]); a != g_apps.end() && a->second == app)
            {
                put(i + 1);
                return;
            }
        if (r >= 0)
            for (size_t i = 0; i < g_order.size(); ++i)
                if (ranks[i] > r)
                {
                    put(i);
                    return;
                }
        ranks.push_back(r);
    }
    g_order.push_back(w.hwnd);
}

// ---- Stacks (stackTaskButtons; needs reorderTaskButtons, by which they are made)
//
// A task button dragged onto the middle of another stacks them (2026-11-25,
// user request): the bar shows the stack's first window's button; hovered,
// a column of the others grows out of it, glued to the bar (taskbutton.dil).
// A stack is a run of windows next to each other in g_order, each marked with
// the stack's id: moving the stack's button moves the run, breaking the stack
// forgets the ids -- its buttons spread where it was, in its order. A stack
// lives as long as two of its windows do; nothing is saved.
std::unordered_map<HWND, int> g_stackOf;   // window -> its stack's id
int                           g_nextStack = 1;
// Each stack's column: its windows after the first (Tasks.stack_rows). Kept
// for the life of the shell: a bar's binding holds the pointer.
std::map<int, std::unique_ptr<dil::VecModel<ui::TaskRow>>> g_stackRows;

bool stacks_on() { return ui::Cfg::reorderTaskButtons() && ui::Cfg::stackTaskButtons(); }

// stackStyle 1 (the default, user's choice 2026-11-25): a stack's button on
// the bar stands for the stack -- a stack glyph and the title of the window
// of it last in front; a click opens the column, which holds every window.
// 0: the button is the stack's first window's, the column the others.
bool stack_buttons() { return ui::Cfg::stackStyle() == ui::StackStyle::StackButton; }

// Each stack's window last in front (for its stack button's title).
std::unordered_map<int, HWND> g_stackLast;

// Each stack's button's identity on the bars (sync_rows): the key it had as
// the stack was first shown, kept while the stack lives. Its key is its first
// window's, and that one closing re-keyed it: the bar made the button again,
// and a column open on it closed (2026-12-02 review). Matched by its anchor,
// the row is the same one with a new key. The button the stack was made on
// keeps its delegate too (its anchor is that button's key).
std::unordered_map<int, std::string> g_stackAnchor;

// A stack left with one window (the others closed, or popped out of it) is
// no stack any more -- but on the bars it is still that one button, which the
// window left takes over. Kept for the refresh that follows (normalize_stacks
// notes them, refresh_all forgets them): the gone stack's anchor by its id
// (the row the bars still hold names the stack), and the same anchor by the
// key of the window left (its new row names no stack). Without them the two
// were different rows: a stack of two whose first window closed shrank its
// button away and grew the other window's in at the same place, and its
// delegate was made anew -- what g_stackAnchor already spares a stack of
// three or more.
std::unordered_map<int, std::string>         g_dissolved;   // stack id -> the anchor it had
std::unordered_map<std::string, std::string> g_heirs;       // the window left's key -> that anchor

// What makes a bar's row the same row from one refresh to the next: its key,
// or -- a stack's button -- its stack's anchor (a stack just gone: the one it
// had, which the window left of it answers to as well). One rule for the rows
// (sync_rows) and for which buttons came and went (mark_comings_and_goings).
std::string row_identity(const ui::TaskRow& r)
{
    if (r.stack)
    {
        if (auto a = g_stackAnchor.find(r.stack); a != g_stackAnchor.end())
            return a->second;
        if (auto d = g_dissolved.find(r.stack); d != g_dissolved.end())
            return d->second;
    }
    else if (auto h = g_heirs.find(r.key); h != g_heirs.end())
        return h->second;
    return r.key;
}

int stack_of(HWND h)
{
    auto it = g_stackOf.find(h);
    return it == g_stackOf.end() ? 0 : it->second;
}

// A stack's windows, in their order.
std::vector<HWND> members_of(int id)
{
    std::vector<HWND> out;
    if (id)
        for (HWND h : g_order)
            if (stack_of(h) == id)
                out.push_back(h);
    return out;
}

// Those of a stack's windows in the tracker's list (not away on another
// Space): what its button and its column show, in their order.
std::vector<HWND> shown_members_of(int id)
{
    std::vector<HWND> out = members_of(id);
    out.erase(std::remove_if(out.begin(), out.end(), [](HWND h) { return !WindowTracker::instance().find(h); }),
              out.end());
    return out;
}

// What a button on the bar stands for: a stack's windows, or the window.
std::vector<HWND> block_of(HWND h)
{
    const int id = stack_of(h);
    return id ? members_of(id) : std::vector<HWND>{ h };
}

size_t order_index(HWND h)
{
    return (size_t)(std::find(g_order.begin(), g_order.end(), h) - g_order.begin());
}

void erase_from_order(const std::vector<HWND>& hs)
{
    g_order.erase(std::remove_if(g_order.begin(), g_order.end(),
                                 [&](HWND h) { return std::find(hs.begin(), hs.end(), h) != hs.end(); }),
                  g_order.end());
}

// The stacks kept right: closed windows out, a stack of one no stack, and each
// stack's windows together where its first one is (a window placed between
// them -- keepAppOrder's -- goes after the run). A window away on another
// Space is in g_order still (update_order): it keeps its stack alive.
void normalize_stacks()
{
    if (!stacks_on())
    {
        g_stackOf.clear();
        g_stackAnchor.clear();
        return;
    }
    const std::unordered_set<HWND> live(g_order.begin(), g_order.end());
    std::unordered_map<int, int>   count;
    for (auto it = g_stackOf.begin(); it != g_stackOf.end();)
    {
        if (!live.count(it->first))
            it = g_stackOf.erase(it);
        else
        {
            ++count[it->second];
            ++it;
        }
    }
    // A stack left with one window: its button is that window's from now on
    // (g_dissolved, g_heirs). The window answers to the anchor only when it
    // is not the anchor itself and the anchor's own window is gone: one that
    // is still open (popped out of the stack) has a row of its own by that key.
    for (const auto& [h, id] : g_stackOf)
        if (count[id] == 1)
            if (auto a = g_stackAnchor.find(id); a != g_stackAnchor.end())
            {
                // The anchor's own window still open and not the one left
                // (it was popped out, the other stays): the stack's button
                // goes on as the window left, by that window's own key --
                // named by the anchor, it became the popped window's row,
                // and the window that never left grew in anew.
                const bool anchor_left = a->second != key_of(h) &&
                                         WindowTracker::instance().find(hwnd_of(a->second)) != nullptr;
                g_dissolved[id] = anchor_left ? key_of(h) : a->second;
                if (a->second != key_of(h) && !anchor_left)
                    g_heirs[key_of(h)] = a->second;
            }
    for (auto it = g_stackOf.begin(); it != g_stackOf.end();)
        it = count[it->second] < 2 ? g_stackOf.erase(it) : std::next(it);
    // A gone stack's last window forgotten.
    for (auto it = g_stackLast.begin(); it != g_stackLast.end();)
        it = count[it->first] < 2 ? g_stackLast.erase(it) : std::next(it);
    for (auto it = g_stackAnchor.begin(); it != g_stackAnchor.end();)
        it = count[it->first] < 2 ? g_stackAnchor.erase(it) : std::next(it);
    // Each stack's windows gathered in one pass, then put where its first is.
    std::unordered_map<int, std::vector<HWND>> runs;
    for (HWND h : g_order)
        if (const int id = stack_of(h))
            runs[id].push_back(h);
    std::vector<HWND> order;
    order.reserve(g_order.size());
    for (HWND h : g_order)
    {
        const int id = stack_of(h);
        if (!id)
            order.push_back(h);
        else if (auto r = runs.find(id); r != runs.end())
        {
            order.insert(order.end(), r->second.begin(), r->second.end());
            runs.erase(r);
        }
    }
    g_order = std::move(order);
}

// ---- The order kept across the shell's restarts
//
// The windows outlive maczee (a rebuild, "Restart Maczee"): its order and
// stacks did not. Saved in maczee.db's meta, one window a line,
// "<window id>\t<app>\t<stack id>", whenever it changes; read back once, at
// the first refresh with windows. A line counts only if that window is open
// and still its app's: a number the window server gave out again (after a
// logout) is another window. Open on another Space (not in the tracker's
// list): its owner's program must lie in that app's bundle.
constexpr const char* kOrderMeta = "tasks.order";
bool        g_seeded = false;
std::string g_savedOrder;

// Whether process `pid` runs the app keyed `app` (app_of's key: its bundle's
// path in lower case): its program in that bundle, or that program itself.
bool runs_app(int pid, const std::string& app)
{
    char buf[PROC_PIDPATHINFO_MAXSIZE];
    if (pid <= 0 || app.empty() || proc_pidpath(pid, buf, sizeof buf) <= 0)
        return false;
    // Lowered as app_of lowers (towlower, character by character): ASCII
    // alone here missed an app whose path has a capital past it
    // ("Übersicht.app"), and its windows away on another Space lost their
    // saved places.
    std::wstring wexe = store::widen(buf);
    for (auto& c : wexe)
        c = (wchar_t)towlower(c);
    const std::string exe = store::narrow(wexe);
    return exe == app || (exe.size() > app.size() && exe.compare(0, app.size(), app) == 0 && exe[app.size()] == '/');
}

void seed_order()
{
    g_seeded = true;
    const std::string saved = store::meta(kOrderMeta);
    g_savedOrder            = saved;
    std::unordered_map<int, int> stackIds;   // saved id -> this run's
    // A window saved under another key its app had (winzee's: its exe's
    // path before its app ID was read). Kept for when the key changes form
    // again: matched by it, the saved order of apps (task_order,
    // keepAppOrder) is moved to the new key too.
    std::map<std::string, std::string> renamed;   // old key -> new
    auto                               legacy_key = [](const TrackedWindow& w) {
        std::wstring exe = w.app_exe.empty() ? w.exe : w.app_exe;
        for (auto& c : exe)
            c = (wchar_t)towlower(c);
        return store::narrow(exe);
    };
    std::vector<std::string> lines;
    std::vector<HWND>        away;   // saved windows not in the tracker's list
    size_t                   at = 0;
    while (at < saved.size())
    {
        size_t            end  = saved.find('\n', at);
        const std::string line = saved.substr(at, end == std::string::npos ? std::string::npos : end - at);
        at                     = end == std::string::npos ? saved.size() : end + 1;
        const size_t t1 = line.find('\t'), t2 = line.rfind('\t');
        if (t1 == std::string::npos || t2 == t1)
            continue;
        const HWND h = (HWND)(uintptr_t)strtoull(line.c_str(), nullptr, 10);
        if (!WindowTracker::instance().find(h))
            away.push_back(h);
        lines.push_back(line);
    }
    // Those the window server still knows: open on another Space (one
    // message for all of them).
    const auto owners = window_server::owners(away);
    std::unordered_set<HWND> taken(g_order.begin(), g_order.end());
    for (const std::string& line : lines)
    {
        const size_t         t1 = line.find('\t'), t2 = line.rfind('\t');
        const HWND           h  = (HWND)(uintptr_t)strtoull(line.c_str(), nullptr, 10);
        const TrackedWindow* w  = WindowTracker::instance().find(h);
        if (taken.count(h))
            continue;
        const std::string savedApp = line.substr(t1 + 1, t2 - t1 - 1);
        if (!w)
        {
            const auto o = owners.find(h);
            if (o == owners.end() || !runs_app(o->second, savedApp))
                continue;   // closed, or another app's window under a number given out again
            g_apps[h] = savedApp;   // its app while it is away (app_of)
        }
        else
        {
            const std::string app = app_of(*w);
            if (app != savedApp)
            {
                if (savedApp != legacy_key(*w))
                    continue;   // another window under a handle given out again
                renamed.emplace(savedApp, app);
            }
        }
        taken.insert(h);
        g_order.push_back(h);
        if (const int id = atoi(line.c_str() + t2 + 1); id > 0)
        {
            auto [it, fresh] = stackIds.emplace(id, 0);
            if (fresh)
                it->second = g_nextStack++;
            g_stackOf[h] = it->second;
        }
    }
    if (!renamed.empty())
    {
        std::vector<std::string>        order = store::task_order();
        std::unordered_set<std::string> have(order.begin(), order.end());
        bool                            moved = false;
        for (auto& k : order)
            if (auto r = renamed.find(k); r != renamed.end() && !have.count(r->second))
            {
                have.insert(r->second);
                k     = r->second;
                moved = true;
            }
        if (moved)
        {
            store::set_task_order(order);
            g_ranks_read = false;
        }
        dil::log_info("maczee", "tasks: %zu app(s) of the saved order known by a new key now", renamed.size());
    }
}

void save_order()
{
    if (!ui::Cfg::reorderTaskButtons())
        return;
    std::string out;
    for (HWND h : g_order)
        out += std::to_string((unsigned long long)(uintptr_t)h) + "\t" + app_of(h) + "\t" +
               std::to_string(stack_of(h)) + "\n";
    if (out == g_savedOrder)
        return;
    g_savedOrder = out;
    store::set_meta(kOrderMeta, out);
}

// save_order a second after the last change, not at each: a drag, a Space
// switch or an app opening its windows one by one changed the layout several
// times in a row, each a database write on the frame thread. Written at once
// as maczee ends (flush).
bool g_save_due = false;

void save_order_soon()
{
    if (g_save_due)
        return;
    g_save_due = true;
    dil::after(1000, [] {
        if (!g_save_due)
            return;   // flushed meanwhile
        g_save_due = false;
        save_order();
    });
}

// g_order brought up to the tracker's windows: closed ones out, new ones in.
// Without reorderTaskButtons, simply the tracker's order.
//
// Out of the tracker's list is not closed: a window on a Space not in front
// is left out of it (its app's Accessibility list names only the Space in
// front's), and dropping it lost its place and its stack at every Space
// switch -- saved so, and back at the end of the bar on the way back
// (2026-12-04 review). It keeps its place (no button while away: refresh_bar
// skips it) until the window server no longer knows its number.
void update_order()
{
    const auto& ws = WindowTracker::instance().windows();
    if (ui::Cfg::reorderTaskButtons() && !g_seeded && !ws.empty())
        seed_order();
    // Each tracked window's app read now: kept for it while it is away.
    for (const auto& w : ws)
    {
        (void)app_of(w);
        if (w.minimized)
            g_last_minimized.insert(w.hwnd);
        else
            g_last_minimized.erase(w.hwnd);
    }
    if (!ui::Cfg::reorderTaskButtons())
    {
        g_order.clear();
        for (const auto& w : ws)
            g_order.push_back(w.hwnd);
    }
    else
    {
        std::unordered_set<HWND> live;
        for (const auto& w : ws)
            live.insert(w.hwnd);
        std::vector<HWND> away;
        for (HWND h : g_order)
            if (!live.count(h))
                away.push_back(h);
        // Closed: the window server no longer knows its number -- or knows
        // it on no Space, ordered out by an app that keeps a closed window
        // for later (it kept a stack of one alive). A minimized one may be
        // on none either: kept while it is known.
        //
        // Whether each is on a Space is a message to the window server a
        // window, asked at every whole refresh: its answer kept while the
        // tracker's windows are the same ones, for two seconds at most (a
        // window just closed may still be on its Space for a moment: asked
        // again at a later refresh, not kept there for good).
        struct OnSpace
        {
            int                                   answer;
            std::chrono::steady_clock::time_point at;
        };
        static std::unordered_map<HWND, OnSpace> s_on_space;
        static std::unordered_set<HWND>          s_live;
        if (live != s_live)
        {
            s_on_space.clear();
            s_live = live;
            // Looked at once more when the windows are other ones: a window
            // just closed may still be on its Space for a moment (above),
            // and nothing asked again -- it kept its place, and a stack of
            // two its stack button, until some other window came or went.
            static int s_gen = 0;
            const int  mine  = ++s_gen;
            dil::after(2500, [mine] {
                if (mine == s_gen)
                    refresh_soon();
            });
        }
        const auto now_t    = std::chrono::steady_clock::now();
        auto       on_space = [&](HWND h) {
            auto it = s_on_space.find(h);
            if (it != s_on_space.end() && now_t - it->second.at < std::chrono::seconds(2))
                return it->second.answer;
            const int answer = window_server::on_a_space(h);
            s_on_space[h]    = OnSpace{ answer, now_t };
            return answer;
        };
        std::unordered_set<HWND> closed;
        if (!away.empty())
        {
            const auto known = window_server::owners(away);
            for (HWND h : away)
            {
                // Minimized when last listed: kept while it is known -- but
                // not one the bar itself was just asked to close.
                bool minimized = g_last_minimized.count(h) != 0;
                if (auto asked = g_close_asked.find(h);
                    asked != g_close_asked.end() && now_t - asked->second < std::chrono::seconds(30))
                    minimized = false;
                if (!known.count(h) || (!minimized && on_space(h) == 0))
                    closed.insert(h);
            }
        }
        else
            s_on_space.clear();
        if (!closed.empty())
            g_order.erase(std::remove_if(g_order.begin(), g_order.end(), [&](HWND h) { return closed.count(h) != 0; }),
                          g_order.end());
        std::unordered_set<HWND> have(g_order.begin(), g_order.end());
        std::vector<int>         ranks;
        bool                     ranked = false;
        for (const auto& w : ws)
            if (!have.count(w.hwnd))
            {
                if (ui::Cfg::keepAppOrder() && !ranked)
                {
                    ranked = true;
                    ranks.reserve(g_order.size() + ws.size());
                    for (HWND h : g_order)
                        ranks.push_back(rank_of(app_of(h)));
                }
                place_new(w, ranks);
            }
    }
    // A closed window's app forgotten (a reused HWND is another app's); one
    // away on another Space keeps it.
    const std::unordered_set<HWND> kept(g_order.begin(), g_order.end());
    for (auto it = g_apps.begin(); it != g_apps.end();)
        it = kept.count(it->first) || WindowTracker::instance().find(it->first) ? std::next(it) : g_apps.erase(it);
    for (auto it = g_last_minimized.begin(); it != g_last_minimized.end();)
        it = kept.count(*it) || WindowTracker::instance().find(*it) ? std::next(it) : g_last_minimized.erase(it);
    for (auto it = g_close_asked.begin(); it != g_close_asked.end();)
        it = kept.count(it->first) && std::chrono::steady_clock::now() - it->second < std::chrono::seconds(30)
                 ? std::next(it)
                 : g_close_asked.erase(it);
    normalize_stacks();
}

// The apps' saved order after a drag: the apps on the bar take the places in
// the saved list that they held (new ones at its end), in the bar's order;
// apps not running keep theirs.
void save_app_order()
{
    std::vector<std::string>        now;
    std::unordered_set<std::string> seen;
    for (HWND h : g_order)
    {
        std::string app = app_of(h);
        if (!app.empty() && seen.insert(app).second)
            now.push_back(app);
    }
    std::vector<std::string> saved = keep_places(store::task_order(), now);   // saved_order.h
    // Apps that are gone leave the list: it kept every app that ever ran
    // during a drag, for good (2026-12-01 review). Only one not running, on
    // a disk that answers at once (pins::quick_path: not under /Volumes, a
    // drive that may be away for now, nor a network share, which could keep
    // the frame thread waiting) and no longer there. The key is the path in
    // lower case: the startup disk's file system ignores case, so it is
    // found as written. On one that tells case apart (asked of the disk,
    // once) the lowered path names nothing, and every app not running lost
    // its place at each drag: nothing is taken off the list there.
    static const bool ignores_case = pathconf("/", _PC_CASE_SENSITIVE) == 0;
    saved.erase(std::remove_if(saved.begin(), saved.end(),
                               [&](const std::string& key) {
                                   if (!ignores_case || seen.count(key) || !pins::quick_path(key))
                                       return false;
                                   return access(key.c_str(), F_OK) != 0;
                               }),
                saved.end());
    store::set_task_order(saved);
    g_ranks_read = false;   // read again from what was just written
}

// A bar's buttons coming and going (animateButtonOpenClose), before its
// rows become `want`: the rows new to a bar that has had buttons are a batch
// of arrivals (TaskArrival), growing in; the rows leaving it leave a batch of
// ghosts where their buttons were (TaskGhost), shrinking away. The bar is
// told of each (buttonsCame, ghostsCame) before the rows change, so the
// buttons after them move in step with the growing or shrinking from the
// first frame -- one clock each, over buttonOpenCloseMs. A new batch
// replaces the one before (its last bit skipped): one batch of each a bar at
// most, also for a bar that draws no frames (hidden) and so never says it is
// done.
int g_ghostIds = 0;

void mark_comings_and_goings(Bar& bar, std::vector<ui::TaskRow>& want)
{
    const bool animate = ui::Cfg::animateButtonOpenClose() && bar.filled;
    if (!want.empty())
        bar.filled = true;
    if (!animate || !bar.ghosts || !bar.arrivals)
        return;
    // A stack's button is keyed by its first window: that one closed, the
    // stack lives on under the next one's key. Still the same button -- it
    // shrank away and grew back in at once in the same place (2026-12-02
    // review). A row stays by what sync_rows keeps it by (row_identity: its
    // key, a stack's anchor) -- the same rule, so what is drawn coming or
    // going is what the rows then do. (By "its key, or its stack on both
    // sides", a window popped out of a stack whose anchor it was counted as
    // staying while its row was made anew: it appeared without growing in.)
    std::unordered_set<std::string> had;
    for (const auto& r : bar.rows->rows())
        had.insert(row_identity(r));
    std::unordered_set<std::string> keys;
    for (const auto& r : want)
        keys.insert(row_identity(r));
    auto stays_new = [&](const ui::TaskRow& r) { return had.count(row_identity(r)) != 0; };
    auto stays_old = [&](const ui::TaskRow& r) { return keys.count(row_identity(r)) != 0; };
    std::vector<ui::TaskArrival> came;
    for (size_t j = 0; j < want.size(); ++j)
    {
        if (!stays_new(want[j]))
        {
            ui::TaskArrival a;
            a.at = (int)j;
            came.push_back(a);
        }
    }
    // A new batch replaces the one before (its last bit of growing skipped):
    // one batch a bar at most, also for a bar that draws no frames (hidden).
    if (!came.empty())
    {
        bar.arrivals->assign(std::move(came));
        ui::Tasks::buttonsCame(bar.screen);
    }

    // The batch before goes now (below): its copies of pictures with it.
    std::vector<int> before;
    before.swap(bar.ghostIcons);
    std::vector<ui::TaskGhost> batch;
    const auto&                old = bar.rows->rows();
    // The buttons that stay, by their places in the new row (in their order,
    // which is the old one's). A ghost's `at` is in the new row's places, as
    // the bar reads it (bar.dil ghostsBefore): it was the old row's, less the
    // ghosts before it -- the same only while no button came before it in the
    // same refresh. With one that did (keepAppOrder puts a new window by its
    // app's), the buttons between were counted a place off: they jumped and
    // were drawn over the ghost (2026-12-02 review).
    std::vector<int> stayAt;
    for (size_t j = 0; j < want.size(); ++j)
        if (stays_new(want[j]))
            stayAt.push_back((int)j);
    size_t stayed = 0;   // of the old rows before `i`, those that stay
    for (size_t i = 0; i < old.size(); ++i)
    {
        if (stays_old(old[i]))
        {
            ++stayed;
            continue;
        }
        ui::TaskGhost g;
        g.ghostId = ++g_ghostIds;
        g.title   = old[i].title;
        // A copy of the picture its button shows now, not its window asked
        // again: closing, or gone, that is not the icon it had (win_icons.h).
        g.icon = engine::ghost_icon_source(hwnd_of(old[i].key), g.ghostId);
        if (g.icon.empty())
            g.icon = old[i].icon;   // never drawn (the bar not drawing): as it was named
        else
            bar.ghostIcons.push_back(g.ghostId);
        g.active  = old[i].active;
        g.rank    = (int)batch.size();
        // The first button after it, where it is now; none after: past the
        // last before it.
        g.at = stayed < stayAt.size() ? stayAt[stayed] : stayAt.empty() ? 0 : stayAt.back() + 1;
        batch.push_back(std::move(g));
    }
    if (batch.empty())
    {
        bar.ghostIcons.swap(before);   // no new batch: the one before stays
        return;
    }
    engine::drop_ghost_icons(before);
    bar.ghosts->assign(std::move(batch));
    ui::Tasks::ghostsCame(bar.screen);
}

// A stack's button on a bar: `r`, its first shown window's row, made the
// stack's -- in front while any of its windows is, asking for attention when
// any does. `members`: its windows in the tracker's list (shown_members_of).
void stack_row(ui::TaskRow& r, int id, const std::vector<HWND>& members)
{
    r.stack      = id;
    r.stackCount = (int)members.size();
    bool all_minimized = true;
    for (HWND m : members)
        if (const TrackedWindow* mw = WindowTracker::instance().find(m))
        {
            if (mw->active)
            {
                r.active        = true;
                g_stackLast[id] = m;
            }
            all_minimized = all_minimized && mw->minimized;
            r.flashing    = r.flashing || mw->flashing;   // the stack's button asks for any of them
        }
    if (stack_buttons())
    {
        // Named after the window last in front (the first until one has
        // been); its key stays the first's, the stack's handle. Minimized
        // only when all its windows are.
        auto last = g_stackLast.find(id);
        if (last != g_stackLast.end() && std::find(members.begin(), members.end(), last->second) != members.end())
            if (const TrackedWindow* lw = WindowTracker::instance().find(last->second))
                r.title = store::narrow(lw->title);
        r.minimized = all_minimized;
    }
}


void refresh_bar(Bar& bar, MonitorNames& names)
{
    // Winzee's filterByMonitor: only with a bar on every monitor -- the
    // primary's only bar shows every window.
    const bool only_here = ui::Cfg::showCurrentMonitorAppsOnly() && ui::Cfg::taskbarMonitorMode() == ui::MonitorMode::EveryMonitor;
    // Each stack's windows, gathered in one pass (members_of looked through
    // g_order again for every window of every stack): those in the tracker's
    // list -- one away on another Space has no button, in a stack or not.
    std::unordered_map<int, std::vector<HWND>> runs;
    for (HWND h : g_order)
        if (const int id = stack_of(h); id && WindowTracker::instance().find(h))
            runs[id].push_back(h);
    // Each stack's anchor (g_stackAnchor): its first window's key when it is
    // first shown. Taken again from its first window when the anchor's own
    // window is open outside the stack (popped out of it, or a handle given
    // out again): that window has a row of its own under that key.
    for (const auto& [id, run] : runs)
    {
        auto a = g_stackAnchor.find(id);
        if (a == g_stackAnchor.end())
        {
            g_stackAnchor.emplace(id, key_of(run.front()));
            continue;
        }
        const HWND anchor = hwnd_of(a->second);
        if (WindowTracker::instance().find(anchor) && std::find(run.begin(), run.end(), anchor) == run.end())
            a->second = key_of(run.front());
    }
    std::vector<ui::TaskRow> want;
    for (HWND h : g_order)
    {
        // A stack: one button, its first window's key (the stack's handle),
        // on every bar with one of its windows on its monitor; in front while
        // any of its windows is. (Only on the first window's bar: with the
        // windows apart, the others had no button anywhere.) A window away
        // on another Space: none (update_order keeps its place).
        const TrackedWindow* w = WindowTracker::instance().find(h);
        if (!w)
            continue;
        const int id = stack_of(h);
        if (id && runs[id].front() != h)
            continue;
        static const std::vector<HWND> kNone;
        const std::vector<HWND>&       members = id ? runs[id] : kNone;
        if (only_here)
        {
            bool here = name_of(names, w->monitor) == bar.screen;
            for (size_t k = 1; k < members.size() && !here; ++k)
                if (const TrackedWindow* mw = WindowTracker::instance().find(members[k]))
                    here = name_of(names, mw->monitor) == bar.screen;
            if (!here)
                continue;
        }
        ui::TaskRow r = row_of(*w);
        if (id)
            stack_row(r, id, members);
        want.push_back(std::move(r));
    }
    mark_comings_and_goings(bar, want);
    // Row by row: a button keeps its hover while another comes or goes -- and
    // a stack's button its column, matched by its anchor as its key changes.
    sync_rows(*bar.rows, want, &row_identity);

    // A bar left with no buttons while windows are open: logged once, with
    // where the windows are (2026-11-25: both bars empty after a sleep with
    // the monitors off, every app still running).
    // With per-monitor buttons only a window on its own screen counts (or
    // on none at all, the 2026-11-25 case): every window being on the other
    // screen is no fault, and was most of these lines in winzee (2026-12-05).
    const size_t tracked_n = WindowTracker::instance().windows().size();   // not those away on other Spaces
    bool         expected  = tracked_n != 0;
    if (expected && only_here)
    {
        expected = false;
        for (HWND h : g_order)
            if (const TrackedWindow* w = WindowTracker::instance().find(h))
            {
                const std::string& on = name_of(names, w->monitor);
                if (on == bar.screen || on.empty())
                {
                    expected = true;
                    break;
                }
            }
    }
    const bool none = want.empty() && expected;
    // Not while nobody sees the bars (locked, or the displays asleep): as the
    // displays come back the screens are named again, and for a moment the
    // windows are on none. The bars are looked at again as they come back in
    // sight (on_session_lock): one still empty then is logged.
    if (!g_unseen && none && !bar.shownNone)
    {
        std::string where;
        int         n = 0;
        for (HWND h : g_order)
            if (const TrackedWindow* w = WindowTracker::instance().find(h); w && n++ < 6)
            {
                const std::string& on = name_of(names, w->monitor);
                where += " " + key_of(h) + "@" + (on.empty() ? std::string("(no monitor)") : on);
            }
        dil::log_info("maczee", "tasks: the bar on %s shows none of %zu window(s) (per monitor: %s):%s",
                         bar.screen.empty() ? "(no screen)" : bar.screen.c_str(), tracked_n,
                         only_here ? "on" : "off", where.c_str());
    }
    else if (!g_unseen && !none && bar.shownNone)
        dil::log_info("maczee", "tasks: the bar on %s shows %zu button(s) again", bar.screen.c_str(), want.size());
    if (!g_unseen)
        bar.shownNone = none;

    // This bar's places of buttons it no longer has.
    std::unordered_set<std::string> shown;
    for (const auto& r : want)
        shown.insert(r.key);
    for (auto it = g_places.begin(); it != g_places.end();)
    {
        if (!shown.count(it->first))
            it->second.erase(bar.screen);
        it = it->second.empty() ? g_places.erase(it) : std::next(it);
    }
}

// Each stack's column: its windows after the first (with a stack button,
// every one of them); a gone stack's emptied, once. (The models stay -- a
// bar's binding may hold one -- but a gone stack's empty one is skipped, not
// looked through g_order again on every refresh for the life of the shell.)
void refresh_stacks()
{
    std::unordered_set<int> live;
    for (const auto& [h, id] : g_stackOf)
        live.insert(id);
    for (auto& [id, model] : g_stackRows)
    {
        if (!live.count(id) && model->rows().empty())
            continue;
        std::vector<ui::TaskRow> want;
        // The windows shown, the bar button's own (the first of them) left
        // out: counted among all the members, one away on another Space was
        // the one skipped, and the column repeated the button's window.
        const auto               members = shown_members_of(id);
        for (size_t i = stack_buttons() ? 0 : 1; i < members.size(); ++i)
            if (const TrackedWindow* w = WindowTracker::instance().find(members[i]))
            {
                ui::TaskRow r = row_of(*w);
                r.stack       = id;
                want.push_back(std::move(r));
            }
        sync_rows(*model, want);
    }
}

// The screens there are now, by Screen.name.
std::unordered_set<std::string> live_screens()
{
    std::unordered_set<std::string> out;
    for (HMONITOR m : engine::monitors())
        out.insert(store::narrow(engine::monitor_name(m)));
    return out;
}

// The tracker's windows as the last whole refresh saw them, in its order:
// what tells a change of the window in front (or a minimize) alone from one
// the order, the stacks and the pins follow (patch_states).
struct Seen
{
    HWND         hwnd;
    HMONITOR     monitor;
    bool         active, minimized;
    // Its title too: the tracker tells of a title alone (on_row_changed)
    // only when nothing else changed in the same list -- one retitled as
    // another window came in front kept its old title on the bars.
    std::wstring title;
};
std::vector<Seen> g_seen;
bool              g_seen_valid = false;

void note_seen()
{
    g_seen.clear();
    for (const auto& w : WindowTracker::instance().windows())
        g_seen.push_back(Seen{ w.hwnd, w.monitor, w.active, w.minimized, w.title });
    g_seen_valid = true;
}

void refresh_all()
{
    update_order();
    MonitorNames names;
    // A bar's rows stay (its binding may hold them; rows_for hands them back
    // when that monitor returns) but are not made again for a monitor that
    // is gone: every display name seen stayed refreshed for the life of the
    // shell (2026-11-27 review).
    const std::unordered_set<std::string> live = live_screens();
    for (auto& [name, bar] : g_bars)
        if (name.empty() || live.count(name))
            refresh_bar(bar, names);
    // The stacks that just went have their rows now: no longer told apart
    // from any other (a handle given out again must not answer to an old anchor).
    g_dissolved.clear();
    g_heirs.clear();
    refresh_stacks();
    // What follows depends only on which windows there are, in what order,
    // on which monitor, in which stack and of which app: done again only
    // when one of those changed -- a window coming in front or a progress
    // step did all of it before (2026-12-03).
    static std::vector<uintptr_t> s_layout;
    std::vector<uintptr_t>        layout;
    layout.reserve(g_order.size() * 3 + 1);
    layout.push_back(g_app_gen);
    layout.push_back(ui::Cfg::reorderTaskButtons() ? 1 : 0);   // save_order writes only with it on
    for (HWND h : g_order)
    {
        const TrackedWindow* w = WindowTracker::instance().find(h);
        layout.push_back((uintptr_t)h);
        layout.push_back((uintptr_t)(w ? w->monitor : nullptr));
        layout.push_back((uintptr_t)stack_of(h));
    }
    if (layout != s_layout)
    {
        s_layout = std::move(layout);
        // The buttons' pictures of windows gone (each bar's ghosts took
        // copies of theirs above, as their buttons left).
        std::vector<HWND> tracked;
        for (const auto& w : WindowTracker::instance().windows())
            tracked.push_back(w.hwnd);
        engine::keep_window_pictures(tracked);
        save_order_soon();
        // Pins that step aside while their app runs follow the windows too
        // (when the running apps changed: not on every title or progress step).
        pins::windows_changed();
    }
    note_seen();
    // A window preview that is up: its title as it is now.
    thumbs::windows_changed();
#if WZ_SWITCH_DIAGNOSTICS
    check_click();   // a click's timing: whether its button shows it now
#endif
}

// A window in stack `id` changed and nothing else (its title, front,
// minimized, progress): its row in the stack's column, and the stack's button
// on each bar that has it, made again from its windows. Every bar's rows, the
// order and every column were (refresh_all), at each title change and each
// progress step of a stacked window (winzee 2026-12-04). False when the bars
// do not have the stack as it is now: the whole refresh then.
bool patch_stack(const TrackedWindow& w, int id, bool& any)
{
    if (auto col = g_stackRows.find(id); col != g_stackRows.end())
    {
        ui::TaskRow cr = row_of(w);
        cr.stack       = id;
        const auto& rows = col->second->rows();
        for (size_t i = 0; i < rows.size(); ++i)
            if (rows[i].key == cr.key)
            {
                if (!(rows[i] == cr))
                {
                    col->second->set((int)i, cr);
                    any = true;
                }
                break;
            }
    }
    const std::vector<HWND> members = shown_members_of(id);
    const TrackedWindow*    first   = members.empty() ? nullptr : WindowTracker::instance().find(members.front());
    if (!first)
        return false;
    ui::TaskRow sr = row_of(*first);
    stack_row(sr, id, members);
    for (auto& [name, bar] : g_bars)
    {
        const auto& rows = bar.rows->rows();
        for (size_t i = 0; i < rows.size(); ++i)
            if (rows[i].stack == id)
            {
                if (rows[i].key != sr.key)
                    return false;   // its first window not as the bar has it
                if (!(rows[i] == sr))
                {
                    bar.rows->set((int)i, sr);
                    any = true;
                }
                break;
            }
    }
    return true;
}

// The tracker's new list differs from the last whole refresh's only in which
// window is in front or minimized (or its title): those windows' rows set
// again on the bars that show them, and nothing else -- each focus change made
// every bar's rows, the order and the stacks again (2026-12-04 review). A
// window of a stack: its column's row and its stack's button (patch_stack).
// False when more changed (a window came, went or moved monitor; the order):
// the whole refresh then.
bool patch_states()
{
    const auto& ws = WindowTracker::instance().windows();
    if (!g_seen_valid || ws.size() != g_seen.size())
        return false;
    std::vector<size_t> changed;
    for (size_t i = 0; i < ws.size(); ++i)
    {
        const Seen& s = g_seen[i];
        if (ws[i].hwnd != s.hwnd || ws[i].monitor != s.monitor)
            return false;
        if (ws[i].active != s.active || ws[i].minimized != s.minimized || ws[i].title != s.title)
            changed.push_back(i);
    }
    bool any = false;
    for (size_t i : changed)
    {
        g_seen[i].active    = ws[i].active;
        g_seen[i].minimized = ws[i].minimized;
        g_seen[i].title     = ws[i].title;
        // Kept as update_order keeps it: a window minimized since the last
        // whole refresh, then gone from the tracker's list (a Space switch),
        // was taken for one on no Space -- closed -- and lost its place.
        if (ws[i].minimized)
            g_last_minimized.insert(ws[i].hwnd);
        else
            g_last_minimized.erase(ws[i].hwnd);
        if (const int id = stack_of(ws[i].hwnd))
        {
            if (!patch_stack(ws[i], id, any))
            {
                g_seen_valid = false;   // the whole refresh notes them again
                return false;
            }
            continue;
        }
        const ui::TaskRow r = row_of(ws[i]);
        for (auto& [name, bar] : g_bars)
        {
            const auto& rows = bar.rows->rows();
            for (size_t k = 0; k < rows.size(); ++k)
                if (rows[k].key == r.key && !rows[k].stack)
                {
                    if (!(rows[k] == r))
                        bar.rows->set((int)k, r);
                    break;
                }
        }
    }
    thumbs::windows_changed();
#if WZ_SWITCH_DIAGNOSTICS
    check_click();
#endif
    return true;
}

// The windows changed (a title, the front window, a progress step): the rows
// made again once, a frame later, however many changes came meanwhile -- a
// file copy reports its progress many times a second, a busy title often.
// The tracker's word alone (windows_changed_soon) may come down to
// patch_states; anyone else's (refresh_soon) is the whole refresh.
bool g_refresh_due = false;
bool g_whole_due   = false;

void refresh_later()
{
    if (g_refresh_due)
        return;
    g_refresh_due = true;
    dil::after(16, [] {
        g_refresh_due    = false;
        const bool whole = g_whole_due;
        g_whole_due      = false;
        if (whole || !patch_states())
            refresh_all();
    });
}

void refresh_soon()
{
    g_whole_due = true;
    refresh_later();
}

void windows_changed_soon() { refresh_later(); }

// One window's button changed and nothing else (its title, its icon, its
// progress or overlay): its row made again on each bar that shows it, a
// frame later, however many changes came meanwhile -- not every bar's rows,
// the order, the stacks and the pins (refresh_all). A window in a stack (its
// stack's button and column take from several windows), or one whose app
// goes the whole way.
std::unordered_set<HWND> g_rows_due;
bool                     g_patch_due = false;

void patch_rows()
{
    std::unordered_set<HWND> due;
    due.swap(g_rows_due);
    if (g_refresh_due && g_whole_due)
        return;   // the whole refresh on its way covers them
    bool any = false;
    for (HWND h : due)
    {
        const TrackedWindow* w = WindowTracker::instance().find(h);
        if (!w)
            continue;
        if (const int id = stack_of(h))
        {
            if (!patch_stack(*w, id, any))
            {
                refresh_soon();   // not as the bars have it: the whole way
                return;
            }
            continue;
        }
        const ui::TaskRow r = row_of(*w);
        for (auto& [name, bar] : g_bars)
        {
            const auto& rows = bar.rows->rows();
            for (size_t i = 0; i < rows.size(); ++i)
                if (rows[i].key == r.key && !rows[i].stack)
                {
                    if (!(rows[i] == r))
                    {
                        bar.rows->set((int)i, r);
                        any = true;
                    }
                    break;
                }
        }
    }
    if (any)
        thumbs::windows_changed();   // a preview up: its title as it is now
}

void patch_soon(HWND hwnd)
{
    if (g_refresh_due && g_whole_due)
        return;
    g_rows_due.insert(hwnd);
    if (g_patch_due)
        return;
    g_patch_due = true;
    dil::after(16, [] {
        g_patch_due = false;
        patch_rows();
    });
}

// The button Win+T is on, `key` ("" none): the rows of the button it leaves
// and the one it comes to set again, on every bar and stack column -- every
// bar's rows, the order, the stacks and the pins were made again (refresh_all)
// at each press of T, at Win's release and at a lock (2026-12-03 b).
void set_chosen(const std::string& key)
{
    if (key == g_chosen)
        return;
    const std::string old = g_chosen;
    g_chosen               = key;
    auto fix = [&](dil::VecModel<ui::TaskRow>& model) {
        const auto& rows = model.rows();
        for (size_t i = 0; i < rows.size(); ++i)
        {
            const bool chosen = !key.empty() && rows[i].key == key;
            if (rows[i].chosen != chosen && (chosen || rows[i].key == old))
            {
                ui::TaskRow r = rows[i];
                r.chosen      = chosen;
                model.set((int)i, r);
            }
        }
    };
    for (auto& [name, bar] : g_bars)
        fix(*bar.rows);
    for (auto& [id, model] : g_stackRows)
        fix(*model);
}

} // namespace

void refresh_icons() { refresh_all(); }

void flush()
{
    if (!g_save_due)
        return;
    g_save_due = false;
    save_order();
}

std::string app_id(HWND hwnd)
{
    const TrackedWindow* w = WindowTracker::instance().find(hwnd);
    return w ? app_of(*w) : std::string();
}

void start()
{
    if (g_started)
        return;
    g_started = true;
    engine::start_window_icons();
    // The clock and the language indicator follow what the tracker hears
    // (the input language, the window in front, the system's time).
    WindowTracker::instance().on_language([](bool front) {
        if (front)
            clock::front_changed();   // the bars told only if its layout differs
        else
            clock::nudge();
    });
    // The "macOS" theme follows macOS' colours as they change.
    // Gone light or dark: the icons drawn again as the system has them now.
    WindowTracker::instance().on_system_colors([] {
        settings::system_colors_changed();
        if (engine::icons_follow_system_appearance())
        {
            pins::refresh_icons();
            apps::refresh_icons();
            refresh_all();
        }
    });
    // The clock's tick pauses while the session is away (another user in
    // front, the screens asleep).
    WindowTracker::instance().on_session_lock([](bool locked) {
        clock::set_locked(locked);
        // The bars back in sight: looked at again, so one left empty is logged
        // (refresh_bar's "shows none", held back while unseen).
        g_unseen = locked;
        if (!locked)
            refresh_soon();
        if (locked && !g_chosen.empty())
            set_chosen("");
    });
    // The screens changed: which screen's pins a bar shows (pins::displays_changed).
    // The bars' rows made whole again too (the tracker's word that follows
    // may otherwise come down to patch_states).
    WindowTracker::instance().on_displays([] {
        g_whole_due = true;
        pins::displays_changed();
        // Which screen is the primary may have changed: the bars ask again
        // (api_tasks.dil isPrimaryScreen reads this).
        ui::Tasks::set_screensTick(ui::Tasks::screensTick() + 1);
    });
    WindowTracker::instance().set_all_desktops(ui::Cfg::showAllDesktops());
    // The buttons' pictures, for their shrinking copies: kept only while
    // they shrink (win_icons.h keep_button_pictures).
    engine::keep_button_pictures(ui::Cfg::animateButtonOpenClose());
    // A title or an icon alone: that button only (patch_soon).
    WindowTracker::instance().on_row_changed(&patch_soon);
    if (!WindowTracker::instance().start(&windows_changed_soon))
        dil::log_warning("maczee", "tasks: the window tracker did not start");
    settings::on_change([](const std::string& key) {
        if (key.empty() || key == "showAllDesktops")
            WindowTracker::instance().set_all_desktops(ui::Cfg::showAllDesktops());
        if (key.empty() || key == "animateButtonOpenClose")
            engine::keep_button_pictures(ui::Cfg::animateButtonOpenClose());
        if (key.empty())   // a backup read in: its saved order of apps
            g_ranks_read = false;
        if (key.empty() || key == "showCurrentMonitorAppsOnly" || key == "taskbarMonitorMode" ||
            key == "reorderTaskButtons" || key == "stackTaskButtons" || key == "stackStyle")
            refresh_all();
    });
}

namespace {

Bar& bar_named(const std::string& screen)
{
    auto it = g_bars.find(screen);
    if (it == g_bars.end())
    {
        // A screen name not seen before: a new screen, or one named anew
        // (" (2)" moving to the other of two alike as they reconnect).
        dil::log_info("maczee", "tasks: buttons for the bar on %s", screen.empty() ? "(no screen)" : screen.c_str());
        Bar bar;
        bar.screen = screen;
        bar.rows   = std::make_unique<dil::VecModel<ui::TaskRow>>();
        bar.ghosts   = std::make_unique<dil::VecModel<ui::TaskGhost>>();
        bar.arrivals = std::make_unique<dil::VecModel<ui::TaskArrival>>();
        it         = g_bars.emplace(screen, std::move(bar)).first;
    }
    return it->second;
}

} // namespace

dil::Model<ui::TaskRow>* rows_for(const std::string& screen)
{
    Bar& bar = bar_named(screen);
    // Made now -- a known one too: its monitor may be back after a while
    // gone, in which its rows were not kept up (refresh_all). What a whole
    // refresh does after the rows (the stacks' columns, the saved order, the
    // pins) follows a frame later: update_order may have ended a stack.
    update_order();
    MonitorNames names;
    refresh_bar(bar, names);
    refresh_soon();
    return bar.rows.get();
}

dil::Model<ui::TaskGhost>* ghosts_for(const std::string& screen)
{
    return bar_named(screen).ghosts.get();
}

dil::Model<ui::TaskArrival>* arrivals_for(const std::string& screen)
{
    return bar_named(screen).arrivals.get();
}

void arrivals_done(const std::string& screen)
{
    auto it = g_bars.find(screen);
    if (it != g_bars.end() && it->second.arrivals && !it->second.arrivals->rows().empty())
        it->second.arrivals->clear();
}

void ghosts_gone(const std::string& screen)
{
    auto it = g_bars.find(screen);
    if (it == g_bars.end())
        return;
    engine::drop_ghost_icons(it->second.ghostIcons);
    it->second.ghostIcons.clear();
    if (it->second.ghosts && !it->second.ghosts->rows().empty())
        it->second.ghosts->clear();
}

namespace {

// The main screen's bar's name (Screen.name).
std::string primary_screen() { return store::narrow(engine::monitor_name(engine::primary_monitor())); }

} // namespace

void placed(const std::string& key, const std::string& screen, double x, double y, double w, double h, double ratio)
{
    g_places[key][screen] = Place{ x, y, w, h, ratio };
}

bool button_rect(const std::string& key, const std::string& screen, RECT& out)
{
    auto k = g_places.find(key);
    if (k == g_places.end())
        return false;
    auto s = k->second.find(screen);
    if (s == k->second.end())
        return false;
    OwnWindow bar = bar_window(screen);
    RECT      br{};
    if (!bar || !own_window_rect(bar, br))
        return false;
    // The bar's dp are not its points: a dp is Theme.desktopScale points
    // (0.8 at 100 %, shell.dil), and taken for one, the rect fell a fifth
    // short of the button -- a stack's column dropped on its own button
    // missed it, and a preview opened beside another (app::dp_points).
    const Place& p = s->second;
    out.left   = br.left + std::lround(app::dp_points(p.x));
    out.top    = br.top + std::lround(app::dp_points(p.y));
    out.right  = br.left + std::lround(app::dp_points(p.x + p.w));
    out.bottom = br.top + std::lround(app::dp_points(p.y + p.h));
    return true;
}

HWND window_of(const std::string& key) { return hwnd_of(key); }

namespace {

// What starts another copy of a window's app: its bundle.
std::string launch_path_of(HWND hwnd)
{
    const TrackedWindow* w = WindowTracker::instance().find(hwnd);
    return w ? store::narrow(w->exe) : std::string();
}

// What a button on the bar brings forward: a stack button (stackStyle 1)
// the window of its stack last in front -- the one it is named after --
// else the button's own window.
std::string front_key_of(const std::string& key)
{
    const int id = stack_of(hwnd_of(key));
    if (!id || !stack_buttons())
        return key;
    auto last = g_stackLast.find(id);
    if (last == g_stackLast.end())
        return key;
    // Of the windows it shows: one away on another Space is no window the
    // tracker knows, and the button named after another did nothing.
    const std::vector<HWND> members = shown_members_of(id);
    return std::find(members.begin(), members.end(), last->second) != members.end() ? key_of(last->second) : key;
}

} // namespace

void activate_button(const std::string& key) { activate(front_key_of(key)); }

namespace {

const TrackedWindow* tracked(const std::string& key) { return WindowTracker::instance().find(hwnd_of(key)); }

// Whether the window is the one in front: its app frontmost and it that
// app's focused window (the tracker's `active`), and not minimized.
bool in_front(HWND hwnd)
{
    const TrackedWindow* w = WindowTracker::instance().find(hwnd);
    return w && w->active && !w->minimized;
}

} // namespace

void launch_new(const std::string& key, const std::string& screen)
{
    // A window of maczee's own (its settings): brought forward, as a
    // single-instance app answers "New window".
    const TrackedWindow* w = tracked(key);
    if (w && w->pid == getpid())
    {
        bring_forward(key);
        return;
    }
    // A pinned app's window: another one as its pin starts it, with the pin's
    // options -- its window's layout, and its parameters should a second copy
    // of the app be what starts. It started without them: the same app one
    // way from its pin and another from its button (from Winzee). The pin on
    // the button's own bar, else on the main screen's.
    std::string pin = pins::pinned_as(screen, key);
    if (pin.empty())
        pin = pins::pinned_as(primary_screen(), key);
    if (!pin.empty())
    {
        pins::launch(pin, screen, store::pin_open_in(pin), store::pin_place(pin), true, store::pin_params(pin));
        return;
    }
    std::string path = pins::launch_target(key);
    if (path.empty())
        path = launch_path_of(hwnd_of(key));
    if (path.empty())
    {
        dil::log_info("maczee", "tasks: no app known to start again for window %s", key.c_str());
        return;
    }
    // Another instance, as Shift+click asks: on the Mac, another window of
    // the running app (pins::launch's new_instance).
    pins::launch(path, screen, {}, {}, true);
}

std::string front_key(const std::string& key) { return front_key_of(key); }

void bring_forward(const std::string& key)
{
    const HWND hwnd = hwnd_of(front_key_of(key));
    if (!WindowTracker::instance().find(hwnd) || in_front(hwnd))
        return;   // gone, or there already
    engine::window_activate(hwnd);
}

int mouse_hover_ms() { return 400; }   // macOS has no hover time setting: Windows' default

bool is_minimized(const std::string& key)
{
    const TrackedWindow* w = tracked(key);
    return w && w->minimized;
}

void activate(const std::string& key)
{
    const HWND hwnd = hwnd_of(key);
    if (!WindowTracker::instance().find(hwnd))
        return;
    // A stack's button (its first window's key): it shows the stack in front
    // while any of its windows is, so its click is the stack's -- that window
    // minimized; none in front, the first brought forward. (With a stack
    // button, no window's key is the stack's button: each click is a column
    // entry's, for its own window.)
    if (const int id = stack_of(hwnd); id && !stack_buttons())
    {
        const std::vector<HWND> members = shown_members_of(id);
        if (!members.empty() && members.front() == hwnd)
            for (HWND m : members)
                if (in_front(m))
                {
                    engine::window_minimize(m);
                    return;
                }
    }
    // Winzee's click: the window in front is minimized, any other brought
    // forward (unminimized, its app unhidden and made active).
    if (in_front(hwnd))
        engine::window_minimize(hwnd);
    else
        engine::window_activate(hwnd);
}

void move(const std::string& from, const std::string& to)
{
    if (!ui::Cfg::reorderTaskButtons() || from == to)
        return;
    const HWND f = hwnd_of(from), t = hwnd_of(to);
    if (order_index(f) >= g_order.size() || order_index(t) >= g_order.size())
        return;
    // What each button stands for: a stack moves as a whole, and lands
    // beside a stack, never inside it.
    const std::vector<HWND> moving = block_of(f), target = block_of(t);
    if (std::find(target.begin(), target.end(), f) != target.end())
        return;
    // Dragged towards the end: after `to`'s run; towards the start: before it.
    const bool later = order_index(moving.front()) < order_index(target.front());
    erase_from_order(moving);
    const size_t at = later ? order_index(target.back()) + 1 : order_index(target.front());
    g_order.insert(g_order.begin() + (ptrdiff_t)std::min(at, g_order.size()), moving.begin(), moving.end());
    save_app_order();
    refresh_all();
}

dil::Model<ui::TaskRow>* stack_rows(int id)
{
    auto& model = g_stackRows[id];
    if (!model)
    {
        model = std::make_unique<dil::VecModel<ui::TaskRow>>();
        refresh_stacks();
    }
    return model.get();
}

void stack_onto(const std::string& from, const std::string& onto)
{
    if (!stacks_on() || from == onto)
        return;
    const HWND f = hwnd_of(from), o = hwnd_of(onto);
    if (order_index(f) >= g_order.size() || order_index(o) >= g_order.size())
        return;
    if (stack_of(f) && stack_of(f) == stack_of(o))
        return;   // already together
    // The stack it joins: `onto`'s, or a new one with `onto` first.
    int id = stack_of(o);
    if (!id)
    {
        id           = g_nextStack++;
        g_stackOf[o] = id;
    }
    // What joins: a stack's whole run when its bar button was dragged (its
    // first window), else the window alone (one dragged out of a column).
    // The bar button is the first of the windows shown: with the stack's
    // first window away on another Space, it was taken for one of a column.
    const std::vector<HWND> b = block_of(f);
    const std::vector<HWND> shown_b = shown_members_of(stack_of(f));
    const std::vector<HWND> moving = (stack_of(f) && !shown_b.empty() && shown_b.front() == f) ? b : std::vector<HWND>{ f };
    erase_from_order(moving);
    for (HWND h : moving)
        g_stackOf[h] = id;
    const std::vector<HWND> members = members_of(id);
    const size_t            at      = order_index(members.back()) + 1;
    g_order.insert(g_order.begin() + (ptrdiff_t)std::min(at, g_order.size()), moving.begin(), moving.end());
    save_app_order();
    refresh_all();
}

void stack_move(const std::string& key, int to)
{
    const HWND h  = hwnd_of(key);
    const int  id = stack_of(h);
    if (!id)
        return;
    std::vector<HWND> members = members_of(id);
    // The window in its stack's run of g_order (a mark left on a window gone
    // from the order would have had end() erased: undefined).
    const auto self = std::find(members.begin(), members.end(), h);
    if (self == members.end())
        return;
    const size_t first = order_index(members.front());
    // `to` is a place among the windows shown (the column's): before the
    // one shown there now, with any away on another Space kept where they are.
    std::vector<HWND> shown = shown_members_of(id);
    shown.erase(std::remove(shown.begin(), shown.end(), h), shown.end());
    members.erase(self);
    const ptrdiff_t at = std::clamp<ptrdiff_t>(to, 0, (ptrdiff_t)shown.size());
    const auto      before =
        at < (ptrdiff_t)shown.size() ? std::find(members.begin(), members.end(), shown[(size_t)at]) : members.end();
    members.insert(before, h);
    // The run rewritten in place: a stack's windows are side by side in g_order.
    std::copy(members.begin(), members.end(), g_order.begin() + (ptrdiff_t)first);
    // A stack of several apps reordered: their saved order follows, as a
    // button dragged on the bar (else new windows went by the old one).
    save_app_order();
    refresh_all();
}

void stack_drop(const std::string& key, const std::string& screen)
{
    const HWND h  = hwnd_of(key);
    const int  id = stack_of(h);
    if (!id)
        return;
    const std::vector<HWND> members = shown_members_of(id);   // its button is the first shown's
    if (members.empty())
        return;
    double                  px = 0, py = 0;
    mac::pointer_at(px, py);
    auto inside = [&](const RECT& rc) { return px >= rc.left && px < rc.right && py >= rc.top && py < rc.bottom; };
    RECT r{};
    // On the stack's own button: its first window from now on -- or, a stack
    // button standing for them all, it stays where it was.
    if (button_rect(key_of(members.front()), screen, r) && inside(r))
    {
        if (!stack_buttons())
            stack_move(key, 0);
        return;
    }
    // Out of the stack. Over the bar: beside the button under the pointer,
    // before or after it by which half; elsewhere: right after the stack.
    g_stackOf.erase(h);
    erase_from_order({ h });
    const std::vector<HWND> rest = members_of(id);
    size_t                  at   = rest.empty() ? g_order.size() : order_index(rest.back()) + 1;
    RECT                    br{};
    const OwnWindow         bar  = bar_window(screen);
    if (bar && own_window_rect(bar, br) && inside(br))
    {
        const bool vertical = ui::Cfg::vertical();
        auto       bit      = g_bars.find(screen);
        if (bit != g_bars.end())
            for (const auto& row : bit->second.rows->rows())
                if (button_rect(row.key, screen, r) &&
                    (vertical ? (py >= r.top && py < r.bottom) : (px >= r.left && px < r.right)))
                {
                    // Level with its own stack's button (its row still names
                    // this window, the stack's first until now, which is out
                    // of the order): after what is left of the stack, as
                    // above -- it went to the end of the row.
                    if (hwnd_of(row.key) == h)
                        break;
                    const std::vector<HWND> under = block_of(hwnd_of(row.key));
                    const bool after = vertical ? py >= (r.top + r.bottom) / 2.0 : px >= (r.left + r.right) / 2.0;
                    at = after ? order_index(under.back()) + 1 : order_index(under.front());
                    break;
                }
    }
    g_order.insert(g_order.begin() + (ptrdiff_t)std::min(at, g_order.size()), h);
    save_app_order();
    refresh_all();
}

// The column is a popup of the app's own (bar_window.mm).
bool pointer_on_own_popup() { return mz::pointer_on_own_popup(); }

void break_stack(const std::string& key)
{
    const int id = stack_of(hwnd_of(key));
    if (!id)
        return;
    // Its windows stay where they are, side by side in the stack's order:
    // spread on the bar where the stack was.
    for (auto it = g_stackOf.begin(); it != g_stackOf.end();)
        it = it->second == id ? g_stackOf.erase(it) : std::next(it);
    refresh_all();
}

void stack_pop(const std::string& key, bool first)
{
    const int id = stack_of(hwnd_of(key));
    if (!id)
        return;
    const std::vector<HWND> members = shown_members_of(id);
    if (members.empty())
        return;
    // Its place in g_order is the run's first or last already: out of the
    // stack, its button comes right before or after the stack's. (A stack
    // left with one window is none: normalize_stacks.) The first or last of
    // those shown -- one away on another Space is not what the menu named;
    // taken out, it is moved to that end of the run.
    const HWND h = first ? members.front() : members.back();
    g_stackOf.erase(h);
    const std::vector<HWND> rest = members_of(id);
    if (!rest.empty())
    {
        erase_from_order({ h });
        const size_t at = first ? order_index(rest.front()) : order_index(rest.back()) + 1;
        g_order.insert(g_order.begin() + (ptrdiff_t)std::min(at, g_order.size()), h);
    }
    refresh_all();
}

void stack_open_all(const std::string& key)
{
    const int id = stack_of(hwnd_of(key));
    if (!id)
        return;
    const std::vector<HWND> members = shown_members_of(id);
    // Each put in front in turn, the last first: the stack's order from the
    // top down, the first in front (the Accessibility thread does them in
    // the order asked).
    for (auto it = members.rbegin(); it != members.rend(); ++it)
        pins::bring_to_front(*it);
}

void stack_hide_all(const std::string& key)
{
    const int id = stack_of(hwnd_of(key));
    if (!id)
        return;
    for (HWND h : members_of(id))
        if (const TrackedWindow* w = WindowTracker::instance().find(h); w && !w->minimized)
            engine::window_minimize(h);
}

void stack_close_all(const std::string& key)
{
    const int id = stack_of(hwnd_of(key));
    if (!id)
        return;
    // Asked, as "Close window" asks each: an app may still ask to save.
    // Those shown: one away on another Space is not on the column the user
    // said yes to.
    for (HWND h : shown_members_of(id))
        ask_close(h);
}

// ---- Force quit

std::string end_task_target(const std::string& key)
{
    const TrackedWindow* w = tracked(key);
    if (!w || w->pid <= 0 || w->pid == getpid())
        return {};
    // Its launch time tells it from a later process given the same ID. Not
    // read (the process gone already): no target -- "<pid>/0" matched any
    // process the time of which could not be read either.
    const uint64_t started = mac::process_started(w->pid);
    if (!started)
        return {};
    return std::to_string(w->pid) + "/" + std::to_string(started);
}

void end_task(const std::string& target)
{
    const size_t slash = target.find('/');
    if (slash == std::string::npos)
        return;
    const int      pid     = atoi(target.c_str());
    const uint64_t started = pid > 0 ? mac::process_started(pid) : 0;
    if (!started || std::to_string(started) != target.substr(slash + 1))
    {
        dil::log_info("maczee", "tasks: force quit: process %d is gone (or another one now)", pid);
        return;
    }
    engine::app_quit(pid, true);
}

void close(const std::string& key) { ask_close(hwnd_of(key)); }

bool is_primary(const std::string& screen) { return screen == primary_screen(); }

void minimize(const std::string& key)
{
    const TrackedWindow* w = tracked(key);
    if (w && !w->minimized)
        engine::window_minimize(w->hwnd);
}

void hide_app(const std::string& key)
{
    if (const TrackedWindow* w = tracked(key); w && w->pid != getpid())
        engine::app_hide(w->pid);
}

void quit_app(const std::string& key)
{
    if (const TrackedWindow* w = tracked(key); w && w->pid != getpid())
        engine::app_quit(w->pid, false);
}

} // namespace tasks
} // namespace mz
