#include "src/pins.h"
#include "src/tr.h"

#include "src/apps.h"
#include "src/bar_window.h"   // bar_monitor
#include "src/tasks.h"
#include "src/window_server.h"

#include "src/engine/win_icons.h"
#include "src/engine/window_tracker.h"
#include "src/mac/system.h"
#include "src/model_sync.h"
#include "src/settings.h"
#include "src/split_args.h"
#include "src/store.h"

#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"

#include <unistd.h>   // getpid

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iterator>   // std::size
#include <map>
#include <memory>
#include <unordered_map>
#include <unordered_set>

namespace mz {
namespace pins {

namespace {

struct Bar
{
    std::string                                screen;
    std::unique_ptr<dil::VecModel<ui::PinRow>> rows;
};

std::string lower_ascii(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return s;
}

// A path as pins compare it: lower case (macOS' disks are case-insensitive
// unless formatted otherwise), no trailing '/' (a folder dropped from Finder
// may carry one).
std::string path_key(const std::string& path)
{
    std::string k = lower_ascii(path);
    while (k.size() > 1 && k.back() == '/')
        k.pop_back();
    return k;
}

} // namespace

// The prefixes in any case: tasks.cpp asks of its keys, paths in lower case.
bool quick_path(const std::string& p)
{
    auto under = [&](const char* dir) {
        const size_t n = strlen(dir);
        return p.size() >= n && lower_ascii(p.substr(0, n)) == dir;
    };
    return !under("/volumes/") && !under("/network/") && !under("/net/");
}

namespace {

bool app_path(const std::string& p)
{
    const std::string k = path_key(p);
    return k.size() > 4 && k.compare(k.size() - 4, 4, ".app") == 0;
}

// Finder's bundle: whose windows a folder opens in.
const char* const kFinder = "/System/Library/CoreServices/Finder.app";

// ---- openAppsOnSameMonitor's second half: macOS opens an app's windows
// where the app says (its own saved frames, state restoration), with no way
// for the one launching it to name a screen. So, for a few seconds after a
// launch, the first new window of what was launched is moved to the bar's
// monitor, as Winzee's LaunchHelper did.
//
// A pin with a window layout (its Options' "Window", store::pin_place) has
// that window put there too: filling the screen, or one half of it. macOS
// has no way to start an app at a place: the window is moved once it shows
// (Accessibility, engine::window_set_frame), as for the monitor. The area is
// the screen's visible frame (under the menu bar); the work-area nudge
// (workarea.cpp) then keeps it off the bar as it does any window. Without a
// layout, nothing of this runs.
//
// "Max" fills the visible frame -- what Option-clicking the green button
// does; macOS has no maximized state to set. The snaps ("snap-right",
// "snap-left": Windows' own snap, which winzee typed Win+Arrow for) are the
// halves here: macOS' tiling has no API. The first window of the pin takes
// the first half, a second one the other (snap_half), as on Windows.
//
// Only the launched app's window counts: any new window for 6 s did on
// Windows, and when the app was slow, or showed none, another app's window
// coming meanwhile was moved in its place (2026-11-28). Told apart by its
// app's bundle (LaunchOwner); a folder's window is Finder's. A document
// names no app here (the one macOS picks): any new window, as before.
//
// Not held there afterwards as winzee held it (2 s against the app moving it
// back): nothing tells maczee a drag by the user from the app's own move
// without an event tap, and fighting the user is worse than an app that
// restores its own frame.
enum class Place { None, Max, Left, Right, Top, Bottom, SnapRight, SnapLeft };

// Whose window a launch brings: an app's bundle path (path_key) and its
// bundle identifier, lower case; both empty: anyone's.
struct LaunchOwner
{
    std::string app;
    std::string bundle;
};

Place parse_place(const std::string& s)
{
    if (s == "max")
        return Place::Max;
    if (s == "left")
        return Place::Left;
    if (s == "right")
        return Place::Right;
    if (s == "top")
        return Place::Top;
    if (s == "bottom")
        return Place::Bottom;
    if (s == "snap-right")
        return Place::SnapRight;
    if (s == "snap-left")
        return Place::SnapLeft;
    return Place::None;
}

using Clock = std::chrono::steady_clock;

struct Placing
{
    bool              active = false;
    Place             place  = Place::None;
    std::string       path;            // the pin launched (a snap looks for its other windows)
    HMONITOR          mon    = nullptr;
    Clock::time_point until;
    std::unordered_set<HWND> before;   // every window there was at the launch, on any Space
    LaunchOwner       owner;           // whose window it waits for
    bool              told   = false;  // another app's window passed over: logged once
};
Placing g_placing;   // frame thread

// MACZEE_NO_MOVE=1: no moving after the launch.
bool moving_off()
{
    static const bool off = [] {
        const char* v = getenv("MACZEE_NO_MOVE");
        return v && v[0] == '1';
    }();
    return off;
}

void stop_placing() { g_placing = Placing{}; }

// Each app bundle's identifier, lower case, read once ("" none): a window's
// app, compared with a pin's.
std::unordered_map<std::string, std::string> g_bundles;   // frame thread

const std::string& bundle_of(const std::string& path)
{
    auto it = g_bundles.find(path);
    if (it != g_bundles.end())
        return it->second;
    std::string id = app_path(path) && quick_path(path) ? lower_ascii(mac::bundle_id(path)) : std::string();
    return g_bundles.emplace(path, std::move(id)).first->second;
}

LaunchOwner owner_of_app(const std::string& app)
{
    return LaunchOwner{ path_key(app), bundle_of(app) };
}

// Whether `w` is a window of what the launch started (LaunchOwner): its app
// by path, or by identifier (the same app run from another copy).
bool of_launch(const engine::TrackedWindow& w, const LaunchOwner& o)
{
    if (o.app.empty() && o.bundle.empty())
        return true;   // nothing to tell it by: anyone's, as before
    const std::string exe = store::narrow(w.exe);
    if (!o.app.empty() && path_key(exe) == o.app)
        return true;
    return !o.bundle.empty() && bundle_of(exe) == o.bundle;
}

// Centred in the monitor's visible frame, at its size (kept within it).
void move_to(const engine::TrackedWindow& w, HMONITOR mon)
{
    if (w.monitor == mon)
        return;
    RECT full{}, vis{};
    if (!engine::monitor_frame(mon, full, vis))
        return;
    const double vw = (double)(vis.right - vis.left), vh = (double)(vis.bottom - vis.top);
    const double ww = std::min(w.w, vw), wh = std::min(w.h, vh);
    engine::window_set_frame(w.hwnd, vis.left + (vw - ww) / 2, vis.top + (vh - wh) / 2, ww, wh);
    dil::log_info("maczee", "pins: moved a launched window to the bar's monitor");
}

// `w` put in its layout on `mon`: its visible frame whole, or that half of
// it. Taken onto the monitor by the same call (a frame is a place on the
// desktop, whichever screen it falls on).
void place_window(const engine::TrackedWindow& w, HMONITOR mon, Place place)
{
    RECT full{}, vis{};
    if (place == Place::None || !engine::monitor_frame(mon, full, vis))
        return;
    RECT       r  = vis;
    const long cx = vis.left + (vis.right - vis.left) / 2;
    const long cy = vis.top + (vis.bottom - vis.top) / 2;
    switch (place)
    {
    case Place::Left:
    case Place::SnapLeft: r.right = cx; break;
    case Place::Right:
    case Place::SnapRight: r.left = cx; break;
    case Place::Top: r.bottom = cy; break;
    case Place::Bottom: r.top = cy; break;
    default: break;
    }
    engine::window_set_frame(w.hwnd, r.left, r.top, r.right - r.left, r.bottom - r.top);
    dil::log_info("maczee", "pins: put a launched window in its layout");
}

// Which half of `vis` a window holds: 1 the right, -1 the left, 0 neither.
// Its edges on the visible frame's top, bottom and that side (the tracker's
// last word on its frame).
int half_held(const engine::TrackedWindow& w, const RECT& vis)
{
    if (w.minimized)
        return 0;
    constexpr double kSlack = 4;
    const double     l = w.x, t = w.y, r = w.x + w.w, b = w.y + w.h;
    if (std::abs(t - vis.top) > kSlack || std::abs(b - vis.bottom) > kSlack)
        return 0;
    if (std::abs(r - vis.right) <= kSlack && l > vis.left + kSlack)
        return 1;
    if (std::abs(l - vis.left) <= kSlack && r < vis.right - kSlack)
        return -1;
    return 0;
}

// `w`, a window of the pin at `path`, put on a half of `mon`: its first (the
// right with `right_first`), or the other when another window of the pin on
// that monitor holds the first and none holds the other. Both held: the
// first again.
void snap_half(const engine::TrackedWindow& w, HMONITOR mon, const std::string& path, bool right_first)
{
    RECT full{}, vis{};
    if (!engine::monitor_frame(mon, full, vis))
        return;
    bool right_taken = false, left_taken = false;
    for (const auto& o : engine::WindowTracker::instance().windows())
    {
        if (o.hwnd == w.hwnd || o.monitor != mon)
            continue;
        const int half = half_held(o, vis);
        if (half != 0 && runs_as(path, o.hwnd))
            (half > 0 ? right_taken : left_taken) = true;
    }
    const bool first_taken = right_first ? right_taken : left_taken;
    const bool other_taken = right_first ? left_taken : right_taken;
    const bool right       = first_taken && !other_taken ? !right_first : right_first;
    if (half_held(w, vis) == (right ? 1 : -1))
        return;   // there already
    place_window(w, mon, right ? Place::Right : Place::Left);
    dil::log_info("maczee", "pins: a launched window on the %s half", right ? "right" : "left");
}

// The tracker's every new list (WindowTracker::on_any): while a launch is
// awaited, its first new window is placed.
void on_windows()
{
    if (!g_placing.active)
        return;
    if (Clock::now() > g_placing.until)
    {
        stop_placing();
        return;
    }
    const int me = (int)::getpid();
    for (const auto& w : engine::WindowTracker::instance().windows())
    {
        if (w.pid == me || w.minimized || g_placing.before.count(w.hwnd))
            continue;
        // Another app's window, come while this launch's was awaited: left
        // where it is (it was taken for the launch's).
        if (!of_launch(w, g_placing.owner))
        {
            if (!g_placing.told)
            {
                g_placing.told = true;
                dil::log_info("maczee", "pins: a window of %s came during the launch of %s: not the launch's, left alone",
                              store::narrow(w.exe).c_str(), g_placing.path.c_str());
            }
            continue;
        }
        const engine::TrackedWindow found = w;   // the list may be replaced by what follows
        const HMONITOR              mon   = g_placing.mon;
        const Place                 place = g_placing.place;
        const std::string           path  = g_placing.path;
        stop_placing();
        // A layout is kept on the bar's monitor (`mon`), else on the one the
        // window opened on.
        const HMONITOR on = mon ? mon : found.monitor;
        if (place == Place::SnapRight || place == Place::SnapLeft)
            snap_half(found, on, path, place == Place::SnapRight);
        else if (place != Place::None)
            place_window(found, on, place);
        else if (mon)
            move_to(found, mon);
        // In front, as a click on the bar promised: an app already running
        // that opens a new window (a document's) may leave it behind.
        if (!found.active)
            bring_to_front(found.hwnd);
        return;
    }
}

void start_placing(HMONITOR mon, const LaunchOwner& owner, Place place = Place::None, const std::string& path = {})
{
    stop_placing();
    if (moving_off() || (!mon && place == Place::None))
        return;   // nothing to move: the app opens as it would
    g_placing.active = true;
    g_placing.place  = place;
    g_placing.path   = path;
    g_placing.owner  = owner;
    g_placing.mon    = mon;
    g_placing.until  = Clock::now() + std::chrono::milliseconds(6000);
    // Every window the window server knows, not the tracker's list alone:
    // that names the Space in front's only, and a launch of a running app
    // can switch to a Space with its windows -- one of those was taken for
    // the launch's and moved or snapped (2026-12-04 review).
    for (const auto& w : engine::WindowTracker::instance().windows())
        g_placing.before.insert(w.hwnd);
    for (HWND h : window_server::all_windows())
        g_placing.before.insert(h);
    dil::after(6500, [] {
        if (g_placing.active && Clock::now() > g_placing.until)
        {
            dil::log_info("maczee", "pins: no window came from the launch in 6 s");
            stop_placing();
        }
    });
}

} // namespace

// `hwnd` restored if minimized (its app unhidden), raised and its app made
// the active one, on the Accessibility thread: macOS has no foreground lock
// to get past, as Windows had (winzee pressed a key of its own first).
void bring_to_front(HWND hwnd) { engine::window_activate(hwnd); }

namespace {

std::map<std::string, Bar> g_bars;

// Winzee's PinnedFolder.h markers.
constexpr char kSep    = '\x01';
constexpr char kMarker = 'F';
constexpr char kCover  = '\x02';
// A cover that is not one of the group's apps but an icon of its own, picked
// in macOS' Open panel (ask_group_icon): "<file>|" -- the file whose icon
// Finder shows (an app, an image, a folder), then a '|'. Winzee's covers were
// "<icon file>|<index>"; on macOS a file has one icon, so no index, and the
// mark is at the end: a path may hold a '|', but none ends with one, so an
// app's path is never taken for such a cover.
constexpr char kIconAt = '|';

bool own_icon_cover(const std::string& cover) { return !cover.empty() && cover.back() == kIconAt; }
// A group's own options (its menu's "Options...", ask_group_options), after
// its name and before its cover: "i" its popup shows the apps' icons only, in
// a grid; "c<n>" that grid's columns. Maczee's own (Winzee has neither): a
// token without it is a group with the default options.
constexpr char kOpts = '\x03';
constexpr int  kDefaultGroupColumns = 4;
constexpr int  kMaxGroupColumns     = 12;

// A group's token taken apart and put back together (Winzee's PinnedFolder:
// \x01F<name>[\x03<options>][\x02<cover>]\x01<child>\x01<child>...).
struct GroupToken
{
    std::string              name;
    std::string              cover;
    std::vector<std::string> children;
    bool                     icons_only = false;
    int                      columns    = kDefaultGroupColumns;
};

GroupToken parse_group(const std::string& token)
{
    GroupToken  g;
    size_t      end  = token.find(kSep, 2);
    std::string head = token.substr(2, end == std::string::npos ? std::string::npos : end - 2);
    size_t      cov  = head.find(kCover);
    g.cover          = cov == std::string::npos ? std::string() : head.substr(cov + 1);
    head             = cov == std::string::npos ? head : head.substr(0, cov);
    size_t opt       = head.find(kOpts);
    g.name           = opt == std::string::npos ? head : head.substr(0, opt);
    if (opt != std::string::npos)
    {
        const std::string o = head.substr(opt + 1);
        g.icons_only        = o.find('i') != std::string::npos;
        const size_t c      = o.find('c');
        if (c != std::string::npos)
        {
            const int n = std::atoi(o.c_str() + c + 1);
            if (n >= 1 && n <= kMaxGroupColumns)
                g.columns = n;
        }
    }
    while (end != std::string::npos)
    {
        size_t      next  = token.find(kSep, end + 1);
        std::string child = token.substr(end + 1, next == std::string::npos ? std::string::npos : next - end - 1);
        if (!child.empty())
            g.children.push_back(child);
        end = next;
    }
    return g;
}

std::string build_group(const GroupToken& g)
{
    std::string t;
    t += kSep;
    t += kMarker;
    t += g.name;
    // Written only when not the defaults: a plain group's token stays Winzee's.
    if (g.icons_only || g.columns != kDefaultGroupColumns)
    {
        t += kOpts;
        if (g.icons_only)
            t += 'i';
        t += 'c';
        t += std::to_string(g.columns);
    }
    if (!g.cover.empty())
    {
        t += kCover;
        t += g.cover;
    }
    for (const auto& c : g.children)
    {
        t += kSep;
        t += c;
    }
    return t;
}

// ---- What a menu (or a drag) named, found again
//
// The bar's menus say which pin they are for by its place in the saved list
// -- the place it had when the menu opened. While a menu is up the list may
// change (another bar sharing it, a pin stepping aside does not, but an edit
// on another monitor's bar does), and the place alone then unpinned, moved
// or ungrouped whatever had come there (2026-11-29 review). So each also says
// what it saw there (the pin's token; a group's app by its path): the place
// counts while it still holds that, else wherever that is now; gone, or
// changed meanwhile, nothing is done. An empty token: the place as it is.

int locate(const std::vector<std::string>& list, int index, const std::string& token)
{
    const bool in = index >= 0 && (size_t)index < list.size();
    if (token.empty())
        return in ? index : -1;
    if (in && list[(size_t)index] == token)
        return index;
    const auto it = std::find(list.begin(), list.end(), token);
    return it == list.end() ? -1 : (int)(it - list.begin());
}

// The group `token` named at `index` -- found as locate() finds a pin, and a
// group -- and its app `path` named at `child`.
int locate_group(const std::vector<std::string>& list, int index, const std::string& token)
{
    const int at = locate(list, index, token);
    return at >= 0 && list[(size_t)at].size() >= 2 && list[(size_t)at][0] == kSep && list[(size_t)at][1] == kMarker
               ? at
               : -1;
}

int locate_child(const GroupToken& g, int child, const std::string& path)
{
    return locate(g.children, child, path);
}

// The list a bar's pins are kept under, or "" when every monitor shares one.
std::string list_key(const std::string& screen)
{
    if (!ui::Cfg::pinnedAppsPerMonitor())
        return {};
    return monitor_list(store::BarPins, screen);
}

} // namespace

std::string monitor_list(store::PinList list, const std::string& screen)
{
    std::string id = store::narrow(engine::monitor_id(store::widen(screen)));
    // The screen's own id could not be read. A screen that never had one
    // this run (one with no EDID: AirPlay, Sidecar, a virtual display) keeps
    // its list under its Screen.name, as always. One that had: macOS could
    // not say for the moment (the screens changing) -- the id it last had,
    // not the Screen.name list, which that screen never reads again: a pin
    // made then was lost to it (2026-12-01 review). Read again as the
    // displays change (displays_changed).
    static std::map<std::string, std::string> last_id;   // frame thread
    static std::unordered_set<std::string>    told;
    if (id.empty())
    {
        auto known = last_id.find(screen);
        if (known == last_id.end())
            return screen;
        if (told.insert(screen).second)   // once, not at every refresh meanwhile
            dil::log_info("maczee", "pins: the screen %s could not be named: its list still %s", screen.c_str(),
                          known->second.c_str());
        return known->second;
    }
    // `told` not forgotten as the screen is named again: the screen goes
    // unnamed for a moment after most wakes, and it was said again after
    // each one (winzee 2026-12-05 review). Once a run.
    // The kept list, not a copy (this runs for every bar at every pins
    // refresh): everything asked of it is asked before the first write
    // below, which lets it go.
    const auto& mons = store::pin_monitors(list);
    auto        has  = [&mons](const std::string& m) { return std::find(mons.begin(), mons.end(), m) != mons.end(); };
    // One of two screens alike (one serial number) is named by its UUID
    // only while the other is there too (engine::monitor_id); alone, by the
    // id they shared -- whose list went once each took its own (below), and
    // it showed none. Its own list, once it has one, stays its list.
    {
        const std::string own = store::narrow(engine::monitor_uuid_id(store::widen(screen)));
        if (!own.empty() && own != id && has(own))
            id = own;
    }
    last_id[screen] = id;
    const std::string old       = store::narrow(engine::monitor_legacy_id(store::widen(screen)));
    const bool        by_name   = has(screen) && !has(id);
    const bool        by_legacy = !old.empty() && old != id && has(old);
    if (!by_name && !by_legacy)
        return id;
    // `mons` is not read past here: the writes below let it go.
    // A list still under the Screen.name (one made while the id could not
    // be read): moved to the screen's own id, once.
    if (by_name)
    {
        // The old list goes only once the new one is there, read back:
        // refused (maczee.db busy for a moment) with the clear getting
        // through, the screen's pins were gone. Kept under the old name until
        // then, and moved at a later ask (winzee 2026-12-11 review, g).
        const std::vector<std::string> moved = store::pins(list, screen);
        if (moved.empty())
            return screen;   // its read failed (store.cpp): asked again later
        store::set_pins(list, id, moved);
        if (store::pins(list, id) != moved)
        {
            // Only part of it written: taken back. Left there, the screen
            // had a list of its own by the next ask, the short one, and the
            // whole one was never read again.
            store::set_pins(list, id, {});
            return screen;
        }
        store::set_pins(list, screen, {});
        dil::log_info("maczee", "pins: list %d of %s now kept under %s", (int)list, screen.c_str(), id.c_str());
    }
    // A list under the id screens alike once shared (vendor-model-serial,
    // engine::monitor_legacy_id): each screen there now that had that id
    // takes a copy under its own -- what each showed stays what it shows --
    // and the shared one goes, once.
    if (by_legacy)
    {
        const std::vector<std::string> shared = store::pins(list, old);
        if (shared.empty())
            return id;   // its read failed (store.cpp): moved at a later ask
        // The shared list goes only once every copy is there, read back (as
        // by_name above): a copy refused, the shared one stays for a later
        // ask, and a screen whose copy did go in keeps it (it has its own
        // list then, and is not written over again).
        bool all_in = true;
        for (HMONITOR m : engine::monitors())
        {
            const std::wstring name = engine::monitor_name(m);
            if (store::narrow(engine::monitor_legacy_id(name)) != old)
                continue;
            // Only a screen with no list of its own now -- asked as the lists
            // are now: one just moved there from its Screen.name (above) was
            // written over with the shared one.
            const std::string own = store::narrow(engine::monitor_id(name));
            const auto&       now = store::pin_monitors(list);
            if (!own.empty() && own != old && std::find(now.begin(), now.end(), own) == now.end())
            {
                store::set_pins(list, own, shared);
                if (store::pins(list, own) != shared)
                {
                    store::set_pins(list, own, {});
                    all_in = false;
                }
            }
        }
        if (!all_in)
        {
            // This screen's own copy among those refused: it shows the shared
            // list meanwhile, not none.
            const auto& now = store::pin_monitors(list);
            return std::find(now.begin(), now.end(), id) != now.end() ? id : old;
        }
        store::set_pins(list, old, {});
        dil::log_info("maczee", "pins: list %d kept under %s (shared by screens alike) now each screen's own", (int)list,
                      old.c_str());
    }
    return id;
}

namespace {

std::string stem(const std::string& path)
{
    std::string name = path;
    // A path written as a folder's ("/Volumes/x/my.project/"): its whole last
    // part -- "my.project" was "my", as if the rest were a file's extension
    // (winzee 2026-12-12). (Not asked of the disk: this is the name for a
    // path that may not answer at once, quick_path.)
    const bool folder = name.size() > 1 && name.back() == '/';
    while (name.size() > 1 && name.back() == '/')
        name.pop_back();
    size_t slash = name.find_last_of('/');
    name         = slash == std::string::npos ? name : name.substr(slash + 1);
    size_t dot   = name.find_last_of('.');
    if (!folder && dot != std::string::npos && dot > 0)
        name.resize(dot);
    return name;
}

// Finder's names of pins the apps menu does not list (documents, folders,
// apps outside its folders), read once: each refresh makes every row again.
std::unordered_map<std::string, std::string> g_names;   // frame thread

// The name Maczee gives a pinned app, the user's own aside (name_of): as the
// apps menu lists it, else as Finder shows it
// (mac::display_name: no ".app", the localized name), else the file's name.
std::string default_name_of(const std::string& path)
{
    const std::string listed = apps::app_name(path);
    if (!listed.empty())
        return listed;
    auto it = g_names.find(path);
    if (it != g_names.end())
        return it->second;
    std::string shown = quick_path(path) ? mac::display_name(path) : std::string();
    if (shown.empty())
        shown = stem(path);
    return g_names.emplace(path, std::move(shown)).first->second;
}

// A pinned app's name, shown in a group's popup, its Options window's title
// and its tooltip: the user's own (its Options' "Name"), else the default.
std::string name_of(const std::string& path)
{
    const std::string own = store::pin_name(path);
    return own.empty() ? default_name_of(path) : own;
}

// The file a cover names: an app's path, or an icon of its own ("<file>|").
std::string cover_file(const std::string& cover)
{
    return own_icon_cover(cover) ? cover.substr(0, cover.size() - 1) : cover;
}

ui::PinRow row_of(const std::string& token)
{
    ui::PinRow r;
    r.token = token;
    if (token.size() >= 2 && token[0] == kSep && token[1] == kMarker)
    {
        const GroupToken g = parse_group(token);
        r.group            = true;
        r.name             = g.name;
        r.iconsOnly        = g.icons_only;
        r.columns          = g.columns;
        for (const auto& child : g.children)
        {
            r.childPaths.push_back(child);
            r.childNames.push_back(name_of(child));
            r.childIcons.push_back(engine::file_icon_source(child));
        }
        r.icon = g.cover.empty() ? std::string() : engine::file_icon_source(cover_file(g.cover));
        return r;
    }
    r.path = token;
    r.name = name_of(token);
    r.icon = engine::file_icon_source(token);
    return r;
}

bool is_group_token(const std::string& t) { return t.size() >= 2 && t[0] == kSep && t[1] == kMarker; }

// ---- What a pin stands for, to know its app's windows
//
// A pin is an app's bundle, or any other file or folder. A window is its
// app's: the tracker names it by the app's bundle path (TrackedWindow::exe).
// Compared by that path alone, the same app run from another place never
// matched -- Safari runs from a system cryptex, not /Applications/Safari.app
// -- so by its bundle identifier too: "Pin to taskbar" was offered again, the
// pin never stepped aside and Win+digit started a second copy, as winzee saw
// with shortcuts (2026-11-25 review).
struct Identity
{
    std::string path;     // path_key of the pinned path
    std::string bundle;   // an app's bundle identifier, lower case ("" none, or not read)
};
std::unordered_map<std::string, Identity> g_identities;   // frame thread

const Identity& identity_of(const std::string& path)
{
    auto it = g_identities.find(path);
    if (it != g_identities.end())
        return it->second;
    // A folder or a document has no bundle identifier and never names a
    // window's app (an app's bundle is no folder a user pins as one).
    Identity id{ path_key(path), bundle_of(path) };
    return g_identities.emplace(path, std::move(id)).first->second;
}

void refresh_all();   // below

// The identities and names read again (icons rebuilt, pins healed, apps
// scanned): an app reinstalled elsewhere, or under another identifier.
void forget_identities()
{
    g_identities.clear();
    g_bundles.clear();
    g_names.clear();
}

// The running apps as last seen (windows_changed): what decides whether the
// rows need making again.
std::vector<std::string> g_running;

// Each bar shows only its own monitor's windows (tasks.cpp's refresh_bar:
// showCurrentMonitorAppsOnly, with a bar on every monitor).
bool per_monitor_buttons()
{
    return ui::Cfg::showCurrentMonitorAppsOnly() && ui::Cfg::taskbarMonitorMode() == ui::MonitorMode::EveryMonitor;
}

// The apps with a window on a bar, as runs_as tells a pin's: their bundles'
// paths (path_key) and identifiers. Made once a refresh: each pin was
// compared with each window before (runs_as, a narrowing and a lower-case
// copy each), O(pins x windows) on every change of the running apps.
struct Running
{
    std::unordered_set<std::string> paths;
    std::unordered_set<std::string> bundles;
};

// By the bar (Screen.name) that shows their windows; with every bar showing
// every window, all under "". Empty with pinnedAppsAsButtonsWhenOpen on (no
// pin steps aside).
using RunningApps = std::unordered_map<std::string, Running>;

RunningApps running_apps()
{
    RunningApps out;
    if (ui::Cfg::pinnedAppsAsButtonsWhenOpen())
        return out;
    const bool                      mons = per_monitor_buttons();
    std::map<HMONITOR, std::string> names;   // monitor_name once per monitor, not per window
    for (const auto& w : engine::WindowTracker::instance().windows())
    {
        if (w.exe.empty())
            continue;
        std::string screen;
        if (mons)
        {
            auto it = names.find(w.monitor);
            if (it == names.end())
                it = names.emplace(w.monitor, store::narrow(engine::monitor_name(w.monitor))).first;
            screen = it->second;
        }
        Running&          r   = out[screen];
        const std::string exe = store::narrow(w.exe);
        r.paths.insert(path_key(exe));
        if (const std::string& b = bundle_of(exe); !b.empty())
            r.bundles.insert(b);
    }
    return out;
}

// What keeps a bar's pin row the same row from one refresh to the next
// (sync_rows_as): its token, and which of the list's pins of that token it
// is (a list may hold one twice).
std::vector<std::string> pin_ids(const std::vector<ui::PinRow>& rows)
{
    std::vector<std::string>             out;
    std::unordered_map<std::string, int> seen;
    out.reserve(rows.size());
    for (const auto& r : rows)
        out.push_back(r.token + '\x04' + std::to_string(seen[r.token]++));
    return out;
}

void refresh_bar(Bar& bar, const RunningApps& apps)
{
    // Winzee's pinnedAppsAsButtonsWhenOpen off: an app's pin steps aside
    // while it has a window on this bar (its task button stands for it).
    const auto     found   = apps.find(per_monitor_buttons() ? bar.screen : std::string());
    const Running* running = found == apps.end() ? nullptr : &found->second;
    std::vector<ui::PinRow> want;
    int                     at = 0;
    for (const auto& t : store::pins(store::BarPins, list_key(bar.screen)))
    {
        const int here = at++;
        // What it is read now (identity_of: its bundle identifier): known
        // by the time a click asks what it runs as.
        if (!is_group_token(t))
        {
            const Identity& id = identity_of(t);
            if (running && (running->paths.count(id.path) || (!id.bundle.empty() && running->bundles.count(id.bundle))))
                continue;
        }
        ui::PinRow r = row_of(t);
        r.at         = here;
        want.push_back(std::move(r));
    }
    // Row by row, not the whole list assigned: a pin keeps its hover (and
    // its delegate) as another steps aside or comes back.
    if (want != bar.rows->rows())
        sync_rows_as(*bar.rows, want, pin_ids(bar.rows->rows()), pin_ids(want));
}

void refresh_bar(Bar& bar) { refresh_bar(bar, running_apps()); }

void refresh_all()
{
    const RunningApps apps = running_apps();
    for (auto& [name, bar] : g_bars)
        refresh_bar(bar, apps);
}

// A name as a group may carry: no marker characters, trimmed, at most 64
// bytes of UTF-8 -- cut before a character, not inside one: cut at byte 64
// alone, a long name in another script (Portuguese, CJK, an emoji) could end
// in half a character, shown as a replacement mark (2026-12-02 review).
std::string clean_name(std::string s)
{
    s.erase(std::remove_if(s.begin(), s.end(),
                           [](char c) { return c == kSep || c == kCover || c == kOpts || c == '\r' || c == '\n'; }),
            s.end());
    auto trim = [](std::string& t) {
        const size_t a = t.find_first_not_of(" \t");
        const size_t b = t.find_last_not_of(" \t");
        t = a == std::string::npos ? std::string() : t.substr(a, b - a + 1);
    };
    trim(s);
    if (s.size() > 64)
    {
        size_t n = 64;
        while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80)   // s[n] a continuation byte: inside a character
            --n;
        s.resize(n);
        trim(s);   // the cut may leave a space at the end
    }
    return s;
}

// The dialogs' asks (api_pins.dil): each has a ticket of its own, and an
// answer is taken only with the ticket of the ask open now.
int g_tickets = 0;
int next_ticket() { return ++g_tickets; }

// What the name window was opened for.
struct NameAsk
{
    enum Kind { None, NewGroup, RenameGroup } kind = None;
    std::string screen;
    int         index = -1;   // the group, for RenameGroup
    std::string token;        // ...and what it was then: found again by it, as the list may change meanwhile
    int         ticket = 0;
};
NameAsk g_ask;

// A pinned app's options (its Options window: "Name", "Parameters", ...)
// are kept by the pin's path, and stayed when the pin went: an app pinned
// again months later came back under the name and with the layout its old pin
// had, with nothing to say why. Dropped here, after a list was written, for
// every path pinned nowhere any more -- on no bar's list (the shared one,
// each monitor's), in no group, and not in an apps menu's pins (which show
// the same name). Nothing is dropped when a list could not be read: an empty
// answer then is not "pinned nowhere".
void drop_orphan_options()
{
    const auto open_in = store::pin_open_ins();
    const auto place   = store::pin_places();
    const auto name    = store::pin_names();
    const auto params  = store::all_pin_params();
    if (open_in.empty() && place.empty() && name.empty() && params.empty())
        return;
    const unsigned                  failures = store::read_failures();
    std::unordered_set<std::string> pinned;
    for (const store::PinList which : { store::BarPins, store::MenuPins })
    {
        std::vector<std::string> monitors = store::pin_monitors(which);
        monitors.push_back("");   // the shared list (pin_monitors leaves it out)
        for (const auto& m : monitors)
            for (const auto& t : store::pins(which, m))
            {
                if (!is_group_token(t))
                {
                    pinned.insert(t);
                    continue;
                }
                for (const auto& child : parse_group(t).children)
                    pinned.insert(child);
            }
    }
    if (store::read_failures() != failures)
        return;
    int dropped = 0;
    for (const auto& [path, v] : open_in)
        if (!pinned.count(path))
            store::set_pin_open_in(path, {}), ++dropped;
    for (const auto& [path, v] : place)
        if (!pinned.count(path))
            store::set_pin_place(path, {}), ++dropped;
    for (const auto& [path, v] : name)
        if (!pinned.count(path))
            store::set_pin_name(path, {}), ++dropped;
    for (const auto& [path, v] : params)
        if (!pinned.count(path))
            store::set_pin_params(path, {}), ++dropped;
    if (dropped)
        dil::log_info("maczee", "pins: %d option(s) of apps no longer pinned dropped", dropped);
}

void write(const std::string& screen, const std::vector<std::string>& list)
{
    store::set_pins(store::BarPins, list_key(screen), list);
    drop_orphan_options();
    // Bars sharing the list (all of them, without per-monitor pins) follow.
    refresh_all();
}

} // namespace

void start()
{
    settings::on_change([](const std::string& key) {
        if (key.empty() || key == "pinnedAppsPerMonitor" || key == "pinnedAppsAsButtonsWhenOpen" ||
            key == "showCurrentMonitorAppsOnly" || key == "taskbarMonitorMode")
            refresh_all();
    });
    // A launch's window looked for in every new list, a window that only
    // moved included (the tracker's changed_ leaves those out; on_any not).
    engine::WindowTracker::instance().on_any(&on_windows);
}

dil::Model<ui::PinRow>* rows_for(const std::string& screen)
{
    auto it = g_bars.find(screen);
    if (it == g_bars.end())
    {
        Bar bar;
        bar.screen = screen;
        bar.rows   = std::make_unique<dil::VecModel<ui::PinRow>>();
        it         = g_bars.emplace(screen, std::move(bar)).first;
        refresh_bar(it->second);
    }
    return it->second.rows.get();
}

void names_changed()
{
    // An app the scan found anew may be another copy (or version) of a
    // pinned one: its name, path and identifier read again.
    forget_identities();
    refresh_all();
}

void displays_changed()
{
    // monitor_id's answers were forgotten by the tracker first, so each
    // bar's list_key is the screen it is on now.
    refresh_all();
}

// A pin's click starts the app or -- running -- brings it forward, as the
// Dock's icon does; with Shift held (shiftClickNewInstance, as a task
// button's), another window of it (launch's new_instance). Every click made
// a new one before, as Windows' taskbar does (2026-12-03) -- but that is the
// app's own Cmd+N: "New Message" in Mail, a new playlist in Music, and a
// second copy of an app whose Cmd+N is off, each time an app running with no
// window on this Space was clicked (2026-12-27 review).
void launch_pin(const std::string& path, const std::string& screen)
{
    const bool another = ui::Cfg::shiftClickNewInstance() && mac::shift_held();
    launch(path, screen, store::pin_open_in(path), store::pin_place(path), another, store::pin_params(path));
}

void launch(const std::string& path, const std::string& screen, const std::string& open_in,
            const std::string& place_name, bool new_instance, const std::string& params)
{
    if (path.empty())
        return;
    // "Open in" is not used: LaunchServices opens an app as a process of
    // its own, started by launchd in "/", with no working folder the one who
    // asks can name (a Mac app never reads one anyway). Kept as saved, so a
    // backup carries it.
    (void)open_in;
    // Read by the app as it starts: one already running is brought forward
    // without them.
    const std::vector<std::string> args = split_args(params);
    // The bar's monitor: the launch's first new window is moved there once
    // it shows (start_placing), as macOS lets no launch name a screen.
    HMONITOR on = nullptr;
    if (!screen.empty() && ui::Cfg::openAppsOnSameMonitor())
        on = bar_monitor(screen);   // the floating bar: the screen it is on now
    // Only a window of what it opens (LaunchOwner): an app's own; a folder's
    // is Finder's; a document's, the app macOS picks -- anyone's. Asked of
    // the disk only where that is quick (quick_path): a folder on a share is
    // told apart by nothing here, and its window is anyone's.
    LaunchOwner owner;
    if (app_path(path))
        owner = owner_of_app(path);
    else if (quick_path(path) && mac::is_folder(path))
        owner = owner_of_app(kFinder);
    start_placing(on, owner, parse_place(place_name), path);
    // A new instance of a running app: another window of it, as its own
    // File > New Window makes one (engine::app_new_window); a second copy of
    // the app (open -n) only when it has no such command.
    // Its bundle read only where that is quick (quick_path).
    if (new_instance && app_path(path) && quick_path(path))
        if (const int pid = engine::app_pid(store::widen(path)))
        {
            engine::app_new_window(pid, [path, args] {
                if (!mac::open_path(path, {}, true, args))
                    dil::log_warning("maczee", "pins: opening %s again failed", path.c_str());
            });
            store::note_launch(path);
            return;
        }
    // LaunchServices does the work off the frame thread (mac::open_path).
    if (!mac::open_path(path, {}, false, args))
    {
        dil::log_warning("maczee", "pins: opening %s failed", path.c_str());
        stop_placing();   // nothing comes: not left to move another window
        return;
    }
    // The launch counted (the apps menu's most used).
    store::note_launch(path);
}

void launch_folder(const std::string& path, const std::string& screen)
{
    if (path.empty())
        return;
    HMONITOR on = nullptr;
    if (!screen.empty() && ui::Cfg::openAppsOnSameMonitor())
        on = bar_monitor(screen);   // the floating bar: the screen it is on now
    // As a pinned folder opens (launch): a Finder window, on the bar's
    // monitor, put in front as it comes. A folder Finder already shows is
    // brought forward instead, as Finder does on a double click.
    start_placing(on, owner_of_app(kFinder));
    if (!mac::open_path(path))
    {
        dil::log_warning("maczee", "pins: opening the folder %s failed", path.c_str());
        stop_placing();
    }
}

// ---- Files dropped on a pinned app: opened with it (the Dock's way)

namespace {

std::vector<std::string> split_lines(const std::string& s)
{
    std::vector<std::string> out;
    size_t                   at = 0;
    while (at < s.size())
    {
        size_t end = s.find('\n', at);
        if (end == std::string::npos)
            end = s.size();
        std::string line = s.substr(at, end - at);
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (!line.empty())
            out.push_back(std::move(line));
        at = end + 1;
    }
    return out;
}

} // namespace

bool open_with(const std::string& path, const std::string& files_utf8, const std::string& screen)
{
    std::vector<std::string> files = split_lines(files_utf8);
    if (path.empty() || is_group_token(path) || files.empty())
        return false;
    // Only an app takes files, as on the Dock: a folder or a document pin
    // takes none -- the bar pins them where they were let go instead (false).
    // An executable that is no bundle (a script, a Unix program) takes none
    // either: LaunchServices opens documents with an app only.
    if (!app_path(path))
        return false;
    // An app dropped onto its own pin is not handed to itself (it would
    // open with its own bundle as a document).
    const Identity& id = identity_of(path);
    files.erase(std::remove_if(files.begin(), files.end(),
                               [&](const std::string& f) {
                                   return path_key(f) == id.path ||
                                          (!id.bundle.empty() && bundle_of(f) == id.bundle);
                               }),
                files.end());
    if (files.empty())
        return true;   // taken: nothing left to open
    HMONITOR on = nullptr;
    if (!screen.empty() && ui::Cfg::openAppsOnSameMonitor())
        on = bar_monitor(screen);   // the floating bar: the screen it is on now
    start_placing(on, owner_of_app(path), parse_place(store::pin_place(path)), path);
    const bool ok = mac::open_path(path, files, false, split_args(store::pin_params(path)));
    dil::log_info("maczee", "pins: %zu file(s) dropped on %s: %s", files.size(), path.c_str(),
                  ok ? "opened" : "not opened");
    if (ok)
        store::note_launch(path);
    else
        stop_placing();
    return true;
}

bool runs_as(const std::string& path, HWND hwnd)
{
    const engine::TrackedWindow* w = engine::WindowTracker::instance().find(hwnd);
    if (!w || w->exe.empty() || path.empty() || is_group_token(path))
        return false;
    const Identity&   id  = identity_of(path);
    const std::string exe = store::narrow(w->exe);
    if (path_key(exe) == id.path)
        return true;
    // The same app elsewhere: its identifier, read once per app.
    return !id.bundle.empty() && bundle_of(exe) == id.bundle;
}

void windows_changed()
{
    // No pin steps aside (pinnedAppsAsButtonsWhenOpen on): nothing follows
    // the running apps, and they are not gathered for nothing. Forgotten, so
    // the first change after the setting goes off is told (its own change
    // refreshes every bar besides).
    if (ui::Cfg::pinnedAppsAsButtonsWhenOpen())
    {
        g_running.clear();
        return;
    }
    // The running apps: each window's app -- and, with per-monitor buttons,
    // its monitor (a window moved to another monitor moves which bar's pin
    // steps aside).
    const bool                      mons = per_monitor_buttons();
    std::map<HMONITOR, std::string> names;   // monitor_name once per monitor, not per window
    std::vector<std::string>        now;
    for (const auto& w : engine::WindowTracker::instance().windows())
    {
        std::string app = store::narrow(w.exe);
        if (mons)
        {
            auto it = names.find(w.monitor);
            if (it == names.end())
                it = names.emplace(w.monitor, store::narrow(engine::monitor_name(w.monitor))).first;
            app += "|" + it->second;
        }
        now.push_back(std::move(app));
    }
    std::sort(now.begin(), now.end());
    now.erase(std::unique(now.begin(), now.end()), now.end());
    if (now == g_running)
        return;
    g_running = std::move(now);
    refresh_all();
}

std::string pinned_as(const std::string& screen, const std::string& task_key)
{
    const HWND hwnd = tasks::window_of(task_key);
    for (const auto& t : store::pins(store::BarPins, list_key(screen)))
    {
        // An app in a pinned group is pinned too: "Pin to taskbar" pinned a
        // second copy of it (2026-11-27 review).
        if (is_group_token(t))
        {
            for (const auto& c : parse_group(t).children)
                if (runs_as(c, hwnd))
                    return c;
        }
        else if (runs_as(t, hwnd))
            return t;
    }
    return {};
}

bool is_pinned(const std::string& screen, const std::string& task_key)
{
    return !pinned_as(screen, task_key).empty();
}

// ---- What pinning a window saves (the bar's "Pin to taskbar", the apps
// menu's "Pin to apps menu"): its app's bundle. macOS has none of what
// Windows' taskbar read first -- PreventPinning, relaunch commands, a
// Start Menu shortcut to prefer -- and an app's windows are its own (no
// helper process drawing them).

namespace {

const engine::TrackedWindow* tracked(const std::string& task_key)
{
    const engine::TrackedWindow* w = engine::WindowTracker::instance().find(tasks::window_of(task_key));
    return w && !w->exe.empty() ? w : nullptr;
}

// The app's installed bundle: an app opened from a download runs from
// Gatekeeper's translocated copy (a random read-only mount that is gone
// once it quits), which a pin must not keep -- the installed copy by its
// identifier, else the path as it is.
std::string app_target(const engine::TrackedWindow& w)
{
    const std::string exe = store::narrow(w.exe);
    if (exe.find("/AppTranslocation/") == std::string::npos)
        return exe;
    const std::string id  = mac::bundle_id(exe);
    std::string       app = id.empty() ? std::string() : mac::app_for_bundle_id(id);
    if (!app.empty() && app.find("/AppTranslocation/") == std::string::npos)
        return app;
    dil::log_info("maczee", "pins: %s runs translocated, its installed copy not found", exe.c_str());
    return exe;
}

} // namespace

bool can_pin_window(const std::string& task_key) { return tracked(task_key) != nullptr; }

std::string pin_target(const std::string& task_key)
{
    const engine::TrackedWindow* w = tracked(task_key);
    return w ? app_target(*w) : std::string();
}

std::string launch_target(const std::string& task_key)
{
    // As pin_target: another instance is the same bundle opened again (with
    // launch()'s new_instance).
    return pin_target(task_key);
}

void pin_window(const std::string& screen, const std::string& task_key)
{
    if (is_pinned(screen, task_key))
    {
        dil::log_info("maczee", "pins: window %s is pinned on %s already", task_key.c_str(), screen.c_str());
        return;
    }
    const std::string path = pin_target(task_key);
    if (path.empty())
    {
        dil::log_info("maczee", "pins: window %s has nothing to pin", task_key.c_str());
        return;
    }
    dil::log_info("maczee", "pins: %s pinned on %s", path.c_str(), screen.c_str());
    auto list = store::pins(store::BarPins, list_key(screen));
    list.push_back(path);
    write(screen, list);
}

namespace {

// Whether two pinned paths start the same app: the same path, or the same
// bundle identifier (one app at two places).
bool same_app(const std::string& a, const std::string& b)
{
    if (is_group_token(a) || is_group_token(b))
        return a == b;
    const Identity& x = identity_of(a);
    const Identity& y = identity_of(b);
    if (x.path == y.path)
        return true;
    return !x.bundle.empty() && x.bundle == y.bundle;
}

} // namespace

bool path_pinned(const std::string& screen, const std::string& path)
{
    if (path.empty())
        return false;
    for (const auto& t : store::pins(store::BarPins, list_key(screen)))
    {
        if (is_group_token(t))   // an app in a group is pinned too (is_pinned)
        {
            for (const auto& c : parse_group(t).children)
                if (same_app(c, path))
                    return true;
        }
        else if (same_app(t, path))
            return true;
    }
    return false;
}

void pin_path(const std::string& screen, const std::string& path) { pin_path_at(screen, path, -1); }

bool pin_path_at(const std::string& screen, const std::string& path, int at)
{
    if (path.empty() || path_pinned(screen, path))
        return false;
    auto list = store::pins(store::BarPins, list_key(screen));
    if (at < 0 || (size_t)at > list.size())
        list.push_back(path);
    else
        list.insert(list.begin() + at, path);
    write(screen, list);
    return true;
}

namespace {

// macOS' panels the bar opens ("Pin a program...", a group's "Change
// icon...", the Options' Browse): modal, the frame thread waiting in the
// panel's own loop (mac::pick_files). One at a time: a second ask made while
// one is up (a click that reached a bar meanwhile) is dropped -- winzee's
// pickers piled up before it kept them to one each (2026-12-01 review).
bool g_picking = false;   // frame thread

// Opened on the next turn of the frame loop, not inside the menu's or the
// window's call that asked: the menu closes first, and the panel's modal
// loop never runs inside a DIL callback.
void picker(std::function<void()> run)
{
    if (g_picking)
        return;
    g_picking = true;
    dil::post([run = std::move(run)] {
        run();
        g_picking = false;
    });
}

} // namespace

void ask_pin_program(const std::string& screen)
{
    // macOS' Open panel, in /Applications; any file may be picked (a
    // document, a script), and several at once, each pinned in turn.
    picker([screen] {
        const auto chosen = mac::pick_files(tr("Pin to the bar"), false, true, "/Applications");
        for (const auto& path : chosen)
            if (!path.empty() && !pin_path_at(screen, path, -1))
                dil::log_info("maczee", "pins: %s is pinned already", path.c_str());
    });
}

void unpin_path(const std::string& screen, const std::string& path)
{
    auto list    = store::pins(store::BarPins, list_key(screen));
    bool changed = false;
    // Out of the groups too: path_pinned counts an app in one as pinned, so
    // the apps menu offers "Unpin" for it.
    for (auto& t : list)
    {
        if (!is_group_token(t))
            continue;
        GroupToken g    = parse_group(t);
        const auto gend = std::remove_if(g.children.begin(), g.children.end(),
                                         [&](const std::string& c) { return same_app(c, path); });
        if (gend == g.children.end())
            continue;
        g.children.erase(gend, g.children.end());
        // Its cover went with it -- an app's; an icon of its own ("<file>|")
        // is no app of it, and stays.
        if (!g.cover.empty() && !own_icon_cover(g.cover) && same_app(g.cover, path))
            g.cover.clear();
        // Its last app gone, the group goes too (marked here, erased below).
        t       = g.children.empty() ? std::string() : build_group(g);
        changed = true;
    }
    const auto end = std::remove_if(list.begin(), list.end(),
                                    [&](const std::string& t) { return t.empty() || (!is_group_token(t) && same_app(t, path)); });
    if (end != list.end())
    {
        list.erase(end, list.end());
        changed = true;
    }
    if (changed)
        write(screen, list);
}

// A window's menu's "Unpin from taskbar": every pin it runs as (is_pinned's
// rule), out of the groups too, as unpin_path. The menu offered only "Pin",
// and nothing once pinned (2026-11-29 review).
void unpin_window(const std::string& screen, const std::string& task_key)
{
    const HWND hwnd    = tasks::window_of(task_key);
    auto       list    = store::pins(store::BarPins, list_key(screen));
    bool       changed = false;
    for (auto& t : list)
    {
        if (!is_group_token(t))
            continue;
        GroupToken g    = parse_group(t);
        const auto gend = std::remove_if(g.children.begin(), g.children.end(),
                                         [&](const std::string& c) { return runs_as(c, hwnd); });
        if (gend == g.children.end())
            continue;
        g.children.erase(gend, g.children.end());
        if (!g.cover.empty() && !own_icon_cover(g.cover) && runs_as(g.cover, hwnd))
            g.cover.clear();   // its cover went with it (an app's; not an icon of its own)
        // Its last app gone, the group goes too (marked here, erased below).
        t       = g.children.empty() ? std::string() : build_group(g);
        changed = true;
    }
    const auto end = std::remove_if(list.begin(), list.end(),
                                    [&](const std::string& t) { return t.empty() || (!is_group_token(t) && runs_as(t, hwnd)); });
    if (end != list.end())
    {
        list.erase(end, list.end());
        changed = true;
    }
    if (changed)
        write(screen, list);
}

void unpin(const std::string& screen, int index, const std::string& token)
{
    auto      list = store::pins(store::BarPins, list_key(screen));
    const int at   = locate(list, index, token);
    if (at < 0)
        return;   // gone or changed while the menu was up
    list.erase(list.begin() + at);
    write(screen, list);
}

void refresh_icons()
{
    forget_identities();   // apps and names read again too
    refresh_all();
}

namespace {

// A healed pin's options go with it: they are kept by the pin's path, and
// the renamed shortcut's had none -- its options were lost
// without a word (2026-11-29 review). Not over options the new path has.
void carry_options(const std::string& was, const std::string& now)
{
    if (const std::string dir = store::pin_open_in(was); !dir.empty())
    {
        if (store::pin_open_in(now).empty())
            store::set_pin_open_in(now, dir);
        store::set_pin_open_in(was, {});
    }
    if (const std::string place = store::pin_place(was); !place.empty())
    {
        if (store::pin_place(now).empty())
            store::set_pin_place(now, place);
        store::set_pin_place(was, {});
    }
    if (const std::string name = store::pin_name(was); !name.empty())
    {
        if (store::pin_name(now).empty())
            store::set_pin_name(now, name);
        store::set_pin_name(was, {});
    }
    if (const std::string params = store::pin_params(was); !params.empty())
    {
        if (store::pin_params(now).empty())
            store::set_pin_params(now, params);
        store::set_pin_params(was, {});
    }
}

} // namespace

void heal(std::string (*renamed)(const std::string&))
{
    std::vector<std::string> lists = store::pin_monitors(store::BarPins);
    lists.push_back("");
    bool any = false;
    for (const auto& list : lists)
    {
        auto pins    = store::pins(store::BarPins, list);
        bool changed = false;
        for (auto& t : pins)
        {
            if (is_group_token(t))
            {
                GroupToken g       = parse_group(t);
                bool       touched = false;
                for (auto& c : g.children)
                    if (std::string now = renamed(c); !now.empty())
                    {
                        dil::log_info("maczee", "pins: group app %s is gone: now %s", c.c_str(), now.c_str());
                        carry_options(c, now);
                        c       = now;
                        touched = true;
                    }
                // No cover, or an icon of its own (no app): nothing to heal.
                if (std::string now = g.cover.empty() || own_icon_cover(g.cover) ? std::string() : renamed(g.cover);
                    !now.empty())
                {
                    g.cover = now;
                    touched = true;
                }
                if (touched)
                {
                    // The app one became in the group already: once (apps.cpp heal_pins).
                    std::vector<std::string> once;
                    for (auto& c : g.children)
                        if (std::none_of(once.begin(), once.end(),
                                         [&c](const std::string& have) { return store::same_path(have, c); }))
                            once.push_back(std::move(c));
                    g.children = std::move(once);
                    t          = build_group(g);
                    changed    = true;
                }
            }
            else if (std::string now = renamed(t); !now.empty())
            {
                dil::log_info("maczee", "pins: bar pin %s is gone: now %s", t.c_str(), now.c_str());
                carry_options(t, now);
                t       = now;
                changed = true;
            }
        }
        if (changed)
        {
            // ...and on the bar: a pin healed into an app pinned there already
            // made two pins of it. Groups are each their own token, kept.
            std::vector<std::string> once;
            for (auto& t : pins)
                if (is_group_token(t) ||
                    std::none_of(once.begin(), once.end(), [&t](const std::string& have) {
                        return !is_group_token(have) && store::same_path(have, t);
                    }))
                    once.push_back(std::move(t));
            store::set_pins(store::BarPins, list, once);
            any = true;
        }
    }
    if (any)
    {
        forget_identities();
        refresh_all();
    }
}

void ask_new_group(const std::string& screen)
{
    g_ask = NameAsk{ NameAsk::NewGroup, screen, -1, {}, next_ticket() };
    ui::Pins::nameAsked(g_ask.ticket, tr("New pinned group"), tr("New group"));
}

void ask_rename_group(const std::string& screen, int index, const std::string& token)
{
    auto list = store::pins(store::BarPins, list_key(screen));
    index     = locate_group(list, index, token);
    if (index < 0)
        return;
    g_ask = NameAsk{ NameAsk::RenameGroup, screen, index, list[(size_t)index], next_ticket() };
    ui::Pins::nameAsked(g_ask.ticket, tr("Rename group"), parse_group(list[(size_t)index]).name);
}

void name_answered(int ticket, const std::string& text)
{
    if (ticket != g_ask.ticket)
        return;   // an ask no longer open
    const NameAsk ask = g_ask;
    g_ask             = NameAsk{};
    const std::string name = clean_name(text);
    if (ask.kind == NameAsk::None || name.empty())
        return;
    auto list = store::pins(store::BarPins, list_key(ask.screen));
    if (ask.kind == NameAsk::NewGroup)
        list.push_back(build_group(GroupToken{ name, {}, {} }));
    else
    {
        // The group asked about, wherever it is now: another bar's edit
        // (a shared list) or a drag meanwhile moved it, and the index alone
        // renamed whatever had come to that place.
        size_t at = (size_t)ask.index;
        if (ask.index < 0 || at >= list.size() || list[at] != ask.token)
        {
            auto it = std::find(list.begin(), list.end(), ask.token);
            if (it == list.end())
                return;   // gone meanwhile
            at = (size_t)(it - list.begin());
        }
        GroupToken g = parse_group(list[at]);
        g.name       = name;
        list[at]     = build_group(g);
    }
    write(ask.screen, list);
}

// ---- A pinned group's Options window (ui/groupoptions.dil)

namespace {

// The group the window is open for, found again by its token as the name
// window's (NameAsk): the list may change while it is up.
struct GroupOptionsAsk
{
    std::string screen;
    int         index = -1;
    std::string token;
    int         ticket = 0;
};
GroupOptionsAsk g_group_options;

} // namespace

void ask_group_options(const std::string& screen, int index, const std::string& token)
{
    auto list = store::pins(store::BarPins, list_key(screen));
    index     = locate_group(list, index, token);
    if (index < 0)
        return;
    const GroupToken g = parse_group(list[(size_t)index]);
    g_group_options    = GroupOptionsAsk{ screen, index, list[(size_t)index], next_ticket() };
    ui::Pins::groupOptionsAsked(g_group_options.ticket, tr_args("%1 - Options", { g.name }), g.icons_only, g.columns);
}

void group_options_answered(int ticket, bool ok, bool icons_only, int columns)
{
    if (ticket != g_group_options.ticket)
        return;   // an ask no longer open
    const GroupOptionsAsk ask = g_group_options;
    g_group_options           = GroupOptionsAsk{};
    if (!ok || ask.token.empty())
        return;
    auto   list = store::pins(store::BarPins, list_key(ask.screen));
    size_t at   = (size_t)ask.index;
    if (ask.index < 0 || at >= list.size() || list[at] != ask.token)
    {
        auto it = std::find(list.begin(), list.end(), ask.token);
        if (it == list.end())
            return;   // gone meanwhile
        at = (size_t)(it - list.begin());
    }
    GroupToken g = parse_group(list[at]);
    g.icons_only = icons_only;
    g.columns    = std::max(1, std::min(kMaxGroupColumns, columns));
    list[at]     = build_group(g);
    dil::log_info("maczee", "pins: group %s: %s, %d columns", g.name.c_str(), icons_only ? "icons only" : "names",
                  g.columns);
    write(ask.screen, list);
}

// ---- A pinned app's Options window (ui/pinoptions.dil)

namespace {

// The path the Options window is open for ("" none) and its ask's ticket,
// frame thread.
std::string g_options_path;
std::string g_options_default_name;   // the name it has without one of the user's, as the ask gave it
int         g_options_ticket = 0;

// The Options window's "Window" choices, in its drop-down's order
// (ui/pinoptions.dil): "" first, as the app places it.
const char* const kPlaces[] = { "", "max", "left", "right", "top", "bottom", "snap-right", "snap-left" };

int place_index(const std::string& place)
{
    for (int i = 0; i < (int)std::size(kPlaces); ++i)
        if (place == kPlaces[i])
            return i;
    return 0;
}

} // namespace

void ask_options(const std::string& path)
{
    if (path.empty() || is_group_token(path))
        return;
    g_options_path         = path;
    g_options_default_name = default_name_of(path);
    g_options_ticket       = next_ticket();
    // No "Open in" to offer (canOpenIn false, no default folder): macOS
    // starts an app with no working folder of the caller's choosing
    // (launch). A folder saved (a backup from winzee) is shown as it is.
    ui::Pins::optionsAsked(g_options_ticket, tr_args("%1 - Options", { name_of(path) }), name_of(path),
                           g_options_default_name, store::pin_params(path), store::pin_open_in(path), place_index(store::pin_place(path)),
                           std::string(), false, app_path(path));
}

void options_answered(int ticket, bool ok, const std::string& name, const std::string& params,
                      const std::string& open_in, int place)
{
    if (ticket != g_options_ticket)
        return;   // an ask no longer open
    const std::string path = g_options_path;
    g_options_path.clear();
    g_options_ticket = 0;
    if (!ok || path.empty())
        return;
    // Left as the default (or emptied): saved as none, so the pin goes on
    // following the app's own name (a language change, a renamed app).
    // Both cleaned: a default longer than a name may be is no change either.
    std::string own = clean_name(name);
    if (own == clean_name(g_options_default_name))
        own.clear();
    if (own != store::pin_name(path))
    {
        store::set_pin_name(path, own);
        dil::log_info("maczee", "pins: %s is named %s", path.c_str(), own.empty() ? "by default" : own.c_str());
        refresh_all();
        apps::refresh_icons();   // the apps menu's pin of it shows the same name
    }
    // As typed, the blanks around it off. Not written to the log: it may hold
    // a password or a key.
    const size_t      p0   = params.find_first_not_of(" \t\r\n");
    const size_t      p1   = params.find_last_not_of(" \t\r\n");
    const std::string with = p0 == std::string::npos ? std::string() : params.substr(p0, p1 - p0 + 1);
    if (with != store::pin_params(path))
    {
        store::set_pin_params(path, with);
        dil::log_info("maczee", "pins: %s starts with %s", path.c_str(), with.empty() ? "no parameters" : "parameters of its own");
    }
    // Trimmed, without a trailing '/' (but "/" kept), quotes dropped (a path
    // pasted from Finder's "Copy as Pathname" in quotes).
    std::string dir = open_in;
    dir.erase(std::remove(dir.begin(), dir.end(), '"'), dir.end());
    const size_t a = dir.find_first_not_of(" \t");
    const size_t b = dir.find_last_not_of(" \t");
    dir = a == std::string::npos ? std::string() : dir.substr(a, b - a + 1);
    while (dir.size() > 1 && dir.back() == '/')
        dir.pop_back();
    // Written when changed only, as the name and the parameters are: each
    // OK wrote both again, and said so, whatever had been touched (from
    // Winzee).
    if (dir != store::pin_open_in(path))
    {
        store::set_pin_open_in(path, dir);
        dil::log_info("maczee", "pins: %s opens in %s", path.c_str(), dir.empty() ? "its own folder" : dir.c_str());
    }
    const std::string where = place >= 0 && place < (int)std::size(kPlaces) ? kPlaces[place] : "";
    if (where != store::pin_place(path))
    {
        store::set_pin_place(path, where);
        dil::log_info("maczee", "pins: %s window layout: %s", path.c_str(), where.empty() ? "as it opens" : where.c_str());
    }
}

void browse_open_in(int ticket, const std::string& start)
{
    if (ticket != g_options_ticket)
        return;
    // macOS' folder panel, one at a time as the other pickers: a double
    // click on Browse... opened two on Windows (2026-12-02 review).
    picker([ticket, start] {
        const std::string dir = mac::pick_folder(tr("Open in"), start);
        if (dir.empty() || g_options_ticket != ticket)
            return;   // none picked, or the window closed meanwhile
        ui::Pins::openInBrowsed(ticket, dir);
    });
}

void remove_from_group(const std::string& screen, int group_index, const std::string& group_token, int child,
                       const std::string& child_path)
{
    auto list   = store::pins(store::BarPins, list_key(screen));
    group_index = locate_group(list, group_index, group_token);
    if (group_index < 0)
        return;
    GroupToken g = parse_group(list[(size_t)group_index]);
    child        = locate_child(g, child, child_path);
    if (child < 0)
        return;
    if (g.cover == g.children[(size_t)child])
        g.cover.clear();
    g.children.erase(g.children.begin() + child);
    // Its last app removed, the group goes too.
    if (g.children.empty())
        list.erase(list.begin() + group_index);
    else
        list[(size_t)group_index] = build_group(g);
    write(screen, list);
}

namespace {

// The pin at `app` moved into the group at `group` (both places in `list`),
// at the group's end -- once: a group that has that app already (pinned on
// the bar too, by a list made per monitor or an older import) keeps the one
// it has, and the pin on the bar goes. It was added a second time.
void add_to_group(std::vector<std::string>& list, size_t group, size_t app)
{
    GroupToken        g    = parse_group(list[group]);
    const std::string path = list[app];
    if (std::none_of(g.children.begin(), g.children.end(), [&](const std::string& c) { return same_app(c, path); }))
    {
        g.children.push_back(path);
        list[group] = build_group(g);
    }
    list.erase(list.begin() + (ptrdiff_t)app);
}

} // namespace

std::vector<std::string> group_names(const std::string& screen)
{
    std::vector<std::string> out;
    for (const auto& t : store::pins(store::BarPins, list_key(screen)))
        if (is_group_token(t))
            out.push_back(parse_group(t).name);
    return out;
}

void move_into_group(const std::string& screen, int app_index, const std::string& app_token, int group_ordinal,
                     const std::string& group_name)
{
    auto list = store::pins(store::BarPins, list_key(screen));
    app_index = locate(list, app_index, app_token);
    if (app_index < 0 || is_group_token(list[(size_t)app_index]))
        return;
    // The group the menu listed at `group_ordinal`, by its name: that place
    // while it still holds a group so named, else the first so named.
    std::vector<size_t> groups;
    for (size_t i = 0; i < list.size(); ++i)
        if (is_group_token(list[i]))
            groups.push_back(i);
    auto named = [&](size_t i) { return group_name.empty() || parse_group(list[i]).name == group_name; };
    size_t target = list.size();
    if (group_ordinal >= 0 && (size_t)group_ordinal < groups.size() && named(groups[(size_t)group_ordinal]))
        target = groups[(size_t)group_ordinal];
    else if (!group_name.empty())
        for (size_t i : groups)
            if (named(i))
            {
                target = i;
                break;
            }
    if (target >= list.size())
        return;   // no such group any more
    add_to_group(list, target, (size_t)app_index);
    write(screen, list);
}

void drop_into_group(const std::string& screen, int app_index, const std::string& app_token, int group_index,
                     const std::string& group_token)
{
    auto list   = store::pins(store::BarPins, list_key(screen));
    app_index   = locate(list, app_index, app_token);
    group_index = locate_group(list, group_index, group_token);
    if (app_index < 0 || group_index < 0 || app_index == group_index || is_group_token(list[(size_t)app_index]))
        return;
    add_to_group(list, (size_t)group_index, (size_t)app_index);
    write(screen, list);
}

void group_apps(const std::string& screen, int app_index, const std::string& app_token, int onto_index,
                const std::string& onto_token)
{
    auto list  = store::pins(store::BarPins, list_key(screen));
    app_index  = locate(list, app_index, app_token);
    onto_index = locate(list, onto_index, onto_token);
    if (app_index < 0 || onto_index < 0 || app_index == onto_index || is_group_token(list[(size_t)app_index]) ||
        is_group_token(list[(size_t)onto_index]))
        return;
    // Named "New group" (then "New group 2", ...) as the bar's other groups
    // stay told apart in Move to group; Rename group names it.
    const auto        names = group_names(screen);
    const std::string base  = tr("New group");
    std::string       name  = base;
    for (int n = 2; std::find(names.begin(), names.end(), name) != names.end(); ++n)
        name = base + " " + std::to_string(n);
    GroupToken g;
    g.name     = name;
    g.children = { list[(size_t)onto_index], list[(size_t)app_index] };
    list[(size_t)onto_index] = build_group(g);
    list.erase(list.begin() + app_index);
    write(screen, list);
}

void add_files_to_group(const std::string& screen, int group_index, const std::string& group_token,
                        const std::string& files)
{
    // The group by what it was where the files were let go, as the menus'
    // picks name theirs (locate): the place alone took whatever was there.
    auto list   = store::pins(store::BarPins, list_key(screen));
    group_index = locate_group(list, group_index, group_token);
    if (group_index < 0)
        return;
    GroupToken g     = parse_group(list[(size_t)group_index]);
    bool       added = false;
    for (const auto& p : split_lines(files))
    {
        // As a drop between pins: an app pinned on this bar already (on the
        // bar or in a group) is not pinned twice.
        if (path_pinned(screen, p) ||
            std::any_of(g.children.begin(), g.children.end(), [&](const std::string& c) { return same_app(c, p); }))
            continue;
        g.children.push_back(p);
        added = true;
    }
    if (!added)
        return;
    list[(size_t)group_index] = build_group(g);
    write(screen, list);
}

void move_in_group(const std::string& screen, int group_index, const std::string& group_token, int from,
                   const std::string& from_path, int to)
{
    auto list   = store::pins(store::BarPins, list_key(screen));
    group_index = locate_group(list, group_index, group_token);
    if (group_index < 0)
        return;
    GroupToken g = parse_group(list[(size_t)group_index]);
    from         = locate_child(g, from, from_path);   // the app dragged, wherever it is now
    if (from < 0 || to < 0 || from == to)
        return;
    to = std::min(to, (int)g.children.size() - 1);
    std::string c = g.children[(size_t)from];
    g.children.erase(g.children.begin() + from);
    g.children.insert(g.children.begin() + to, c);
    list[(size_t)group_index] = build_group(g);
    write(screen, list);
}

void take_out_of_group(const std::string& screen, int group_index, const std::string& group_token, int child,
                       const std::string& child_path)
{
    auto list   = store::pins(store::BarPins, list_key(screen));
    group_index = locate_group(list, group_index, group_token);
    if (group_index < 0)
        return;
    GroupToken g = parse_group(list[(size_t)group_index]);
    child        = locate_child(g, child, child_path);
    if (child < 0)
        return;
    const std::string app = g.children[(size_t)child];
    g.children.erase(g.children.begin() + child);
    if (g.cover == app)
        g.cover.clear();   // its cover went with it
    // Right after the group -- or, its last app taken out, in its place:
    // the group goes.
    if (g.children.empty())
        list[(size_t)group_index] = app;
    else
    {
        list[(size_t)group_index] = build_group(g);
        list.insert(list.begin() + group_index + 1, app);
    }
    write(screen, list);
}

void set_group_cover(const std::string& screen, int group_index, const std::string& group_token, int child,
                     const std::string& child_path)
{
    auto list   = store::pins(store::BarPins, list_key(screen));
    group_index = locate_group(list, group_index, group_token);
    if (group_index < 0)
        return;
    GroupToken g = parse_group(list[(size_t)group_index]);
    child        = locate_child(g, child, child_path);
    if (child < 0)
        return;
    g.cover = g.children[(size_t)child];
    list[(size_t)group_index] = build_group(g);
    write(screen, list);
}

void ask_group_icon(const std::string& screen, int index, const std::string& asked)
{
    auto list = store::pins(store::BarPins, list_key(screen));
    index     = locate_group(list, index, asked);
    if (index < 0)
        return;
    const std::string token = list[(size_t)index];
    const GroupToken  g     = parse_group(token);
    // Opened where the icon it has is, else in /Applications (an app's icon
    // is the likely pick). Any file: the icon Finder shows for it is the
    // group's (engine::file_icon_source).
    std::string start = "/Applications";
    if (own_icon_cover(g.cover))
    {
        const std::string file  = cover_file(g.cover);
        const size_t      slash = file.find_last_of('/');
        if (slash != std::string::npos && slash > 0)
            start = file.substr(0, slash);
    }
    picker([screen, index, token, start] {
        const auto chosen = mac::pick_files(tr("Change icon"), false, false, start);
        if (chosen.empty() || chosen.front().empty())
            return;
        const std::string cover = chosen.front() + kIconAt;
        // The group asked about, wherever it is now (name_answered).
        auto   list = store::pins(store::BarPins, list_key(screen));
        size_t pos  = (size_t)index;
        if (pos >= list.size() || list[pos] != token)
        {
            auto it = std::find(list.begin(), list.end(), token);
            if (it == list.end())
                return;   // gone or changed meanwhile
            pos = (size_t)(it - list.begin());
        }
        GroupToken g = parse_group(list[pos]);
        g.cover      = cover;
        list[pos]    = build_group(g);
        dil::log_info("maczee", "pins: group %s has its own icon %s", g.name.c_str(), cover.c_str());
        write(screen, list);
    });
}

void reset_group_icon(const std::string& screen, int index, const std::string& token)
{
    auto list = store::pins(store::BarPins, list_key(screen));
    index     = locate_group(list, index, token);
    if (index < 0)
        return;
    GroupToken g = parse_group(list[(size_t)index]);
    if (g.cover.empty())
        return;
    g.cover.clear();
    list[(size_t)index] = build_group(g);
    write(screen, list);
}

void ungroup(const std::string& screen, int index, const std::string& token)
{
    dil::log_info("maczee", "pins: ungroup %d on %s", index, screen.c_str());
    auto list = store::pins(store::BarPins, list_key(screen));
    index     = locate_group(list, index, token);
    if (index < 0)
        return;
    const GroupToken g = parse_group(list[(size_t)index]);
    list.erase(list.begin() + index);
    list.insert(list.begin() + index, g.children.begin(), g.children.end());   // its apps where it was
    write(screen, list);
}

void move(const std::string& screen, int from, const std::string& from_token, int to, const std::string& to_token)
{
    // Both by what they were as the drag ended (locate): the pin dragged, and
    // the one whose place it takes.
    auto list = store::pins(store::BarPins, list_key(screen));
    from      = locate(list, from, from_token);
    to        = locate(list, to, to_token);
    if (from < 0 || to < 0 || from == to)
        return;
    to = std::min(to, (int)list.size() - 1);
    std::string t = list[(size_t)from];
    list.erase(list.begin() + from);
    list.insert(list.begin() + to, t);
    write(screen, list);
}

} // namespace pins
} // namespace mz
