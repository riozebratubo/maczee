// The apps menu (Winzee's AppMenuWindow, list layout):
// the Mac's apps (as Launchpad has them: /Applications and the system's) as
// a tree whose folders open in place, the apps pinned to its top (per
// monitor, Winzee's appMenuPinned*), and a search over every app. One menu for the whole shell, opened over the bar it was asked
// from (ui/appsmenu.dil, a frameless tool Window in shell.dil). Frame thread.
//
// The list comes from maczee.db's `app` table at once, then from a scan on a
// worker (engine/app_scanner), run again when something changes in the app
// folders (FSEvents: apps.cpp watch_app_sources).
#pragma once

#include "api_apps.dil.h"
#include "globals.dil.h"

#include "dil/runtime/dil_model.h"

#include <string>
#include <vector>

namespace mz {
namespace apps {

void start();

dil::Model<ui::AppRow>* rows();

// The bar on `screen` (Screen.name) asked: opens there, or closes when open.
void toggle(const std::string& screen);
// The same from the keyboard (the global hotkey, app.cpp): on the screen
// holding that desktop point (points, top-left of the main screen).
void toggle_at(int x, int y);
void close();

void set_query(const std::string& text);
// A row picked: a folder opens or closes, an app starts (and the menu goes).
void activate(const std::string& key);
// The first row's key (Enter in the search box).
std::string first_key();

// Pinned to the menu's top on the monitor it is open on, or taken off.
void pin(const std::string& key);
void unpin(const std::string& key);
bool is_pinned(const std::string& key);
// A task button's window's app (task key) pinned to the menu of the bar's
// monitor (`screen`, Screen.name), and whether it is already.
void pin_window(const std::string& screen, const std::string& task_key);
bool window_pinned(const std::string& screen, const std::string& task_key);
// ...and taken off it (a window's menu's Unpin).
void unpin_window(const std::string& screen, const std::string& task_key);
// An app's name as the menu lists it (Finder's display name), by its bundle
// path; "" when the scan has no such app. A pin's name (pins.cpp).
std::string app_name(const std::string& path);
// A row's app (an "a:" or "p:" key) pinned to the bar of the monitor the
// menu is open on, or taken off it; whether it is, and whether it can be.
bool can_pin_to_bar(const std::string& key);
bool bar_pinned(const std::string& key);
void pin_to_bar(const std::string& key);
void unpin_from_bar(const std::string& key);

// The sidebar: 0 Finder (a window on the home folder), 1 System Settings,
// and the power menu's 10 lock, 11 log out, 12 sleep, 13 restart, 14 shut
// down; the bar's menu: 20 "Run" -- the apps menu opened, its search
// taking the keys (Spotlight cannot be opened by a public API) --, 21
// Activity Monitor; the classic layout's places, 30..36. 15 and 16 (winzee's
// update and shut down / restart) are never offered.
void action(int what);

// Rows made again (their icon sources too): after "Rebuild icon cache".
void refresh_icons();

// "Scan disk for new unregistered apps" (the bar's menu): Mac apps outside
// the app folders (~/Qt's Qt Creator) searched for on a worker, added to
// the menu's list for good, and the user told what was found.
void scan_disk_for_apps();

} // namespace apps
} // namespace mz
