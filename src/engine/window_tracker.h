// The windows a taskbar shows a button for -- winzee's WindowTracker, for
// macOS (window_tracker.mm). The same interface as winzee's, so tasks.cpp
// and pins.cpp read as they did; what it watches is macOS':
//
//   - every regular app (NSWorkspace: launched, ended, activated, hidden),
//   - each app's windows through the Accessibility API: an AXObserver per
//     app (window created, focused, main, hidden/shown) and per window
//     (destroyed, minimized, restored, retitled, moved),
//   - the Space in front changing: everything read again.
//
// The Accessibility calls run on a thread of their own (each is a message
// to the app, and a hung app answers none: 0.25 s at most each), which hands
// the frame thread a whole new list -- never the frame thread waiting.
//
// Without the Accessibility permission it falls back to the window server's
// list (CGWindowList): the windows on screen, by app, titled by the app's
// name unless Screen Recording lets their own titles be read; nothing
// minimized. Frame thread, unless said.
#pragma once

#include "src/mac/compat.h"

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace mz {
namespace engine {

struct TrackedWindow
{
    HWND         hwnd = nullptr;   // its CGWindowID (compat.h)
    std::wstring title;
    std::wstring exe;              // the app's bundle (or program) path
    // winzee's helper-process app; never set on macOS (an app's windows are its own).
    std::wstring app_exe;
    int          pid       = 0;
    bool         active    = false;
    bool         minimized = false;   // or its app hidden (⌘H)
    HMONITOR     monitor   = nullptr; // where it is (where it was, while minimized)
    uint32_t     iconGen   = 0;
    bool         flashing  = false;   // never on macOS: nothing says an app asks for attention
    // In native full screen (a Space of its own, AXFullScreen): no bar over
    // it, so the work-area nudge leaves it alone. Never set without the
    // Accessibility permission.
    bool         fullscreen = false;
    // Where it is, points on the desktop (top-left of the main screen).
    double       x = 0, y = 0, w = 0, h = 0;
};

class WindowTracker
{
public:
    bool start(std::function<void()> changed);

    const std::vector<TrackedWindow>& windows() const { return windows_; }
    const TrackedWindow*              find(HWND hwnd) const;

    void on_row_changed(std::function<void(HWND)> row) { row_changed_ = std::move(row); }
    void on_destroyed(std::function<void(HWND)> gone) { destroyed_ = std::move(gone); }
    void on_language(std::function<void(bool front)> changed) { language_ = std::move(changed); }
    void on_system_colors(std::function<void()> changed) { colors_ = std::move(changed); }
    void on_session_lock(std::function<void(bool unseen)> changed) { lock_ = std::move(changed); }
    void on_displays(std::function<void()> changed) { displays_ = std::move(changed); }
    // The Accessibility permission granted or taken away (System Settings):
    // the tracker hears macOS' note of it and polls it besides (every 2 s
    // without it, every 10 s with it), so nobody else needs to.
    void on_access(std::function<void(bool trusted)> changed) { access_ = std::move(changed); }
    // Calls `fn` (frame thread) after every new list, a window that only moved
    // or resized included (what changed_ leaves out): the work-area nudge.
    void on_any(std::function<void()> fn) { any_.push_back(std::move(fn)); }

    // winzee's: nothing on macOS (no taskbar tabs, no virtual-desktop flag
    // the window server would honour), kept so the callers read as they did.
    void icon_changed(HWND) {}
    void tab_changed(HWND, bool) {}
    void own_window_changed(HWND) {}
    void set_all_desktops(bool) {}

    // What the Accessibility thread found: the frame thread's copy replaced.
    void apply(std::vector<TrackedWindow> list, bool displays_changed);
    void language_changed(bool front) { if (language_) language_(front); }
    // Main thread. One change of the look comes as several notes (light or
    // dark, the accent, AppKit's colours, the icon style): told once, a
    // moment after the last of them.
    void colors_changed();
    void session_changed(bool unseen) { if (lock_) lock_(unseen); }
    void access_changed(bool trusted) { if (access_) access_(trusted); }

    static WindowTracker& instance();

private:
    std::vector<TrackedWindow>          windows_;
    std::unordered_map<HWND, size_t>    index_;
    std::unordered_map<HWND, uint32_t>  gens_;   // each window's iconGen, kept across lists
    uint32_t                            next_gen_ = 1;
    std::function<void()>               changed_;
    std::function<void(HWND)>           row_changed_;
    std::function<void(HWND)>           destroyed_;
    std::function<void(bool front)>     language_;
    std::function<void()>               colors_;
    int                                 colors_gen_ = 0;   // colors_changed's wait: the latest one counts
    std::function<void(bool locked)>    lock_;
    std::function<void()>               displays_;
    std::function<void(bool)>           access_;
    std::vector<std::function<void()>>  any_;
    void notify_any() { for (auto& f : any_) f(); }
};

// A screen's name as DIL's Screen.name says it (its localized name, " (2)"
// after the second of two alike), and back. Any thread.
std::wstring monitor_name(HMONITOR m);
HMONITOR     monitor_by_name(const std::wstring& name);
// A name that stays the screen's own across reconnects: its vendor, model
// and serial numbers -- or, with no serial number or one another screen has
// too, its vendor, model and macOS' UUID for the display. "" for a screen
// that is not there.
std::wstring monitor_id(const std::wstring& name);
// What monitor_id was before the UUID (vendor-model-serial, shared by screens
// alike): a list kept under it is moved to monitor_id's (pins::monitor_list).
std::wstring monitor_legacy_id(const std::wstring& name);
// Its vendor, model and macOS' UUID, whether monitor_id says that or not: a
// screen alike another has that id only while the other is there too, and
// alone keeps the list it had under it (pins::monitor_list).
std::wstring monitor_uuid_id(const std::wstring& name);
// winzee's helper-process app: "" on macOS.
inline std::wstring helper_app(HWND) { return std::wstring(); }

// The window's actions, on the Accessibility thread (asynchronous; the
// tracker's next list says how it went). `activate`: restored if minimized
// (or its app unhidden), raised, and its app made the active one.
void window_activate(HWND hwnd);
void window_minimize(HWND hwnd);
void window_close(HWND hwnd);
// Its frame set (points, desktop top-left): the work-area nudge. Maczee's
// own windows at once, through AppKit.
void window_set_frame(HWND hwnd, double x, double y, double w, double h);
// The app's windows all minimized / hidden (⌘H); the app asked to quit, or
// ended (force).
void app_hide(int pid);
// Another window of a running app, as its own File > New Window (⌘N) makes
// one -- what "a new instance" is on the Mac, where an app runs once (Finder
// cannot run twice; `open -n` starts a second copy most apps were never made
// for). The app's menu bar is searched for an enabled item whose key is ⌘N
// alone, pressed, and the app brought forward. `none` (frame thread) when it
// has no such item.
void app_new_window(int pid, std::function<void()> none);
// The process of a running app by its bundle's path; 0 when it is not running.
int app_pid(const std::wstring& bundle_path);
void app_quit(int pid, bool force);

// Whether maczee may use the Accessibility API; `prompt` asks the user
// (System Settings > Privacy & Security > Accessibility).
bool accessibility_trusted(bool prompt);

// Screen geometry, points on the desktop (top-left of the main screen).
// `visible`: under the menu bar. False for a screen that is gone.
bool monitor_frame(HMONITOR m, RECT& full, RECT& visible);
HMONITOR primary_monitor();
std::vector<HMONITOR> monitors();
// The screen holding a desktop point (points, top-left of the main screen);
// null when none does.
HMONITOR monitor_at(double x, double y);

} // namespace engine
} // namespace mz
