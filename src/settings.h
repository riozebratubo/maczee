// The shell's settings: the properties of the Cfg global (ui/globals.dil,
// `global Cfg reflect`), declared there once with their defaults and ranges,
// under the same keys as Winzee's Settings.h members. Stored in maczee.db's
// `setting` table -- only what differs from the default has a row. A change
// is saved at once and set on Cfg, which the .dil reads as it is and C++ reads
// typed (ui::Cfg::showClock(), ui::Cfg::thickness().value). These functions
// are for code that goes by key: the settings window (settings_ui.cpp, its
// labels and hints), the backup, the Winzee import. Frame thread only.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace mz {
namespace settings {

enum Kind { Bool = 1, Int = 2, Color = 3, Text = 4 };

// Reads the stored values over Cfg's declared defaults, and sets Cfg. After
// store::open() (without a store: the defaults, and nothing is saved).
void load();
// load()'s last read of maczee.db failed: the values in use are the defaults,
// not the user's (a backup made of them would pass for the user's settings).
bool read_failed();

bool        has(const char* key);
Kind        kind(const char* key);
// An int setting's range (one with none: -100000..100000).
void        range(const char* key, int& min, int& max);
bool        b(const char* key);
int         i(const char* key);
// A colour as 0xRRGGBB.
uint32_t    color(const char* key);
// Text as it is; a colour as "#RRGGBB"; a bool/int as its number.
std::string s(const char* key);

// Kept within the setting's range; a colour from "#RRGGBB". An unknown key or
// a wrong kind is ignored (and logged). Saved at once.
void set_bool(const char* key, bool v);
void set_int(const char* key, int v);
void set_color(const char* key, uint32_t rgb);
void set_text(const char* key, const std::string& v);
void reset(const char* key);
void reset_all();
// Whether the setting holds its default (never changed, or reset).
bool is_default(const char* key);

// The theme's colours as the Look global has them (globals.dil), for what
// C++ draws itself: the window previews (thumbs.cpp). 0xRRGGBB each.
struct ThemeColors
{
    bool     dark   = true;
    uint32_t menuBg = 0x242424;
    uint32_t text   = 0xE8E8E8;
    uint32_t textDim = 0x838383;   // halfway from the bar's colour to text
};
const ThemeColors& theme();
// macOS' light or dark mode or its accent colour changed: the theme made
// again when it is "macOS" (theme 11), which follows them.
void system_colors_changed();

// After any value changed, with its key ("" when all may have).
void on_change(std::function<void(const std::string& key)> fn);

// Values set in the last moments, written to maczee.db now (a value is
// written once it has been still a moment): as the shell ends.
void flush();

// Many settings set together (a backup read in, the Winzee import): while one
// is alive, values are written in one transaction of maczee.db's and set on
// Cfg, and what follows from a change -- the theme, every on_change listener
// -- waits; once the last one ends, it is committed and on_change("") runs
// once. Each setting was its own commit and its own refresh of every bar
// before (about 150 of each for a backup, 2026-12-03). Nests. Anything else
// written to maczee.db meanwhile (pins, the tray's lists) joins the
// transaction.
class Batch
{
public:
    Batch();
    ~Batch();
    // Ends the transaction now, the outermost batch's only (a nested one says
    // true and leaves it to that one): true when everything written under it
    // went in. When anything failed nothing is kept -- the transaction is
    // rolled back -- and the settings are read again from maczee.db, so what
    // Cfg shows is what is saved. The changes are still said as the batch ends.
    // The outermost batch ending without it commits by the same rule.
    bool commit();
    // Whether its transaction began (maczee.db busy at that instant: no).
    // One that did not is no batch to write under: each write then went in
    // on its own, and "nothing is kept" kept some of it.
    bool began() const;
    Batch(const Batch&)            = delete;
    Batch& operator=(const Batch&) = delete;
};

// Every key, in the table's order.
std::vector<std::string> keys();

} // namespace settings
} // namespace mz
