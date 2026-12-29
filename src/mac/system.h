// What maczee asks of macOS besides the windows (engine/window_tracker.h)
// and the icons (engine/win_icons.h): system.mm. Plain C++ in, so the
// modules copied from winzee stay C++. Frame thread unless said.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace mz {
namespace mac {

// ---- Look
// Whether macOS is in dark mode, and its accent colour (0xRRGGBB).
bool     system_dark();
uint32_t system_accent();
// Maczee's own windows drawn light or dark (their title bars, AppKit's
// panels), whatever macOS' mode is.
void     set_app_dark(bool dark);

// ---- Starting things
// An app (a bundle), a document or a folder opened, as Finder opens it.
// `files`: documents the app opens. `new_instance`: another copy of a
// running app (open -n). `args`: what an app is started with (open --args;
// one already running does not get them). False only for a path that makes no URL: macOS
// opens it off the frame thread, and a refusal then is logged.
bool open_path(const std::string& path, const std::vector<std::string>& files = {}, bool new_instance = false,
               const std::vector<std::string>& args = {});
// A URL (https:, x-apple.systempreferences:, mailto:).
bool open_url(const std::string& url);
// The app a bundle identifier names, "" when not installed.
std::string app_for_bundle_id(const std::string& id);
// A bundle's identifier; "" when not an app.
std::string bundle_id(const std::string& path);
// The name Finder shows for a file or an app (no ".app").
std::string display_name(const std::string& path);
bool        is_app(const std::string& path);
bool        is_folder(const std::string& path);
bool        exists(const std::string& path);

// ---- Pickers (modal, the frame thread waits)
// Files, one or more ("" none picked); `apps_only`: applications.
// `extension` ("json"): only files of that type offered; and a file saved
// is given it.
std::vector<std::string> pick_files(const std::string& title, bool apps_only, bool many, const std::string& start = {},
                                    const std::string& extension = {});
std::string              pick_folder(const std::string& title, const std::string& start = {});
std::string              pick_save(const std::string& title, const std::string& name, const std::string& extension = {});
// A message with buttons: the index of the one pressed. The first is the
// default (Return); with two or more, the last answers Escape (whatever the
// language: AppKit gives it only to one titled "Cancel" in English).
// `destructive`: the first does what cannot be undone -- a critical alert,
// that button marked so.
int ask(const std::string& title, const std::string& text, const std::vector<std::string>& buttons,
        bool destructive = false);

// ---- Power (the login window, as the Apple menu's items: Restart, Shut
// Down and Log Out show macOS' own confirmation first)
void lock_screen();
void sleep_now();
void restart();
void shut_down();
void log_out();

// ---- The Dock (the bar takes its place)
// What the user had, saved before maczee changed it.
struct DockState
{
    bool        autohide = false;
    double      delay    = -1;   // autohide-delay; -1 not set
    std::string orientation;     // bottom, left, right; "" none set (the bottom)
};
DockState dock_state();
// Hidden for good: auto-hide on with a reveal delay of `delay` seconds, on
// that edge ("" leave it). Applied by restarting the Dock (killall Dock).
void dock_hide(double delay, const std::string& orientation);
void dock_restore(const DockState& was);
// Auto-hide as the Dock has it now, and switched at once -- no restart, the
// reveal delay kept for when it is on again (the Dock's own switch; without
// it, macOS' opt+cmd+D typed, which needs Accessibility).
bool dock_autohide_now();
void set_dock_autohide_now(bool on);

// ---- Login item (SMAppService.mainApp, macOS 13+)
bool login_item_enabled();
bool set_login_item(bool on);
// The login item as macOS has it: 0 not registered, 1 enabled, 2 registered
// but waiting for the user's approval (System Settings > General > Login
// Items), 3 not found (or before macOS 13).
int login_item_status();

// ---- Permissions
// Screen Recording, for other apps' window titles without Accessibility and
// for previews; `prompt` asks.
bool screen_capture_allowed(bool prompt);
// Whether Screen Recording is allowed now: CGPreflightScreenCaptureAccess
// answers as it did when the process started, so a grant since is read from
// the window server, which names other apps' windows only with it. No prompt.
bool screen_capture_granted_now();
// The pane of System Settings for each: "accessibility", "screen", "login"
// (General > Login Items).
void open_privacy_pane(const std::string& which);

// ---- A global hotkey (Carbon's RegisterEventHotKey: no permission needed)
// "opt+space", "ctrl+cmd+a", "f13": modifiers (ctrl, opt/alt, shift,
// cmd) and a key. Replaces the one set before; "" none. False when the
// text names no key, two keys, or a key with no modifier (f1..f19 aside:
// a letter or space alone would be taken from all typing), or macOS
// refused it (another app holds it). One per `slot`: 1 the apps menu's, 2
// the Dock's.
bool set_hotkey(const std::string& combo, std::function<void()> pressed, int slot = 1);
// An app made the active one (NSWorkspace): `fn` with its process ID, on
// the frame thread. One listener.
void on_app_activated(std::function<void(int pid)> fn);

// ---- Keyboard state
bool shift_held();
// The input source's short name ("EN", "PT"), every one enabled, the
// selected one's index; selecting one by index.
std::string              input_source_short();
std::vector<std::string> input_sources();
int                      input_source_index();
void                     select_input_source(int index);

// ---- Processes
// When a process started (microseconds since the epoch): what tells it from
// a later one given the same ID. 0 for none.
uint64_t process_started(int pid);

// ---- The pointer
// Desktop points (top-left of the main screen).
void pointer_at(double& x, double& y);
// The primary mouse button held down now (a window being dragged, say).
bool mouse_button_down();

// ---- The app itself
std::string app_version();
// Moved to the Trash with its data (the uninstall): after the Dock and the
// login item are put back.
void trash_self();
// Started again (a new process of the same bundle, once this one ended).
void relaunch();
// A file or folder moved to the Trash.
void trash_path(const std::string& path);
// Another process of this app (the same bundle identifier) runs; and that
// one asked to show its settings (it is reopened, as Finder reopens an app).
bool other_instance_running();
void ask_other_instance_for_settings();
// The app opened again while it runs (Finder, Spotlight, `open`): `fn` on
// the frame thread.
void on_reopen(std::function<void()> fn);
// Maczee made the active app (its own windows brought forward), even when
// another app is in front and nothing of maczee's was clicked (the hotkey).
void activate_self();
// The process about to end by Cocoa's quit -- a logout, a shutdown, Activity
// Monitor's Quit, an AppleScript `quit`, DIL's own quit: `fn` on the frame
// thread, before it ends (it waits for `fn`).
void on_will_terminate(std::function<void()> fn);
// SIGTERM, SIGINT or SIGHUP (the terminal it ran from closed) received: `fn`
// on the frame thread (a dispatch source, nothing run inside the signal
// handler).
void on_terminate_signal(std::function<void()> fn);
// macOS is logging out, restarting or shutting down (NSWorkspace's
// will-power-off, heard in the last two minutes: a logout an app cancelled
// is forgotten after that).
bool powering_off();
// A watcher for a crash: a process forked now that waits, asleep, for this
// one to end. Ended with `marker` still there -- a crash, a kill -9: what a
// clean ending removes first -- it opens the app again when this one ran a
// minute or more; sooner (a crash at start, again and again) it puts the
// Dock back as `marker` holds it ("autohide|delay|orientation", as
// dock_state; empty: maczee had not hidden it) and leaves it so.
void watch_for_crash(const std::string& marker);

} // namespace mac
} // namespace mz
