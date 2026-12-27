#include "src/backup.h"
#include "src/tr.h"

#include "src/engine/window_tracker.h"   // engine::monitor_id
#include "src/settings.h"
#include "src/store.h"

#include "src/mac/paths.h"
#include "src/mac/system.h"

#include "api_settings.dil.h"
#include "globals.dil.h"

#include "dil/runtime/dil_after.h"   // dil::post
#include "dil/runtime/dil_log.h"

#include <locale.h>
#include <strings.h>
#include <sys/stat.h>  // fchmod
#include <unistd.h>    // fsync, close
#include <xlocale.h>   // strtod_l, snprintf_l (c_numbers)

#include <algorithm>
#include <cctype>    // isxdigit (parse_rgb)
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>   // strlen (starts_with_nocase)
#include <ctime>
#include <cwctype>   // towlower (local_app_key)
#include <functional>
#include <map>
#include <vector>

namespace mz {
namespace backup {

namespace {

// The longest text setting an import takes (a format, a hotkey: a few dozen bytes).
constexpr size_t kMaxTextSetting = 1024;

// ---- a small JSON reader and writer: what the file holds, nothing more

// Numbers as JSON writes them, a '.' before the decimals, whatever locale
// the process is in: strtod and printf follow it, and under one with a
// decimal comma (pt-BR) a launch score was written "1,5000" and read back
// as 1 (2026-12-03 b). Nothing sets one today; this makes sure.
locale_t c_numbers()
{
    static const locale_t c = newlocale(LC_NUMERIC_MASK, "C", nullptr);
    return c;
}

struct Json;
using JsonObj = std::vector<std::pair<std::string, Json>>;   // in the file's order
struct Json
{
    enum Type { Null, Bool, Num, Str, Arr, Obj } type = Null;
    bool                 b = false;
    double               n = 0;
    std::string          s;
    std::vector<Json>    a;
    JsonObj              o;

    const Json* get(const char* k) const
    {
        if (type != Obj)
            return nullptr;
        for (const auto& [key, v] : o)
            if (key == k)
                return &v;
        return nullptr;
    }
};

struct Reader
{
    const std::string& t;
    size_t             p = 0;
    bool               bad = false;

