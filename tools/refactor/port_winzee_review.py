"""What winzee's review of 2026-12-23 found that Maczee has too, brought over.
Run once from Maczee's root:

    python tools/refactor/port_winzee_review.py

Each change asserts on the text it expects, so a second run (or a file that
moved on) stops instead of guessing.

- A change of the primary screen is followed (Tasks.screensTick).
- Paths compared without case for every letter, not ASCII's alone
  (store::same_path).
- The two detached std::threads go through work::run (src/work.h).
- Settings: a task button's tooltip on by default, the ranges that allowed a
  broken apps menu, and one setting put back to its default from its row.
- The apps menu: the sidebar's pictures with its width, the search box no
  wider than the grid, the classic places scrolled above Shut down.
- The windows ask what a row or a settings category is (an enum), not how its
  key or name is spelled.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(__file__))
from rep import F

# ---- the primary screen followed
f = F('ui/api_tasks.dil')
f.sub('''    function isPrimaryScreen(screen: string) -> bool reads()''',
      '''    // Moved each time the screens change (src/tasks.cpp, the tracker's
    // on_displays): which one is the primary may have, and what asks is read
    // again.
    readonly property int screensTick: 0
    function isPrimaryScreen(screen: string) -> bool reads(screensTick)''')
f.save()

f = F('src/tasks.cpp')
f.sub('''    WindowTracker::instance().on_displays([] {
        g_whole_due = true;
        pins::displays_changed();
    });''', '''    WindowTracker::instance().on_displays([] {
        g_whole_due = true;
        pins::displays_changed();
        // Which screen is the primary may have changed: the bars ask again
        // (api_tasks.dil isPrimaryScreen reads this).
        ui::Tasks::set_screensTick(ui::Tasks::screensTick() + 1);
    });''')
f.save()

# ---- paths compared without case
f = F('src/store.h')
f.sub('''std::string  narrow(const std::wstring& w);
std::wstring widen(const std::string& s);
''', '''std::string  narrow(const std::wstring& w);
std::wstring widen(const std::string& s);
// Whether two paths (UTF-8) are the same without regard to case, as the
// disk's file names are: every letter, not ASCII's alone, and whichever way
// an accented one is written (composed or not). Use this, not strcasecmp,
// which goes byte by byte and folds A-Z only.
bool same_path(const std::string& a, const std::string& b);
''')
f.save()

f = F('src/store.cpp')
f.sub('''#include "src/mac/paths.h"

#include <cmath>''', '''#include "src/mac/paths.h"

#include <CoreFoundation/CoreFoundation.h>   // CFStringCompare (same_path)

#include <strings.h>   // strcasecmp (same_path)

#include <cmath>''')
f.sub('''bool open()
{
    if (g_db.is_open())''', '''bool same_path(const std::string& a, const std::string& b)
{
    if (a == b)
        return true;
    // ASCII alone (most paths): no conversion.
    auto ascii = [](const std::string& s) {
        for (unsigned char c : s)
            if (c >= 0x80)
                return false;
        return true;
    };
    if (ascii(a) && ascii(b))
        return strcasecmp(a.c_str(), b.c_str()) == 0;
    CFStringRef x = CFStringCreateWithBytes(nullptr, (const UInt8*)a.data(), (CFIndex)a.size(), kCFStringEncodingUTF8, false);
    CFStringRef y = CFStringCreateWithBytes(nullptr, (const UInt8*)b.data(), (CFIndex)b.size(), kCFStringEncodingUTF8, false);
    const bool  same = x && y &&
                      CFStringCompare(x, y, kCFCompareCaseInsensitive | kCFCompareNonliteral) == kCFCompareEqualTo;
    if (x)
        CFRelease(x);
    if (y)
        CFRelease(y);
    return same;
}

bool open()
{
    if (g_db.is_open())''')
f.save()

f = F('src/apps.cpp')
f.sub('''        if (strcasecmp(p.c_str(), path.c_str()) == 0)
            return true;''', '''        if (store::same_path(p, path))
            return true;''')
f.sub('''[&](const std::string& p) { return strcasecmp(p.c_str(), path.c_str()) == 0; });''',
      '''[&](const std::string& p) { return store::same_path(p, path); });''')

# ---- the detached threads owned (src/work.h)
f.sub('''    std::thread([pass, langs, previous = same_langs ? g_apps : std::vector<mz::db::App>(), extra = extra_apps()] {
        auto apps = engine::scan_apps(pass, previous, extra);
        dil::post([apps = std::move(apps), langs]() mutable { scanned(std::move(apps), langs); });
    }).detach();''', '''    work::run("apps: scan", [pass, langs, previous = same_langs ? g_apps : std::vector<mz::db::App>(),
                             extra = extra_apps()] {
        auto apps = engine::scan_apps(pass, previous, extra);
        dil::post([apps = std::move(apps), langs]() mutable { scanned(std::move(apps), langs); });
    });''')
f.sub('''    std::thread([known = std::move(known)] {
        auto found = engine::find_unregistered_apps(known);''', '''    // (May last: the whole disk is searched.)
    const bool started = work::run("apps: disk search", [known = std::move(known)] {
        auto found = engine::find_unregistered_apps(known);''')
f.sub('''                     { tr("OK") });
        });
    }).detach();''', '''                     { tr("OK") });
        });
    }, work::Lasting);
    if (!started)
        busy = false;   // not started (said in the log): free to ask again''')
f.sub('#include "src/tr.h"\n', '#include "src/tr.h"\n#include "src/work.h"\n')
assert 'std::thread' not in f.s
f.sub('#include <thread>\n', '')

# ---- what a row is, said by an enum
f.sub('''// ASCII lower case: what strcasecmp compares by''', '''// What a row is, from its key -- the one place that reads a key's prefix for
// the windows (api_apps.dil AppRowKind): "a:<path>" an app, "p:<path>" a pin,
// "f:<folder>" a folder, "s:<command>" a system tool, "b:" the grid's Back,
// "A:" classic's All programs and "B:" its Back.
ui::AppRowKind row_kind(const std::string& key)
{
    switch (key.empty() ? '\\0' : key[0])
    {
    case 'p': return ui::AppRowKind::Pin;
    case 'f': return ui::AppRowKind::Folder;
    case 's': return ui::AppRowKind::Tool;
    case 'b': return ui::AppRowKind::GridBack;
    case 'A': return ui::AppRowKind::AllPrograms;
    case 'B': return ui::AppRowKind::ClassicBack;
    default: return ui::AppRowKind::App;
    }
}

// ASCII lower case: what strcasecmp compares by''')
f.sub('''    sync_rows(*g_rows, want);''', '''    for (auto& r : want)
        r.kind = row_kind(r.key);
    sync_rows(*g_rows, want);''')
f.save()

f = F('main.cpp')
f.sub('''#include "src/app.h"
''', '''#include "src/app.h"
#include "src/work.h"
''')
f.sub('''    mz::app::start();
    return app.run<ui::Shell>();''', '''    mz::app::start();
    const int rc = app.run<ui::Shell>();
    // The work still running off the frame thread given a moment to end
    // before the process's own teardown (src/work.h).
    mz::work::finish();
    return rc;''')
f.save()

f = F('CMakeLists.txt')
f.sub('''        src/thumbs.mm
''', '''        src/thumbs.mm
        src/work.cpp
''')
f.save()

f = F('ui/api_apps.dil')
f.sub('''struct AppRow
{
    key: string        // "a:<path>" an app, "p:<path>" a pin, "f:<folder>" a folder
''', '''// What a row of the apps menu is (src/apps.cpp row_kind, from its key): the
// windows ask this, not the key's own spelling.
enum AppRowKind
{
    App,           // an app of the list or a search's hit
    Pin,           // one of the pins at the top
    Folder,        // a folder of apps
    Tool,          // a system tool, found by the search
    GridBack,      // the grid's Back, first in an open folder
    AllPrograms,   // classic's "All programs"
    ClassicBack    // ...and the Back that row's list starts with
}

struct AppRow
{
    key: string        // what AppsMenu.activate() and the rest take; its meaning is `kind`
    kind: AppRowKind
''')
f.save()

f = F('ui/appsmenu.dil')
import re
n_before = len(re.findall(r'"[ABb]:"', f.s))
f.s = f.s.replace('model.key == "A:" || model.key == "B:"', 'menu.listSwitch(model.kind)')
f.s = f.s.replace('model.key != "A:" && model.key != "B:"', '!menu.listSwitch(model.kind)')
f.s = f.s.replace('model.key == "A:"', 'model.kind == AppRowKind.AllPrograms')
f.s = f.s.replace('model.key == "b:"', 'model.kind == AppRowKind.GridBack')
f.sub('return menu.isGrid && menu.rows.count > 0 && menu.rows.get(0).key == "b:"',
      'return menu.isGrid && menu.rows.count > 0 && menu.rows.get(0).kind == AppRowKind.GridBack')
f.sub('''let other = k == "A:" || k == "B:" || (menu.isGrid && menu.rows.get(menu.sel).folder)''',
      '''let other = menu.listSwitch(menu.rows.get(menu.sel).kind) || (menu.isGrid && menu.rows.get(menu.sel).folder)''')
f.sub('''menu.sel = (top == "b:" || top == "B:") && menu.rows.count > 1 ? 1 : 0''',
      '''menu.sel = (top == AppRowKind.GridBack || top == AppRowKind.ClassicBack) && menu.rows.count > 1 ? 1 : 0''')
top_let = [l for l in f.s.split('\n') if 'let top = ' in l]
assert len(top_let) == 1 and top_let[0].strip() == 'let top = menu.rows.get(0).key', top_let
f.sub('let top = menu.rows.get(0).key', 'let top = menu.rows.get(0).kind')
f.sub('else if (menu.inGridFolder()) { AppsMenu.activate("b:"); menu.sel = -1 }',
      'else if (menu.inGridFolder()) { AppsMenu.activate(menu.rows.get(0).key); menu.sel = -1 }')
f.sub('''    function inGridFolder() -> bool {''', '''    // Classic's "All programs" and its Back: rows that show another list.
    function listSwitch(kind: AppRowKind) -> bool {
        return kind == AppRowKind.AllPrograms || kind == AppRowKind.ClassicBack
    }
    function inGridFolder() -> bool {''')
assert not re.search(r'"[ABb]:"', f.s), re.findall(r'.*"[ABb]:".*', f.s)

# ---- the apps menu's layout
f.sub('''    property real sideW: Cfg.appMenuSidebarEnabled && !menu.isClassic ? Cfg.appMenuSidebarWidth.value : 0
''', '''    property real sideW: Cfg.appMenuSidebarEnabled && !menu.isClassic ? Cfg.appMenuSidebarWidth.value : 0
    // The sidebar's pictures with its width: 16 in a sidebar 40 wide, smaller
    // in a narrow one.
    readonly property real sideGlyph: Math.max(12, Math.min(16, Math.round(menu.sideW * 0.45)))
    // The apps' own column: the list's width, or the grid's whole tiles.
    readonly property real appsW: menu.isGrid ? menu.cellW * menu.gridCols : Cfg.appMenuWidth.value
''')
for name in ('settings', 'finder', 'gear', 'power'):
    f.sub('name: "%s"; size: 16; color: Look.text }' % name, 'name: "%s"; size: menu.sideGlyph; color: Look.text }' % name)
f.sub('''            width: Cfg.appMenuWidth.value - 2 * Cfg.appMenuPadding.value
            height: Math.max(0, menu.searchH - Cfg.appMenuPadding.value)''',
      '''            // The apps' column's width: the grid's is whole tiles, a little
            // less than appMenuWidth.
            width: menu.appsW - 2 * Cfg.appMenuPadding.value
            height: Math.max(0, menu.searchH - Cfg.appMenuPadding.value)''')
f.sub('''            Column {
                x: 6
                y: 10
                width: panel.width - 12
                spacing: 2
                Repeater {
                    model: menu.placeNames.length''', '''            // Within the room above Shut down, scrolled when the menu is too
            // short for them all.
            Flickable {
                id: placesScroll
                x: 6
                y: 10
                width: panel.width - 12
                height: Math.max(0, panel.height - 10 - 52)
                clip: true
                flickableDirection: Flickable.VerticalFlick
                contentHeight: placesColumn.height
                ScrollBar.vertical: ScrollBar {}
            Column {
                id: placesColumn
                width: placesScroll.width
                spacing: 2
                Repeater {
                    model: menu.placeNames.length''')
f.sub('''                            onClicked: { AppsMenu.action(menu.placeActions[index]) }
                        }
                    }
                }
            }
''', '''                            onClicked: { AppsMenu.action(menu.placeActions[index]) }
                        }
                    }
                }
            }
            }
''')
f.save()

# ---- the settings
f = F('ui/globals.dil')
f.sub('readonly property bool hideTaskButtonTooltips: true', 'readonly property bool hideTaskButtonTooltips: false')
f.sub('readonly property IntSetting appMenuSidebarWidth: IntSetting { value: 40, min: 4, max: 120 }',
      'readonly property IntSetting appMenuSidebarWidth: IntSetting { value: 40, min: 28, max: 120 }')
f.sub('readonly property IntSetting appMenuClassicPanelWidth: IntSetting { value: 180, min: 80, max: 400 }',
      'readonly property IntSetting appMenuClassicPanelWidth: IntSetting { value: 180, min: 140, max: 400 }')
f.sub('readonly property IntSetting appMenuMaxHeight: IntSetting { value: 600, min: 100, max: 2000 }',
      'readonly property IntSetting appMenuMaxHeight: IntSetting { value: 600, min: 240, max: 2000 }')
f.sub('readonly property IntSetting floatWidth: IntSetting { value: 400, min: 100, max: 100000 }',
      'readonly property IntSetting floatWidth: IntSetting { value: 400, min: 100, max: 16000 }')
f.save()

f = F('ui/bar.dil')
f.sub('''            MouseArea {
                id: langArea
                anchors.fill: parent
                hoverEnabled: true
                onClicked: (mouse) => {''', '''            MouseArea {
                id: langArea
                anchors.fill: parent
                hoverEnabled: true
                // Named, as the bar's other buttons.
                ToolTip.text: qsTr("Input language")
                ToolTip.visible: !Cfg.barTooltipsOff && containsMouse
                ToolTip.delay: 500
                onClicked: (mouse) => {''')
f.save()

f = F('ui/api_settings.dil')
f.sub('''    live: bool             // false: maczee keeps it but does not use it yet
''', '''    live: bool             // false: maczee keeps it but does not use it yet
    changed: bool          // not at its default: its row offers to put it back
''')
f.sub('''    function resetAll()
''', '''    function resetAll()
    // One setting back to its default (its row's reset button).
    function reset(key: string)
    // What a category shows (SettingsPage).
    function pageOf(category: string) -> SettingsPage reads()
''')
f.sub('''struct SettingRow
{''', '''// What the settings window shows for a category (SettingsUi.pageOf): its
// list of settings, or a page of its own. The window asks this, not the
// category's name.
enum SettingsPage { List, Permissions, Backup, Reset, About }

struct SettingRow
{''')
f.save()

f = F('src/api_settings.cpp')
f.sub('''    void resetAll() override { mz::settings_ui::reset_all(); }
''', '''    void resetAll() override { mz::settings_ui::reset_all(); }
    void reset(const std::string& key) override { mz::settings_ui::reset(key); }
    ui::SettingsPage pageOf(const std::string& category) const override { return mz::settings_ui::page_of(category); }
''')
f.save()

f = F('src/settings_ui.h')
f.sub('''void reset_all();
''', '''void reset_all();
// One setting back to its default.
void reset(const std::string& key);
// What the window shows for a category: its list, or one of the pages that
// are not lists (Permissions, Backup, Reset, About).
ui::SettingsPage page_of(const std::string& category);
''')
f.save()

f = F('src/settings_ui.cpp')
f.sub('''void reset_all() { settings::reset_all(); }
''', '''void reset_all() { settings::reset_all(); }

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
''')
f.sub('''    if (r.kind == ui::SettingKind::Number)
    {
        settings::range(u.key, r.min, r.max);
    }
    return r;''', '''    if (r.kind == ui::SettingKind::Number)
    {
        settings::range(u.key, r.min, r.max);
    }
    r.changed = !settings::is_default(u.key);
    return r;''')
f.save()

f = F('src/settings.h')
f.sub('''void reset(const char* key);
void reset_all();
''', '''void reset(const char* key);
void reset_all();
// Whether the setting holds its default (never changed, or reset).
bool is_default(const char* key);
''')
f.save()

f = F('src/settings.cpp')
f.sub('''void reset(const char* key)
{
    size_t at = 0;
    if (find(key, &at))
        store_value(at, g_defaults[at]);
}
''', '''void reset(const char* key)
{
    size_t at = 0;
    if (find(key, &at))
        store_value(at, g_defaults[at]);
}

bool is_default(const char* key) { return at_default(key); }
''')
f.save()

f = F('ui/settings.dil')
f.sub('''    readonly property bool     onAbout: sw.category == "About" && find.text == ""''',
      '''    // What the category shows (api_settings.dil SettingsPage); a search shows
    // its hits as a plain list, whatever the category.
    readonly property SettingsPage page: find.text == "" ? SettingsUi.pageOf(sw.category) : SettingsPage.List
    readonly property bool     onAbout: sw.page == SettingsPage.About''')
f.sub('''    readonly property bool     onReset: sw.category == "Reset" && find.text == ""''',
      '''    readonly property bool     onReset: sw.page == SettingsPage.Reset''')
f.sub('''    readonly property bool     onBackup: sw.category == "Backup" && find.text == ""''',
      '''    readonly property bool     onBackup: sw.page == SettingsPage.Backup''')
f.sub('''    readonly property bool     onPermissions: sw.category == "Permissions" && find.text == ""''',
      '''    readonly property bool     onPermissions: sw.page == SettingsPage.Permissions''')
f.sub('''                    width: sw.ctlBoxX - x - 10
                    text: model.label''', '''                    // (Room kept for the reset button, there or not.)
                    width: sw.ctlBoxX - x - 10 - 30
                    text: model.label''')
f.sub('''                // The control, in a box of its own at the right.
                Item {
                    x: sw.ctlBoxX''', '''                // Back to its default: shown for a setting that is not at it.
                Rectangle {
                    visible: model.changed
                    x: sw.ctlBoxX - 34
                    anchors.verticalCenter: parent.verticalCenter
                    width: 26
                    height: 26
                    radius: Theme.controlRadius
                    color: resetArea.containsMouse ? Theme.rowPressed : "transparent"
                    Text {
                        anchors.centerIn: parent
                        text: "\\u21BA"   // an anticlockwise arrow: back
                        font.pixelSize: Cfg.fontPx
                        color: Theme.labelSecondary
                    }
                    MouseArea {
                        id: resetArea
                        anchors.fill: parent
                        hoverEnabled: true
                        ToolTip.text: qsTr("Reset to default")
                        ToolTip.visible: !Cfg.hideTooltips && containsMouse
                        ToolTip.delay: 500
                        onClicked: { SettingsUi.reset(model.key) }
                    }
                }

                // The control, in a box of its own at the right.
                Item {
                    x: sw.ctlBoxX''')
f.save()
print('ok: %d key comparisons replaced in appsmenu.dil' % n_before)
