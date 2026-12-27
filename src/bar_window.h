// Maczee's own windows (its bars, the apps menu, the settings window), as
// AppKit has them: found by their title -- a DIL Window's -- and the screen
// they are on, placed, brought forward, watched for losing the keyboard
// (bar_window.mm). Desktop points, the main screen's top-left the origin.
// Frame thread.
#pragma once

#include "src/mac/compat.h"

#include <functional>
#include <string>

namespace mz {

// An NSWindow of this app's (opaque to C++).
using OwnWindow = void*;

// The bar shown on the screen named `screen` (Screen.name). "" (the floating
// bar, dragged anywhere): the one bar shown, when exactly one is. Null when
// there is none.
OwnWindow bar_window(const std::string& screen);
bool      is_bar_window(OwnWindow w);
// The screen the bar for `screen` is on: that screen, or -- the floating bar,
// dragged anywhere -- the one it is on now, for "open on the bar's screen".
// Null when `screen` names none.
HMONITOR  bar_monitor(const std::string& screen);
// The shown window titled `title`; null when there is none.
OwnWindow own_window(const std::wstring& title);
// Calls `shown` (frame thread) once a window titled `title` is shown -- a
// .dil window that show() makes a frame or more later. One wait per title:
// asked again before it came, the newer replaces the older. False never (kept
// for the callers).
bool when_own_window_shown(const std::wstring& title, std::function<void(OwnWindow)> shown);
void stop_waiting_for(const std::wstring& title);

bool own_window_rect(OwnWindow w, RECT& out);
void own_window_move(OwnWindow w, long x, long y);
// Moved and sized at once (desktop points, top-left): the floating bar, whose
// width and thickness nothing else gives its window.
void own_window_place(OwnWindow w, long x, long y, long width, long height);
// Made the key window, maczee the active app (an agent app's window is deaf
// to the keyboard otherwise).
void own_window_front(OwnWindow w);
// `lost` (frame thread) each time `w` stops being the key window -- the apps
// menu closing as another window takes the keyboard. Replaces the one set
// before for `w`; null stops it.
void on_own_window_resigned(OwnWindow w, std::function<void()> lost);
// Rounded corners of `radius` points on a window (the apps menu): its layer
// clipped, its shadow following.
void own_window_round(OwnWindow w, double radius);

// `pressed` (frame thread) each time a right or middle button goes down on
// one of the bars -- the apps menu closing as a bar's menu opens, which takes
// no keyboard from it (winzee's mouse hook on its bars). Watched only while
// set; null stops it. An in-app monitor: it sees this app's own events only.
void on_bar_right_press(std::function<void()> pressed);

// Whether the pointer is on one of the app's popup windows (a stack's column).
bool pointer_on_own_popup();

} // namespace mz