    void ws()
    {
        while (p < t.size() && (t[p] == ' ' || t[p] == '\t' || t[p] == '\r' || t[p] == '\n'))
            ++p;
    }
    bool eat(char c)
    {
        ws();
        if (p < t.size() && t[p] == c)
        {
            ++p;
            return true;
        }
        return false;
    }
    static void put_utf8(std::string& out, unsigned cp)
    {
        if (cp < 0x80)
            out += (char)cp;
        else if (cp < 0x800)
        {
            out += (char)(0xC0 | (cp >> 6));
            out += (char)(0x80 | (cp & 0x3F));
        }
        else if (cp < 0x10000)
        {
            out += (char)(0xE0 | (cp >> 12));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        }
        else
        {
            out += (char)(0xF0 | (cp >> 18));
            out += (char)(0x80 | ((cp >> 12) & 0x3F));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        }
    }
    unsigned hex4()
    {
        // Four hex digits exactly: strtoul stopped at the first other one,
        // and "\u12zz" was read as U+0012.
        unsigned v = 0;
        for (int k = 0; k < 4; ++k, ++p)
        {
            const char c = p < t.size() ? t[p] : '\0';
            const int  d = c >= '0' && c <= '9' ? c - '0'
                         : c >= 'a' && c <= 'f' ? c - 'a' + 10
                         : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                                : -1;
            if (d < 0)
            {
                bad = true;
                return 0;
            }
            v = v * 16 + (unsigned)d;
        }
        return v;
    }
    std::string str()
    {
        std::string out;
        if (!eat('"'))
        {
            bad = true;
            return out;
        }
        while (p < t.size() && t[p] != '"')
        {
            char c = t[p++];
            if (c != '\\')
            {
                out += c;
                continue;
            }
            if (p >= t.size())
                break;
            char e = t[p++];
            switch (e)
            {
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'r': out += '\r'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'u':
            {
                unsigned cp = hex4();
                if (cp >= 0xD800 && cp < 0xDC00)
                {
                    // A high surrogate: paired only with a low one that
                    // follows; anything else leaves it unpaired, and the
                    // \u after it is read as its own escape.
                    unsigned lo = 0;
                    if (p + 6 <= t.size() && t[p] == '\\' && t[p + 1] == 'u')
                    {
                        const size_t back = p;
                        p += 2;
                        lo = hex4();
                        if (lo < 0xDC00 || lo > 0xDFFF)
                        {
                            p  = back;
                            lo = 0;
                        }
                    }
                    cp = lo ? 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00) : 0xFFFD;
                }
                else if (cp >= 0xDC00 && cp <= 0xDFFF)
                    cp = 0xFFFD;   // a low surrogate on its own
                put_utf8(out, cp);
                break;
            }
            default: out += e; break;   // \" \\ \/
            }
        }
        if (p >= t.size())
            bad = true;
        else
            ++p;
        return out;
    }
    Json value(int depth = 0)
    {
        Json v;
        ws();
        if (p >= t.size() || depth > 16)
        {
            bad = true;
            return v;
        }
        char c = t[p];
        if (c == '{')
        {
            ++p;
            v.type = Json::Obj;
            if (eat('}'))
                return v;
            do
            {
                std::string k = str();
                if (!eat(':'))
                {
                    bad = true;
                    return v;
                }
                v.o.emplace_back(std::move(k), value(depth + 1));
            } while (!bad && eat(','));
            if (!eat('}'))
                bad = true;
        }
        else if (c == '[')
        {
            ++p;
            v.type = Json::Arr;
            if (eat(']'))
                return v;
            do
                v.a.push_back(value(depth + 1));
            while (!bad && eat(','));
            if (!eat(']'))
                bad = true;
        }
        else if (c == '"')
        {
            v.type = Json::Str;
            v.s    = str();
        }
        else if (t.compare(p, 4, "true") == 0)
        {
            v.type = Json::Bool;
            v.b    = true;
            p += 4;
        }
        else if (t.compare(p, 5, "false") == 0)
        {
            v.type = Json::Bool;
            p += 5;
        }
        else if (t.compare(p, 4, "null") == 0)
            p += 4;
        else if ((c >= '0' && c <= '9') || (c == '-' && p + 1 < t.size() && t[p + 1] >= '0' && t[p + 1] <= '9'))
        {
            // A JSON number only: its span found by JSON's own grammar first
            // (-? digits, .digits?, e[+-]digits?) and only that handed to
            // strtod -- which, given the rest of the text, also took a hex
            // number ("0x1A" read as 26), none of which JSON has.
            const size_t from = p;
            auto digits = [&] {
                const size_t was = p;
                while (p < t.size() && t[p] >= '0' && t[p] <= '9')
                    ++p;
                return p > was;
            };
            if (t[p] == '-')
                ++p;
            digits();
            if (p < t.size() && t[p] == '.')
            {
                ++p;
                if (!digits())
                    bad = true;
            }
            if (p < t.size() && (t[p] == 'e' || t[p] == 'E'))
            {
                ++p;
                if (p < t.size() && (t[p] == '+' || t[p] == '-'))
                    ++p;
                if (!digits())
                    bad = true;
            }
            const std::string span = t.substr(from, p - from);
            char*             end  = nullptr;
            v.n                    = strtod_l(span.c_str(), &end, c_numbers());
            if (end != span.c_str() + span.size())
                bad = true;
            v.type = Json::Num;
        }
        else
            bad = true;
        return v;
    }
};

void quote(std::string& j, const std::string& s)
{
    j += '"';
    for (unsigned char c : s)
    {
        switch (c)
        {
        case '"': j += "\\\""; break;
        case '\\': j += "\\\\"; break;
        case '\n': j += "\\n"; break;
        case '\r': j += "\\r"; break;
        case '\t': j += "\\t"; break;
        default:
            if (c < 0x20)
            {
                char u[8];
                snprintf(u, sizeof u, "\\u%04x", c);
                j += u;
            }
            else
                j += (char)c;
        }
    }
    j += '"';
}

void string_list(std::string& j, const std::vector<std::string>& items, const char* indent)
{
    j += "[";
    for (size_t k = 0; k < items.size(); ++k)
    {
        j += k ? ",\n" : "\n";
        j += indent;
        j += "  ";
        quote(j, items[k]);
    }
    if (!items.empty())
    {
        j += "\n";
        j += indent;
    }
    j += "]";
}

std::string portable(std::string s);   // below

void pin_lists(std::string& j, store::PinList list)
{
    j += "{";
    // Each monitor's own list, and the one every bar shares (pinnedAppsPerMonitor
    // off, Winzee's PinnedPaths) under "": pin_monitors leaves that one out, and
    // it was never written -- a backup lost the shared pins, and its import
    // left them as they were. Written even when empty: left out, an import
    // took "" as "keep the current list", and a backup made with no shared
    // pins could not bring back "none".
    auto monitors = store::pin_monitors(list);
    monitors.insert(monitors.begin(), std::string());
    bool first    = true;
    for (const auto& m : monitors)
    {
        j += first ? "\n      " : ",\n      ";
        first = false;
        quote(j, m);
        j += ": ";
        std::vector<std::string> items = store::pins(list, m);
        for (auto& p : items)
            p = portable(p);   // a group's token too: its apps and its icon are paths
        string_list(j, items, "      ");
    }
    j += first ? "}" : "\n    }";
}

// The file's text; "" or why not. One over 4 MB is no backup of ours, and is
// said to be too large rather than cut and taken for no backup at all.
std::string read_file(const std::wstring& path, std::string& out)
{
    constexpr size_t kMost = 4u << 20;
    FILE* f = fopen(store::narrow(path).c_str(), "rb");
    if (!f)
        return tr("could not read the file");
    char buf[8192];
    size_t got;
    while ((got = fread(buf, 1, sizeof buf, f)) > 0 && out.size() <= kMost)
        out.append(buf, got);
    const bool failed = ferror(f) != 0;
    fclose(f);
    if (out.size() > kMost)
        return tr("the file is too large");
    if (failed)
        return tr("could not read the file");
    if (out.size() >= 3 && (unsigned char)out[0] == 0xEF && (unsigned char)out[1] == 0xBB && (unsigned char)out[2] == 0xBF)
        out.erase(0, 3);
    return "";
}

// A number from the file as a whole number in [lo, hi]: one out of range (or
// NaN) is clamped, never cast -- a double past the integer's range cast to it
// is undefined ("Trace": -1 cast to a DWORD, "barHeight": 1e10 to an int).
int64_t whole(double n, int64_t lo, int64_t hi)
{
    if (!(n >= (double)lo))   // NaN too
        return lo;
    if (n >= (double)hi)
        return hi;
    return (int64_t)n;
}

// A colour from "#RRGGBB"; false when it is not one. Six hex digits exactly:
// strtoul alone also took a sign or spaces ("#-12345", "# 12345").
bool parse_rgb(const std::string& s, uint32_t& rgb)
{
    if (s.size() != 7 || s[0] != '#' ||
        !std::all_of(s.begin() + 1, s.end(), [](char c) { return isxdigit((unsigned char)c) != 0; }))
        return false;
    rgb = (uint32_t)strtoul(s.c_str() + 1, nullptr, 16);
    return true;
}

void status(const std::string& text) { ui::SettingsUi::set_backupStatus(text); }

// The Save or Open panel (modal, on the frame thread: AppKit's panels run
// their own loop); the chosen path handed on. Opened on the next turn of the
// frame loop, not inside the settings window's call that asked (the panel's
// modal loop never runs inside a DIL callback: pins.cpp picker), and one at a
// time -- a second click on Export or Import while one is up is dropped.
void ask(bool save, std::function<void(const std::wstring&)> then)
{
    static bool asking = false;
    if (asking)
        return;
    asking = true;
    dil::post([save, then = std::move(then)] {
        std::string chosen;
        // JSON only: a save is given ".json" whatever is typed, and the
        // Open panel offers no file that cannot be a backup.
        if (save)
            chosen = mac::pick_save(tr("Export Maczee's settings"), "maczee-settings.json", "json");
        else
        {
            auto picked = mac::pick_files(tr("Import Maczee's settings"), false, false, {}, "json");
            if (!picked.empty())
                chosen = picked.front();
        }
        asking = false;
        if (!chosen.empty())
            then(store::widen(chosen));
    });
}

std::string file_name(const std::wstring& path)
{
    size_t slash = path.find_last_of(L"\\/");
    return store::narrow(slash == std::wstring::npos ? path : path.substr(slash + 1));
}

// ---- Paths that travel to another Mac (backup format 2)
//
// A pin, an "Open in" folder, a task button's app and the launch history hold
// paths. Those inside the user's home are written with it as %HOME%, so
// another user name or another Mac finds them in its own; an import expands
// it again. Only a whole folder name at a path's start matches ("/Users/ann"
// is not in "/Users/anna", nor in "/Volumes/X/Users/ann").

struct Place
{
    std::string token;   // "%HOME%"
    std::string path;    // "/Users/ann"
};

std::vector<Place> places() { return { Place{ "%HOME%", paths::home() } }; }

bool starts_name(const std::string& s, size_t at)
{
    // Where a path may start: the string's start, or after one of a pin
    // token's own marks (pins.cpp: a group's \x01 before each app, \x02
    // before its cover).
    return at == 0 || s[at - 1] == '\x01' || s[at - 1] == '\x02';
}

bool ends_name(const std::string& s, size_t at)
{
    // What may follow a folder's name: its end, a path's next part, or one
    // of a pin token's own marks (pins.cpp: \x01, \x02, '|').
    return at >= s.size() || s[at] == '/' || s[at] == '\x01' || s[at] == '\x02' || s[at] == '|';
}

// `from` replaced by `to` wherever it stands as a whole path's first folder.
std::string swap_start(std::string s, const std::string& from, const std::string& to, bool nocase)
{
    if (from.empty())
        return s;
    size_t i = 0;
    while (i + from.size() <= s.size())
    {
        const bool same = starts_name(s, i) &&
                          (nocase ? strncasecmp(s.c_str() + i, from.c_str(), from.size()) == 0
                                  : s.compare(i, from.size(), from) == 0);
        if (same && ends_name(s, i + from.size()))
        {
            s.replace(i, from.size(), to);
            // On past what was put there, never back into it -- and one on at
            // least: `i += to.size() - 1` (then ++i) wrapped round for an
            // empty `to`.
            i += std::max<size_t>(to.size(), 1);
        }
        else
            ++i;
    }
    return s;
}

std::string portable(std::string s)
{
    for (const auto& pl : places())
        s = swap_start(std::move(s), pl.path, pl.token, true);
    return s;
}

// Expanded again on import (a format-2 backup's paths): what portable()
// writes, %HOME%, and nothing else -- a %VAR% of the environment is not the
// file's to name.
std::string local(const std::string& s)
{
    std::string out = s;
    for (const auto& pl : places())
        if (!pl.path.empty())
            out = swap_start(std::move(out), pl.token, pl.path, false);
    return out;
}

// A task button's app key: an AppUserModelID ("aumid:..."), or an exe's path
// in lower case (tasks.cpp app_of) -- kept so once expanded. Lowered as
// app_of lowers (towlower, every letter): A to Z alone left a home folder's
// own capitals ("/Users/Émile") as they were, and no key matched again.
std::string local_app_key(const std::string& k)
{
    if (k.compare(0, 6, "aumid:") == 0)
        return k;
    std::wstring out = store::widen(local(k));
    for (wchar_t& c : out)
        c = (wchar_t)towlower((wint_t)c);
    return store::narrow(out);
}

// ---- The monitors' own pin lists, on another set of monitors
//
// Per-monitor lists are kept under each monitor's own id (vendor, model and
// serial or UUID, engine::monitor_id), which another Mac's monitors do not
// have. The backup says where each of this Mac's monitors is; an import gives a list whose
// monitor is not connected to a connected one that has no list in the file,
// matched as the monitors stand: the primary first, then left to right,
// top to bottom.

struct Monitor
{
    std::string id;
    long        x = 0, y = 0;
    bool        primary = false;
};

std::vector<Monitor> connected_monitors()
{
    std::vector<Monitor> out;
    const HMONITOR primary = engine::primary_monitor();
    for (HMONITOR m : engine::monitors())
    {
        RECT full{}, vis{};
        if (!engine::monitor_frame(m, full, vis))
            continue;
        Monitor mon;
        const std::wstring name = engine::monitor_name(m);
        mon.id                  = store::narrow(engine::monitor_id(name));
        // One of two screens alike, alone now, whose lists are under its
        // UUID's id (pins::monitor_list): known by that id here too -- by the
        // id it shares, its lists were taken for another monitor's.
        const std::string own = store::narrow(engine::monitor_uuid_id(name));
        if (!own.empty() && own != mon.id)
            for (store::PinList list : { store::BarPins, store::MenuPins })
            {
                const auto& mons = store::pin_monitors(list);   // only read here
                if (std::find(mons.begin(), mons.end(), own) != mons.end())
                {
                    mon.id = own;
                    break;
                }
            }
        mon.x       = full.left;
        mon.y       = full.top;
        mon.primary = m == primary;
        if (!mon.id.empty())
            out.push_back(mon);
    }
    return out;
}

void sort_places(std::vector<Monitor>& m)
{
    std::stable_sort(m.begin(), m.end(), [](const Monitor& a, const Monitor& b) {
        if (a.primary != b.primary)
            return a.primary;
        return a.x != b.x ? a.x < b.x : a.y < b.y;
    });
}

// The file's monitor ids -> this Mac's: unchanged for a connected one.
std::map<std::string, std::string> monitor_map(const Json& root)
{
    std::map<std::string, std::string> map;
    std::vector<Monitor>               here = connected_monitors();
    auto connected = [&](const std::string& id) {
        return std::any_of(here.begin(), here.end(), [&](const Monitor& m) { return m.id == id; });
    };
    // Every id the file has a list for, with its place when the file says it.
    std::vector<Monitor> theirs;
    std::vector<std::string> seen;
    if (const Json* pins = root.get("pins"))
        for (const char* list : { "bar", "menu" })
            if (const Json* byMon = pins->get(list); byMon && byMon->type == Json::Obj)
                for (const auto& [id, v] : byMon->o)
                    if (!id.empty() && std::find(seen.begin(), seen.end(), id) == seen.end())
                    {
                        seen.push_back(id);
                        Monitor m;
                        m.id = id;
                        if (const Json* mons = root.get("monitors"))
                            if (const Json* at = mons->get(id.c_str()))
                            {
                                if (const Json* x = at->get("x"); x && x->type == Json::Num)
                                    m.x = (long)whole(x->n, LONG_MIN, LONG_MAX);
                                if (const Json* y = at->get("y"); y && y->type == Json::Num)
                                    m.y = (long)whole(y->n, LONG_MIN, LONG_MAX);
                                if (const Json* p = at->get("primary"); p && p->type == Json::Bool)
                                    m.primary = p->b;
                            }
                        if (connected(id))
                            map[id] = id;
                        else
                            theirs.push_back(m);
                    }
    std::vector<Monitor> free;
    for (const auto& m : here)
        if (std::find(seen.begin(), seen.end(), m.id) == seen.end())
            free.push_back(m);
    sort_places(theirs);
    sort_places(free);
    for (size_t i = 0; i < theirs.size(); ++i)
        map[theirs[i].id] = i < free.size() ? free[i].id : theirs[i].id;   // none left: kept for that monitor
    for (const auto& [from, to] : map)
        if (from != to)
            dil::log_info("maczee", "backup: the pins of monitor %s go to %s", from.c_str(), to.c_str());
    return map;
}

} // namespace

std::string export_to(const std::wstring& path)
{
    // Format 2 (winzee's): paths in the user's home written portably
    // (portable()), the screens' places, the launch history. (A winzee
    // backup is not read at all: import wants the "maczee" key.)
    if (!store::is_open())
        return tr("Maczee's own data (maczee.db) could not be read");
    const unsigned failures = store::read_failures();
    std::string j = "{\n  \"maczee\": 2,\n  \"settings\": {";
    bool        first = true;
    for (const auto& key : settings::keys())
    {
        j += first ? "\n    " : ",\n    ";
        first = false;
        quote(j, key);
        j += ": ";
        switch (settings::kind(key.c_str()))
        {
        case settings::Bool: j += settings::b(key.c_str()) ? "true" : "false"; break;
        case settings::Int: j += std::to_string(settings::i(key.c_str())); break;
        default: quote(j, settings::s(key.c_str())); break;   // colour "#RRGGBB", text
        }
    }
    j += "\n  },\n  \"pins\": {\n    \"bar\": ";
    pin_lists(j, store::BarPins);
    j += ",\n    \"menu\": ";
    pin_lists(j, store::MenuPins);
    j += "\n  },\n  \"pinOpenIn\": {";   // a pinned app's Options: the folder it starts in
    {
        bool firstOpt = true;
        for (const auto& [path, dir] : store::pin_open_ins())
        {
            j += firstOpt ? "\n    " : ",\n    ";
            firstOpt = false;
            quote(j, portable(path));
            j += ": ";
            quote(j, portable(dir));
        }
        j += firstOpt ? "}" : "\n  }";
    }
    j += ",\n  \"pinPlace\": {";   // a pinned app's Options: its window layout
    {
        bool firstOpt = true;
        for (const auto& [path, place] : store::pin_places())
        {
            j += firstOpt ? "\n    " : ",\n    ";
            firstOpt = false;
            quote(j, portable(path));
            j += ": ";
            quote(j, place);
        }
        j += firstOpt ? "}" : "\n  }";
    }
    j += ",\n  \"pinName\": {";   // a pinned app's Options: its name, where the user changed it
    {
        bool firstOpt = true;
        for (const auto& [path, name] : store::pin_names())
        {
            j += firstOpt ? "\n    " : ",\n    ";
            firstOpt = false;
            quote(j, portable(path));
            j += ": ";
            quote(j, name);
        }
        j += firstOpt ? "}" : "\n  }";
    }
    j += ",\n  \"trayOrder\": ";
    string_list(j, store::tray_order(), "  ");
    j += ",\n  \"trayHidden\": ";   // in the overflow
    string_list(j, store::tray_hidden(), "  ");
    j += ",\n  \"trayRemoved\": ";  // switched off: shown nowhere
    string_list(j, store::tray_removed(), "  ");
    j += ",\n  \"taskOrder\": ";    // the apps' order on the task buttons
    {
        std::vector<std::string> order = store::task_order();
        for (auto& k : order)
            k = portable(k);
        string_list(j, order, "  ");
    }
    // Where this Mac's monitors are: per-monitor pins find their monitor on
    // another Mac by it (monitor_map).
    j += ",\n  \"monitors\": {";
    {
        bool firstMon = true;
        for (const auto& m : connected_monitors())
        {
            j += firstMon ? "\n    " : ",\n    ";
            firstMon = false;
            quote(j, m.id);
            j += ": { \"x\": " + std::to_string(m.x) + ", \"y\": " + std::to_string(m.y) +
                 ", \"primary\": " + (m.primary ? "true" : "false") + " }";
        }
        j += firstMon ? "}" : "\n  }";
    }
    // What was started from Maczee, how often and when last: the apps
    // menu's most used and its search's ranking.
    j += ",\n  \"launches\": {";
    {
        bool firstLaunch = true;
        for (const auto& l : store::launches())
        {
            j += firstLaunch ? "\n    " : ",\n    ";
            firstLaunch = false;
            quote(j, portable(l.path));
            char score[32];
            snprintf_l(score, sizeof score, c_numbers(), "%.4f", l.score);
            j += ": [" + std::to_string(l.count) + ", " + std::to_string(l.last) + ", " + score + "]";
        }
        j += firstLaunch ? "}" : "\n  }";
    }
    j += "\n}\n";

    // A list that could not be read was written as an empty one: the backup
    // passed for good, over the one before, and its import emptied the user's
    // pins.
    // The settings likewise (settings::load): read as the defaults, they
    // were exported as what the user had set.
    if (store::read_failures() != failures || settings::read_failed())
        return tr("Maczee's own data (maczee.db) could not be read");

    // Written beside it and renamed over it once whole: a failed write
    // leaves the backup that was there as it was. Under a name of its own
    // (mkstemps): a fixed "<name>.tmp" was another file the user may have
    // had there, written over and then removed.
    const std::string target = store::narrow(path);
    std::string       tmp    = target + ".XXXXXX.tmp";
    const int         fd     = mkstemps(tmp.data(), 4);
    if (fd < 0)
        return tr("could not write the file");
    fchmod(fd, 0644);   // as a file saved anywhere else (mkstemps makes it the owner's alone)
    FILE* f = fdopen(fd, "wb");
    if (!f)
    {
        ::close(fd);
        remove(tmp.c_str());
        return tr("could not write the file");
    }
    bool ok = fwrite(j.data(), 1, j.size(), f) == j.size();
    ok      = fflush(f) == 0 && ok;
    ok      = fsync(fileno(f)) == 0 && ok;
    ok      = fclose(f) == 0 && ok;
    if (ok && rename(tmp.c_str(), target.c_str()) == 0)
        return "";
    remove(tmp.c_str());
    return tr("could not write the whole file");
}

namespace {

// A backup file read and taken apart: "" when it is one (`root` is it), else
// why not. Nothing is changed.
std::string read_backup(const std::wstring& path, Json& root)
{
    std::string text;
    if (std::string why = read_file(path, text); !why.empty())
        return why;
    Reader r{ text };
    root = r.value();
    // Nothing after it but blanks: a file cut short and joined to another,
    // or two backups pasted into one, was read up to its first object's end.
    r.ws();
    if (r.p != text.size())
        r.bad = true;
    if (r.bad || root.type != Json::Obj || !root.get("maczee"))
        return tr("it is not a Maczee backup");
    // Its format a number this Maczee knows (1, 2), and its settings there:
    // anything named "maczee" passed -- a later format read as this one, and
    // a file with no settings at all put every setting back to its default
    // and said "Imported".
    {
        const Json* f = root.get("maczee");
        if (f->type != Json::Num || f->n < 1)
            return tr("it is not a Maczee backup");
        if (f->n > 2)
            return tr("it was made by a newer Maczee");
        const Json* set = root.get("settings");
        if (!set || set->type != Json::Obj)
            return tr("it is not a Maczee backup");
    }
    return "";
}

// ---- What a backup would do, said before it is read in (winzee's
// backup_summary.h)
//
// A backup may come from someone else (its paths are written to travel): it
// can pin anything -- a script, a program on a server -- under any name (a
// pin's own "Name"). None of that is refused; it is counted here and shown
// to the user, who then says yes or no (import_ask).

// The paths a pin's token starts: an app's own, or each of a group's apps'
// (pins.cpp: \x01 F <name> [options] [\x02 <cover>] \x01 <app> \x01 <app> ...).
std::vector<std::string> pin_targets(const std::string& token, bool& group)
{
    group = token.size() >= 2 && token[0] == '\x01' && token[1] == 'F';
    if (!group)
        return token.empty() ? std::vector<std::string>{} : std::vector<std::string>{ token };
    std::vector<std::string> out;
    size_t                   at = token.find('\x01', 2);   // past the group's name, options and cover
    while (at != std::string::npos)
    {
        const size_t end = token.find('\x01', at + 1);
        std::string  app = token.substr(at + 1, end == std::string::npos ? std::string::npos : end - at - 1);
        if (!app.empty())
            out.push_back(std::move(app));
        at = end;
    }
    return out;
}

bool starts_with_nocase(const std::string& s, const char* start)
{
    return strncasecmp(s.c_str(), start, strlen(start)) == 0;
}

// Not on this Mac's own disk: another volume (a server's share mounts as one,
// as an external disk does: the path does not say which), or an automount.
bool elsewhere(const std::string& path)
{
    return starts_with_nocase(path, "/Volumes/") || starts_with_nocase(path, "/Network/") ||
           starts_with_nocase(path, "/net/");
}

// A script, or a program that runs whatever it is handed: what a pin that
// looks like an app may hide. By the file's name alone (nothing is opened).
bool runs_commands(const std::string& path)
{
    std::string p = path;
    while (p.size() > 1 && p.back() == '/')
        p.pop_back();
    const size_t      slash = p.find_last_of('/');
    const std::string file  = slash == std::string::npos ? p : p.substr(slash + 1);
    const size_t      dot   = file.rfind('.');
    const std::string ext   = dot == std::string::npos ? std::string() : file.substr(dot);
    static const char* const kScripts[] = { ".sh",   ".command", ".tool", ".bash",  ".zsh",      ".csh",   ".fish",
                                            ".scpt", ".scptd",   ".applescript",    ".workflow", ".action", ".terminal",
                                            ".py",   ".rb",      ".pl",   ".js",    ".jar",      ".pkg",   ".mpkg" };
    for (const char* e : kScripts)
        if (strcasecmp(ext.c_str(), e) == 0)
            return true;
    static const char* const kRunners[] = { "sh",   "bash",   "zsh",     "csh",  "tcsh", "ksh", "dash",
                                            "fish", "python", "python3", "perl", "ruby", "osascript" };
    for (const char* r : kRunners)
        if (strcasecmp(file.c_str(), r) == 0)
            return true;
    return false;
}

struct ImportSummary
{
    int settings = 0, bar_apps = 0, menu_apps = 0, groups = 0;
    std::vector<std::string> elsewhere, commands;                // pinned paths to look at, each once
    std::vector<std::pair<std::string, std::string>> named;      // a name of the file's own, and what it starts
};

ImportSummary summarize(const Json& root)
{
    ImportSummary s;
    if (const Json* set = root.get("settings"); set && set->type == Json::Obj)
        s.settings = (int)set->o.size();
    auto note = [](std::vector<std::string>& list, const std::string& path) {
        if (std::find(list.begin(), list.end(), path) == list.end())
            list.push_back(path);
    };
    if (const Json* pins = root.get("pins"))
        for (const bool bar : { true, false })
        {
            const Json* byMon = pins->get(bar ? "bar" : "menu");
            if (!byMon || byMon->type != Json::Obj)
                continue;
            for (const auto& entry : byMon->o)
                for (const auto& v : entry.second.a)
                {
                    if (v.type != Json::Str)
                        continue;
                    bool       group   = false;
                    const auto targets = pin_targets(v.s, group);
                    s.groups += group ? 1 : 0;
                    for (const auto& path : targets)
                    {
                        ++(bar ? s.bar_apps : s.menu_apps);
                        if (elsewhere(path))
                            note(s.elsewhere, path);
                        if (runs_commands(path))
                            note(s.commands, path);
                    }
                }
        }
    if (const Json* names = root.get("pinName"); names && names->type == Json::Obj)
        for (const auto& entry : names->o)
            if (entry.second.type == Json::Str && !entry.second.s.empty())
                s.named.emplace_back(entry.second.s, entry.first);
    return s;
}

// What to look at before saying yes, the first few of each: "" when there is
// nothing.
std::string warning_text(const ImportSummary& s)
{
    constexpr size_t kShown = 4;
    std::string      out;
    auto             add = [&](const std::string& heading, const std::vector<std::string>& items) {
        if (items.empty())
            return;
        out += (out.empty() ? "" : "\n\n") + heading;
        for (size_t i = 0; i < items.size() && i < kShown; ++i)
            out += "\n    " + items[i];
        if (items.size() > kShown)
            out += "\n    " + tr_args("...and %1 more", { std::to_string(items.size() - kShown) });
    };
    add(tr("Pinned apps on another disk or a server:"), s.elsewhere);
    add(tr("Pinned scripts, or programs that run commands:"), s.commands);
    std::vector<std::string> named;
    for (const auto& [name, path] : s.named)
        named.push_back(name + "  =  " + path);
    add(tr("Pins shown under a name the file gives them, and what each really starts:"), named);
    return out;
}

// The file chosen, read and held until the user's answer: the very contents
// that were shown are read in, not the file from the disk a second time.
struct Pending
{
    bool        there = false;
    Json        root;
    std::string file;   // its name, for the status line
};
Pending g_pending;

std::string import_backup(const Json& root)
{
    // Every list it replaces can be read now. One that cannot is not written
    // over either (store.cpp may_write): the import went through without it,
    // and "Imported" was said with the old pins still there. Nothing is
    // changed then.
    if (!store::is_open())
        return tr("Maczee's own data (maczee.db) could not be read");
    {
        const unsigned failures = store::read_failures();
        for (const store::PinList list : { store::BarPins, store::MenuPins })
        {
            store::pins(list, "");
            for (const auto& m : store::pin_monitors(list))
                store::pins(list, m);
        }
        store::tray_order();
        store::tray_hidden();
        store::tray_removed();
        store::task_order();
        if (store::read_failures() != failures)
            return tr("Maczee's own data (maczee.db) could not be read");
    }

    // Everything below in one transaction, and the bars and windows made
    // again once, as it ends (settings::Batch).
    settings::Batch batch;
    // Not begun (maczee.db held by another program just then): nothing is
    // written at all -- without the transaction each list went in on its
    // own, and the import that "could not be saved" had saved half of it.
    if (!batch.began())
        return tr("it could not be saved");

    // Format 2 writes the user's folders as %VARS%: expanded for this user.
    const Json* format   = root.get("maczee");
    const bool  portable = format && format->type == Json::Num && format->n >= 2;
    auto        here     = [&](const std::string& s) { return portable ? local(s) : s; };

    // Pins first: the settings' change below redraws everything once. A
    // monitor's own list goes to its monitor, or to the one standing where
    // it stood (monitor_map).
    if (const Json* pins = root.get("pins"))
    {
        const std::map<std::string, std::string> mons = monitor_map(root);
        auto                                     to   = [&](const std::string& id) {
            auto it = mons.find(id);
            return it == mons.end() ? id : it->second;
        };
        const std::pair<const char*, store::PinList> lists[] = { { "bar", store::BarPins }, { "menu", store::MenuPins } };
        for (const auto& [name, list] : lists)
        {
            const Json* byMon = pins->get(name);
            if (!byMon || byMon->type != Json::Obj)
                continue;
            std::map<std::string, std::vector<std::string>> lists_here;
            for (const auto& [mon, arr] : byMon->o)
            {
                std::vector<std::string>& paths = lists_here[mon.empty() ? mon : to(mon)];
                for (const auto& v : arr.a)
                    if (v.type == Json::Str && !v.s.empty())
                        paths.push_back(here(v.s));
            }
            // Monitors' lists the file does not hold: emptied. The shared one
            // ("") is replaced only when the file has it: a backup written
            // before export wrote it holds none, and emptied, its import lost
            // the shared pins.
            // A copy: each write lets the kept list go (store::pin_monitors).
            const std::vector<std::string> had = store::pin_monitors(list);
            for (const auto& m : had)
                if (!lists_here.count(m))
                    store::set_pins(list, m, {});
            for (const auto& [mon, paths] : lists_here)
                store::set_pins(list, mon, paths);
        }
    }
    // The pinned apps' "Open in" folders: a backup made before they existed
    // empties them.
    {
        std::map<std::string, std::string> openIn;
        if (const Json* opts = root.get("pinOpenIn"); opts && opts->type == Json::Obj)
            for (const auto& [path, v] : opts->o)
                if (v.type == Json::Str && !v.s.empty())
                    openIn[here(path)] = here(v.s);
        store::set_pin_open_ins(openIn);
    }
    // Their window layouts, the same way.
    {
        std::map<std::string, std::string> place;
        if (const Json* opts = root.get("pinPlace"); opts && opts->type == Json::Obj)
            for (const auto& [path, v] : opts->o)
                if (v.type == Json::Str && !v.s.empty())
                    place[here(path)] = v.s;
        store::set_pin_places(place);
    }
    // And their names.
    {
        std::map<std::string, std::string> names;
        if (const Json* opts = root.get("pinName"); opts && opts->type == Json::Obj)
            for (const auto& [path, v] : opts->o)
                if (v.type == Json::Str && !v.s.empty())
                    names[here(path)] = v.s;
        store::set_pin_names(names);
    }
    // The launch history: kept as it is when the backup predates it.
    if (const Json* ls = root.get("launches"); ls && ls->type == Json::Obj)
    {
        std::vector<store::Launch> all;
        for (const auto& [path, v] : ls->o)
            if (v.type == Json::Arr && v.a.size() >= 2 && v.a[0].type == Json::Num && v.a[1].type == Json::Num)
            {
                store::Launch l;
                l.path  = here(path);
                l.count = whole(v.a[0].n, 0, INT64_MAX);
                // No later than now: a time ahead (a file edited by hand, or
                // one in milliseconds) never aged and was never dropped, and
                // its app led the menu for good.
                l.last  = whole(v.a[1].n, 0, (int64_t)time(nullptr));
                // Its score (as of `last`); a backup from before it had
                // none: the count, as the database's own migration took.
                l.score = v.a.size() >= 3 && v.a[2].type == Json::Num && v.a[2].n >= 0 && v.a[2].n < 1e9
                              ? v.a[2].n
                              : (double)l.count;
                all.push_back(std::move(l));
            }
        store::set_launches(all);
    }
    if (const Json* order = root.get("trayOrder"); order && order->type == Json::Arr)
    {
        std::vector<std::string> keys;
        for (const auto& v : order->a)
            if (v.type == Json::Str)
                keys.push_back(v.s);
        store::set_tray_order(keys);
    }
    // The overflow's icons and the ones switched off: a backup made before
    // either existed empties them.
    auto key_list = [&](const char* name) {
        std::vector<std::string> keys;
        if (const Json* arr = root.get(name); arr && arr->type == Json::Arr)
            for (const auto& v : arr->a)
                if (v.type == Json::Str)
                    keys.push_back(v.s);
        return keys;
    };
    store::set_tray_hidden(key_list("trayHidden"));
    store::set_tray_removed(key_list("trayRemoved"));
    // The apps' order on the task buttons: kept as it is when the backup
    // predates it.
    if (const Json* order = root.get("taskOrder"); order && order->type == Json::Arr)
    {
        std::vector<std::string> keys = key_list("taskOrder");
        if (portable)
            for (auto& k : keys)
                k = local_app_key(k);
        store::set_task_order(keys);
    }

    int skipped = 0;
    settings::reset_all();
    if (const Json* set = root.get("settings"); set && set->type == Json::Obj)
    {
        for (const auto& [key, v] : set->o)
        {
            const char* k = key.c_str();
            if (!settings::has(k))
            {
                ++skipped;
                continue;
            }
            uint32_t rgb = 0;
            switch (settings::kind(k))
            {
            case settings::Bool:
                if (v.type == Json::Bool)
                    settings::set_bool(k, v.b);
                else
                    ++skipped;
                break;
            case settings::Int:
                if (v.type == Json::Num)
                    settings::set_int(k, (int)whole(v.n, INT_MIN, INT_MAX));
                else
                    ++skipped;
                break;
            case settings::Color:
                if (v.type == Json::Str && parse_rgb(v.s, rgb))
                    settings::set_color(k, rgb);
                else
                    ++skipped;
                break;
            case settings::Text:
                // No text setting is longer than a format or a hotkey: one
                // of any length the file held was taken whole.
                if (v.type == Json::Str && v.s.size() <= kMaxTextSetting)
                    settings::set_text(k, v.s);
                else
                    ++skipped;
                break;
            }
        }
    }
    if (skipped)
        dil::log_info("maczee", "backup: %d setting(s) in the file skipped (unknown or of another kind)", skipped);
    // All of it or none: a write that failed rolls the whole import back, and
    // the settings shown are read again from what is saved.
    if (!batch.commit())
        return tr("it could not be saved");
    return "";
}

} // namespace

std::string import_from(const std::wstring& path)
{
    Json              root;
    const std::string why = read_backup(path, root);
    return why.empty() ? import_backup(root) : why;
}

void export_ask()
{
    status("");
    ask(true, [](const std::wstring& path) {
        std::string why = export_to(path);
        status(why.empty() ? tr_args("Exported to %1.", { file_name(path) }) : tr_args("Not exported: %1.", { why }));
    });
}

void import_ask()
{
    status("");
    g_pending = Pending{};
    ask(false, [](const std::wstring& path) {
        Pending           p;
        const std::string why = read_backup(path, p.root);
        if (!why.empty())
        {
            status(tr_args("Not imported: %1.", { why }));
            return;
        }
        p.there   = true;
        p.file    = file_name(path);
        g_pending = std::move(p);
        const ImportSummary s = summarize(g_pending.root);
        ui::SettingsUi::importAsked(
            g_pending.file,
            tr_args("%1 settings; %2 apps pinned to the bars (%3 groups) and %4 to the apps menu.",
                    { std::to_string(s.settings), std::to_string(s.bar_apps), std::to_string(s.groups),
                      std::to_string(s.menu_apps) }),
            warning_text(s));
    });
}

void import_confirmed()
{
    if (!g_pending.there)
        return;   // asked twice, or nothing chosen
    Pending p;
    std::swap(p, g_pending);
    const std::string why = import_backup(p.root);
    status(why.empty() ? tr_args("Imported from %1.", { p.file }) : tr_args("Not imported: %1.", { why }));
}

void import_canceled()
{
    if (g_pending.there)
        status(tr_args("Not imported: %1 was left as it is.", { g_pending.file }));
    g_pending = Pending{};
}

} // namespace backup
} // namespace mz
