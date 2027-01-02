// Pinned apps on the bar: Winzee's pins, in maczee.db
// (store::pins), one model of PinRow per bar. Frame thread.
//
// As Winzee: the pins come before the task buttons, as icons; a click
// launches (a running app keeps its own task button). A pinned group of apps
// -- Winzee's "pinned folder", its PinnedFolder.h token
// "\x01F<name>[\x02<cover>]\x01<child>..." -- shows its cover app's icon and
// opens a menu of its apps. ("Folder" is kept for pins of Finder folders.)
// With pinnedAppsPerMonitor each monitor has its own list (its
// engine::monitor_id), else all share one ("").
//
// A pin is a path: an app's bundle (/Applications/Foo.app), or any file or
// folder. No shortcuts, no AppUserModelIDs, no shell names on macOS: a
// window is known as a pin's by its app's bundle path, or its bundle
// identifier (the same app installed elsewhere).
#pragma once

#include "api_pins.dil.h"
#include "globals.dil.h"

#include "src/store.h"

#include "dil/runtime/dil_model.h"

#include "src/mac/compat.h"

#include <string>
#include <vector>

namespace mz {
namespace pins {

void start();

dil::Model<ui::PinRow>* rows_for(const std::string& screen);
// The apps the menu lists changed (a scan): the pins named after them
// (apps::app_name) are named again.
void names_changed();
// The monitors changed (tasks.cpp, the tracker's on_displays): each bar's
// list read again. A bar is kept by its screen's name (Screen.name, the
// localized name, " (2)" after the second of two alike), which can pass to
// the other screen of two alike as they reconnect: the list is kept by the
// screen's own id (monitor_list), read again here.
void displays_changed();

// The name a monitor's own pinned list (`list`) is kept under, for the bar
// or the apps menu on `screen` (Screen.name): the monitor's own id
// (engine::monitor_id), not its Screen.name, which another screen can take.
// A list still under the Screen.name is moved to it.
std::string monitor_list(store::PinList list, const std::string& screen);

// Opens an app, a document or a folder as Finder does (mac::open_path, off
// the frame thread). `screen` (Screen.name): the bar or menu it was started
// from; with openAppsOnSameMonitor on, its first new window is moved there.
// `open_in`: kept for the pin's options, not used -- macOS opens an app
// with no working folder of the caller's choosing. `place`: its window
// layout (store::pin_place), "" as the app places it. `new_instance`: a
// running app makes another window (its own File > New Window; a second
// copy, open -n, only when it has none) -- a pin's or a task button's
// Shift+click, "New window" -- else a running app is only brought forward.
// `params`: what an app is started with, split as a shell does
// (split_args.h); one already running does not get them.
void launch(const std::string& path, const std::string& screen = {}, const std::string& open_in = {},
            const std::string& place = {}, bool new_instance = false, const std::string& params = {});
// A pinned app (a bar pin, an app of a pinned group): launched with its
// options (store::pin_open_in, pin_place, pin_params; its Options window).
void launch_pin(const std::string& path, const std::string& screen = {});
// A folder opened as a pinned folder is: a Finder window, moved to the bar's
// monitor (openAppsOnSameMonitor) as it comes, brought to the front. Not
// counted as a launch (the apps menu's most used).
void launch_folder(const std::string& path, const std::string& screen);

// The window's program pinned at the end of that bar's list (nothing when it
// is there already).
void pin_window(const std::string& screen, const std::string& task_key);
// The calls a menu (or a drag) makes for a pin name it by its place in the
// saved list and by its token there as the menu saw it (PinRow.token; a
// group's app also by its path): found again where it is now if the list
// changed meanwhile, and nothing done if it is gone. "" for a token: the
// place alone.
void unpin(const std::string& screen, int index, const std::string& token);
// A window's pins on that bar (is_pinned's), groups' apps too: its menu's Unpin.
void unpin_window(const std::string& screen, const std::string& task_key);
// A path (an apps-menu entry: an app bundle; or any file) pinned at the end
// of that bar's list, or every pin of its app taken off; and whether its app
// is pinned there (by path or bundle identifier).
void pin_path(const std::string& screen, const std::string& path);
void unpin_path(const std::string& screen, const std::string& path);
// The same at index `at` of that bar's saved list (-1 or past its end: at
// the end): a file dropped on the bar's pins. False when its app is pinned
// there already (nothing added).
bool pin_path_at(const std::string& screen, const std::string& path, int at);
// "Pin a program...": macOS' Open panel (in /Applications), and the files
// chosen pinned at the end of that bar's list.
void ask_pin_program(const std::string& screen);
bool path_pinned(const std::string& screen, const std::string& path);
// Drag reorder: the pin at `from` put at `to` (indexes of that bar's list).
// Each also by its token (what it was there): found again if the list
// changed meanwhile, nothing done when it is gone.
void move(const std::string& screen, int from, const std::string& from_token, int to, const std::string& to_token);

// Whether the window's program is pinned on that bar (for "Pin" / "Unpin").
bool is_pinned(const std::string& screen, const std::string& task_key);
// ...and the pin it is there ("" none): the first of that bar's pins, a
// group's apps too, that the window runs as. A new window asked from the
// window's button starts as that pin does (tasks.cpp launch_new).
std::string pinned_as(const std::string& screen, const std::string& task_key);

// What pinning a window saves -- the bar's "Pin to taskbar" and the apps
// menu's "Pin to apps menu" alike ("" none: a window not tracked): its
// app's bundle path -- the installed copy, when the app runs translocated
// (Gatekeeper's read-only copy of an app opened from Downloads). macOS has
// no PreventPinning nor relaunch commands: every tracked app may be pinned.
std::string pin_target(const std::string& task_key);
// What starts another instance of the window's app: pin_target's answer
// ("" a window not tracked).
std::string launch_target(const std::string& task_key);
// Whether the window may be pinned at all: any tracked window with an app.
bool can_pin_window(const std::string& task_key);

// Pinned groups (Winzee's pinned folders). A new one and a rename ask for a
// name (Pins.nameAsked: the name window); name_answered() is its OK. Each
// ask has a ticket, and an answer with another ticket than the ask's open
// now is dropped (api_pins.dil).
void ask_new_group(const std::string& screen);
void ask_rename_group(const std::string& screen, int index, const std::string& token);
void name_answered(int ticket, const std::string& text);
// A group's Options window (ui/groupoptions.dil; Pins.groupOptionsAsked):
// whether its popup shows its apps' icons only, in a grid, and the grid's
// columns. group_options_answered() is its OK (ok) or Cancel.
void ask_group_options(const std::string& screen, int index, const std::string& token);
void group_options_answered(int ticket, bool ok, bool icons_only, int columns);
// The bar's groups, by name, in order; move_into_group() takes an app pin
// (its index in the bar's list) into the group_ordinal-th of them -- the one
// named `group_name`, as the menu listed it.
std::vector<std::string> group_names(const std::string& screen);
void move_into_group(const std::string& screen, int app_index, const std::string& app_token, int group_ordinal,
                     const std::string& group_name);
// A group's apps back on the bar as pins of their own, where it was.
void ungroup(const std::string& screen, int index, const std::string& token);
// An app pin dragged onto a group pin (both indexes in the bar's list).
void drop_into_group(const std::string& screen, int app_index, const std::string& app_token, int group_index,
                     const std::string& group_token);
// An app pin dragged onto another app pin: a new group in the latter's place,
// with it first and the app dragged after it.
void group_apps(const std::string& screen, int app_index, const std::string& app_token, int onto_index,
                const std::string& onto_token);
// Files dropped from Finder onto a group's pin (one path a line): added to
// it as its apps, any already pinned on that bar left out. And an app of a
// group dragged in its popup from place `from` to `to` (the group's order).
// The group by its place and its token, the app dragged by its place and
// its path, as the menus' picks name theirs.
void add_files_to_group(const std::string& screen, int group_index, const std::string& group_token,
                        const std::string& files);
void move_in_group(const std::string& screen, int group_index, const std::string& group_token, int from,
                   const std::string& from_path, int to);
// Files dropped onto an app pin (one path a line), opened with it as the
// Dock does (mac::open_path with the files). An app dropped onto its own
// pin is left out. False when the pin takes no files (a folder, a document,
// anything but an app): the bar pins them instead.
bool open_with(const std::string& path, const std::string& files, const std::string& screen);
// One app out of a group, pinned right after it; and a group's cover (the
// icon its pin shows) set to one of its apps.
void take_out_of_group(const std::string& screen, int group_index, const std::string& group_token, int child,
                       const std::string& child_path);
void set_group_cover(const std::string& screen, int group_index, const std::string& group_token, int child,
                     const std::string& child_path);
// A group's icon of its own: a file picked in macOS' Open panel (an app, an
// image, a folder: the icon Finder shows for it), saved as its cover
// "<file>|"; and its cover taken off (the GridView glyph again).
void ask_group_icon(const std::string& screen, int index, const std::string& token);
void reset_group_icon(const std::string& screen, int index, const std::string& token);
// One app of a group unpinned (taken off the bar altogether).
void remove_from_group(const std::string& screen, int group_index, const std::string& group_token, int child,
                       const std::string& child_path);

// A pinned app's Options window (ui/pinoptions.dil; Pins.optionsAsked):
// opened for the path it is pinned as (a bar pin, an app of a group). Its
// options: "Name", its display name (one left as the default, or emptied, is
// saved as none); "Parameters", what it is started with; "Open in", the folder it starts in ("" for its own); "Window",
// its window's layout (`place`, the drop-down's index: as it opens,
// filling the screen, left/right/top/bottom half). options_answered() is its
// OK (ok) or Cancel; browse_open_in() is macOS' folder panel, its pick handed
// back as Pins.openInBrowsed. All by the ask's ticket, as the name window's.
// "Open in" is kept as saved but not offered (canOpenIn false): macOS opens
// an app with no working folder of the caller's choosing.
void ask_options(const std::string& path);
void options_answered(int ticket, bool ok, const std::string& name, const std::string& params,
                      const std::string& open_in, int place);
void browse_open_in(int ticket, const std::string& start);

// Rows made again (their icon sources too): after "Rebuild icon cache".
void refresh_icons();

// After an apps scan: each bar pin (and group app) whose app is gone
// and that `renamed` names a successor for ("" none) takes it, saved so.
void heal(std::string (*renamed)(const std::string&));

// The tracked windows changed (tasks.cpp): the pins that step aside while
// their app runs (pinnedAppsAsButtonsWhenOpen off) follow -- worked out again
// only when the set of running apps changed, not on every title or progress
// step.
void windows_changed();

// Whether the (tracked) window `hwnd` is the pinned app at `path`: its app's
// bundle path is the pin's, or both have the same bundle identifier (one
// app installed at two places; Safari runs from a system cryptex, not from
// /Applications). Read once per path.
bool runs_as(const std::string& path, HWND hwnd);

// On a disk that answers at once: not a network share (/Network, /net) or a
// removable volume (under /Volumes), which could keep the frame thread
// waiting a timeout when slow or gone -- nothing is read from those but the
// path itself. Any case (tasks.cpp's keys are in lower case).
bool quick_path(const std::string& path);

// `hwnd` restored if minimized (its app unhidden) and put in front, its app
// made the active one (engine::window_activate): a launch's new window, a
// stack's "Open all".
void bring_to_front(HWND hwnd);

} // namespace pins
} // namespace mz
