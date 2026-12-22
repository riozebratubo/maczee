// The task buttons: the engine's WindowTracker as one
// model of TaskRow per bar, and what a button does when clicked. Frame thread.
//
// Each bar shows the windows on its own monitor (Winzee's
// showCurrentMonitorAppsOnly, the default), or every window when that is off.
// A minimized window counts as on the monitor it goes back to.
#pragma once

#include "api_tasks.dil.h"
#include "globals.dil.h"

#include "dil/runtime/dil_model.h"

#include "src/mac/compat.h"

#include <string>

namespace mz {
namespace tasks {

// Starts the tracker and the window-icon provider. After settings::load().
void start();
// The buttons' order, saved a second after it changes, written now: maczee
// is ending (app.cpp's wind_down).
void flush();

// The rows of the bar on the monitor named `screen` (DIL's Screen.name: its
// localized name, "DELL U2720Q (2)" after a second alike). The same model for the same name, for the life of the shell.
dil::Model<ui::TaskRow>* rows_for(const std::string& screen);
// The buttons that left that bar, shrinking away (TaskGhost,
// animateButtonOpenClose); out once the bar says their shrinking is done.
dil::Model<ui::TaskGhost>* ghosts_for(const std::string& screen);
void ghosts_gone(const std::string& screen);
// The buttons that came onto that bar, growing in (TaskArrival); out once
// the bar says their growing is done.
dil::Model<ui::TaskArrival>* arrivals_for(const std::string& screen);
void arrivals_done(const std::string& screen);

// Winzee's click: the active window is minimized, any other is brought to
// the front (restored when minimized).
void activate(const std::string& key);
// A bar button picked by other means than its own click (the "+N" menu of
// buttons that do not fit): activate(), but a stack button (stackStyle 1)
// goes to the window of its stack last in front, whose title it shows.
void activate_button(const std::string& key);
// Another instance of the window's app, opening on `screen`'s monitor
// (openAppsOnSameMonitor): Shift+click on its button, the window
// menu's "New window", Win+Shift+digit.
void launch_new(const std::string& key, const std::string& screen);
// The window activate_button goes to: a stack button's (stackStyle 1) window
// last in front, else `key` itself (the "+N" menu's right click).
std::string front_key(const std::string& key);
// A file drag resting on a bar button (bar.dil's taskDrop), as on Windows'
// own taskbar: the button's window (a stack button's, the one last in front)
// restored and brought forward -- never minimized, whatever is in front.
void bring_forward(const std::string& key);
// Windows' mouse hover time (SPI_GETMOUSEHOVERTIME, ms; 400 by default):
// how long such a drag rests on a button before its window comes forward.
int mouse_hover_ms();
// Asks the window to close (WM_SYSCOMMAND SC_CLOSE), as the window menu does.
void close(const std::string& key);
void minimize(const std::string& key);
// The window's app hidden (⌘H), or asked to quit (⌘Q: it may ask to save).
void hide_app(const std::string& key);
void quit_app(const std::string& key);
bool is_minimized(const std::string& key);

// "Force quit", as macOS' Force Quit window offers it: end_task_target
// names the window's app by its process ID and launch time ("<pid>/<time>";
// "" for none: a window not tracked, maczee's own), and end_task ends it --
// only if it is still that process. The end is forced: unsaved work is lost.
std::string end_task_target(const std::string& key);
void        end_task(const std::string& target);

// Drag reorder (reorderTaskButtons): the window `from` put at the place of
// `to` (after it when dragged rightwards/down, before it otherwise). Task
// keys; the order is one for every bar, each showing its own windows of it.
void move(const std::string& from, const std::string& to);

// Stacks (stackTaskButtons, tasks.cpp). The column of stack `id`: its windows
// after the first (one model per stack, for the life of the shell).
dil::Model<ui::TaskRow>* stack_rows(int id);
// `from` dragged onto the middle of `onto`'s button: stacked with it (`onto`
// first). A stack's button brings its whole stack; a window dragged out of a
// column comes alone.
void stack_onto(const std::string& from, const std::string& onto);
// Within a stack: the window put at place `to` (0: the stack's first, its
// button on the bar).
void stack_move(const std::string& key, int to);
// A window dragged out of its stack's column and let go: on the stack's own
// button it becomes the first; over the bar on `screen`, out of the stack
// beside the button under the pointer; elsewhere, out, right after the stack.
void stack_drop(const std::string& key, const std::string& screen);
// "Break the stack": its windows spread on the bar where it was, in its order.
void break_stack(const std::string& key);
// A stack button's menu (stackStyle 1): its first or last window out of the
// stack (beside it, on its side); every window brought forward, the first in
// front; every window minimized; every window asked to close (once the user
// said yes: taskbutton.dil asks).
void stack_pop(const std::string& key, bool first);
void stack_open_all(const std::string& key);
void stack_hide_all(const std::string& key);
void stack_close_all(const std::string& key);
// Whether the pointer is on one of the shell's own popup windows (a stack's
// column is one): what keeps the column open. DIL's hover reached the
// column's entries late or not at all, and it closed under the pointer
// (traced 2026-11-25).
bool pointer_on_own_popup();

// Whether `screen` (Screen.name) is the primary monitor.
bool is_primary(const std::string& screen);

// Where a bar shows a window's button (dp within the bar window, its px per
// dp): the button a stack's column and a key's outline are placed by.
void placed(const std::string& key, const std::string& screen, double x, double y, double w, double h, double ratio);
// Where a bar shows a window's button now, in desktop points (as last told).
bool button_rect(const std::string& key, const std::string& screen, RECT& out);
HWND window_of(const std::string& key);
// Rows made again (their icon sources too): after "Rebuild icon cache".
void refresh_icons();

// A tracked window's app: its bundle's path in lower case; "" for a window
// not tracked.
std::string app_id(HWND hwnd);

} // namespace tasks
} // namespace mz
