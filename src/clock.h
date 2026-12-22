// The clock's text and the input-language indicator, as Winzee makes them
// (ApplyClockPattern), with macOS' input sources (clock.cpp). Frame thread.
#pragma once

#include <string>
#include <vector>

namespace mz {
namespace clock {

// Winzee's patterns: time "$hh", "$mm", "$ss"; date "$yyyy", "$yy", "$dd",
// "$mm" (the month). Everything else is kept as it is. Local time, now.
std::string format(const std::string& pattern, bool is_time);

// The input source's language, "EN" / "PT"; "" when unknown.
std::string language();

// The milliseconds until the bars' clock should be read again: to the start
// of the next second when the time's `pattern` shows seconds ("$ss") or
// `seconds` asks for them (the open calendar's time), else to the start of
// the next minute. A few ms past it, so the read lands in the new one.
int ms_to_next_tick(const std::string& pattern, bool seconds);

// Once, at start: the clock's tick begun, and the system's clock, time zone
// and region watched (each change read at once, nudge). The input source
// needs no watch: macOS says when it changes (the tracker hears it, and
// nudges).
void start();
// Another app came in front: the bars nudged only when the input source is
// another one than last seen.
void front_changed();
// The session away (true: another user in front, the screens asleep) or
// back: the clock's tick paused meanwhile, read at once when back.
void set_locked(bool locked);

// The clock and the language indicator read again now, on every bar (one
// Clock.tick): the input language changed, another window came in front
// (each has its own), or the system's time, time zone or region changed.
void nudge();

// The shell's one clock (Clock.tick): moved at each minute's start -- each
// second's while the format shows seconds or a bar asks for them
// (want_seconds: its calendar open) -- for every bar at once; paused while
// the bars are out of sight (set_locked). Started by start().
void want_seconds(bool on);

// The clock's click without useOwnCalendar: Maczee's own calendar all the
// same (macOS has no calendar of its own to open from an app), asked of the
// bar under the pointer (Clock.calendarAsked).
void open_calendar();
// System Settings' Notifications pane (macOS gives no way to open the
// Notification Center itself).
void open_notifications();
// System Settings' Date & Time pane.
void open_date_time_settings();
// winzee's: Windows' flyouts closed when the bar was clicked. macOS closes
// its own menus and panels itself: false always.
bool dismiss_windows_flyout();

// Today in the user's long date format ("Wednesday, 25 November 2026"), and
// the time now with seconds, as Windows formats them. `tick` is the bar's
// clock tick: a binding passing it is worked out again each second.
std::string long_date();
std::string time_with_seconds();

// The enabled input sources, for the indicator's menu (Winzee's
// ShowLangMenu): their names, and which is in use.
std::vector<std::string> languages();
int                      current_language();
// Selects languages()[index] (TISSelectInputSource).
void set_language(int index);
void open_language_settings();

} // namespace clock
} // namespace mz
