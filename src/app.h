// Maczee as a whole: start-up and ending, and what reaches macOS for it --
// the Dock, the apps menu's hotkey, the login item. Frame thread.
#pragma once

#include <string>

namespace mz {
namespace app {

// Before Application::run(): one Maczee at a time, the app's own window kept
// hidden (the bars are Window elements of their own), maczee.db opened, the
// modules started.
void start();

// The bars are docked (shell.dil): the Dock is put out of sight (hideDock).
void bars_up(int bars);

// Ends maczee for real (the bar menu's Exit, SIGTERM): the Dock comes back.
void quit();

// Ends maczee and starts it again ("Restart Maczee"): the Dock stays hidden.
void restart();

// Maczee's dp as desktop points: DIL's dp are Theme.desktopScale points
// (shell.dil sets it from Cfg.uiScale), for the windows placed from here.
double dp_points(double dp);

// Shows the settings window, in front (the bar's menu, the apps menu).
void open_settings();
// winzee's "Rebuild icon cache": every icon drawn afresh.
void rebuild_icons();

// The hidden Dock (hideDock) shown, or hidden again: auto-hide switched off
// and on at once. Shown, it hides by itself once another app is made active
// (one picked in it). Host.dockShown follows.
void toggle_dock();

// System Settings' Accessibility pane, maczee asking to be listed there.
void ask_window_access();
// Asks, then takes Maczee off this Mac.
void uninstall();

// The floating bar (position 4), placed and moved by its window directly.
// place_floating_bar puts it at floatX, floatY (desktop points), floatWidth
// wide and the bar's thickness tall; move_floating_bar shifts it by (dx, dy)
// and keeps its place in floatX and floatY.
void place_floating_bar(const std::string& screen, double ratio);
void move_floating_bar(const std::string& screen, double dx, double dy, double ratio, bool save);

} // namespace app
} // namespace mz
