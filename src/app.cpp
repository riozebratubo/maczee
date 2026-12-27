#include "src/app.h"

#include "src/api.h"
#include "src/apps.h"
#include "src/bar_window.h"
#include "src/clock.h"
#include "src/engine/win_icons.h"
#include "src/engine/window_tracker.h"
#include "src/log_file.h"
#include "src/mac/paths.h"
#include "src/mac/system.h"
#include "src/pins.h"
#include "src/settings.h"
#include "src/settings_ui.h"
#include "src/tr.h"
#include "src/work.h"
#include "src/workarea.h"

#include "api_host.dil.h"
#include "globals.dil.h"
#include "src/store.h"
#include "src/tasks.h"

#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"
#include "dil/runtime/dil_app_window.h"
#include "dil/support/dil_desktop.h"   // desktop_factor (dp_points)

#include <locale.h>
#include <unistd.h>
#include <xlocale.h>   // snprintf_l, strtod_l (the Dock's delay)

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace mz {
namespace app {

namespace {

bool g_ending = false;
bool g_bars_up = false;
// The hidden Dock shown for now (toggle_dock), and when.
bool   g_dock_shown    = false;
double g_dock_shown_at = 0;
// There while maczee runs (mac::watch_for_crash): what a clean ending
// removes, holding the Dock to put back after a crash (meta "dock").
std::string g_marker;

// A floating bar's rect moved wholly onto the screen it is most on (one saved
// on a screen since unplugged opened out of sight). `mon`: the screen to keep
// it on, else the one the rect is most on.
RECT on_screen(long x, long y, long w, long h, HMONITOR mon = nullptr)
{
    // `mon`'s visible frame when it is there; else the one of the screen the
    // rect is most on. (`mon` gone -- unplugged during the drag -- left the
    // rect empty, and the bar was put at the desktop's top-left corner.)
    RECT best{}, kept{};
    long most     = -1;
    bool has_kept = false;
    for (HMONITOR m : engine::monitors())
    {
        RECT full{}, vis{};
        if (!engine::monitor_frame(m, full, vis))
            continue;
        if (mon && m == mon)
        {
            kept     = vis;
            has_kept = true;
        }
        const long ix = std::max(0L, std::min(x + w, full.right) - std::max(x, full.left));
        const long iy = std::max(0L, std::min(y + h, full.bottom) - std::max(y, full.top));
        if (ix * iy > most)
        {
            most = ix * iy;
            best = vis;
        }
    }
    if (has_kept)
        best = kept;
    RECT r;
    r.left   = std::clamp(x, best.left, std::max(best.left, best.right - w));
    r.top    = std::clamp(y, best.top, std::max(best.top, best.bottom - h));
    r.right  = r.left + w;
    r.bottom = r.top + h;
    return r;
}

// ---- The Dock
//
// What the user had is saved in maczee.db (meta "dock") the first time maczee
// hides it, and stays there until it is put back: a maczee that crashed or was
// killed finds it at its next start and keeps it, so the Dock the user had is
// never lost under a second hiding.

std::string edge_name(ui::DockEdge e)
{
    switch (e)
    {
    case ui::DockEdge::Left: return "left";
    case ui::DockEdge::Right: return "right";
    default: return "bottom";
    }
}

// The Dock's saved state as save_dock_once made it, kept here too: maczee.db
// closed, or refusing the write, the note was kept nowhere -- the Dock was
// hidden all the same, and Exit, Uninstall and the crash watcher had nothing
// to put back.
std::string g_dock_note;

// The note of the Dock to put back: maczee.db's, else the one kept here.
std::string dock_note()
{
    const std::string v = store::meta("dock");
    return v.empty() ? g_dock_note : v;
}

// The crash watcher's marker written: the Dock's note as it is now.
void sync_marker()
{
    if (g_marker.empty() || g_ending)
        return;
    const std::string v = dock_note();
    if (FILE* f = fopen(g_marker.c_str(), "w"))
    {
        fwrite(v.data(), 1, v.size(), f);
        fputc('\n', f);
        fclose(f);
    }
}

// The delay as text with a '.' before its decimals whatever the process'
// locale (backup.cpp's c_numbers): std::to_string and atof follow it, and
// under a decimal comma "0,500000" was what the crash watcher's script had
// to mend before `defaults` took it.
locale_t c_numbers()
{
    static const locale_t c = newlocale(LC_NUMERIC_MASK, "C", nullptr);
    return c;
}

void save_dock_once()
{
    if (!dock_note().empty())
        return;
    const mac::DockState s = mac::dock_state();
    char delay[32];
    snprintf_l(delay, sizeof delay, c_numbers(), "%.6f", s.delay);
    g_dock_note = std::string(s.autohide ? "1" : "0") + "|" + delay + "|" + s.orientation;
    store::set_meta("dock", g_dock_note);
    sync_marker();
}

bool saved_dock(mac::DockState& s)
{
    const std::string v = dock_note();
    const size_t a = v.find('|'), b = a == std::string::npos ? a : v.find('|', a + 1);
    if (b == std::string::npos)
        return false;
    s.autohide = v.substr(0, a) == "1";
    // An older note written under a decimal comma: read with a '.' all the same.
    std::string delay = v.substr(a + 1, b - a - 1);
    std::replace(delay.begin(), delay.end(), ',', '.');
    s.delay       = strtod_l(delay.c_str(), nullptr, c_numbers());
    s.orientation = v.substr(b + 1);
    return true;
}

void restore_dock()
{
    mac::DockState s;
    if (!saved_dock(s))
        return;
    mac::dock_restore(s);
    store::set_meta("dock", "");
    g_dock_note.clear();
    sync_marker();
    dil::log_info("maczee", "dock: put back as it was (auto-hide %s, %s)", s.autohide ? "on" : "off",
                  s.orientation.empty() ? "bottom, none set" : s.orientation.c_str());
}

double seconds_now()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// dockReveal's delay, in seconds: Never is one too long to reach.
double reveal_delay()
{
    switch (ui::Cfg::dockReveal())
    {
    case ui::DockReveal::HalfSecond: return 0.5;
    case ui::DockReveal::OneSecond: return 1;
    case ui::DockReveal::TwoSeconds: return 2;
    default: return 1000;
    }
}

void set_dock_shown(bool shown)
{
    g_dock_shown = shown;
    g_dock_shown_at = shown ? seconds_now() : 0;
    if (ui::Host::dockShown() != shown)
        ui::Host::set_dockShown(shown);
}

void apply_dock()
{
    if (!g_bars_up)
        return;
    // Shown for now (toggle_dock): hidden again at once by its own switch --
    // marked hidden only, it stayed up, or dock_hide restarted the Dock.
    if (g_dock_shown)
        mac::set_dock_autohide_now(true);
    set_dock_shown(false);   // hidden again, or the user's own Dock back
    if (ui::Cfg::hideDock())
    {
        save_dock_once();
        mac::dock_hide(reveal_delay(), edge_name(ui::Cfg::dockPosition()));
    }
    else
        restore_dock();
}

// Held only while the Dock is maczee's to hide (hideDock): with it off the
// keys did nothing (toggle_dock), yet a hotkey holds its keys from every
// other app -- they were taken from them for nothing.
void apply_dock_hotkey()
{
    const std::string combo = ui::Cfg::hideDock() ? ui::Cfg::dockHotkey() : std::string();
    if (!mac::set_hotkey(combo, [] { toggle_dock(); }, 2))
        dil::log_warning("maczee", "dock: the hotkey \"%s\" could not be set", combo.c_str());
}

// Shown, the Dock hides again once an app is made active -- one picked in
// it -- but not in the moment after it showed (the bar's menu closing gives
// the app before it back).
void watch_dock_picks()
{
    mac::on_app_activated([](int pid) {
        if (!g_dock_shown || pid == (int)getpid() || seconds_now() - g_dock_shown_at < 1.5)
            return;
        mac::set_dock_autohide_now(true);
        set_dock_shown(false);
    });
}

// ---- The apps menu's hotkey

void apply_hotkey()
{
    const std::string combo = ui::Cfg::appsHotkey();
    if (!mac::set_hotkey(combo, [] {
            double x = 0, y = 0;
            mac::pointer_at(x, y);
            apps::toggle_at((int)x, (int)y);
        }))
        dil::log_warning("maczee", "apps menu: the hotkey \"%s\" could not be set", combo.c_str());
}

// meta "login_item": "1" once maczee has registered itself. Registered
// before and no longer so as maczee starts, the user switched it off in
// System Settings > Login Items: the setting follows that choice -- it was
// registered again at every start, whatever was chosen there.
constexpr const char* kLoginMeta = "login_item";

// maczee.db not opened, or a damaged one set aside: what it means, told.
void tell_store_problem()
{
    const store::OpenProblem p = store::open_problem();
    const std::string file = store::folder() + "/maczee.db";
    std::string text;
    if (p == store::OpenProblem::Replaced)
        text = tr("Maczee's settings file was damaged. It was kept beside the new one, as maczee.db.damaged-..., and "
                  "Maczee started with its default settings.");
    else if (p == store::OpenProblem::Newer)
        text = tr("Maczee's settings file was written by a newer version of Maczee. This version leaves it alone: it "
                  "runs with its default settings, and nothing you change will be kept. Use the newer Maczee, or "
                  "move the file away.");
    else
        text = tr("Maczee's settings file could not be opened. It runs with its default settings, and nothing you "
                  "change will be kept. The log says why.");
    mac::ask(tr("Maczee's settings"), text + "\n\n" + file, { tr("OK") }, false);
}

void apply_login_item(bool starting = false)
{
    const bool want       = ui::Cfg::launchAtLogin();
    const bool registered = store::meta(kLoginMeta) == "1";
    // Off, while a registration still waits for the user's approval (System
    // Settings > Login Items): not "enabled", so it passed for off already
    // and stayed listed there -- approved later, Maczee opened at login with
    // the setting off.
    if (!want && mac::login_item_status() == 2)
    {
        mac::set_login_item(false);
        store::set_meta(kLoginMeta, "");
        return;
    }
    if (mac::login_item_enabled() == want)
    {
        if (registered != want)
            store::set_meta(kLoginMeta, want ? "1" : "");
        return;
    }
    if (starting && want && registered)
    {
        dil::log_info("maczee", "login item: switched off in System Settings: Open at login is off now");
        store::set_meta(kLoginMeta, "");
        settings::set_bool("launchAtLogin", false);
        return;
    }
    // Registered, and waiting for the user's approval (System Settings >
    // Login Items): it was registered again at every start, Reset all and
    // import -- each time a refusal logged, or macOS telling of a new login
    // item once more. Approved there, it is enabled. (One enabled before and
    // switched off there is the case above, at start.)
    if (want && mac::login_item_status() == 2)
        return;
    // Marked registered only once macOS has it enabled: a registration that
    // waits for the user's approval (System Settings > Login Items) was taken
    // for one the user switched off there, and the next start turned "Open at
    // login" off before it was ever approved.
    if (mac::set_login_item(want))
        store::set_meta(kLoginMeta, want && mac::login_item_enabled() ? "1" : "");
}

// The Accessibility permission, watched (the tracker polls it): granted
// later (System Settings), the bars switch to a button per window.
void watch_window_access()
{
    engine::WindowTracker::instance().on_access([](bool now) {
        if (now != ui::Host::windowAccess())
            ui::Host::set_windowAccess(now);
    });
}

// One Maczee at a time: a second one (the app opened again, a build run
// beside the installed one) shows the first's settings and ends.
void only_one()
{
    if (getenv("MACZEE_ALLOW_SECOND"))
        return;
    // Another process of the same bundle identifier.
    if (mac::other_instance_running())
    {
        dil::log_warning("maczee", "another Maczee is running: this one (pid %d) ends", (int)getpid());
        mac::ask_other_instance_for_settings();
        _exit(0);
    }
}

// What every way of ending does, once: Exit, Restart, SIGTERM, and Cocoa's
// own quit. Exit puts the Dock back; Restart keeps it hidden for the next
// one, and so does `keep_dock` (a logout with maczee starting at login).
bool wind_down(bool relaunch, bool keep_dock = false)
{
    if (g_ending)
        return false;
    g_ending = true;
    settings::flush();   // a value set a moment ago, written now
    tasks::flush();      // and the buttons' order
    workarea::set_enabled(false);
    // Both hotkeys: the Dock's, pressed after the Dock was put back, hid it again.
    mac::set_hotkey("", nullptr, 1);
    mac::set_hotkey("", nullptr, 2);
    if (relaunch || keep_dock)
    {
        // Shown for now: hidden again by its switch, so the next maczee
        // finds it as it left it and need not restart the Dock.
        if (g_dock_shown)
            mac::set_dock_autohide_now(true);
        if (relaunch)
            mac::relaunch();
        else
        {
            dil::log_info("maczee", "dock: kept hidden (macOS is ending the session; maczee starts at login)");
            // Should the session go on after all (another app's "Save
            // changes?" cancelled the logout), the crash watcher opens
            // maczee again: there was no bar, the Dock stayed hidden, and
            // nothing was left to start anything from. Its sign to do so
            // (mac::watch_for_crash's script); the session ending, the
            // watcher ends with it.
            if (!g_marker.empty())
                if (FILE* f = fopen((g_marker + ".logout").c_str(), "w"))
                    fclose(f);
        }
    }
    else
        restore_dock();
    // A clean ending: the crash watcher leaves everything as it is.
    if (!g_marker.empty())
        unlink(g_marker.c_str());
    return true;
}

void end(bool relaunch)
{
    if (wind_down(relaunch))
        dil::app_window::quit();
}

} // namespace

void start()
{
    log_file::start();   // first: what follows is kept
    only_one();          // ends this process when another runs
    // Before the threads multiply: a crash (or kill -9) brings maczee back,
    // or the Dock when it keeps crashing -- without either, nothing was
    // left on screen to start anything from.
    g_marker = paths::support() + "/running";
    unlink((g_marker + ".logout").c_str());   // a logout's sign no watcher took (wind_down): not this run's
    mac::watch_for_crash(g_marker);

    // The app's own window is reserved for settings: not shown at start,
    // and its close button hides it rather than ending maczee.
    dil::app_window::set_start_hidden(true);
    dil::app_window::set_close_hides(true);
    dil::app_window::set_close_hides_guard([] { return true; });

    // What the windows call (ui/api_*.dil): every controller registered
    // before the first frame (src/api.h).
    api::connect();

    // maczee.db: the settings over their defaults. Without the file it still runs.
    const bool stored = store::open();
    settings::load();
    // Not opened (or a damaged one replaced): said, once the bars are up --
    // it ran as ever, kept nothing, and only the log told.
    if (store::open_problem() != store::OpenProblem::None)
        dil::after(1500, [] { tell_store_problem(); });
    sync_marker();   // the Dock a crash before left hidden, if any

    tasks::start();
    clock::start();
    pins::start();
    apps::start();
    settings_ui::start();
    workarea::start();

    ui::Host::set_windowAccess(engine::accessibility_trusted(false));
    watch_window_access();
    // The first start: the permission that makes a button per window asked
    // for (macOS shows its own prompt, once).
    if (stored && store::meta("asked_access").empty())
    {
        store::set_meta("asked_access", "1");
        dil::after(1500, [] { engine::accessibility_trusted(true); });
    }

    // Settings that reach macOS, applied now and on every change. (The Dock
    // waits for the bars: bars_up.)
    apply_hotkey();
    apply_dock_hotkey();
    watch_dock_picks();
    apply_login_item(true);
    workarea::set_enabled(ui::Cfg::keepWindowsOffBar());
    settings::on_change([](const std::string& key) {
        // "": every setting at once (Reset all, a backup read in) -- all of
        // these applied again; they stayed as they were until a restart.
        if (key.empty())
        {
            apply_dock();
            apply_hotkey();
            apply_dock_hotkey();
            apply_login_item();
            workarea::set_enabled(ui::Cfg::keepWindowsOffBar());
            workarea::bars_changed();
        }
        // The bars at another edge, of another size, or on other screens:
        // the windows now under one moved off it (only a new screen's bars
        // had them looked at again).
        else if (key == "position" || key == "thickness" || key == "uiScale" || key == "taskbarMonitorMode" ||
                 key == "leftRightHeight" || key == "showTitlesOnVertical")
            workarea::bars_changed();
        else if (key == "hideDock")
        {
            apply_dock();
            apply_dock_hotkey();   // held only while the Dock is hidden
        }
        else if (key == "dockPosition" || key == "dockReveal")
            apply_dock();
        else if (key == "appsHotkey")
            apply_hotkey();
        else if (key == "dockHotkey")
            apply_dock_hotkey();
        else if (key == "launchAtLogin")
            apply_login_item();
        else if (key == "keepWindowsOffBar")
            workarea::set_enabled(ui::Cfg::keepWindowsOffBar());
    });

    // SIGTERM (`pkill Maczee`, rebuild.sh): ended as Exit ends it.
    mac::on_terminate_signal([] { quit(); });
    // Cocoa's quit -- a logout or shutdown (an Apple Event, not SIGTERM),
    // Activity Monitor's Quit, an AppleScript `quit` -- ends the process
    // from DIL without passing end(): the Dock put back here, or it stayed
    // hidden with Maczee gone.
    // A logout, restart or shutdown with maczee starting at login keeps the
    // Dock hidden: put back now, it was hidden again at the next login --
    // the Dock restarted twice, seen coming and going.
    mac::powering_off();   // listening from now
    mac::on_will_terminate([] {
        wind_down(false, mac::powering_off() && ui::Cfg::hideDock() && ui::Cfg::launchAtLogin() &&
                             mac::login_item_enabled());
        // The work off the frame thread told the end has come, and waited
        // for a moment: main.cpp's finish() is never reached on this way out
        // (DIL's run does not return), and a scan handed its result to a
        // process already taking itself down.
        work::finish(1000);
    });
    mac::on_reopen([] { open_settings(); });
}

void bars_up(int bars)
{
    if (bars <= 0)
        return;
    g_bars_up = true;
    apply_dock();
    workarea::bars_changed();
}

void quit() { end(false); }

void restart() { end(true); }

void open_settings() { ui::Host::settingsAsked(); }

void toggle_dock()
{
    if (g_ending || !g_bars_up || !ui::Cfg::hideDock())
        return;   // ending, or the Dock is the user's own: left as it is
    const bool show = !g_dock_shown;
    mac::set_dock_autohide_now(!show);
    set_dock_shown(show);
    dil::log_info("maczee", "dock: %s", show ? "shown" : "hidden again");
}

void ask_window_access()
{
    engine::accessibility_trusted(true);
    mac::open_privacy_pane("accessibility");
}

void uninstall()
{
    // Asked on the next turn of the frame loop, not inside the window's call
    // that asked: the alert's modal loop never runs inside a DIL callback
    // (pins.cpp picker). One at a time: a second ask while it is up is dropped.
    static bool asking = false;
    if (asking || g_ending)
        return;
    asking = true;
    dil::post([] {
        const int answer = mac::ask(tr("Uninstall Maczee?"),
                                    tr("The Dock comes back as it was, Maczee no longer starts at login, and Maczee "
                                       "and its settings go to the Trash."),
                                    { tr("Uninstall"), tr("Cancel") }, true);
        asking = false;
        if (answer != 0 || g_ending)
            return;
        restore_dock();
        mac::set_login_item(false);
        // The crash watcher's marker taken away before its folder goes:
        // wind_down's unlink then missed it, and the folder went to the Trash
        // with it in it.
        if (!g_marker.empty())
        {
            unlink(g_marker.c_str());
            g_marker.clear();
        }
        // maczee.db closed before its folder goes: wind_down's last writes
        // (the settings, the buttons' order) went into the file in the Trash.
        store::close();
        mac::trash_path(paths::support());
        // Its icons' cache and its log too: they stayed behind. Where the
        // cache keeps them (paths::caches: never the machine's own
        // /Library/Caches), looked at, not made first.
        mac::trash_path(paths::caches(false));
        mac::trash_path(paths::logs());
        mac::trash_self();
        end(false);
    });
}

double dp_points(double dp) { return dp * dil::desktop::desktop_factor(); }

void place_floating_bar(const std::string& screen, double ratio)
{
    (void)ratio;   // the bar's dp in points: dp_points
    if (ui::Cfg::position() != ui::BarPosition::Floating)
    {
        stop_waiting_for(L"maczee bar");
        return;
    }
    OwnWindow h = bar_window(screen);
    if (!h)
    {
        // Its window not shown yet (show() makes it in a later frame).
        when_own_window_shown(L"maczee bar", [screen, ratio](OwnWindow) { place_floating_bar(screen, ratio); });
        return;
    }
    stop_waiting_for(L"maczee bar");
    const long w = std::lround(dp_points(ui::Cfg::floatWidth().value));
    const long thick = std::lround(dp_points(ui::Cfg::thickness().value));
    const RECT at = on_screen(ui::Cfg::floatX(), ui::Cfg::floatY(), w, thick);
    // Its size too: nothing else gives a floating bar's window one (DIL docks
    // the four edges only), and it kept the docked bar's -- the width and the
    // thickness settings did nothing.
    own_window_place(h, at.left, at.top, w, thick);
}

void move_floating_bar(const std::string& screen, double dx, double dy, double ratio, bool save)
{
    (void)ratio;
    OwnWindow h = bar_window(screen);
    RECT wr{};
    if (!h || ui::Cfg::position() != ui::BarPosition::Floating || !own_window_rect(h, wr))
        return;
    // Kept on the screen under the pointer, so it can be dragged onto another.
    double px = 0, py = 0;
    mac::pointer_at(px, py);
    const HMONITOR under = engine::monitor_at(px, py);
    // dx, dy: the pointer's move in the bar, in dp.
    const RECT at = on_screen(wr.left + std::lround(dp_points(dx)), wr.top + std::lround(dp_points(dy)), wr.right - wr.left,
                              wr.bottom - wr.top, under);
    own_window_move(h, at.left, at.top);
    if (save)
    {
        settings::set_int("floatX", (int)at.left);
        settings::set_int("floatY", (int)at.top);
    }
}

void rebuild_icons()
{
    engine::bump_icon_generation();
    pins::refresh_icons();
    apps::refresh_icons();
    tasks::refresh_icons();
    dil::log_info("maczee", "icons: rebuilt (every source changed)");
}

} // namespace app
} // namespace mz
