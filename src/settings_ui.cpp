#include "src/settings_ui.h"

#include "src/engine/fuzzy.h"            // fold (the search)
#include "src/engine/window_tracker.h"   // the window's button
#include "src/model_sync.h"
#include "src/settings.h"
#include "src/tr.h"

#include "dil/runtime/dil.h"
#include "dil/runtime/dil_log.h"

#include "src/mac/system.h"
#include "src/store.h"

#include <locale.h>
#include <xlocale.h>   // strtod_l (parse_tenths)

#include <algorithm>
#include <cstdint>   // INT32_MIN (parse_tenths)
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

namespace mz {
namespace settings_ui {

namespace {

// One row of the window. `choices`: a number shown as a drop-down, '|' between
// the names (the stored number is the index). `live` false: Winzee has it and
// maczee keeps it, but nothing uses it yet -- shown dimmed, saying so.
// `parent`: a switch this one depends on, shown indented under it.
// `tenths`: an int kept in tenths, shown with one decimal.
// `themeAtMin`: the number's lowest value means "the theme's own", shown as "Default".
// `firstChoice`: the stored number of the drop-down's first entry (the setting's
// lowest value, when it is not 0), and `choiceStep` from one entry to the next.
struct Ui
{
    const char* key;
    const char* category;
    const char* label;
    const char* hint;
    const char* choices     = nullptr;
    bool        live        = true;
    const char* parent      = nullptr;
    bool        tenths      = false;
    bool        themeAtMin  = false;
    int         firstChoice = 0;
    int         choiceStep  = 1;
};

const Ui kUi[] = {
    // ---- macOS (maczee's own: src/app.cpp, src/workarea.cpp)
    { "hideDock", WZ_TR_NOOP("macOS"), WZ_TR_NOOP("Hide the Dock"), WZ_TR_NOOP("While the bars are up the Dock stays out of sight: auto-hidden, shown when you ask (the bar's menu, keys of your own, or its edge). Exit puts back the Dock you had.") },
    { "dockPosition", WZ_TR_NOOP("macOS"), WZ_TR_NOOP("The Dock's edge"), WZ_TR_NOOP("Where the hidden Dock waits."), WZ_TR_NOOP("Bottom|Left|Right"), true, "hideDock" },
    { "dockReveal", WZ_TR_NOOP("macOS"), WZ_TR_NOOP("Show the Dock at its edge"), WZ_TR_NOOP("Hold the pointer at the Dock's edge this long and it shows, as an auto-hidden Dock does. Never: only Show the Dock (the bar's menu, or its keys) brings it."), WZ_TR_NOOP("Never|After 0.5 s|After 1 s|After 2 s"), true, "hideDock" },
    { "dockHotkey", WZ_TR_NOOP("macOS"), WZ_TR_NOOP("Show the Dock keys"), WZ_TR_NOOP("Show the hidden Dock, and hide it again: as the apps menu keys are written (\"ctrl+opt+d\"). It hides by itself once you pick an app in it. Empty: none."), nullptr, true, "hideDock" },
    { "keepWindowsOffBar", WZ_TR_NOOP("macOS"), WZ_TR_NOOP("Keep windows off the bar"), WZ_TR_NOOP("macOS keeps no room for a bar: a window moved or zoomed over it is moved off it, and made smaller when it must be. Needs the Accessibility permission.") },
    { "appsHotkey", WZ_TR_NOOP("macOS"), WZ_TR_NOOP("Apps menu keys"), WZ_TR_NOOP("Modifiers and a key, joined by +: ctrl, opt, shift, cmd; a letter, a digit, space, f1 to f19. \"opt+space\", \"ctrl+cmd+a\". Empty: none.") },
    { "launchAtLogin", WZ_TR_NOOP("macOS"), WZ_TR_NOOP("Open at login"), WZ_TR_NOOP("Maczee starts as you log in (System Settings > General > Login Items lists it).") },

    // ---- Taskbar
    { "uiScale", WZ_TR_NOOP("Bar"), WZ_TR_NOOP("Size"), WZ_TR_NOOP("How large Maczee draws everything -- the bars, their icons and text, the menus, the settings -- as a share of its usual size."), WZ_TR_NOOP("50 %|55 %|60 %|65 %|70 %|75 %|80 %|85 %|90 %|95 %|100 %|105 %|110 %|115 %|120 %|125 %|130 %|135 %|140 %|145 %|150 %|155 %|160 %|165 %|170 %|175 %|180 %|185 %|190 %|195 %|200 %|205 %|210 %|215 %|220 %|225 %|230 %|235 %|240 %|245 %|250 %"), true, nullptr, false, false, 50, 5 },
    { "thickness", WZ_TR_NOOP("Bar"), WZ_TR_NOOP("Thickness"), WZ_TR_NOOP("How tall the bar is. It grows with Size.") },
    { "position", WZ_TR_NOOP("Bar"), WZ_TR_NOOP("Position"), WZ_TR_NOOP("Which edge of the screen the bar sits on, or Floating: a bar windows are not kept off, moved by dragging an empty spot (on the main screen only)."), WZ_TR_NOOP("Top|Bottom|Left|Right|Floating") },
    { "taskbarMonitorMode", WZ_TR_NOOP("Bar"), WZ_TR_NOOP("Bars on"), WZ_TR_NOOP("A bar on every screen, or on the main one only (which then shows every window)."), WZ_TR_NOOP("All screens|The main screen") },
    { "showCurrentMonitorAppsOnly", WZ_TR_NOOP("Bar"), WZ_TR_NOOP("Each bar shows its own screen's windows"), WZ_TR_NOOP("Off: every bar shows every window.") },
    { "showAppMenuOnAllMonitors", WZ_TR_NOOP("Bar"), WZ_TR_NOOP("Apps menu button on every bar"), WZ_TR_NOOP("Off: only the main screen's bar has it (its keys still open the menu anywhere).") },
    { "openAppsOnSameMonitor", WZ_TR_NOOP("Bar"),WZ_TR_NOOP("Open apps on the bar's screen"), WZ_TR_NOOP("An app started from a bar or the apps menu opens on that screen (apps that remember their own place keep it).") },
    { "showTitlesOnVertical", WZ_TR_NOOP("Bar"), WZ_TR_NOOP("Titles on a vertical bar"), WZ_TR_NOOP("Left or right: the windows' titles beside their icons (the bar as wide as below); off, icons only."), nullptr, true },
    { "leftRightHeight", WZ_TR_NOOP("Bar"), WZ_TR_NOOP("Width when on the left or right"), WZ_TR_NOOP("With titles shown on a vertical bar."), nullptr, true, "showTitlesOnVertical" },
    { "floatWidth", WZ_TR_NOOP("Bar"), WZ_TR_NOOP("Floating bar width"), WZ_TR_NOOP("Drag the bar by an empty spot to move it."), nullptr, true },

    // ---- Buttons
    { "maxButtonWidth", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Widest button"), WZ_TR_NOOP("Task buttons share the bar's room, each at most this wide.") },
    { "minButtonWidth", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Narrowest button"), WZ_TR_NOOP("Below about an icon and a few letters, only the icon shows.") },
    { "appButtonIconSize", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Icon size"), WZ_TR_NOOP("The task buttons' icons, kept within the bar: a larger size than fits shows at the largest that does. Pinned apps have their own.") },
    { "taskButtonSpacing", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Gap between buttons"), WZ_TR_NOOP("In pixels.") },
    { "adaptiveButtonSizes", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Adaptive sizes when adding or closing windows"), WZ_TR_NOOP("While the mouse is on the task buttons, closing a window leaves the others their width, so the next button slides in under the mouse; they spread out once the mouse leaves the bar. A window opened still makes them narrower if it must. Off: they resize at once.") },
    { "animateTaskButtons", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Animate task buttons"), WZ_TR_NOOP("The buttons slide to their new places and sizes as windows open and close. Off: they jump there.") },
    { "taskButtonAnimationMs", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Animation time"), WZ_TR_NOOP("How long the buttons take to slide, in milliseconds."), nullptr, true, "animateTaskButtons" },
    { "animateButtonOpenClose", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Animate opening and closing windows"), WZ_TR_NOOP("A window's button grows in as it opens and shrinks away as it closes. Off: it appears and disappears at once.") },
    { "buttonOpenCloseMs", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Open and close time"), WZ_TR_NOOP("How long a button takes to grow in or shrink away, in milliseconds; the buttons after it move over the same time."), nullptr, true, "animateButtonOpenClose" },
    // Window previews (showThumbnails, src/thumbs.mm) are built but not offered
    // for now (the user's choice, 2026-12-03): off, and no row here.
    { "menuGap", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Menu gap from the bar"), WZ_TR_NOOP("How far from the bar the menus of buttons, pins and the language open. The bar's own right-click menu opens at the mouse, kept this far from the bar too.") },
    { "middleClickClose", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Middle click closes the window"), "" },
    { "reorderTaskButtons", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Reorder task buttons by dragging"), WZ_TR_NOOP("The buttons stay in the order you give them, whatever order macOS lists the windows in; a new window's button goes at the end. Off: the order they opened in.") },
    { "stackTaskButtons", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Stack buttons"), WZ_TR_NOOP("Drag a button onto the middle of another and hold it there a moment to stack them: the stack's windows come out in a column while the mouse is on it. A right click breaks it."), nullptr, true, "reorderTaskButtons" },
    { "stackStyle", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("A stack shows"), WZ_TR_NOOP("On the bar, its first window's button (a click is that window's; the others in the column), or a stack button named after the window last in front (a click opens the column, with every window in it)."), WZ_TR_NOOP("Its first window|A stack button"), true, "stackTaskButtons" },
    { "stackOpenDelay", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Stack opens after"), WZ_TR_NOOP("How long the mouse rests on a stack before its column opens, in milliseconds."), nullptr, true, "stackTaskButtons" },
    { "keepAppOrder", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Keep each app's place"), WZ_TR_NOOP("A new window goes beside its app's other buttons; an app opened again goes where you last left its buttons (remembered between runs)."), nullptr, true, "reorderTaskButtons" },
    { "buttonOutlineRadius", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Corner radius"), WZ_TR_NOOP("Of the task buttons, the pinned apps' and the bar's other highlights. Default: the theme's own (10); a number overrides it."), nullptr, true, nullptr, false, true },
    { "showMinimizedIndicator", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Mark minimized windows"), "" },
    { "minimizedIndicatorType", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("How"), WZ_TR_NOOP("A small bar under the button, or the button dimmed."), WZ_TR_NOOP("A small bar|The button dimmed"), true, "showMinimizedIndicator" },
    { "minimizedIndicatorW", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Bar width"), "", nullptr, true, "showMinimizedIndicator" },
    { "minimizedIndicatorH", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Bar height"), "", nullptr, true, "showMinimizedIndicator" },
    { "minimizedIndicatorDim", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Dimmed by (%)"), "", nullptr, true, "showMinimizedIndicator" },
    { "showRightClickGap", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Gap for right clicks"), WZ_TR_NOOP("Some empty bar left before the clock, to right-click for the bar's menu however many buttons there are.") },
    { "showSeparators", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Separators"), WZ_TR_NOOP("Thin lines after the pinned apps and before the clock.") },
    { "separatorColor", WZ_TR_NOOP("Buttons"), WZ_TR_NOOP("Separator colour"), WZ_TR_NOOP("Left at its default, a light bar shows a softer line in the theme's colours."), nullptr, true, "showSeparators" },

    // ---- Pinned
    { "pinnedAppsPerMonitor", WZ_TR_NOOP("Pinned"), WZ_TR_NOOP("Each screen has its own pinned apps"), WZ_TR_NOOP("Off: one list on every bar.") },
    { "showPinnedAppsAsButtons", WZ_TR_NOOP("Pinned"), WZ_TR_NOOP("Pinned apps look like buttons"), WZ_TR_NOOP("A button's background behind each pinned icon.") },
    { "pinnedIconSize", WZ_TR_NOOP("Pinned"), WZ_TR_NOOP("Icon size"), WZ_TR_NOOP("The pinned apps' icons, kept within the bar.") },
    { "pinnedSpacing", WZ_TR_NOOP("Pinned"), WZ_TR_NOOP("Gap between pinned apps"), WZ_TR_NOOP("In pixels.") },
    { "pinnedAppsAsButtonsWhenOpen", WZ_TR_NOOP("Pinned"), WZ_TR_NOOP("Keep a pin while its app runs"), WZ_TR_NOOP("Off: a pinned app's pin steps aside while it has a window open (its button stands for it).") },
    // ---- Tray and clock
    { "showLangIndicator", WZ_TR_NOOP("Clock"), WZ_TR_NOOP("Show the input language"), WZ_TR_NOOP("Clicked: the input sources, to switch.") },
    { "showClock", WZ_TR_NOOP("Clock"), WZ_TR_NOOP("Show the clock"), WZ_TR_NOOP("Clicked: the calendar.") },
    { "clockTimeFormat", WZ_TR_NOOP("Clock"), WZ_TR_NOOP("Time"), WZ_TR_NOOP("$hh hours (24-hour), $HH or $H hours (12-hour, with or without a leading zero), $mm minutes, $ss seconds, $ap AM or PM (as your region writes it)."), nullptr, true, "showClock" },
    { "clockDateFormat", WZ_TR_NOOP("Clock"), WZ_TR_NOOP("Date"), WZ_TR_NOOP("$dd day, $mm month, $yyyy or $yy year."), nullptr, true, "showClock" },
    { "clockTimeFontSize", WZ_TR_NOOP("Clock"), WZ_TR_NOOP("Time size (pt)"), "", nullptr, true, "showClock" },
    { "clockDateFontSize", WZ_TR_NOOP("Clock"), WZ_TR_NOOP("Date size (pt)"), "", nullptr, true, "showClock" },
    { "clockTimeColor", WZ_TR_NOOP("Clock"), WZ_TR_NOOP("Time colour"), WZ_TR_NOOP("Left at its default, a light bar shows the time in the theme's text colour."), nullptr, true, "showClock" },
    { "clockDateColor", WZ_TR_NOOP("Clock"), WZ_TR_NOOP("Date colour"), WZ_TR_NOOP("Left at its default, a light bar shows the date in the theme's dimmed text colour."), nullptr, true, "showClock" },
    { "clockWidth", WZ_TR_NOOP("Clock"), WZ_TR_NOOP("Width"), "", nullptr, true, "showClock" },
    { "clockLineSpacing", WZ_TR_NOOP("Clock"), WZ_TR_NOOP("Line spacing"), WZ_TR_NOOP("Between the time and the date; below 0 the lines draw closer."), nullptr, true, "showClock" },

    // ---- Apps menu
    { "appMenuOpenOn", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("The keys open it on"), WZ_TR_NOOP("The screen of the window in front, or where the mouse is."), WZ_TR_NOOP("The window in front's screen|The mouse's screen") },
    { "appMenuLayout", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Layout"), WZ_TR_NOOP("The list (folders open in place, as a tree), a grid of tiles (a folder's tile opens it), or classic: two columns, the folders you use at the right."), WZ_TR_NOOP("List|Grid|Classic|Classic, rounded") },
    { "appMenuGridCols", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Grid columns"), WZ_TR_NOOP("Tiles across the grid."), nullptr, true },
    { "appMenuGridRows", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Grid rows"), WZ_TR_NOOP("Tiles down the grid before it scrolls."), nullptr, true },
    { "appMenuClassicPanelWidth", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Classic: right column width"), WZ_TR_NOOP("In pixels."), nullptr, true },
    { "appMenuClassicShowDocuments", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Classic: Documents"), "", nullptr, true },
    { "appMenuClassicShowPictures", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Classic: Pictures"), "", nullptr, true },
    { "appMenuClassicShowMusic", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Classic: Music"), "", nullptr, true },
    { "appMenuClassicShowDownloads", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Classic: Downloads"), "", nullptr, true },
    { "appMenuClassicShowRecentItems", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Classic: Recent items"), "", nullptr, true },
    { "appMenuClassicShowThisPC", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Classic: Computer"), "", nullptr, true },
    { "appMenuClassicShowControlPanel", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Classic: Applications"), "", nullptr, true },
    { "appMenuClassicShowShutDown", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Classic: Shut down"), WZ_TR_NOOP("The Shut down button at the bottom of the right column. Off, Shut down is in the menu of the arrow beside it, with the other power choices."), nullptr, true },
    { "appMenuCorners", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Corners"), WZ_TR_NOOP("Default: the theme's rounding."), WZ_TR_NOOP("Default (8 px)|Small (4 px)|Square") },
    { "appMenuFlattenMode", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Folders"), WZ_TR_NOOP("Folders of apps (Utilities, a maker's) opening in place, or every app in one list."), WZ_TR_NOOP("Folders|One list"), true, nullptr, false, false, 1 },
    { "appMenuPinnedPerMonitor", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Each screen has its own menu pins"), "" },
    { "appMenuWidth", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Width"), "" },
    { "appMenuMaxHeight", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Height"), "" },
    { "appMenuEntryHeight", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Row height"), "" },
    { "appMenuFontSize", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Text size"), WZ_TR_NOOP("Every layout: the list, the grid's tiles, classic's columns, the search box."), nullptr, true, nullptr, true },
    { "appMenuPadding", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Padding"), "" },
    { "appMenuMargin", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Gap from the bar"), WZ_TR_NOOP("How far from the bar the menu opens.") },
    { "appMenuSearchEnabled", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Search box"), "" },
    { "appMenuSearchFuzzy", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Partial matches"), WZ_TR_NOOP("\"vsc\" finds Visual Studio Code."), nullptr, true, "appMenuSearchEnabled" },
    { "appMenuSearchSystem", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Find System Settings pages and system tools"), WZ_TR_NOOP("After the apps: the pages of System Settings and macOS' own tools, by their names and the words they are known by (\"task manager\" finds Activity Monitor)."), nullptr, true, "appMenuSearchEnabled" },
    { "appMenuSidebarEnabled", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Sidebar"), WZ_TR_NOOP("Finder, System Settings and Power, at the left.") },
    { "appMenuSidebarWidth", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Sidebar width"), "", nullptr, true, "appMenuSidebarEnabled" },
    { "appMenuSidebarShowExplorer", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Finder"), "", nullptr, true, "appMenuSidebarEnabled" },
    { "appMenuSidebarShowSettings", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("System Settings"), "", nullptr, true, "appMenuSidebarEnabled" },
    { "appMenuSidebarShowPower", WZ_TR_NOOP("Apps menu"), WZ_TR_NOOP("Power"), "", nullptr, true, "appMenuSidebarEnabled" },

    // ---- Appearance
    { "barFontSize", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Bar text size"), WZ_TR_NOOP("The bar's texts: task titles, the language. The clock has its own."), nullptr, true, nullptr, true },
    { "fontSize", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Text size"), WZ_TR_NOOP("Maczee's windows and menus: this window, the bar's menus, tooltips. The apps menu has its own."), nullptr, true, nullptr, true },
    { "hideTooltips", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Hide tooltips"), WZ_TR_NOOP("No tooltips on the bar's buttons and pins, nor in the apps menu.") },
    { "hideTaskbarTooltips", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Hide tooltips on the bar"), WZ_TR_NOOP("Only on the bar itself: its task buttons and pinned apps. The apps menu, a stack's column and a pinned group's popup keep theirs.") },
    { "hideTaskButtonTooltips", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Hide tooltips on app buttons"), WZ_TR_NOOP("Only the windows' buttons on the bar (the title of one too narrow to show it). Pinned apps keep theirs.") },
    { "hidePinnedTooltips", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Hide tooltips on pinned apps"), WZ_TR_NOOP("Only the pinned apps and groups on the bar (their names). Task buttons keep theirs.") },
    { "theme", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Theme"), WZ_TR_NOOP("Colour presets. Every colour comes from two: the bar's and the accent. macOS: its own light or dark mode and accent colour, followed as they change."), WZ_TR_NOOP("Default|Light|Ocean|Forest|Sunset|Midnight|Rose|Nord|Slate|Mocha|Custom|macOS") },
    { "customThemeTaskbar", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Custom theme: bar"), WZ_TR_NOOP("Used by the Custom theme.") },
    { "customThemeAccent", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Custom theme: accent"), WZ_TR_NOOP("Used by the Custom theme.") },
    { "useCustomTaskbarColor", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Own bar colour"), WZ_TR_NOOP("Over any theme: the bar's colour only, the rest still the theme's.") },
    { "customTaskbarColor", WZ_TR_NOOP("Appearance"), WZ_TR_NOOP("Bar colour"), "", nullptr, true, "useCustomTaskbarColor" },

    // ---- Shortcuts
    { "shiftClickNewInstance", WZ_TR_NOOP("Shortcuts"), WZ_TR_NOOP("Shift+click: a new instance"), WZ_TR_NOOP("Shift held while clicking a task button opens another instance of its app.") },
};

constexpr size_t kUiCount = sizeof kUi / sizeof kUi[0];

std::unique_ptr<dil::VecModel<ui::SettingRow>> g_rows;
std::string                                    g_category = "Bar";
std::string                                    g_search;

// The choices, translated as the one text they are extracted as
// ("Top|Bottom|..."; a translation keeps the '|'s): the stored number is the
// index, whatever the words.
std::vector<std::string> split(const char* source)
{
    std::vector<std::string> out;
    if (!source)
        return out;
    const std::string shown = tr(source);
    const char*       p     = shown.c_str();
    while (true)
    {
        const char* bar = strchr(p, '|');
        out.emplace_back(p, bar ? (size_t)(bar - p) : strlen(p));
        if (!bar)
            break;
        p = bar + 1;
    }
    return out;
}

// Text as the search compares it: every letter's case (a translation's "É"
// too: the bytes' tolower folded only A-Z, 2026-11-29 review) and its accents
// aside -- "configuracao" finds "configuração", as the apps menu's search
// finds an app (engine::fold, 2026-12-01). UTF-8 in and out.
std::string lower(const std::string& s)
{
    return s.empty() ? s : store::narrow(engine::fold(store::widen(s)));
}

ui::SettingRow row_of(const Ui& u)
{
    ui::SettingRow r;
    r.key    = u.key;
    // The table's words are its source texts: shown translated (src/tr.h).
    r.label  = tr(u.label);
    r.hint   = u.hint[0] ? tr(u.hint) : std::string();
    if (!u.live)
        r.hint += (r.hint.empty() ? "" : " ") + tr("Not used by Maczee yet.");
    r.live   = u.live;
    r.sub    = u.parent != nullptr;
    r.tenths = u.tenths;
    r.themeAtMin = u.themeAtMin;
    r.choices = split(u.choices);
    switch (settings::kind(u.key))
    {
    case settings::Bool:
        r.kind = ui::SettingKind::OnOff;
        r.on   = settings::b(u.key);
        break;
    case settings::Int:
        r.kind = u.choices ? ui::SettingKind::Choice : ui::SettingKind::Number;
        r.num  = u.choices ? (settings::i(u.key) - u.firstChoice) / u.choiceStep : settings::i(u.key);   // a drop-down's index
        break;
    case settings::Text:
        r.kind = ui::SettingKind::TextEntry;
        r.text = settings::s(u.key);
        break;
    case settings::Color:
        r.kind = ui::SettingKind::ColourEntry;
        r.text = settings::s(u.key);
        break;
    }
    if (r.kind == ui::SettingKind::Number)
    {
        settings::range(u.key, r.min, r.max);
    }
    r.changed = !settings::is_default(u.key);
    return r;
}

// Every switch above it is on: its parent's, and that one's own parent's --
// a row under a row that is itself hidden showed with the direct parent alone
// asked (the stack's style with reordering off).
bool shown_under_parent(const Ui& u)
{
    if (!u.parent)
        return true;
    if (!settings::b(u.parent))
        return false;
    for (const Ui& p : kUi)
        if (strcmp(p.key, u.parent) == 0)
            return &p != &u && shown_under_parent(p);
    return true;
}

// The search's words, as lower() compares them.
std::vector<std::string> search_words(const std::string& search)
{
    std::vector<std::string> out;
    const std::string        all = lower(search);
    for (size_t at = all.find_first_not_of(" \t"); at != std::string::npos;)
    {
        const size_t end = all.find_first_of(" \t", at);
        out.push_back(all.substr(at, end == std::string::npos ? end : end - at));
        at = end == std::string::npos ? end : all.find_first_not_of(" \t", end);
    }
    return out;
}

// Whether the window shows (window_shown, window_hidden): the rows are made
// again on a setting's change only then -- and as it shows.
bool g_shown = false;

// What the search reads of each row of kUi: its label, hint and category
// folded, as the table has them and translated -- made once per language,
// not for every row at every key typed.
std::vector<std::vector<std::string>> g_search_texts;   // parallel to kUi
uint32_t                              g_search_texts_language = 0;

const std::vector<std::string>& search_texts(size_t i)
{
    const uint32_t language = dil::i18n::version() + 1;   // 0: not made yet
    if (g_search_texts.size() != kUiCount || g_search_texts_language != language)
    {
        g_search_texts.assign(kUiCount, {});
        for (size_t k = 0; k < kUiCount; ++k)
            for (const char* text : { kUi[k].label, kUi[k].hint, kUi[k].category })
                if (text[0])
                {
                    g_search_texts[k].push_back(lower(text));
                    g_search_texts[k].push_back(lower(tr(text)));
                }
        g_search_texts_language = language;
    }
    return g_search_texts[i];
}

void refresh()
{
    if (!g_rows)
        return;
    std::vector<ui::SettingRow>    want;
    const std::vector<std::string> words = search_words(g_search);
    for (size_t i = 0; i < kUiCount; ++i)
    {
        const Ui& u = kUi[i];
        if (!settings::has(u.key))
            continue;
        if (words.empty())
        {
            if (g_category != u.category || !shown_under_parent(u))
                continue;
        }
        else
        {
            // Every word typed in its label, hint or category, as shown
            // (translated) or in the source's words. The text typed was
            // looked for whole: "dock hide" found nothing, nor did "clock "
            // for the space after it (winzee 2026-12-11 review, h).
            const auto& texts = search_texts(i);
            if (!std::all_of(words.begin(), words.end(), [&](const std::string& word) {
                    return std::any_of(texts.begin(), texts.end(),
                                       [&](const std::string& text) { return text.find(word) != std::string::npos; });
                }))
                continue;
        }
        want.push_back(row_of(u));
    }
    // Row by row (src/model_sync.h): a switch that shows or hides the settings
    // under it inserts or removes their rows, and the list keeps its scroll
    // position and the controls their state -- assigning the whole list made
    // it again, at the top. Another category is a wholly new list: one assign.
    sync_rows(*g_rows, want);
}

} // namespace

void start()
{
    g_rows = std::make_unique<dil::VecModel<ui::SettingRow>>();
    refresh();
    settings::on_change([](const std::string&) {
        if (g_shown)
            refresh();
    });
}

dil::Model<ui::SettingRow>* rows() { return g_rows.get(); }

std::vector<std::string> categories()
{
    std::vector<std::string> out;
    for (const auto& u : kUi)
        if (std::find(out.begin(), out.end(), u.category) == out.end())
            out.emplace_back(u.category);
    out.emplace_back(WZ_TR_NOOP("Permissions"));   // macOS' permissions Maczee uses, and their state
    out.emplace_back(WZ_TR_NOOP("Backup"));   // export / import, a page of its own as Reset
    out.emplace_back(WZ_TR_NOOP("Reset"));   // a page of its own: a button under the list read as resetting the page in view
    out.emplace_back(WZ_TR_NOOP("About"));
    return out;
}

void show_category(const std::string& name)
{
    g_category = name;
    refresh();
}

void check_permissions()
{
    const bool screen = mac::screen_capture_granted_now();
    if (screen != ui::SettingsUi::screenAllowed())
        ui::SettingsUi::set_screenAllowed(screen);
    int login = 0;
    if (ui::Cfg::launchAtLogin())
    {
        const int s = mac::login_item_status();
        login = s == 1 ? 1 : s == 2 ? 2 : 3;
    }
    if (login != ui::SettingsUi::loginItem())
        ui::SettingsUi::set_loginItem(login);
    // Accessibility: the tracker watches it into Host.windowAccess.
}

void ask_permission(const std::string& which)
{
    if (which == "accessibility")
        engine::accessibility_trusted(true);   // listed in the pane, macOS' prompt once
    else if (which == "screen")
        mac::screen_capture_allowed(true);     // likewise
    else if (which == "login")
    {
        settings::set_bool("launchAtLogin", true);   // registers it, when it was off (app.cpp)
        // On already and still not registered (a registration that failed):
        // registered now. Not when it waits for the user's approval -- it is
        // registered then, and asking again only failed; the pane opened
        // below is where it is approved.
        if (mac::login_item_status() == 0)
            mac::set_login_item(true);
    }
    open_permission_pane(which);
    check_permissions();
}

void open_permission_pane(const std::string& which) { mac::open_privacy_pane(which); }

void search(const std::string& text)
{
    g_search = text;
    refresh();
}

void set_bool(const std::string& key, bool v)
{
    settings::set_bool(key.c_str(), v);
}
void set_int(const std::string& key, int v)
{
    // A drop-down says its index: the stored number is firstChoice on, by choiceStep.
    for (const Ui& u : kUi)
        if (u.choices && key == u.key)
        {
            v = u.firstChoice + v * u.choiceStep;
            break;
        }
    settings::set_int(key.c_str(), v);
}
void set_text(const std::string& key, const std::string& v) { settings::set_text(key.c_str(), v); }

void set_color(const std::string& key, uint32_t abgr)
{
    const uint32_t r = abgr & 0xFF, g = (abgr >> 8) & 0xFF, b = (abgr >> 16) & 0xFF;
    settings::set_color(key.c_str(), (r << 16) | (g << 8) | b);
}

void reset_all() { settings::reset_all(); }

void reset(const std::string& key)
{
    if (settings::has(key.c_str()))
        settings::reset(key.c_str());
}

ui::SettingsPage page_of(const std::string& category)
{
    // By the names categories() gives them.
    if (category == "Permissions")
        return ui::SettingsPage::Permissions;
    if (category == "Backup")
        return ui::SettingsPage::Backup;
    if (category == "Reset")
        return ui::SettingsPage::Reset;
    if (category == "About")
        return ui::SettingsPage::About;
    return ui::SettingsPage::List;
}

std::string tenths_text(int v)
{
    char buf[32];
    // The sign apart: -5 is "-0.5" (v / 10 is 0, and lost it).
    const long long a = v < 0 ? -(long long)v : v;
    snprintf(buf, sizeof buf, "%s%lld.%lld", v < 0 ? "-" : "", a / 10, a % 10);
    return buf;
}

int parse_tenths(const std::string& text)
{
    std::string t = text;
    std::replace(t.begin(), t.end(), ',', '.');
    // Read with a '.' whatever the process' locale (as backup.cpp reads its
    // numbers): strtod follows it, and under a decimal comma the ',' made a
    // '.' above was where it stopped -- "1,5" read as 1.
    static const locale_t c_numbers = newlocale(LC_NUMERIC_MASK, "C", nullptr);
    char*        end = nullptr;
    const double d   = strtod_l(t.c_str(), &end, c_numbers);
    if (end == t.c_str() || d != d)   // none, or NaN
        return INT32_MIN;
    // Clamped before the cast: a double past an int's range cast to it is
    // undefined ("1e20"). INT32_MIN itself means "not a number".
    const double tenths = d * 10.0 + (d < 0 ? -0.5 : 0.5);
    if (tenths <= (double)INT32_MIN + 1)
        return INT32_MIN + 1;
    if (tenths >= (double)INT32_MAX)
        return INT32_MAX;
    return (int)tenths;
}

// ---- The window
//
// A DIL Window of the app's own; macOS gives it its title bar. Its place and
// size are not kept between runs (a secondary window remembers only when it
// opts in -- DIL's rememberAs).

void window_shown()
{
    g_shown = true;
    refresh();
}

void window_hidden() { g_shown = false; }

std::string version()
{
    const std::string v = mac::app_version();
    return v.empty() ? "0.0.0" : v;
}

std::string third_party_notices()
{
    // Not translated: a licence is read as its authors wrote it.
    // The MIT License's terms, the same under both copyright lines below.
#define MZ_MIT_TERMS \
    "Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated " \
    "documentation files (the \"Software\"), to deal in the Software without restriction, including without " \
    "limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the " \
    "Software, and to permit persons to whom the Software is furnished to do so, subject to the following " \
    "conditions:\n" \
    "\n" \
    "The above copyright notice and this permission notice shall be included in all copies or substantial portions " \
    "of the Software.\n" \
    "\n" \
    "THE SOFTWARE IS PROVIDED \"AS IS\", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED " \
    "TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL " \
    "THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF " \
    "CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER " \
    "DEALINGS IN THE SOFTWARE."
    // Maczee's own: the LICENSE file at the repository's root says the same.
    static const char kMaczee[] =
        "Maczee\n"
        "MIT License\n"
        "\n"
        "Copyright (c) 2026 riozebratubo\n"
        "\n"
        MZ_MIT_TERMS;
    static const char kDil[] =
        "DIL\n"
        "The framework Maczee is built with. MIT License\n"
        "\n"
        "Copyright (c) 2026 riozebratubo\n"
        "\n"
        MZ_MIT_TERMS;
#undef MZ_MIT_TERMS
    static const char kSqlite[] =
        "SQLite\n"
        "Keeps Maczee's settings and pins (maczee.db).\n"
        "\n"
        "The author disclaims copyright to this source code. In place of a legal notice, here is a blessing:\n"
        "\n"
        "   May you do good and not evil.\n"
        "   May you find forgiveness for yourself and forgive others.\n"
        "   May you share freely, never taking more than you give.";

    static const char kStb[] =
        "stb_truetype and stb_rect_pack\n"
        "By Sean Barrett. Available under two licences -- choose whichever you prefer.\n"
        "\n"
        "Alternative A - MIT License. Copyright (c) 2017 Sean Barrett. Permission is hereby granted, free of charge, "
        "to any person obtaining a copy of this software and associated documentation files (the \"Software\"), to "
        "deal in the Software without restriction, including without limitation the rights to use, copy, modify, "
        "merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the "
        "Software is furnished to do so, subject to the following conditions: The above copyright notice and this "
        "permission notice shall be included in all copies or substantial portions of the Software. THE SOFTWARE IS "
        "PROVIDED \"AS IS\", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE "
        "WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE "
        "AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF "
        "CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER "
        "DEALINGS IN THE SOFTWARE.\n"
        "\n"
        "Alternative B - Public Domain (www.unlicense.org). This is free and unencumbered software released into the "
        "public domain. Anyone is free to copy, modify, publish, use, compile, sell, or distribute this software, "
        "either in source code form or as a compiled binary, for any purpose, commercial or non-commercial, and by "
        "any means.\n"
        "\n"
        "The copies built into Maczee carry downstream bug and warning fixes, covered by the MIT License, "
        "Copyright (c) 2014-2025 Omar Cornut, on the same terms as above.";

    static const char kUnicode[] =
        "Unicode data (UCD)\n"
        "Text case, normalisation and direction tables.\n"
        "\n"
        "UNICODE LICENSE V3. COPYRIGHT AND PERMISSION NOTICE. Copyright (c) 1991-2025 Unicode, Inc.\n"
        "\n"
        "NOTICE TO USER: Carefully read the following legal agreement. BY DOWNLOADING, INSTALLING, COPYING OR "
        "OTHERWISE USING DATA FILES, AND/OR SOFTWARE, YOU UNEQUIVOCALLY ACCEPT, AND AGREE TO BE BOUND BY, ALL OF THE "
        "TERMS AND CONDITIONS OF THIS AGREEMENT. IF YOU DO NOT AGREE, DO NOT DOWNLOAD, INSTALL, COPY, DISTRIBUTE OR "
        "USE THE DATA FILES OR SOFTWARE.\n"
        "\n"
        "Permission is hereby granted, free of charge, to any person obtaining a copy of data files and any "
        "associated documentation (the \"Data Files\") or software and any associated documentation (the "
        "\"Software\") to deal in the Data Files or Software without restriction, including without limitation the "
        "rights to use, copy, modify, merge, publish, distribute, and/or sell copies of the Data Files or Software, "
        "and to permit persons to whom the Data Files or Software are furnished to do so, provided that either (a) "
        "this copyright and permission notice appear with all copies of the Data Files or Software, or (b) this "
        "copyright and permission notice appear in associated Documentation.\n"
        "\n"
        "THE DATA FILES AND SOFTWARE ARE PROVIDED \"AS IS\", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, "
        "INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND "
        "NONINFRINGEMENT OF THIRD PARTY RIGHTS.\n"
        "\n"
        "IN NO EVENT SHALL THE COPYRIGHT HOLDER OR HOLDERS INCLUDED IN THIS NOTICE BE LIABLE FOR ANY CLAIM, OR ANY "
        "SPECIAL INDIRECT OR CONSEQUENTIAL DAMAGES, OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR "
        "PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN "
        "CONNECTION WITH THE USE OR PERFORMANCE OF THE DATA FILES OR SOFTWARE.\n"
        "\n"
        "Except as contained in this notice, the name of a copyright holder shall not be used in advertising or "
        "otherwise to promote the sale, use or other dealings in these Data Files or Software without prior written "
        "authorization of the copyright holder.";

    std::string s;
    for (const char* part : { kMaczee, kDil, kSqlite, kStb, kUnicode })
    {
        if (!s.empty())
            s += "\n\n\n";
        s += part;
    }
    return s;
}

} // namespace settings_ui
} // namespace mz
