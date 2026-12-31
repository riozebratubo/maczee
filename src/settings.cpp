#include "src/settings.h"

#include "src/store.h"

#include "globals.dil.h"
#include "maczee.qry.h"

#include "dil/render/dil_font.h"
#include "dil/runtime/dil.h"
#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"
#include "dil/runtime/dil_screen.h"

#include "src/mac/system.h"   // the system's own colours (theme 11)

#include <algorithm>
#include <cctype>   // isxdigit (parse_color)
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <unordered_map>

namespace mz {
namespace settings {

namespace {

// The settings are Cfg's properties (ui/globals.dil, `global Cfg reflect`),
// found through Cfg::reflection(): one Entry per property with a setter (a
// derived one, bound to others, is no setting). Its kind is its type -- a
// bool; an int: a plain one, an IntSetting { value, min, max }, or an enum,
// whose values are its range; a colour; a text -- and its default is the
// value Cfg declares, read before anything is loaded (build()). Keys are the
// properties' names, Winzee's Settings.h members: the registry value of each
// is the same name with its first letter upper-cased.
// Kept elsewhere: the pinned lists (store::pins) and trayIconOrder
// (store::tray_order).
struct Entry
{
    const dil::GlobalPropInfo* p = nullptr;
    Kind kind    = Int;
    bool setting = false;   // an IntSetting: the value is its `value` field
    bool ranged  = false;   // an IntSetting's min..max, an enum's first..last value
    int  min = 0, max = 0;
};

struct Val
{
    int         n = 0;   // bool, int, colour (0xRRGGBB)
    std::string t;       // text
};

std::vector<Entry>                                   g_entries;
std::vector<Val>                                     g_vals;       // what each is now (what Cfg holds)
std::vector<Val>                                     g_defaults;   // ...and what Cfg declared
std::unordered_map<std::string, size_t>              g_index;
std::vector<std::function<void(const std::string&)>> g_listeners;

dil::Color to_dil(uint32_t rgb)
{
    return dil::Color::rgba((uint8_t)(rgb >> 16), (uint8_t)(rgb >> 8), (uint8_t)rgb, 255);
}

// dil::Color is packed ABGR (red in the low byte).
uint32_t rgb_of_dil(dil::Color c)
{
    const uint32_t v = c.u32();
    return ((v & 0xFF) << 16) | (v & 0xFF00) | ((v >> 16) & 0xFF);
}

// The property's value as Cfg holds it now.
Val read_prop(const Entry& e)
{
    const dil::Value x = e.p->get();
    Val              v;
    switch (e.kind)
    {
    case Bool: v.n = x.as_bool() ? 1 : 0; break;
    case Color: v.n = (int)rgb_of_dil(x.as_color()); break;
    case Text: v.t = x.as_string(); break;
    case Int:
        if (e.setting)
        {
            if (const dil::Value* f = dil::field_of(x, "value"))
                v.n = f->as_int();
        }
        else
            v.n = x.i;   // a plain int, or an enum's number
        break;
    }
    return v;
}

// ...and written, through Cfg's own setter: what reads it is worked out again.
void write_prop(const Entry& e, const Val& v)
{
    dil::Value x = e.p->get();   // an IntSetting keeps its range; an enum its description
    switch (e.kind)
    {
    case Bool: x.b = v.n != 0; break;
    case Color: x.c = to_dil((uint32_t)v.n); break;
    case Text: x.s = v.t; break;
    case Int:
        if (e.setting)
        {
            for (int k = 0; x.desc && k < x.desc->field_count && k < (int)x.items.size(); ++k)
                if (strcmp(x.desc->fields[k].name, "value") == 0)
                    x.items[(size_t)k] = dil::Value(v.n);
        }
        else
            x.i = v.n;
        break;
    }
    e.p->set(x);
}

// The entries, from Cfg's table, and the defaults -- once, before anything is
// loaded into Cfg.
void build()
{
    static bool built = false;
    if (built)
        return;
    built = true;
    const dil::GlobalInfo& g = ui::Cfg::reflection();
    for (int k = 0; k < g.prop_count; ++k)
    {
        const dil::GlobalPropInfo& p = g.props[k];
        if (!p.set)
            continue;   // derived: worked out from the settings, not one of them
        Entry e;
        e.p = &p;
        switch (p.type)
        {
        case dil::ValueType::Bool: e.kind = Bool; break;
        case dil::ValueType::Color: e.kind = Color; break;
        case dil::ValueType::String: e.kind = Text; break;
        case dil::ValueType::Int: e.kind = Int; break;
        case dil::ValueType::Enum:
        {
            const dil::TypeDesc* d = p.desc ? p.desc() : nullptr;
            if (!d || d->item_count == 0)
                continue;
            e.kind   = Int;
            e.ranged = true;
            e.min = e.max = d->items[0].value;
            for (int i = 1; i < d->item_count; ++i)
            {
                e.min = std::min(e.min, d->items[i].value);
                e.max = std::max(e.max, d->items[i].value);
            }
            break;
        }
        case dil::ValueType::Struct:
        {
            const dil::Value  x  = p.get();
            const dil::Value* lo = dil::field_of(x, "min");
            const dil::Value* hi = dil::field_of(x, "max");
            if (!dil::field_of(x, "value") || !lo || !hi)
            {
                dil::log_warning("maczee", "settings: Cfg.%s is no IntSetting: not a setting", p.name);
                continue;
            }
            e.kind    = Int;
            e.setting = true;
            e.ranged  = true;
            e.min     = lo->as_int();
            e.max     = hi->as_int();
            break;
        }
        default:
            dil::log_warning("maczee", "settings: Cfg.%s is of no setting's type", p.name);
            continue;
        }
        g_index[p.name] = g_entries.size();
        g_entries.push_back(e);
    }
    g_defaults.clear();
    for (const Entry& e : g_entries)
        g_defaults.push_back(read_prop(e));
    g_vals = g_defaults;
}

const Entry* find(const char* key, size_t* at = nullptr)
{
    auto it = g_index.find(key);
    if (it == g_index.end())
    {
        dil::log_warning("maczee", "settings: no setting \"%s\"", key);
        return nullptr;
    }
    if (at)
        *at = it->second;
    return &g_entries[it->second];
}

int clamp(const Entry& e, int v)
{
    if (e.kind == Bool)
        return v ? 1 : 0;
    if (e.kind == Color)
        return v & 0xFFFFFF;
    if (e.kind == Int && e.ranged)
    {
        // Size: percent, by 5. It was kept in tens of percent (5..25), and a
        // stored value or a backup may still be: 12 is 120 %.
        if (strcmp(e.p->name, "uiScale") == 0)
        {
            if (v >= 5 && v <= 25)
                v *= 10;
            v = std::clamp(v, e.min, e.max);
            v = (v + 2) / 5 * 5;
        }
        if (v < e.min) v = e.min;
        if (v > e.max) v = e.max;
    }
    return v;
}

bool same(const Entry& e, const Val& a, const Val& b) { return e.kind == Text ? a.t == b.t : a.n == b.n; }

std::string color_text(uint32_t rgb)
{
    char buf[8];
    snprintf(buf, sizeof buf, "#%06X", (unsigned)(rgb & 0xFFFFFF));
    return buf;
}

// "#RRGGBB", six hex digits exactly: strtoul alone also took a sign or
// spaces ("#-12345" was a colour).
bool parse_color(const std::string& s, uint32_t& out)
{
    if (s.size() != 7 || s[0] != '#' ||
        !std::all_of(s.begin() + 1, s.end(), [](char c) { return isxdigit((unsigned char)c) != 0; }))
        return false;
    out = (uint32_t)strtoul(s.c_str() + 1, nullptr, 16);
    return true;
}

// The stored text, read by the setting's kind; false: not a value of it.
bool parse(const Entry& e, const std::string& s, Val& out)
{
    switch (e.kind)
    {
    case Text:
        out.t = s;
        return true;
    case Color:
    {
        uint32_t c = 0;
        if (!parse_color(s, c))
            return false;
        out.n = (int)c;
        return true;
    }
    case Bool:
    case Int:
    {
        if (s.empty())
            return false;
        char* end = nullptr;
        long v = strtol(s.c_str(), &end, 10);
        if (*end)
            return false;
        // Into an int's range before the cast: "4294967297" wrapped to 1.
        v     = std::max<long>(INT_MIN, std::min<long>(INT_MAX, v));
        out.n = clamp(e, (int)v);
        return true;
    }
    }
    return false;
}

std::string as_text(const Entry& e, const Val& v)
{
    if (e.kind == Text)
        return v.t;
    if (e.kind == Color)
        return color_text((uint32_t)v.n);
    return std::to_string(v.n);
}

// ---- Winzee's themes, the same formulas.

struct Rgb
{
    int r, g, b;
};

Rgb rgb_of(uint32_t c) { return { (int)((c >> 16) & 0xFF), (int)((c >> 8) & 0xFF), (int)(c & 0xFF) }; }
int clamp255(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }
Rgb adj(Rgb c, int d) { return { clamp255(c.r + d), clamp255(c.g + d), clamp255(c.b + d) }; }
Rgb blend(Rgb a, Rgb b, float t)
{
    const float u = 1.0f - t;
    return { clamp255((int)(a.r * u + b.r * t)), clamp255((int)(a.g * u + b.g * t)), clamp255((int)(a.b * u + b.b * t)) };
}
dil::Color dil_of(Rgb c) { return dil::Color::rgba((uint8_t)c.r, (uint8_t)c.g, (uint8_t)c.b, 255); }

// WCAG 2's relative luminance of an sRGB colour, 0..1.
double luminance(Rgb c)
{
    auto lin = [](int v) {
        const double s = v / 255.0;
        return s <= 0.04045 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * lin(c.r) + 0.7152 * lin(c.g) + 0.0722 * lin(c.b);
}
// The contrast ratio of white text, and of black, on `c` (1..21).
double contrast_white(Rgb c) { return 1.05 / (luminance(c) + 0.05); }
double contrast_black(Rgb c) { return (luminance(c) + 0.05) / 0.05; }

// Winzee's 11 presets: taskbar, accent (0xRRGGBB). Custom (10) takes
// customThemeTaskbar / customThemeAccent.
const uint32_t kThemeBases[11][2] = {
    { 0x1E1E1E, 0x0078D4 },   // Default
    { 0xEBEBEB, 0x0078D4 },   // Light
    { 0x001E3C, 0x00A0D2 },   // Ocean
    { 0x142A14, 0x3CA03C },   // Forest
    { 0x2D1405, 0xDC6414 },   // Sunset
    { 0x0C0A16, 0x6E46DC },   // Midnight
    { 0x230C16, 0xDC3C78 },   // Rose
    { 0x2E3440, 0x88C0D0 },   // Nord
    { 0x161C24, 0x26A69A },   // Slate
    { 0x1C140E, 0xB48255 },   // Mocha
    { 0x282837, 0x785AC8 },   // Custom (its fallback)
};

ThemeColors g_theme;
uint32_t    g_lightSeparator = 0xBABABA;   // apply_theme: the separators' default on a light bar

// GetThemeColorsEx + ThemeDetail::Derive, into the Look global.
void apply_theme()
{
    const int  p        = std::clamp(ui::Cfg::theme().value, 0, 11);
    const bool isCustom = p == 10;
    const bool isSystem = p == 11;
    uint32_t   taskbar  = isCustom ? rgb_of_dil(ui::Cfg::customThemeTaskbar()) : kThemeBases[isSystem ? 0 : p][0];
    uint32_t   accentC  = isCustom ? rgb_of_dil(ui::Cfg::customThemeAccent()) : kThemeBases[isSystem ? 0 : p][1];
    if (isSystem)
    {
        // macOS' own (theme 11): the Default or the Light preset's bar by
        // macOS' light or dark mode, and its accent colour. Followed as they
        // change: system_colors_changed().
        if (!mac::system_dark())
            taskbar = kThemeBases[1][0];
        accentC = mac::system_accent();
    }
    if (ui::Cfg::useCustomTaskbarColor())
        taskbar = rgb_of_dil(ui::Cfg::customTaskbarColor());

    const Rgb   tb     = rgb_of(taskbar), accent = rgb_of(accentC);
    // Light or dark text by contrast (WCAG's relative luminance, from the
    // linear light of each channel): the text that stands out more. A luma of
    // the gamma-encoded channels against fixed thresholds misjudged colours
    // near them (2026-12-03 b).
    const bool  dark   = contrast_white(tb) >= contrast_black(tb);
    const int   lgt    = dark ? 20 : -20;
    const Rgb   text   = dark ? Rgb{ 232, 232, 232 } : Rgb{ 20, 20, 20 };
    const Rgb   btn    = adj(tb, lgt);
    const Rgb   menuBg = adj(tb, lgt / 3);

    ui::Look::set_dark(dark);
    ui::Look::set_barBg(dil_of(tb));
    ui::Look::set_buttonBg(dil_of(btn));
    ui::Look::set_buttonHover(dil_of(blend(btn, accent, 0.25f)));
    ui::Look::set_buttonActive(dil_of(accent));
    ui::Look::set_buttonBorder(dil_of(adj(tb, lgt / 2)));
    ui::Look::set_accent(dil_of(accent));
    ui::Look::set_text(dil_of(text));
    ui::Look::set_textDim(dil_of(blend(tb, text, 0.50f)));
    ui::Look::set_menuBg(dil_of(menuBg));
    ui::Look::set_menuHover(dil_of(blend(menuBg, accent, 0.30f)));
    ui::Look::set_separator(dil_of(adj(tb, lgt)));
    ui::Look::set_progressTrack(dil_of(adj(tb, dark ? 30 : -45)));
    // Text on the accent: white, as Windows writes on its accent colours,
    // while it keeps WCAG's 3:1 for UI text; past that, whichever of black
    // and white stands out more.
    const bool blackOnAccent = contrast_white(accent) < 3.0 && contrast_black(accent) > contrast_white(accent);
    ui::Look::set_onAccent(dil_of(blackOnAccent ? Rgb{ 0, 0, 0 } : Rgb{ 255, 255, 255 }));
    ui::Look::set_folder(dil_of(dark ? Rgb{ 0xE8, 0xB5, 0x4A } : Rgb{ 0xB8, 0x86, 0x1B }));
    // A failed or paused progress bar: Windows' red and amber on a dark bar,
    // deeper ones on a light bar (the amber was lost on it). What dims a
    // minimized window's button: toward black on a dark bar, toward white on
    // a light one (black over a light button read as a dark smudge).
    // ...and one that runs: green, as Windows' own (the accent before; the
    // user's choice, 2026-12-01).
    ui::Look::set_progressOk(dil_of(dark ? Rgb{ 0x16, 0xA3, 0x4A } : Rgb{ 0x0F, 0x7B, 0x0F }));
    ui::Look::set_progressError(dil_of(dark ? Rgb{ 0xC4, 0x2B, 0x1C } : Rgb{ 0xB3, 0x1B, 0x12 }));
    ui::Look::set_progressPaused(dil_of(dark ? Rgb{ 0xBE, 0xA0, 0x00 } : Rgb{ 0x9D, 0x5D, 0x00 }));
    ui::Look::set_shade(dil_of(dark ? Rgb{ 0, 0, 0 } : Rgb{ 255, 255, 255 }));

    // The same colours for what C++ draws itself (thumbs.cpp).
    const auto rgb = [](Rgb c) { return (uint32_t)((c.r << 16) | (c.g << 8) | c.b); };
    g_theme.dark   = dark;
    g_theme.menuBg = rgb(menuBg);
    g_theme.text   = rgb(text);
    g_theme.textDim = rgb(blend(tb, text, 0.50f));
    // The separators' default (Winzee's #464646) on a light bar: a quarter
    // of the way from the bar to the text -- the same soft line it is on a
    // dark bar, where it was a hard dark stroke on a light one.
    g_lightSeparator = rgb(blend(tb, text, 0.25f));
}

// The setting holds its default (never changed, or reset): the user chose nothing.
bool at_default(const char* key)
{
    size_t       at = 0;
    const Entry* e  = find(key, &at);
    return e && same(*e, g_vals[at], g_defaults[at]);
}

// The clock's colours: as set, or -- left at their defaults, Winzee's light
// grey time and dark grey date, made for a dark bar -- the theme's text and
// dimmed text on a light bar, where the time was white on near-white.
uint32_t clock_color(const char* key, bool date)
{
    if (!at_default(key) || g_theme.dark)
        return color(key);
    return date ? g_theme.textDim : g_theme.text;
}

// The separators' colour: as set, or -- left at its default, made for a dark
// bar -- the theme's soft line on a light bar (apply_theme).
uint32_t separator_color()
{
    if (!at_default("separatorColor") || g_theme.dark)
        return color("separatorColor");
    return g_lightSeparator;
}

// The colour settings worked out with the theme (left at their defaults, they
// follow a light or dark bar), as Look shows them: set again with it -- by
// apply(), and by system_colors_changed() as macOS goes light or dark,
// which only redid the rest of Look and left the clock and the separators in
// the old mode's.
void apply_theme_colors()
{
    ui::Look::set_separatorColor(to_dil(separator_color()));
    ui::Look::set_clockTimeColor(to_dil(clock_color("clockTimeColor", false)));
    ui::Look::set_clockDateColor(to_dil(clock_color("clockDateColor", true)));
}

// What follows from the settings besides Cfg itself (which the .dil reads as
// it is, and whose worked-out values are bound there): the theme's Look. The
// controls' own text size is the window's to set (shell.dil applyText ->
// Host.textSizeIs, against the style's own body size); textRender (winzee's
// DirectWrite choices) means nothing here: macOS' text is DIL's own
// rasteriser's.
void apply()
{
    apply_theme();
    apply_theme_colors();
}

// A Batch alive (its depth), its transaction, and whether a value changed
// under it.
int                                 g_batch_depth = 0;
std::unique_ptr<dil::sql::Transaction> g_batch_tx;
bool                                g_batch_changed = false;
bool                                g_batch_failed  = false;   // a write under it did not go in
int                                 g_batch_problems = 0;      // store::problems() as it began

// The settings apply() reads (the theme, the colours worked out with it):
// only these run it. Every key did -- the theme worked out again for any
// switch (2026-12-03 b).
bool feeds_apply(const std::string& key)
{
    static const char* const kKeys[] = { "theme",                 "customThemeTaskbar", "customThemeAccent",
                                         "useCustomTaskbarColor", "customTaskbarColor", "separatorColor",
                                         "clockTimeColor",        "clockDateColor" };
    if (key.empty())
        return true;
    for (const char* k : kKeys)
        if (key == k)
            return true;
    return false;
}

void changed(const std::string& key)
{
    if (g_batch_depth > 0)
    {
        g_batch_changed = true;   // said once, as the batch ends
        return;
    }
    if (feeds_apply(key))
        apply();
    for (auto& fn : g_listeners)
        fn(key);
}

void keep_ordered(size_t at);   // below

// Values set but not written to maczee.db yet (by index), and the write's
// wait. A setting changed in steps -- a SpinBox's arrow held, each step a
// value -- was a transaction of its own per step: now written once it has
// been still for kSaveQuietMs (2026-12-03 b), or at once inside a Batch, or
// as the shell ends (flush).
std::vector<char> g_unsaved;
int               g_save_gen     = 0;
constexpr int     kSaveQuietMs   = 400;

bool write_one(size_t at)
{
    const Entry& e = g_entries[at];
    const Val&   v = g_vals[at];
    auto r = same(e, v, g_defaults[at])
        ? qry::Settings::ResetSetting().set_key(e.p->name).run(store::db())
        : qry::Settings::SetSetting().set_key(e.p->name).set_value(as_text(e, v)).run(store::db());
    if (!r.success)
    {
        if (g_batch_depth > 0)
            g_batch_failed = true;
        dil::log_warning("maczee", "settings: saving %s: %s", e.p->name, r.summary().c_str());
    }
    return r.success;
}

// Every value waiting, written in one transaction.
void save_unsaved()
{
    ++g_save_gen;   // a wait under way has nothing left to do
    if (!store::is_open() || std::find(g_unsaved.begin(), g_unsaved.end(), 1) == g_unsaved.end())
        return;
    const std::vector<char> asked = g_unsaved;
    dil::sql::Transaction   t(store::db());
    // Not begun (maczee.db busy): nothing written one by one outside it --
    // all of it still owed, as when the commit fails below.
    if (!t.ok())
    {
        dil::log_warning("maczee", "settings: saving: %s", store::db().error().c_str());
        return;
    }
    for (size_t k = 0; k < g_unsaved.size(); ++k)
        if (g_unsaved[k] && write_one(k))
            g_unsaved[k] = 0;
    // Not written (maczee.db busy): still owed, and written with the next
    // setting changed or as the shell ends (flush). Taken as written, the
    // value was in use until the restart and then the old one was back
    // (winzee 2026-12-11 review).
    if (!t.commit())
    {
        dil::log_warning("maczee", "settings: saving: %s", store::db().error().c_str());
        g_unsaved = asked;
    }
}

// Keeps `v` as the setting's value: in Cfg, and saved (or its row dropped, at
// the default).
void store_value(size_t at, const Val& v)
{
    const Entry& e = g_entries[at];
    // Nothing changed (a slider let go where it was, a bar dropped in place):
    // nothing written. maczee.db holds what g_vals holds since load().
    if (same(e, g_vals[at], v))
        return;
    g_vals[at] = v;
    write_prop(e, v);
    if (store::is_open())
    {
        if (g_batch_depth > 0)
            write_one(at);   // in the batch's transaction
        else
        {
            if (g_unsaved.size() < g_entries.size())
                g_unsaved.resize(g_entries.size(), 0);
            g_unsaved[at] = 1;
            const int gen = ++g_save_gen;
            dil::after(kSaveQuietMs, [gen] {
                if (gen == g_save_gen)
                    save_unsaved();
            });
        }
    }
    // The other of its pair put right first: told before it, the listeners
    // (the bars) worked with a min above the max for one round.
    keep_ordered(at);
    changed(e.p->name);
}

// Settings that bound a range together: the first never above the second.
// minButtonWidth above maxButtonWidth made the bar ignore the max (its width
// is max(min, min(max, share))).
constexpr const char* kOrdered[][2] = { { "minButtonWidth", "maxButtonWidth" } };

// The setting at `at` just changed: the other of its pair follows it when
// they cross -- a min raised past the max raises the max, a max lowered
// under the min lowers the min (stored, and the settings window shows it).
void keep_ordered(size_t at)
{
    for (const auto& pair : kOrdered)
    {
        size_t lo = 0, hi = 0;
        if (!find(pair[0], &lo) || !find(pair[1], &hi) || (at != lo && at != hi))
            continue;
        if (g_vals[lo].n <= g_vals[hi].n)
            return;
        const size_t other = at == lo ? hi : lo;
        Val          v;
        v.n = clamp(g_entries[other], g_vals[at].n);
        store_value(other, v);
        return;
    }
}

void set_number(const char* key, Kind want, int n)
{
    size_t       at = 0;
    const Entry* e  = find(key, &at);
    if (!e)
        return;
    if (e->kind != want)
    {
        dil::log_warning("maczee", "settings: %s is not of that kind", key);
        return;
    }
    Val v;
    v.n = clamp(*e, n);
    store_value(at, v);
}

} // namespace

namespace {
bool g_read_failed = false;   // load()'s last read of maczee.db failed
}

bool read_failed() { return g_read_failed; }

void load()
{
    build();
    g_vals = g_defaults;
    if (store::is_open())
    {
        auto all = qry::Settings::AllSettings().run(store::db());
        // Said to the backup too (read_failed): the session then runs on
        // the defaults, and an export wrote those as the user's settings.
        g_read_failed = !all.success;
        if (!all.success)
            dil::log_warning("maczee", "settings: reading: %s", all.summary().c_str());
        for (const auto& [key, text] : all.values)
        {
            auto it = g_index.find(key);
            if (it == g_index.end())
                continue;   // a setting of a later maczee: kept, unused
            Val v = g_defaults[it->second];
            if (parse(g_entries[it->second], text, v))
                g_vals[it->second] = v;
            else
                dil::log_warning("maczee", "settings: %s = \"%s\" is not a value of it", key.c_str(), text.c_str());
        }
    }
    // A pair saved crossed (before keep_ordered, or by hand): the max raised
    // to the min, here only -- written once either is next set.
    for (const auto& pair : kOrdered)
    {
        size_t lo = 0, hi = 0;
        if (find(pair[0], &lo) && find(pair[1], &hi) && g_vals[lo].n > g_vals[hi].n)
        {
            dil::log_info("maczee", "settings: %s (%d) was above %s (%d): %s taken as %d", pair[0], g_vals[lo].n,
                          pair[1], g_vals[hi].n, pair[1], g_vals[lo].n);
            g_vals[hi].n = clamp(g_entries[hi], g_vals[lo].n);
        }
    }
    // Every one, defaults too: Cfg then holds exactly what was loaded, however
    // often this runs (app::start runs it once).
    for (size_t k = 0; k < g_entries.size(); ++k)
        write_prop(g_entries[k], g_vals[k]);
    changed("");
}

bool has(const char* key) { return g_index.count(key) != 0; }

Kind kind(const char* key)
{
    const Entry* e = find(key);
    return e ? e->kind : Text;
}

void range(const char* key, int& min, int& max)
{
    min = -100000;
    max = 100000;
    const Entry* e = find(key);
    if (e && e->kind == Int && e->ranged)
    {
        min = e->min;
        max = e->max;
    }
}

bool b(const char* key)
{
    size_t at = 0;
    return find(key, &at) ? g_vals[at].n != 0 : false;
}

int i(const char* key)
{
    size_t at = 0;
    return find(key, &at) ? g_vals[at].n : 0;
}

uint32_t color(const char* key)
{
    size_t at = 0;
    return find(key, &at) ? (uint32_t)g_vals[at].n : 0;
}

std::string s(const char* key)
{
    size_t       at = 0;
    const Entry* e  = find(key, &at);
    return e ? as_text(*e, g_vals[at]) : std::string();
}

void set_bool(const char* key, bool v) { set_number(key, Bool, v ? 1 : 0); }
void set_int(const char* key, int v) { set_number(key, Int, v); }
void set_color(const char* key, uint32_t rgb) { set_number(key, Color, (int)(rgb & 0xFFFFFF)); }

void set_text(const char* key, const std::string& v)
{
    size_t       at = 0;
    const Entry* e  = find(key, &at);
    if (!e)
        return;
    Val val = g_defaults[at];
    if (!parse(*e, v, val))
    {
        dil::log_warning("maczee", "settings: %s = \"%s\" is not a value of it", key, v.c_str());
        return;
    }
    store_value(at, val);
}

void reset(const char* key)
{
    size_t at = 0;
    if (find(key, &at))
        store_value(at, g_defaults[at]);
}

bool is_default(const char* key) { return at_default(key); }

void reset_all()
{
    bool gone = true;
    if (store::is_open())
    {
        auto r = qry::Settings::ResetAllSettings().run(store::db());
        gone   = r.success;
        if (!r.success)
        {
            if (g_batch_depth > 0)
                g_batch_failed = true;
            dil::log_warning("maczee", "settings: resetting: %s", r.summary().c_str());
        }
    }
    // Every row gone: nothing left to write. Refused outside a batch: each
    // still owed, or the old values were back at the next start. Inside one,
    // the batch is rolled back and read again (Batch::commit) instead.
    g_unsaved.assign(g_entries.size(), gone || g_batch_depth > 0 ? 0 : 1);
    ++g_save_gen;
    for (size_t k = 0; k < g_entries.size(); ++k)
        if (!same(g_entries[k], g_vals[k], g_defaults[k]))
            write_prop(g_entries[k], g_defaults[k]);
    g_vals = g_defaults;
    changed("");
}

void on_change(std::function<void(const std::string& key)> fn) { g_listeners.push_back(std::move(fn)); }

void flush() { save_unsaved(); }

Batch::Batch()
{
    if (g_batch_depth++ == 0)
    {
        // A value set a moment before, still waiting for its write: written
        // now, on its own. Left waiting, it was written after the batch --
        // or, the batch failing, lost to load()'s read of what is saved.
        save_unsaved();
        g_batch_changed  = false;
        g_batch_failed   = false;
        g_batch_problems = store::problems();
        if (store::is_open())
            g_batch_tx = std::make_unique<dil::sql::Transaction>(store::db());
        // Not begun: the batch has failed already (commit reads the settings
        // again), said here where it happened.
        if (g_batch_tx && !g_batch_tx->ok())
        {
            g_batch_failed = true;
            dil::log_warning("maczee", "settings: no transaction to set them together in: %s",
                             store::db().error().c_str());
        }
    }
}

bool Batch::began() const { return !g_batch_failed; }

bool Batch::commit()
{
    if (g_batch_depth > 1 || !g_batch_tx)
        return g_batch_depth > 1 || !store::is_open();
    bool ok = g_batch_tx->ok() && !g_batch_failed && store::problems() == g_batch_problems;
    if (ok && !g_batch_tx->commit())
    {
        dil::log_warning("maczee", "settings: saving them together: %s", store::db().error().c_str());
        ok = false;
    }
    g_batch_tx.reset();   // rolled back when not committed
    if (!ok)
    {
        // Cfg and g_vals held what was set under the batch: back to what
        // maczee.db holds. load() says its change as the batch ends.
        dil::log_warning("maczee", "settings: what was set together was not saved: read again");
        store::forget_cached();
        load();
    }
    return ok;
}

Batch::~Batch()
{
    // The outermost one ended without commit(): its rule all the same -- a
    // write that failed rolls the whole batch back and the settings are read
    // again. Committed whatever happened before, part of a batch was kept.
    if (g_batch_depth == 1 && g_batch_tx)
        commit();
    if (--g_batch_depth > 0)
        return;
    if (g_batch_changed)
    {
        g_batch_changed = false;
        changed("");
    }
}

const ThemeColors& theme() { return g_theme; }

void system_colors_changed()
{
    if (ui::Cfg::theme().value == 11)
    {
        apply_theme();
        apply_theme_colors();
    }
}

std::vector<std::string> keys()
{
    std::vector<std::string> out;
    out.reserve(g_entries.size());
    for (const Entry& e : g_entries)
        out.emplace_back(e.p->name);
    return out;
}

} // namespace settings
} // namespace mz
