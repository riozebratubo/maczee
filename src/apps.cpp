#include "src/apps.h"
#include "src/app.h"          // dp_points
#include "src/bar_window.h"   // own_window, when_own_window_shown, on_own_window_resigned
#include "src/tr.h"
#include "src/work.h"
#include "src/system_tools.h"

#include "src/engine/app_scanner.h"
#include "src/engine/fuzzy.h"
#include "src/engine/win_icons.h"
#include "src/engine/window_tracker.h"
#include "src/mac/apps_mac.h"
#include "src/mac/paths.h"
#include "src/mac/system.h"
#include "src/model_sync.h"
#include "src/pins.h"
#include "src/settings.h"
#include "src/store.h"

#include "maczee.qry.h"

#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"
#include "dil/runtime/dil_window.h"
#include "dil/runtime/dil_windows.h"

#include <strings.h>   // strcasecmp

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <ctime>
#include <cwctype>
#include <map>
#include <memory>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace mz {
namespace apps {

namespace {

const std::wstring kMenuTitle = L"maczee apps";   // ui/appsmenu.dil's title

std::vector<mz::db::App>                   g_apps;       // frame thread
std::unique_ptr<dil::VecModel<ui::AppRow>> g_rows;
std::set<std::string>                      g_expanded;   // folder paths open in the tree
// The grid layout (appMenuLayout 1): the folder it shows, "" the top. A
// folder's tile opens it in place, a Back tile goes up.
std::string                                g_grid_folder;

bool grid_layout() { return ui::Cfg::appMenuLayout() == ui::AppMenuLayout::Grid; }

// A system tool's row's icon: its app's own, or System Settings' for one of
// its panes (a URL has no icon of its own).
std::string tool_icon(const std::string& command)
{
    return engine::file_icon_source(is_settings_url(command) ? std::string(kSystemSettingsApp) : command);
}

// The classic layouts (appMenuLayout 2 square, 3 rounded): Windows 7's two
// columns. The left one shows the pins and the most used apps, with "All
// programs" under them, which turns it into the whole tree (a Back row on top).
bool classic_layout()
{
    return ui::Cfg::appMenuLayout() == ui::AppMenuLayout::Classic ||
           ui::Cfg::appMenuLayout() == ui::AppMenuLayout::ClassicRounded;
}
bool g_classic_all = false;
std::string                                g_query;
std::string                                g_screen;     // where it is open
bool                                       g_open      = false;
std::atomic<bool>                          g_scanning{ false };
// The scan's number, which maczee.db's rows carry (the scan that last wrote
// each): one past the highest there is (start() reads it). Gone apps are
// dropped by path (scanned), not by this number.
int64_t                                    g_pass  = 0;

// What the search reads for each app, made once per list (set_apps), not for
// every app at every key typed: its name folded, its word starts.
std::vector<engine::FoldedName>            g_folded;   // parallel to g_apps
// The list's number: bumped by set_apps, so a search's kept hits (below)
// are of the list they were found in.
int g_list_gen = 0;
// The last search: its query (folded), how it matched, and every app that
// matched it (places in g_apps) -- a query typed on scores only those.
struct LastSearch
{
    std::wstring        needle;
    bool                partial = false;
    int                 gen     = 0;
    std::vector<size_t> hits;
    bool                valid   = false;
};
LastSearch g_last_search;
// Each path's launches -- how many, when the last was (Unix seconds), its
// score then -- read when the menu opens (a launch closes it), in one query
// (three of the whole table before).
struct Use
{
    int64_t count = 0;
    int64_t last  = 0;
    double  score = 0;
};
std::unordered_map<std::string, Use> g_launches;

void refresh();

void load_launches()
{
    g_launches.clear();
    std::vector<store::Launch> all = store::launches();   // a failed read is said there
    g_launches.reserve(all.size());
    for (auto& l : all)
        g_launches[std::move(l.path)] = Use{ l.count, l.last, l.score };
}

// How much an app is used, 0..1: its launch score decayed to now
// (store::launch_score_now -- each launch adds 1, halving every two weeks),
// taken to 0..1 smoothly: 0 never, a half at four recent launches, nearer 1
// the more. It was the count (each doubling the same, 63 the most) by a step
// for how lately (3, 30, 180 days): an app's rank jumped at those ages, and
// a burst of recent use counted no more than one launch (2026-12-03).
constexpr double kHalfUsageScore = 4.0;

double usage_of(const std::string& path, int64_t now)
{
    auto u = g_launches.find(path);
    if (u == g_launches.end() || u->second.score <= 0)
        return 0.0;
    const double score = store::launch_score_now(u->second.score, u->second.last, now);
    return score / (score + kHalfUsageScore);
}

int64_t unix_now() { return (int64_t)::time(nullptr); }

// A program, a document, a folder or a pane of System Settings started from
// the menu, and counted (the search's and the classic layout's "most used"):
// macOS opens it as Finder would, off the frame thread (mac::open_path).
// winzee's pins::launch also moved a new window to the bar's monitor
// (openAppsOnSameMonitor); a Mac app places its own windows.
void start_path(const std::string& path)
{
    const bool ok = is_settings_url(path) ? mac::open_url(path) : mac::open_path(path);
    if (ok)
        store::note_launch(path);
    else
        dil::log_warning("maczee", "apps: macOS would not open %s", path.c_str());
}

// A place (a folder, Finder's Recents) opened: not a launch, as winzee's
// pinned folders were not counted either.
void open_place(const std::string& path)
{
    if (!mac::open_path(path))
        dil::log_warning("maczee", "apps: macOS would not open %s", path.c_str());
}

// Every name the menu sorts -- each app's, each folder's -- by its place in
// the user's own order (Finder's: their language's, accents where it puts
// them, "App 2" before "App 10"; not by their bytes: "Écran" came after "Z"),
// worked out once per list (set_apps, mac::sort_names): the sorts on each
// refresh compare numbers. A localized compare ran for every comparison of
// every sort before, at every key typed and every folder opened.
std::vector<int>                     g_rank;        // parallel to g_apps: its name's place
std::unordered_map<std::string, int> g_name_rank;   // a folder's name -> its place

int name_rank(const std::string& name)
{
    auto it = g_name_rank.find(name);
    return it == g_name_rank.end() ? INT_MAX : it->second;
}

// A change came in while a scan ran: scanned again once it is done.
bool                                       g_rescan_again = false;

std::string stem(const std::string& path)
{
    size_t      slash = path.find_last_of('/');
    std::string name  = slash == std::string::npos ? path : path.substr(slash + 1);
    size_t      dot   = name.find_last_of('.');
    if (dot != std::string::npos && dot > 0)
        name.resize(dot);
    return name;
}

std::string menu_list_key()
{
    if (!ui::Cfg::appMenuPinnedPerMonitor())
        return {};
    return pins::monitor_list(store::MenuPins, g_screen);
}

// What a row is, from its key -- the one place that reads a key's prefix for
// the windows (api_apps.dil AppRowKind): "a:<path>" an app, "p:<path>" a pin,
// "f:<folder>" a folder, "s:<command>" a system tool, "b:" the grid's Back,
// "A:" classic's All programs and "B:" its Back.
ui::AppRowKind row_kind(const std::string& key)
{
    switch (key.empty() ? '\0' : key[0])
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

// ASCII lower case: what strcasecmp compares by -- and, near enough, how
// macOS' default file system (case-insensitive APFS) tells paths apart.
std::string ascii_lower(std::string s)
{
    for (char& c : s)
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    return s;
}

// What look-ups read of each app, made once per list (set_apps): each was
// worked out again for every app at every look-up -- a linear search with a
// string compare per app for each pin's name, its folder widened and
// upper-cased per app for each folder of the tree, a versionless copy of
// every name for each pin after a scan (2026-12-03 b).
std::unordered_map<std::string, size_t> g_path_index;   // ascii_lower(path) -> its place in g_apps
std::vector<std::wstring>               g_folder_w;     // parallel to g_apps: its folder, wide
std::vector<std::wstring>               g_folder_k;     // ...and as folder_key() has it
// ascii_lower(its bundle's folder) + '\n' + versionless(its bundle's file
// name) -> how many apps have that, and the first one's place (renamed_to).
std::unordered_map<std::string, std::pair<int, size_t>> g_renames;

const mz::db::App* app_at(const std::string& path)
{
    auto it = g_path_index.find(ascii_lower(path));
    return it == g_path_index.end() ? nullptr : &g_apps[it->second];
}

ui::AppRow app_row(const mz::db::App& a, int depth, const char* prefix)
{
    ui::AppRow r;
    r.key   = std::string(prefix) + a.path;
    r.name  = a.name;
    r.icon  = engine::file_icon_source(a.path);
    r.depth = depth;
    r.path  = a.path;
    return r;
}

// A menu pin's name when it is no app of the list: one of the search's
// system tools, pinned from its row (pin), by its name there ("Network"), not
// its URL's; else the file's stem.
std::string pin_name(const std::string& p)
{
    for (const auto& t : kSystemTools)
        if (strcasecmp(t.command, p.c_str()) == 0)
            return tr(t.name);
    return stem(p);
}

// A menu pin's name as its row shows it: the user's own, when the same path
// is pinned on a bar and named there (its Options' "Name") -- the bar showed
// that name and the menu's pin of the same app the default one -- else the
// app's as the list has it (`listed`, null: no app of the list), else
// pin_name's.
std::string menu_pin_name(const std::string& p, const mz::db::App* listed)
{
    const std::string own = store::pin_name(p);
    if (!own.empty())
        return own;
    return listed ? listed->name : pin_name(p);
}

// A pin's icon: a pane of System Settings draws System Settings'.
std::string pin_icon(const std::string& p) { return tool_icon(p); }

// The menu's pins as rows, at the top of `want` (the list and the classic
// layouts' alike), the last marked. A path the list holds twice -- or in two
// spellings of its case, one pin to is_pinned -- once: two rows of one key
// are what sync_rows must never be given (an import that merged two
// monitors' lists could hold one twice).
void pinned_rows(const std::vector<std::string>& pinned, std::vector<ui::AppRow>& want)
{
    std::unordered_set<std::string> seen;
    for (const auto& p : pinned)
    {
        if (!seen.insert(ascii_lower(p)).second)
            continue;
        ui::AppRow         r;
        const mz::db::App* a = app_at(p);
        r.key    = "p:" + p;
        r.name   = menu_pin_name(p, a);
        r.icon   = pin_icon(p);
        r.path   = p;
        r.pinned = true;
        want.push_back(std::move(r));
    }
    if (!want.empty())
        want.back().lastPinned = true;
}

// An app folder's path as the file system tells folders apart: case aside.
// /Applications and /System/Applications may spell one folder two ways
// ("Utilities", "utilities"); the scan lists both under the name each has,
// and matched exactly, a folder opened showed only the apps of the spelling
// it was listed under (2026-12-01 review). Upper-cased in place: the same
// length, character for character, so a place in it is a place in the path.
std::wstring folder_key(const std::wstring& folder)
{
    std::wstring k = folder;
    for (wchar_t& c : k)
        c = (wchar_t)std::towupper((wint_t)c);
    return k;
}

// The folders directly inside `parent` ("" the root), and its apps, by name;
// with `nest`, an open folder's own rows under it (the list's tree).
void tree(const std::string& parent, int depth, std::vector<ui::AppRow>& out, bool nest = true)
{
    std::map<std::wstring, std::string> folders;   // folder_key(name) -> name, as first listed
    std::vector<const mz::db::App*>     here;
    const std::string                   pre  = parent.empty() ? "" : parent + "/";
    const std::wstring                  pkey = folder_key(store::widen(parent));
    const std::wstring                  prek = folder_key(store::widen(pre));
    for (size_t n = 0; n < g_apps.size() && n < g_folder_k.size(); ++n)
    {
        const auto&         a  = g_apps[n];
        const std::wstring& wf = g_folder_w[n];
        const std::wstring& k  = g_folder_k[n];
        if (k == pkey)
            here.push_back(&a);
        else if (k.size() > prek.size() && k.compare(0, prek.size(), prek) == 0)
        {
            const std::wstring rest = wf.substr(prek.size());
            const std::wstring name = rest.substr(0, rest.find(L'/'));
            folders.emplace(folder_key(name), store::narrow(name));
        }
    }
    struct Entry { bool folder; std::string name; const mz::db::App* app; int rank; };
    std::vector<Entry> all;
    for (const auto& [k, name] : folders)
        all.push_back({ true, name, nullptr, name_rank(name) });
    for (const auto* a : here)
    {
        const size_t n = (size_t)(a - g_apps.data());
        all.push_back({ false, a->name, a, n < g_rank.size() ? g_rank[n] : INT_MAX });
    }
    std::stable_sort(all.begin(), all.end(), [](const Entry& x, const Entry& y) { return x.rank < y.rank; });

    for (const auto& e : all)
    {
        if (!e.folder)
        {
            out.push_back(app_row(*e.app, depth, "a:"));
            continue;
        }
        std::string path = pre + e.name;
        ui::AppRow  r;
        r.key      = "f:" + path;
        r.name     = e.name;
        r.folder   = true;
        r.expanded = g_expanded.count(path) != 0;
        r.depth    = depth;
        out.push_back(r);
        if (nest && r.expanded)
            tree(path, depth + 1, out);
    }
}

void refresh()
{
    if (!g_rows)
        return;
    std::vector<ui::AppRow> want;
    // The query without the spaces around it: a space typed after a word
    // ranked "studio " under "studio" (held only as "its words in any order"),
    // and a lone space searched for nothing and found nothing -- it shows the
    // menu as it is, as no query does (2026-12-01 review).
    std::string query = g_query;
    {
        const size_t a = query.find_first_not_of(" \t");
        const size_t b = query.find_last_not_of(" \t");
        query = a == std::string::npos ? std::string() : query.substr(a, b - a + 1);
    }
    if (!query.empty())
    {
        // Every app that matches, best first. How it matched comes first --
        // the whole name, its start, a word's start, anywhere, its letters in
        // order (engine::match_kind) -- and among apps that matched the same
        // way, how well and how much each is used count together: the score
        // there only tells a shorter name or an earlier place apart (at most
        // a few hundred), and an app used often and lately is worth as much
        // (kUsage). Before, the starts only broke exact ties, which hardly
        // ever happen: "te" always put the shortest name first, whatever was
        // started every day (2026-11-26 review). For letters in order the
        // score's own differences are small, and so is what usage adds.
        const std::wstring needle  = engine::fold(store::widen(query));
        const bool         partial = ui::Cfg::appMenuSearchFuzzy();
        const int64_t      now     = unix_now();
        constexpr double   kUsage      = 300.0;
        constexpr double   kUsageLoose = 40.0;
        struct Hit { int kind; double rank; const mz::db::App* app; };
        std::vector<Hit>    hits;
        std::vector<size_t> matched;   // every app that matched, for the next key typed
        auto consider = [&](size_t k) {
            if (int sc = engine::match_score(g_folded[k], needle, partial))
            {
                const auto& a    = g_apps[k];
                const int   kind = engine::match_kind(sc);
                hits.push_back({ kind, sc + usage_of(a.path, now) * (kind ? kUsage : kUsageLoose), &a });
                matched.push_back(k);
            }
        };
        // The query typed on (the last one with more letters after it): only
        // the apps the last one matched can match it -- a name holds the
        // longer query, as written or its letters in order, only where it held
        // the shorter. Not across the short queries' own rules (one or two
        // letters must start a word) nor with words in any order (a word of
        // one letter must start a word): every app is scored then
        // (2026-12-03 b).
        const bool narrower = g_last_search.valid && g_last_search.gen == g_list_gen &&
                              g_last_search.partial == partial && g_last_search.needle.size() >= 3 &&
                              needle.size() > g_last_search.needle.size() &&
                              needle.compare(0, g_last_search.needle.size(), g_last_search.needle) == 0 &&
                              needle.find(L' ') == std::wstring::npos;
        if (narrower)
        {
            for (size_t k : g_last_search.hits)
                if (k < g_apps.size() && k < g_folded.size())
                    consider(k);
        }
        else
            for (size_t k = 0; k < g_apps.size() && k < g_folded.size(); ++k)
                consider(k);
        g_last_search = LastSearch{ needle, partial, g_list_gen, std::move(matched), true };
        std::stable_sort(hits.begin(), hits.end(), [](const Hit& x, const Hit& y) {
            return x.kind != y.kind ? x.kind > y.kind : x.rank > y.rank;
        });
        for (size_t i = 0; i < hits.size() && i < 60; ++i)
            want.push_back(app_row(*hits[i].app, 0, "a:"));

        // The system's own tools too (Winzee's appMenuSearchSystem): the
        // curated table (system_tools.h), by name or the words they are known
        // by. After the apps, at most six. A tool that is an app of the list
        // shows as that app (its "a:" row, once: keys are one row's alone,
        // sync_rows) -- found by its other words ("task manager"); one that
        // this macOS does not have is left out. (winzee's
        // appMenuSearchSystemDynamic read Windows' "All Tasks" folder; macOS
        // has no such list of its panes to read: the setting is ignored.)
        //
        // Two letters typed, not two bytes: one accented letter ("é") is two
        // in UTF-8, and alone already searched the tools.
        const bool two = needle.size() >= 2;
        if (ui::Cfg::appMenuSearchSystem() && two)
        {
            struct Tool { int score; const SystemTool* tool; };
            // Its words are matched as a name is (a word's start; one letter
            // only there), not anywhere: "ss" was in "processes" and showed
            // Activity Monitor. Folded once per language: folded once for
            // good, the tools were found by their names in the language
            // Maczee had at its first search.
            struct FoldedTool { engine::FoldedName name; engine::FoldedName keywords; };
            static std::vector<FoldedTool> folded_tools;
            static uint32_t                folded_language = 0;   // dil::i18n::version() + 1; 0: not folded yet
            if (const uint32_t language = dil::i18n::version() + 1; folded_language != language)
            {
                folded_tools.clear();
                for (const auto& t : kSystemTools)
                    folded_tools.push_back(
                        { engine::fold_name(store::widen(tr(t.name))), engine::fold_name(store::widen(t.keywords)) });
                folded_language = language;
            }
            std::vector<Tool> tools;
            size_t            k = 0;
            for (const auto& t : kSystemTools)
            {
                const FoldedTool& f  = folded_tools[k++];
                int               sc = engine::match_score(f.name, needle, partial);
                if (!sc && engine::match_kind(engine::match_score(f.keywords, needle, false)) >= 2)
                    sc = 1;   // one of its words, from a word's start
                if (sc)
                    tools.push_back({ sc, &t });
            }
            std::stable_sort(tools.begin(), tools.end(), [](const Tool& x, const Tool& y) { return x.score > y.score; });
            std::set<std::string> keys;
            for (const auto& r : want)
                keys.insert(r.key);
            int shown = 0;
            for (size_t i = 0; i < tools.size() && shown < 6; ++i)
            {
                const std::string command = tools[i].tool->command;
                if (!is_settings_url(command))
                {
                    if (const mz::db::App* a = app_at(command))
                    {
                        if (keys.insert("a:" + a->path).second)
                        {
                            want.push_back(app_row(*a, 0, "a:"));
                            ++shown;
                        }
                        continue;
                    }
                    // Not on this macOS: asked of the disk once per tool, not
                    // at every key typed (the system's tools come and go
                    // only with a macOS update, which restarts maczee).
                    static std::unordered_map<std::string, bool> s_there;
                    auto there = s_there.find(command);
                    if (there == s_there.end())
                        there = s_there.emplace(command, mac::exists(command)).first;
                    if (!there->second)
                        continue;
                }
                ui::AppRow r;
                r.key  = "s:" + command;
                if (!keys.insert(r.key).second)
                    continue;
                r.name = tr(tools[i].tool->name);
                r.icon = tool_icon(command);
                want.push_back(r);
                ++shown;
            }
        }
    }
    else if (grid_layout() && !g_grid_folder.empty())
    {
        // A folder open in the grid: Back, then what it holds.
        ui::AppRow back;
        back.key    = "b:";
        back.name   = tr("Back");
        back.folder = true;
        want.push_back(back);
        tree(g_grid_folder, 0, want, false);
    }
    else if (classic_layout() && !g_classic_all)
    {
        // Windows 7's left column: the pins, the most used apps, All programs.
        // The kept list itself, not a copy: nothing below writes a pin list.
        const std::vector<std::string>& pinned = store::pins(store::MenuPins, menu_list_key());
        pinned_rows(pinned, want);
        {
            // By how much each is used (usage_of: how often, by how lately),
            // as the search ranks them, the count breaking ties. By the count
            // alone, an app started often long ago kept the top for good
            // (2026-11-29 review).
            const auto&   counts = g_launches;
            const int64_t now    = unix_now();
            struct Used { double usage; int64_t count; const mz::db::App* app; };
            std::vector<Used> used;
            // The pins by their path in ASCII lower case (strcasecmp's
            // sameness): one look-up an app, not every pin compared with it.
            std::unordered_set<std::string> pinned_keys;
            for (const auto& p : pinned)
                pinned_keys.insert(ascii_lower(p));
            for (const auto& a : g_apps)
            {
                auto c = counts.find(a.path);
                if (c != counts.end() && c->second.count > 0 && !pinned_keys.count(ascii_lower(a.path)))
                    used.push_back({ usage_of(a.path, now), c->second.count, &a });
            }
            std::stable_sort(used.begin(), used.end(), [](const Used& x, const Used& y) {
                return x.usage != y.usage ? x.usage > y.usage : x.count > y.count;
            });
            for (size_t i = 0; i < used.size() && i < 8; ++i)
                want.push_back(app_row(*used[i].app, 0, "a:"));
            if (!used.empty())
                want.back().lastPinned = true;   // the line before All programs
        }
        ui::AppRow all;
        all.key    = "A:";
        all.name   = tr("All programs");
        all.folder = true;
        want.push_back(all);
    }
    else if (classic_layout())
    {
        // All programs: Back, then the whole tree.
        ui::AppRow back;
        back.key        = "B:";
        back.name       = tr("Back");
        back.folder     = true;
        back.lastPinned = true;
        want.push_back(back);
        tree("", 0, want);
    }
    else
    {
        // The pins first, then everything (Winzee's flatten "All": one list).
        pinned_rows(store::pins(store::MenuPins, menu_list_key()), want);
        if (ui::Cfg::appMenuFlattenMode().value == 2)
        {
            std::vector<size_t> flat(g_apps.size());
            for (size_t n = 0; n < flat.size(); ++n)
                flat[n] = n;
            if (g_rank.size() == g_apps.size())
                std::stable_sort(flat.begin(), flat.end(), [](size_t x, size_t y) { return g_rank[x] < g_rank[y]; });
            for (size_t n : flat)
                want.push_back(app_row(g_apps[n], 0, "a:"));
        }
        else
            tree("", 0, want, !grid_layout());   // the grid: one level at a time
    }
    // Row by row: a folder opened or closed inserts or removes its rows and the
    // list keeps its scroll position (assign() made it again, at the top).
    for (auto& r : want)
        r.kind = row_kind(r.key);
    sync_rows(*g_rows, want);
}

// A name with its version numbers left out, lower case: "Qt Creator 19.0.1
// (Community)" and "Qt Creator 20.0.2 (Community)" are the same app.
std::string versionless(const std::string& name)
{
    std::string out;
    for (char c : name)
    {
        if ((c >= '0' && c <= '9') || c == '.')
            continue;
        if (c == ' ' && (out.empty() || out.back() == ' '))
            continue;
        out += (char)tolower((unsigned char)c);
    }
    while (!out.empty() && out.back() == ' ')
        out.pop_back();
    return out;
}

std::string parent_dir(const std::string& path)
{
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

// A pinned app that is gone, as an update that renames its bundle leaves it
// ("Qt Creator 19.app" became "Qt Creator 20.app": the pin drew no icon and
// started nothing): the one app scanned in the same folder whose name is the
// same once versions are left out, "" when there is none (or more than one).
//
// The scan's list first, the disk last: run on the frame thread after every
// scan, for every pin of the bars and the menu, it asked the disk of each --
// a pin on a share that is slow or gone froze every bar. Now only a pin with
// a renamed app beside it in a scanned folder is looked for on the disk, and
// the scanned folders are the app folders' own.
std::string renamed_to(const std::string& p)
{
    if (p.empty() || is_settings_url(p))
        return {};
    if (app_at(p))
        return {};   // scanned just now: not gone
    auto it = g_renames.find(ascii_lower(parent_dir(p)) + "\n" + versionless(stem(p)));
    if (it == g_renames.end() || it->second.first != 1 || mac::exists(p))
        return {};
    return g_apps[it->second.second].path;
}

// Such pins take the renamed app's place, and are saved so: the apps
// menu's and the bar's (its groups' apps too, pins::heal) -- only the menu's
// were, and a bar pin of the same app stayed broken.
void heal_pins()
{
    std::vector<std::string> lists = store::pin_monitors(store::MenuPins);
    lists.push_back("");
    for (const auto& list : lists)
    {
        auto pins    = store::pins(store::MenuPins, list);
        bool changed = false;
        for (auto& p : pins)
            if (std::string now = renamed_to(p); !now.empty())
            {
                dil::log_info("maczee", "apps: menu pin %s is gone: now %s", p.c_str(), now.c_str());
                p       = now;
                changed = true;
            }
        if (changed)
        {
            // The app it became pinned already ("Photo.app" and "Photo
            // 2.app" both pinned, the first removed): once, not twice.
            std::vector<std::string> once;
            for (auto& p : pins)
                if (std::none_of(once.begin(), once.end(),
                                 [&p](const std::string& have) { return store::same_path(have, p); }))
                    once.push_back(std::move(p));
            store::set_pins(store::MenuPins, list, once);
        }
    }
    pins::heal(&renamed_to);
}

// The places of every app's and folder's name in the user's order (g_rank,
// g_name_rank): one sort of the names each list has (mac::sort_names).
void rank_names()
{
    std::vector<std::string> names;
    names.reserve(g_apps.size() * 2);
    for (size_t n = 0; n < g_apps.size(); ++n)
    {
        names.push_back(g_apps[n].name);
        // Each folder of its path ("Utilities", "Developer/Tools" -> both).
        const std::string& f = g_apps[n].folder;
        for (size_t at = 0; at < f.size();)
        {
            size_t slash = f.find('/', at);
            if (slash == std::string::npos)
                slash = f.size();
            if (slash > at)
                names.push_back(f.substr(at, slash - at));
            at = slash + 1;
        }
    }
    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    mac::sort_names(names);
    g_name_rank.clear();
    g_name_rank.reserve(names.size());
    for (size_t k = 0; k < names.size(); ++k)
        g_name_rank.emplace(names[k], (int)k);
    g_rank.assign(g_apps.size(), INT_MAX);
    for (size_t n = 0; n < g_apps.size(); ++n)
        g_rank[n] = name_rank(g_apps[n].name);
}

// The app list, and what the search reads of it.
void set_apps(std::vector<mz::db::App> apps)
{
    g_apps = std::move(apps);
    ++g_list_gen;   // a search's kept hits are of the old list
    g_folded.clear();
    g_folded.reserve(g_apps.size());
    g_path_index.clear();
    g_folder_w.clear();
    g_folder_k.clear();
    g_renames.clear();
    g_folder_w.reserve(g_apps.size());
    g_folder_k.reserve(g_apps.size());
    for (size_t n = 0; n < g_apps.size(); ++n)
    {
        const auto& a = g_apps[n];
        g_folded.push_back(engine::fold_name(store::widen(a.name)));
        g_path_index.emplace(ascii_lower(a.path), n);   // the first of a path, as the search was
        g_folder_w.push_back(store::widen(a.folder));
        g_folder_k.push_back(folder_key(g_folder_w.back()));
        // By its bundle's file name, as renamed_to looks a gone pin up: by
        // its display name (localized, or the bundle's own CFBundleDisplayName)
        // an app named otherwise in Finder was never found as the successor.
        auto& r = g_renames[ascii_lower(parent_dir(a.path)) + "\n" + versionless(stem(a.path))];
        if (r.first++ == 0)
            r.second = n;
    }
    rank_names();
}

bool same_app(const mz::db::App& a, const mz::db::App& b)
{
    return a.path == b.path && a.name == b.name && a.folder == b.folder && a.target == b.target &&
           a.aumid == b.aumid && a.args == b.args && a.mtime == b.mtime;
}

void rescan();

// maczee.db's meta: the languages the stored apps' names are in (rescan).
constexpr const char* kNameLanguagesKey = "appNameLanguages";

// The scan's result: the list, and maczee.db's copy of it -- only what
// changed written (every row was, on every scan). `langs`: the languages its
// names were read in, noted once the list is saved in them.
void scanned(std::vector<mz::db::App> apps, const std::string& langs)
{
    g_scanning = false;
    // The list as it was (an FSEvents rescan that changed no app), its
    // names in the languages already noted: nothing to make again -- the
    // list, what the search reads of it, the rows, the search's kept hits and
    // the file all stay. Every one of them was made again after every scan
    // (winzee 2026-12-04).
    if (apps.size() == g_apps.size() &&
        std::equal(apps.begin(), apps.end(), g_apps.begin(),
                   [](const mz::db::App& a, const mz::db::App& b) { return same_app(a, b); }) &&
        (!store::is_open() || store::meta(kNameLanguagesKey) == langs))
    {
        if (g_rescan_again)
        {
            g_rescan_again = false;
            rescan();
        }
        return;
    }
    std::unordered_map<std::string, const mz::db::App*> before;
    std::vector<mz::db::App>                            old = std::move(g_apps);
    for (const auto& a : old)
        before.emplace(a.path, &a);
    set_apps(std::move(apps));
    if (store::is_open())
    {
        dil::sql::Transaction t(store::db());
        size_t                written = 0, dropped = 0;
        // Every write checked: one that failed was let by, and the rest
        // committed without it -- the index saved short, and nothing said.
        bool        ok = true;
        std::string why;
        auto        note = [&](bool success, const std::string& summary) {
            if (!success && ok)
            {
                ok  = false;
                why = summary;
            }
        };
        for (auto& a : g_apps)
        {
            auto it = before.find(a.path);
            if (it == before.end() || !same_app(*it->second, a))
            {
                const auto r = qry::Apps::PutApp().run(store::db(), a);
                note(r.success, r.summary());
                ++written;
            }
            if (it != before.end())
                before.erase(it);
        }
        for (const auto& [path, a] : before)   // gone since the last scan
        {
            const auto r = qry::Apps::DropApp().set_path(path).run(store::db());
            note(r.success, r.summary());
            ++dropped;
        }
        // All or nothing: rolled back as `t` ends, and the next scan (which
        // compares with the list in memory, not the file) writes again only
        // what differs from it -- the next start reads the file's old list
        // and writes it whole then.
        if (!ok)
            dil::log_warning("maczee", "apps: saving the scan: %s: not saved", why.c_str());
        else if (!t.commit())
            dil::log_warning("maczee", "apps: saving the scan: %s", store::db().error().c_str());
        // The names' languages noted only with the names saved in them (and
        // before a scan again below reads the note): noted with the save
        // rolled back, the file kept the old language's names, taken as the
        // new one's at every start after.
        else if (store::meta(kNameLanguagesKey) != langs)
            store::set_meta(kNameLanguagesKey, langs);
        if (written || dropped)
            dil::log_info("maczee", "apps: scanned: %zu app(s), %zu new or changed, %zu gone", g_apps.size(), written,
                          dropped);
        heal_pins();   // pins an update renamed, on the apps scanned now
        if (written || dropped)
            pins::names_changed();   // a pin is named after its app here (app_name)
    }
    refresh();
    if (g_rescan_again)
    {
        g_rescan_again = false;
        rescan();
    }
}

// maczee.db's meta: the apps "Scan disk for new unregistered apps" found
// outside the app folders, one path a line. Every scan lists them too.
constexpr const char* kExtraAppsKey = "extraApps";

std::vector<std::string> extra_apps()
{
    std::vector<std::string> out;
    if (!store::is_open())
        return out;
    const std::string all = store::meta(kExtraAppsKey);
    size_t            at  = 0;
    while (at < all.size())
    {
        size_t end = all.find('\n', at);
        if (end == std::string::npos)
            end = all.size();
        if (end > at)
            out.push_back(all.substr(at, end - at));
        at = end + 1;
    }
    return out;
}

void set_extra_apps(const std::vector<std::string>& paths)
{
    std::string all;
    for (const auto& p : paths)
        all += p + "\n";
    store::set_meta(kExtraAppsKey, all);
}

void rescan()
{
    if (g_scanning.exchange(true))
    {
        g_rescan_again = true;   // a change during this scan: once more after it
        return;
    }
    const int64_t pass = ++g_pass;
    // What the last scan found, for the bundles unchanged since (their
    // Info.plist's write time: engine::scan_apps reads only the others) --
    // unless it was named in other languages than the user's now: every
    // bundle read again then, or the names stayed in the old language for
    // good (an unchanged bundle kept its stored name).
    const std::string langs      = engine::name_languages();
    const bool        same_langs = !store::is_open() || store::meta(kNameLanguagesKey) == langs;
    if (!same_langs)
        dil::log_info("maczee", "apps: the languages are now %s: every app's name read again", langs.c_str());
    const bool started =
        work::run("apps: scan", [pass, langs, previous = same_langs ? g_apps : std::vector<mz::db::App>(),
                                 extra = extra_apps()] {
            auto apps = engine::scan_apps(pass, previous, extra);
            if (work::ending())
                return;   // Maczee is ending: nothing is handed back to a frame thread on its way out
            dil::post([apps = std::move(apps), langs]() mutable { scanned(std::move(apps), langs); });
        });
    // Not started (no thread to be had): no scan is running, so the next
    // change scans again -- left marked as scanning, every later one only
    // asked for "once more after it", and none ever ran.
    if (!started)
        g_scanning = false;
}

OwnWindow menu_window() { return own_window(kMenuTitle); }

HMONITOR monitor_named(const std::string& name)
{
    HMONITOR m = engine::monitor_by_name(store::widen(name));
    return m ? m : engine::primary_monitor();
}

// The screen holding a desktop point (points, top-left of the main screen);
// the main one when none does.
HMONITOR monitor_at(double x, double y)
{
    const HMONITOR m = engine::monitor_at(x, y);
    return m ? m : engine::primary_monitor();
}

void place();

void stop_awaiting_show() { stop_waiting_for(kMenuTitle); }

// When it last closed because another window took the keyboard, and on
// which screen: a click on the bar's apps button that took the keyboard
// from it closed it (on_own_window_resigned) and then, as the click's own
// toggle, opened it again at once. That toggle is let go (toggle).
std::chrono::steady_clock::time_point g_resigned_at;
std::string                           g_resigned_screen;

void resigned()
{
    if (!g_open)
        return;
    g_resigned_at     = std::chrono::steady_clock::now();
    g_resigned_screen = g_screen;
    dil::log_info("maczee", "apps: the menu lost the keyboard: closed");
    close();
}

// Puts the shown menu over the bar of its screen -- at the bottom-left of
// what the bar leaves of the screen under the menu bar -- and in front, with
// the keyboard. Its window appears a frame or two after show(): when it is
// not there yet, its showing is awaited (when_own_window_shown, the one
// show-event wait the settings window and the floating bar use too), not
// looked for again and again.
void place_window(OwnWindow h);

// The menu's window placed before it first shows (DIL's before_first_show):
// it opened centred on the screen for a frame, then jumped by the bar.
void before_show(dil::WindowState& w, void* native)
{
    if (g_open && native && store::widen(w.title) == kMenuTitle)
        place_window(native);
}

void place()
{
    if (!g_open)
        return;
    OwnWindow h = menu_window();
    if (!h)
    {
        when_own_window_shown(kMenuTitle, [](OwnWindow) { place(); });
        return;
    }
    place_window(h);
}

// The height the menu may take on its screen, told to the window in dp
// (AppsMenu.roomH): the screen's under the menu bar, less a top or bottom
// bar's strip and the menu's margin. 0 when the screen is not known.
void tell_room()
{
    double room = 0;
    RECT   full{}, wa{};
    if (engine::monitor_frame(monitor_named(g_screen), full, wa))
    {
        long hgt = wa.bottom - wa.top;
        RECT br{};
        const OwnWindow bar = bar_window(g_screen);
        const auto      pos = ui::Cfg::position();
        if (bar && own_window_rect(bar, br) && pos != ui::BarPosition::Left && pos != ui::BarPosition::Right)
            hgt -= br.bottom - br.top;
        hgt -= std::lround(app::dp_points(ui::Cfg::appMenuMargin().value));
        const double point = app::dp_points(1.0);   // a dp, in points
        if (point > 0 && hgt > 0)
            room = std::floor(hgt / point);
    }
    if (ui::AppsMenu::roomH() != room)
        ui::AppsMenu::set_roomH(room);
}

void place_window(OwnWindow h)
{
    stop_awaiting_show();
    // Points throughout: the windows' frames are; the margin is dp (app::dp_points).
    RECT full{}, wa{};
    engine::monitor_frame(monitor_named(g_screen), full, wa);
    RECT r{};
    own_window_rect(h, r);
    const long w = r.right - r.left, hgt = r.bottom - r.top;
    using P = ui::BarPosition;
    const P    pos = ui::Cfg::position();
    // The bar's strip taken off the screen: macOS has no work area that
    // leaves the bar out (the Dock is hidden, the bar is a panel over the
    // screen's edge), so the bar's own frame says where it ends.
    OwnWindow  bar     = bar_window(g_screen);
    RECT       br{};
    const bool has_bar = bar && own_window_rect(bar, br);
    if (has_bar && pos != P::Floating)
    {
        if (pos == P::Bottom)
            wa.bottom = std::min(wa.bottom, br.top);
        else if (pos == P::Top)
            wa.top = std::max(wa.top, br.bottom);
        else if (pos == P::Left)
            wa.left = std::max(wa.left, br.right);
        else if (pos == P::Right)
            wa.right = std::min(wa.right, br.left);
    }
    // Against the bar: under a bar at the top, over one at the bottom.
    // Beside a bar on the left or right, at the area's top; by a right one,
    // at its right edge. (Top, left and right: at the top; floating: by the
    // bar, below.) appMenuMargin (Winzee's): that far out from the bar, in dp.
    const long m = std::lround(app::dp_points(ui::Cfg::appMenuMargin().value));
    long       y = pos == P::Bottom ? wa.bottom - hgt - m : wa.top + (pos == P::Top ? m : 0);
    long       x = pos == P::Right ? wa.right - w - m : wa.left + (pos == P::Left ? m : 0);
    // A floating bar may be anywhere: the menu by it -- under it when there
    // is room, else over it -- at its left edge, kept on its screen. (It
    // opened at the area's top-left wherever the bar was, and under a bar
    // dragged there; 2026-11-29 review.)
    if (pos == P::Floating)
    {
        RECT fb{};
        OwnWindow fbar = bar ? bar : bar_window("");
        if (fbar && own_window_rect(fbar, fb))
        {
            RECT bfull{}, bvis{};
            if (engine::monitor_frame(monitor_at((fb.left + fb.right) / 2, (fb.top + fb.bottom) / 2), bfull, bvis))
                wa = bvis;
            if (fb.bottom + m + hgt <= wa.bottom)
                y = fb.bottom + m;
            else if (fb.top - m - hgt >= wa.top)
                y = fb.top - m - hgt;
            else
                y = wa.top;
            x = std::clamp(fb.left, wa.left, std::max(wa.left, wa.right - w));
            y = std::clamp(y, wa.top, std::max(wa.top, wa.bottom - hgt));
        }
    }
    // Moved only: its size is the .dil's (a layout's width).
    own_window_move(h, x, y);
    // Its corners (Winzee's GDI menu was square; winzee had Windows 11's
    // own): appMenuCorners 0 the theme's rounding (8 pt), 1 small (4 pt),
    // 2 square. Classic is square, as Windows 7's; classic, rounded the
    // theme's.
    static const double kRadius[] = { 8, 4, 0 };
    const ui::AppMenuLayout layout = ui::Cfg::appMenuLayout();
    const double radius = layout == ui::AppMenuLayout::Classic          ? kRadius[2]
                          : layout == ui::AppMenuLayout::ClassicRounded ? kRadius[0]
                                                                        : kRadius[std::clamp(ui::Cfg::appMenuCorners().value, 0, 2)];
    own_window_round(h, radius);
    // In front with the keyboard (maczee is an agent app: its window is deaf
    // to the keys unless maczee is made the active app), and closed as soon as
    // another window takes the keyboard -- another app's, the desktop
    // (Finder), one of maczee's own popups. This is winzee's foreground
    // watch: macOS says when a window stops being the key one.
    own_window_front(h);
    on_own_window_resigned(h, [] { resigned(); });
}

void set_open(bool open)
{
    dil::log_info("maczee", "apps: menu %s on %s", open ? "open" : "closed", g_screen.c_str());
    g_open = open;
    // A right click on a bar opens its menu, which never takes the keyboard:
    // the menu would stay open under it. Heard while it is open.
    on_bar_right_press(open ? std::function<void()>([] { close(); }) : nullptr);
    if (!open)
        if (OwnWindow h = menu_window())
            on_own_window_resigned(h, nullptr);   // closing is no resignation to answer
    // The screen first: the bar's fullscreen rule (bar.dil hideForFullScreen)
    // read "open" with the screen it was opened on before, for a moment.
    ui::AppsMenu::set_screen(g_screen);
    ui::AppsMenu::set_open(open);
    if (!open)
        stop_awaiting_show();
}

// ---- New and removed apps, as they happen
//
// The menu scanned every app on every opening. Now FSEvents watches the app
// folders the scan walks (engine::app_roots: /Applications, the system's,
// ~/Applications), and everything under them: an app dragged in or out,
// renamed, installed by a .pkg or updated in place (its Info.plist written).
// Each change scans once, after the burst an install makes has settled; the
// scan reads again only the bundles whose Info.plist changed.
//
// Settled: 2 s with no change (each change sets the wait again) -- counted
// from the first change, an install writing files for 10 s scanned five
// times. At most 15 s from the first, so a folder that keeps changing is
// still scanned.
using Clock = std::chrono::steady_clock;
constexpr std::chrono::milliseconds kRescanQuiet{ 2000 };
constexpr std::chrono::milliseconds kRescanMax{ 15000 };
Clock::time_point g_rescan_first{};   // the burst's first change; epoch: none
Clock::time_point g_rescan_last{};    // ...and its latest
int               g_rescan_gen = 0;

void rescan_soon()
{
    const Clock::time_point now = Clock::now();
    if (g_rescan_first == Clock::time_point{})
        g_rescan_first = now;
    g_rescan_last = now;
    const Clock::time_point due  = std::min(g_rescan_last + kRescanQuiet, g_rescan_first + kRescanMax);
    const int               gen  = ++g_rescan_gen;
    const long long         wait = std::chrono::duration_cast<std::chrono::milliseconds>(due - now).count();
    dil::after((int)std::max(0LL, wait), [gen] {
        if (gen != g_rescan_gen)
            return;   // a later change set its own wait
        g_rescan_first = Clock::time_point{};
        rescan();
    });
}

void watch_app_sources()
{
    if (!mac::watch_app_folders(engine::app_roots(), [] { rescan_soon(); }))
        dil::log_warning("maczee", "apps: the app folders are not watched: new apps show after a restart");
}

} // namespace

void refresh_icons() { refresh(); }

void scan_disk_for_apps()
{
    static bool busy = false;
    if (busy)
        return;   // one search at a time: its answer comes as a message
    busy = true;
    std::vector<std::string> known = extra_apps();
    for (const auto& a : g_apps)
        known.push_back(a.path);
    dil::log_info("maczee", "apps: searching the disk for apps outside the app folders");
    // (May last: the whole disk is searched.)
    const bool started = work::run("apps: disk search", [known = std::move(known)] {
        auto found = engine::find_unregistered_apps(known);
        if (work::ending())
            return;   // as the scan's: the end does not wait for this one
        dil::post([found = std::move(found)] {
            busy = false;
            // The ones found before, while still there, and the new ones.
            std::vector<std::string> keep;
            for (const auto& p : extra_apps())
                if (mac::exists(p))
                    keep.push_back(p);
            for (const auto& p : found)
                if (std::find(keep.begin(), keep.end(), p) == keep.end())
                    keep.push_back(p);
            set_extra_apps(keep);
            std::string names;
            for (size_t i = 0; i < found.size(); ++i)
            {
                if (i == 12)
                {
                    names += "\n" + tr_args("...and %1 more", { std::to_string(found.size() - 12) });
                    break;
                }
                names += "\n" + mac::display_name(found[i]);
                dil::log_info("maczee", "apps: found %s", found[i].c_str());
            }
            dil::log_info("maczee", "apps: the disk search found %zu new app(s)", found.size());
            if (!found.empty())
                rescan();   // listed now, each under its top folder ("Qt")
            mac::ask(tr("Search the disk for other apps"),
                     found.empty() ? tr("No new apps were found outside the app folders.")
                                   : tr("Added to the apps menu:") + names,
                     { tr("OK") });
        });
    }, work::Lasting);
    if (!started)
        busy = false;   // not started (said in the log): free to ask again
}

void start()
{
    dil::windows::set_before_first_show(&before_show);
    g_rows = std::make_unique<dil::VecModel<ui::AppRow>>();

    // What maczee.db had, at once; the scan after.
    if (store::is_open())
    {
        auto r = qry::Apps::AllApps().run(store::db());
        if (r.success)
        {
            for (const auto& a : r.rows)
                g_pass = std::max<int64_t>(g_pass, a.scan);
            set_apps(std::move(r.rows));
        }
    }
    store::drop_old_launches();   // what was last started years ago
    load_launches();
    refresh();
    rescan();               // what changed while maczee was not running
    watch_app_sources();    // and from now on, as it changes
    settings::on_change([](const std::string& key) {
        if (key.empty() || key == "appMenuFlattenMode" || key == "appMenuLayout" || key == "appMenuPinnedPerMonitor" || key == "appMenuSearchFuzzy" || key == "appMenuSearchSystem")
            refresh();   // (the system's tools turned on or off: an open menu's hits too)
    });
}

dil::Model<ui::AppRow>* rows() { return g_rows.get(); }

void toggle(const std::string& screen)
{
    if (g_open)
    {
        close();
        return;
    }
    // The click that took the keyboard from the menu, closing it: not opened
    // again by that click's own toggle (resigned).
    if (!g_resigned_screen.empty() && screen == g_resigned_screen &&
        Clock::now() - g_resigned_at < std::chrono::milliseconds(400))
    {
        g_resigned_screen.clear();
        return;
    }
    g_screen    = screen;
    g_query.clear();
    g_grid_folder.clear();   // the grid opens at its top
    g_classic_all = false;   // classic: the pins and the most used
    load_launches();   // the counts as they are now (launches since the last opening)
    refresh();
    tell_room();   // before it opens: its size is worked out as it does (appsmenu.dil fitSize)
    set_open(true);
    dil::post([] { place(); });
}

void toggle_at(int x, int y)
{
    // appMenuOpenOn 0: the screen of the window in front (as Windows' Start),
    // that point's when no window is; 1: the pointer's.
    HMONITOR m = nullptr;
    if (ui::Cfg::appMenuOpenOn().value == 1)
    {
        double px = 0, py = 0;
        mac::pointer_at(px, py);
        m = monitor_at(px, py);
    }
    else
    {
        for (const auto& w : engine::WindowTracker::instance().windows())
            if (w.active && !w.minimized && w.monitor)
            {
                m = w.monitor;
                break;
            }
        if (!m)
            m = monitor_at(x, y);
    }
    toggle(store::narrow(engine::monitor_name(m)));
}

void close()
{
    if (!g_open)
        return;
    set_open(false);
}

void set_query(const std::string& text)
{
    if (text == g_query)
        return;
    g_query = text;
    refresh();
}

void activate(const std::string& key)
{
    if (key.size() < 2)
        return;
    std::string rest = key.substr(2);
    if (key[0] == 'A' || key[0] == 'B')   // classic: All programs, and back
    {
        g_classic_all = key[0] == 'A';
        refresh();
        return;
    }
    if (key[0] == 'b')   // the grid's Back: one folder up
    {
        const size_t slash = g_grid_folder.find_last_of('/');
        g_grid_folder      = slash == std::string::npos ? std::string() : g_grid_folder.substr(0, slash);
        refresh();
        return;
    }
    if (key[0] == 'f' && grid_layout())   // the grid: the folder opens in place
    {
        g_grid_folder = rest;
        refresh();
        return;
    }
    if (key[0] == 'f')
    {
        if (!g_expanded.erase(rest))
            g_expanded.insert(rest);
        refresh();
        return;
    }
    // A pin of the menu's own ("p:") whose path a bar's pin gave options:
    // started as that pin is -- its row shows that pin's name (menu_pin_name),
    // and started it without its parameters and its window's layout (from
    // Winzee). Any other row: as Finder opens it.
    if (key[0] == 'p' && (!store::pin_params(rest).empty() || !store::pin_place(rest).empty()))
        pins::launch(rest, g_screen, store::pin_open_in(rest), store::pin_place(rest), false, store::pin_params(rest));
    else
        start_path(rest);
    close();
}

std::string first_key()
{
    if (!g_rows)
        return {};   // (Enter before start())
    for (const auto& r : g_rows->rows())
        if (!r.folder)
            return r.key;
    return {};
}

namespace {

// What a row's key pins to the menu: the path after its prefix -- an app's
// bundle, a pin's path, a system tool's app or its pane's URL.
std::string menu_pin_path(const std::string& key) { return key.substr(2); }

} // namespace

bool is_pinned(const std::string& key)
{
    if (key.size() < 2)
        return false;
    std::string path = menu_pin_path(key);
    for (const auto& p : store::pins(store::MenuPins, menu_list_key()))
        if (store::same_path(p, path))
            return true;
    return false;
}

void pin(const std::string& key)
{
    // Not a folder nor one of the list's own rows (the grid's and the classic
    // menu's Back, All programs: "b:", "B:", "A:"), which name no path: they
    // pinned an empty entry, a blank pin that started nothing (winzee
    // 2026-12-11 review, j).
    if (key.size() < 3 || key[0] == 'f' || key[0] == 'b' || key[0] == 'A' || key[0] == 'B' || is_pinned(key))
        return;
    const std::string path = menu_pin_path(key);
    if (path.empty())
        return;
    // The list's name once: each asks the screen's id (pins::monitor_list).
    const std::string at   = menu_list_key();
    auto              list = store::pins(store::MenuPins, at);
    list.push_back(path);
    store::set_pins(store::MenuPins, at, list);
    refresh();
}

void unpin(const std::string& key)
{
    if (key.size() < 2)
        return;
    const std::string path = menu_pin_path(key);
    const std::string at   = menu_list_key();
    auto              list = store::pins(store::MenuPins, at);
    const auto        end  = std::remove_if(list.begin(), list.end(),
                                            [&](const std::string& p) { return store::same_path(p, path); });
    if (end == list.end())
        return;   // not pinned: nothing written
    list.erase(end, list.end());
    store::set_pins(store::MenuPins, at, list);
    refresh();
}

namespace {

// The apps-menu list a bar on `screen` adds to: that monitor's own with
// appMenuPinnedPerMonitor, else the shared one.
std::string menu_list_for(const std::string& screen)
{
    return ui::Cfg::appMenuPinnedPerMonitor() ? pins::monitor_list(store::MenuPins, screen) : std::string();
}

HWND task_hwnd(const std::string& task_key)
{
    return (HWND)(uintptr_t)strtoull(task_key.c_str(), nullptr, 10);
}

} // namespace

bool window_pinned(const std::string& screen, const std::string& task_key)
{
    const HWND hwnd = task_hwnd(task_key);
    for (const auto& p : store::pins(store::MenuPins, menu_list_for(screen)))
        if (pins::runs_as(p, hwnd))
            return true;
    return false;
}

namespace {

// The path an app row's key stands for, when it can be a bar pin: an app
// ("a:") or a menu pin ("p:"); not a folder, a system tool, or a menu pin
// of a System Settings pane (a URL: the bar pins files).
std::string bar_path_of(const std::string& key)
{
    if (key.size() < 3 || key[1] != ':' || (key[0] != 'a' && key[0] != 'p'))
        return {};
    std::string path = key.substr(2);
    return is_settings_url(path) ? std::string() : path;
}

} // namespace

bool can_pin_to_bar(const std::string& key) { return !bar_path_of(key).empty(); }

bool bar_pinned(const std::string& key)
{
    const std::string path = bar_path_of(key);
    return !path.empty() && pins::path_pinned(g_screen, path);
}

void pin_to_bar(const std::string& key)
{
    const std::string path = bar_path_of(key);
    if (!path.empty())
        pins::pin_path(g_screen, path);
}

void unpin_from_bar(const std::string& key)
{
    const std::string path = bar_path_of(key);
    if (!path.empty())
        pins::unpin_path(g_screen, path);
}

std::string app_name(const std::string& path)
{
    const mz::db::App* a = app_at(path);
    return a ? a->name : std::string();
}

void pin_window(const std::string& screen, const std::string& task_key)
{
    if (window_pinned(screen, task_key))
        return;
    // What a bar's "Pin to taskbar" saves too (pins::pin_target).
    const std::string path = pins::pin_target(task_key);
    if (path.empty())
        return;
    const std::string key  = menu_list_for(screen);
    auto              list = store::pins(store::MenuPins, key);
    list.push_back(path);
    store::set_pins(store::MenuPins, key, list);
    refresh();
}

// A window's menu's "Unpin from apps menu": the menu pins it runs as
// (window_pinned's rule), from the list a bar on `screen` adds to.
void unpin_window(const std::string& screen, const std::string& task_key)
{
    const HWND        hwnd = task_hwnd(task_key);
    const std::string key  = menu_list_for(screen);
    auto              list = store::pins(store::MenuPins, key);
    const auto        end  = std::remove_if(list.begin(), list.end(),
                                            [&](const std::string& p) { return pins::runs_as(p, hwnd); });
    if (end == list.end())
        return;
    list.erase(end, list.end());
    store::set_pins(store::MenuPins, key, list);
    refresh();
}

void action(int what)
{
    close();
    const std::string home = paths::home();
    switch (what)
    {
    // Finder: a window on the home folder (opening Finder.app alone shows
    // nothing when Finder has windows on another Space).
    case 0: open_place(home); break;
    case 1: start_path("x-apple.systempreferences:"); break;
    case 20: {
        // "Run...": Windows' Run dialog. Spotlight has no public way to be
        // opened (posting ⌘Space would break with the user's own shortcut):
        // the apps menu opens instead, its search taking the keys -- it
        // finds the apps, System Settings' panes and the utilities. On the
        // screen the pointer is on: the bar's menu that asked was there.
        double x = 0, y = 0;
        mac::pointer_at(x, y);
        toggle(store::narrow(engine::monitor_name(monitor_at(x, y))));
        break;
    }
    case 21: start_path("/System/Applications/Utilities/Activity Monitor.app"); break;
    // The classic menu's right column: places, opened in Finder.
    case 30: open_place(home + "/Documents"); break;
    case 31: open_place(home + "/Pictures"); break;
    case 32: open_place(home + "/Music"); break;
    case 33: open_place(home + "/Downloads"); break;
    case 34: open_place("/System/Library/CoreServices/Finder.app/Contents/Applications/Recents.app"); break;
    case 35: open_place("/System/Library/CoreServices/Finder.app/Contents/Applications/Computer.app"); break;
    case 36: open_place("/Applications"); break;
    // The power menu: the login window does these (system.mm), as macOS' own
    // menu items do -- Log Out, Restart and Shut Down ask first, with
    // macOS' own countdown dialog.
    case 10: mac::lock_screen(); break;
    case 11: mac::log_out(); break;
    case 12: mac::sleep_now(); break;
    case 13: mac::restart(); break;
    case 14: mac::shut_down(); break;
    // "Update and ...": never offered (macOS' Software Update is not asked).
    case 15:
    case 16: dil::log_info("maczee", "apps: update and shut down/restart: not on macOS"); break;
    default: break;
    }
}

} // namespace apps
} // namespace mz
