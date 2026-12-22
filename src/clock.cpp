#include "src/clock.h"

#include "api_clock.dil.h"
#include "globals.dil.h"
#include "src/mac/system.h"
#include "src/settings.h"

#include "src/store.h"
#include "src/engine/window_tracker.h"   // the screens

#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"

#include <sys/time.h>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <cwchar>

#include <CoreFoundation/CoreFoundation.h>

namespace mz {
namespace clock {

namespace {

void replace_all(std::wstring& s, const wchar_t* token, int value, int digits)
{
    wchar_t buf[16];
    swprintf(buf, 16, L"%0*d", digits, value);
    const size_t n = wcslen(token);
    size_t pos = 0;
    while ((pos = s.find(token, pos)) != std::wstring::npos)
    {
        s.replace(pos, n, buf);
        pos += wcslen(buf);
    }
}

struct Now
{
    tm  t{};
    int ms = 0;
};

Now now()
{
    Now n;
    timeval tv{};
    gettimeofday(&tv, nullptr);
    localtime_r(&tv.tv_sec, &n.t);
    n.ms = (int)(tv.tv_usec / 1000);
    return n;
}

// The region's date formatters, made once for each pair of styles and kept:
// a locale and a formatter were made for every read (each second while a
// calendar is open). A formatter holds the region and the time zone it was
// made with: all of them made again after either changes (forget_formatters,
// from the system's notifications, start()).
struct Formatter
{
    CFDateFormatterStyle date, time;
    CFDateFormatterRef   f;
};
std::vector<Formatter> g_formatters;
// The region's AM and PM, read once (am_pm).
std::wstring g_am, g_pm;
bool         g_am_pm_read = false;

void forget_formatters()
{
    for (const Formatter& x : g_formatters)
        CFRelease(x.f);
    g_formatters.clear();
    g_am_pm_read = false;
}

CFDateFormatterRef formatter(CFDateFormatterStyle date, CFDateFormatterStyle time)
{
    for (const Formatter& x : g_formatters)
        if (x.date == date && x.time == time)
            return x.f;
    CFLocaleRef        loc = CFLocaleCopyCurrent();
    CFDateFormatterRef f   = CFDateFormatterCreate(nullptr, loc, date, time);
    if (loc)
        CFRelease(loc);
    if (f)
        g_formatters.push_back({ date, time, f });
    return f;
}

// A CFString as UTF-8, whatever its length: into a fixed buffer (256 bytes
// for a date, 32 for AM and PM) one that did not fit came back empty -- a
// long date in a script of three bytes a letter is past 256.
std::string utf8_of(CFStringRef s)
{
    if (!s)
        return {};
    if (const char* fast = CFStringGetCStringPtr(s, kCFStringEncodingUTF8))
        return fast;
    const CFIndex len = CFStringGetLength(s);
    std::string  out((size_t)CFStringGetMaximumSizeForEncoding(len, kCFStringEncodingUTF8), '\0');
    CFIndex      used = 0;
    CFStringGetBytes(s, CFRangeMake(0, len), kCFStringEncodingUTF8, '?', false, (UInt8*)out.data(),
                     (CFIndex)out.size(), &used);
    out.resize((size_t)used);
    return out;
}

// Today or now, as the user's region formats it (CFDateFormatter's styles).
std::string cf_format(CFDateFormatterStyle date, CFDateFormatterStyle time)
{
    CFDateFormatterRef f = formatter(date, time);
    if (!f)
        return {};
    CFStringRef s = CFDateFormatterCreateStringWithAbsoluteTime(nullptr, f, CFAbsoluteTimeGetCurrent());
    if (!s)
        return {};
    std::string out = utf8_of(s);
    CFRelease(s);
    return out;
}

std::wstring symbol(CFDateFormatterRef f, CFStringRef which, const wchar_t* fallback)
{
    std::string text;
    if (CFTypeRef v = f ? CFDateFormatterCopyProperty(f, which) : nullptr)
    {
        if (CFGetTypeID(v) == CFStringGetTypeID())
            text = utf8_of((CFStringRef)v);
        CFRelease(v);
    }
    return text.empty() ? fallback : store::widen(text);
}

// The region's AM and PM.
std::wstring am_pm(bool am)
{
    if (!g_am_pm_read)
    {
        CFDateFormatterRef f = formatter(kCFDateFormatterNoStyle, kCFDateFormatterNoStyle);
        g_am         = symbol(f, kCFDateFormatterAMSymbol, L"AM");
        g_pm         = symbol(f, kCFDateFormatterPMSymbol, L"PM");
        g_am_pm_read = true;
    }
    return am ? g_am : g_pm;
}

} // namespace

std::string format(const std::string& pattern, bool is_time)
{
    const Now n = now();
    const tm& t = n.t;
    std::wstring s = store::widen(pattern);
    if (is_time)
    {
        // $hh 24-hour; $HH and $H 12-hour (padded, or not); $ap the region's
        // AM or PM. $HH before $H, which it holds.
        const int h12 = t.tm_hour % 12 == 0 ? 12 : t.tm_hour % 12;
        replace_all(s, L"$hh", t.tm_hour, 2);
        replace_all(s, L"$HH", h12, 2);
        replace_all(s, L"$H", h12, 1);
        replace_all(s, L"$mm", t.tm_min, 2);
        replace_all(s, L"$ss", t.tm_sec, 2);
        if (s.find(L"$ap") != std::wstring::npos)
        {
            const std::wstring ap = am_pm(t.tm_hour < 12);
            for (size_t pos = 0; (pos = s.find(L"$ap", pos)) != std::wstring::npos;)
            {
                s.replace(pos, 3, ap);
                pos += ap.size();
            }
        }
    }
    else
    {
        replace_all(s, L"$yyyy", t.tm_year + 1900, 4);   // before $yy
        replace_all(s, L"$yy", (t.tm_year + 1900) % 100, 2);
        replace_all(s, L"$dd", t.tm_mday, 2);
        replace_all(s, L"$mm", t.tm_mon + 1, 2);
    }
    return store::narrow(s);
}

int ms_to_next_tick(const std::string& pattern, bool seconds)
{
    const Now n = now();
    const bool by_second = seconds || pattern.find("$ss") != std::string::npos;
    const int  left      = by_second ? 1000 - n.ms : (60 - n.t.tm_sec) * 1000 - n.ms;
    return std::max(left, 1) + 5;
}

// ---- The clock's tick (Clock.tick), one for every bar
//
// One chain of dil::after to each second's or minute's start; none while the
// session is away (another user in front, the screens asleep).

namespace {

int  g_seconds_wanted = 0;   // bars showing seconds (their calendar open)
int  g_tick_gen       = 0;   // bumped to drop a wait that is no longer due
bool g_clock_paused   = false;
std::string g_seen_source;   // the input source as last shown

void tick_now();

void schedule_tick()
{
    const int gen = ++g_tick_gen;
    if (g_clock_paused)
        return;
    const int ms = ms_to_next_tick(ui::Cfg::clockTimeFormat(), g_seconds_wanted > 0);
    dil::after(ms, [gen] {
        if (gen == g_tick_gen)
            tick_now();
    });
}

// Every bar's clock and language read again, and the next tick set.
void tick_now()
{
    ui::Clock::set_tick(ui::Clock::tick() + 1);
    schedule_tick();
}

} // namespace

void nudge()
{
    // The input source read here, once, not by every bar at every tick
    // (language()): each change of it nudges (the tracker hears macOS say
    // so; set_language; another app in front).
    g_seen_source = mac::input_source_short();
    if (!g_clock_paused)
        tick_now();
}

void want_seconds(bool on)
{
    const int before  = g_seconds_wanted;
    g_seconds_wanted  = std::max(0, g_seconds_wanted + (on ? 1 : -1));
    if ((before > 0) != (g_seconds_wanted > 0))
        nudge();   // read now, and tick at the new pace
}

void front_changed()
{
    // The input source is the user's, not each window's, on macOS (unless
    // "Automatically switch to a document's input source"): compared, and
    // the bars told only when it is another one.
    if (mac::input_source_short() != g_seen_source)
        nudge();
}

void set_locked(bool locked)
{
    if (g_clock_paused == locked)
        return;
    // The clock's tick paused while nobody sees the bars; back, read at once.
    g_clock_paused = locked;
    if (locked)
        ++g_tick_gen;   // the wait under way is dropped
    else
        nudge();   // the input source too: it may have changed meanwhile
}

// ---- The system's clock, time zone and region changed
//
// The clock is read again at once (it waited for the next minute), in the
// new zone -- localtime_r reads TZ again only after tzset() -- and the
// region's formatters are made again. macOS says so on the process' local
// notification center (NSNotificationCenter's own), on whatever thread made
// the change known: handed to the frame thread.

namespace {

void system_changed(CFNotificationCenterRef, void*, CFStringRef name, const void*, CFDictionaryRef)
{
    const bool zone = name && (CFEqual(name, CFSTR("NSSystemTimeZoneDidChangeNotification")) ||
                               CFEqual(name, kCFTimeZoneSystemTimeZoneDidChangeNotification));
    dil::post([zone] {
        if (zone)
        {
            CFTimeZoneResetSystem();
            tzset();
        }
        forget_formatters();
        nudge();
    });
}

void watch_system_time()
{
    CFNotificationCenterRef c = CFNotificationCenterGetLocalCenter();
    const CFStringRef names[] = { CFSTR("NSSystemClockDidChangeNotification"),
                                  CFSTR("NSSystemTimeZoneDidChangeNotification"),
                                  kCFTimeZoneSystemTimeZoneDidChangeNotification,
                                  kCFLocaleCurrentLocaleDidChangeNotification };
    for (CFStringRef n : names)
        CFNotificationCenterAddObserver(c, &g_formatters, &system_changed, n, nullptr,
                                        CFNotificationSuspensionBehaviorDeliverImmediately);
}

} // namespace

void start()
{
    watch_system_time();
    settings::on_change([](const std::string& key) {
        if (key.empty() || key == "clockTimeFormat")
            nudge();   // read in the new format, ticking each second if it shows them
    });
    g_seen_source = mac::input_source_short();
    tick_now();   // the first read, and the clock's chain of ticks
}

// As last read (nudge): every bar asks at every tick.
std::string language() { return g_seen_source; }

namespace {

// The screen holding a desktop point (points, top-left of the main screen),
// as Screen.name has it; the main one's when none does.
std::string screen_at(double x, double y)
{
    HMONITOR at = engine::monitor_at(x, y);
    if (!at)
        at = engine::primary_monitor();
    return at ? store::narrow(engine::monitor_name(at)) : std::string();
}

} // namespace

// The clock's click without useOwnCalendar (winzee's: Windows' own calendar
// flyout). macOS has no calendar flyout an app can open, so it is Maczee's
// own all the same, on the bar that was clicked: the one under the pointer.
// (calendarAsked("") was asked before: no bar's screen is "", and the click
// did nothing.)
void open_calendar()
{
    double x = 0, y = 0;
    mac::pointer_at(x, y);
    ui::Clock::calendarAsked(screen_at(x, y));
}

void open_notifications()
{
    // macOS has no public way to open the Notification Center: its pane of
    // System Settings instead.
    mac::open_url("x-apple.systempreferences:com.apple.Notifications-Settings.extension");
}

void open_date_time_settings() { mac::open_url("x-apple.systempreferences:com.apple.Date-Time-Settings.extension"); }

// macOS' menus and panels close themselves when another app is clicked:
// nothing of the system's to put away.
bool dismiss_windows_flyout() { return false; }

std::string long_date() { return cf_format(kCFDateFormatterFullStyle, kCFDateFormatterNoStyle); }

std::string time_with_seconds() { return cf_format(kCFDateFormatterNoStyle, kCFDateFormatterMediumStyle); }

std::vector<std::string> languages() { return mac::input_sources(); }

int current_language() { return mac::input_source_index(); }

void set_language(int index)
{
    mac::select_input_source(index);
    nudge();
}

void open_language_settings() { mac::open_url("x-apple.systempreferences:com.apple.Keyboard-Settings.extension"); }

} // namespace clock
} // namespace mz
