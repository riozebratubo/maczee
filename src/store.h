// maczee.db: maczee's one SQLite file, ~/Library/Application Support/Maczee/maczee.db
//. Every statement is in src/maczee.qry. Frame thread only: the
// connection is opened once, at start, and every module runs its queries on it.
#pragma once

#include "dil/sql/dil_sql.h"

#include <map>
#include <string>
#include <vector>

namespace mz {
namespace store {

// Opens (making the folder and the file when missing) and migrates. False
// when it could not: the shell then runs on the defaults, saving nothing.
bool open();
// How the last open() went: None fine; Failed the file could not be opened
// or brought up to date (nothing is kept this run); Newer it is a later
// Maczee's (left alone, nothing kept); Replaced it was damaged, set aside
// beside itself and a new one started (open() true).
enum class OpenProblem { None, Failed, Newer, Replaced };
OpenProblem open_problem();
// Closed for good (the uninstall, before its folder goes to the Trash):
// everything after reads the defaults and saves nothing, as without a file.
void close();

bool                is_open();
dil::sql::Database& db();

// The folder maczee.db is in, UTF-8.
std::string folder();

// How many reads and writes have failed so far (each one logged): a caller
// that must know whether a run of them all went in (a backup's import,
// settings::Batch::commit) compares it before and after.
int problems();

// How many reads have failed so far: an export compares it before and after,
// and writes no backup that holds a list read as empty because its read
// failed. A list whose last read failed refuses writes until a read works.
unsigned read_failures();

// Every list kept in memory here forgotten, read again when next asked: after
// a transaction that wrote some of them was rolled back (settings::Batch).
void forget_cached();

// The shell's own facts (the meta table): "" when unset.
std::string meta(const char* k);
void        set_meta(const char* k, const std::string& v);

// Pinned lists: list 0 the bar's, 1 the apps menu's top.
// monitor "" is the list every monitor shares.
enum PinList { BarPins = 0, MenuPins = 1 };
// The list as kept here (no copy made: it is read at every refresh of the
// pins). Good until that list is next written (set_pins) or forget_cached():
// copy it to change it, or to keep it across either.
const std::vector<std::string>& pins(PinList list, const std::string& monitor);
// The monitors with a list of their own (not ""), kept as pins() keeps a list
// (asked at every pins refresh): good until any list of `list` is written.
const std::vector<std::string>& pin_monitors(PinList list);
// The list written whole, in one transaction.
void set_pins(PinList list, const std::string& monitor, const std::vector<std::string>& paths);

// A pinned app's "Open in" folder (its Options window), by the path it is
// pinned as: "" when none was set (it starts in its own folder). Setting ""
// takes the option off. All of them, for the backup, read and written whole.
std::string                        pin_open_in(const std::string& path);
void                               set_pin_open_in(const std::string& path, const std::string& dir);
std::map<std::string, std::string> pin_open_ins();
void                               set_pin_open_ins(const std::map<std::string, std::string>& all);
// Its window layout ("Window" in its Options): "" as the app places it (the
// launch as it always was), "max", "left", "right", "top", "bottom",
// "snap-right", "snap-left" (Windows' snap, that half first). The same
// shape as the folders.
std::string                        pin_place(const std::string& path);
void                               set_pin_place(const std::string& path, const std::string& place);
std::map<std::string, std::string> pin_places();
void                               set_pin_places(const std::map<std::string, std::string>& all);
// Its display name ("Name" in its Options): "" when the user has not changed
// it (pins.cpp default_name_of's then). The same shape again.
std::string                        pin_name(const std::string& path);
void                               set_pin_name(const std::string& path, const std::string& name);
std::map<std::string, std::string> pin_names();
void                               set_pin_names(const std::map<std::string, std::string>& all);
// The parameters it is started with ("Parameters" in its Options), as typed:
// "" none. The same shape again.
std::string                        pin_params(const std::string& path);
void                               set_pin_params(const std::string& path, const std::string& params);
std::map<std::string, std::string> all_pin_params();
void                               set_all_pin_params(const std::map<std::string, std::string>& all);

// The tray icons' order, keys "exeName|uID".
std::vector<std::string> tray_order();
void                     set_tray_order(const std::vector<std::string>& keys);
// The tray icons put in the overflow, by the same keys.
std::vector<std::string> tray_hidden();
void                     set_tray_hidden(const std::vector<std::string>& keys);
// The tray icons switched off (shown nowhere), by the same keys.
std::vector<std::string> tray_removed();
void                     set_tray_removed(const std::vector<std::string>& keys);

// The apps' order on the task buttons (tasks.cpp, keepAppOrder): app keys.
std::vector<std::string> task_order();
void                     set_task_order(const std::vector<std::string>& keys);

// One more start of `path` from maczee, now (the apps menu's search ranks by it).
void note_launch(const std::string& path);
// The launches of what was last started two years ago or more, forgotten
// (once, as the shell starts): the table kept every path ever started.
void drop_old_launches();

// How much a path is used: a score that each launch adds 1 to and that
// halves every kLaunchHalfLifeDays -- kept as it was at the last launch
// (Launch::last), and decayed to `now` here. A burst of recent use counts
// more than old use, smoothly, with no steps at fixed ages (2026-12-03).
inline constexpr double kLaunchHalfLifeDays = 14.0;
double launch_score_now(double score, int64_t last, int64_t now);

// The whole launch history (a settings backup): each path's count, when it
// was last started (Unix seconds) and its score then; and replaced by another.
struct Launch
{
    std::string path;
    int64_t     count = 0;
    int64_t     last  = 0;
    double      score = 0;
};
std::vector<Launch> launches();
void                set_launches(const std::vector<Launch>& all);

// UTF-32 (wchar_t here) <-> UTF-8: the text the copied winzee code keeps wide.
std::string  narrow(const std::wstring& w);
std::wstring widen(const std::string& s);
// Whether two paths (UTF-8) are the same without regard to case, as the
// disk's file names are: every letter, not ASCII's alone, and whichever way
// an accented one is written (composed or not). Use this, not strcasecmp,
// which goes byte by byte and folds A-Z only.
bool same_path(const std::string& a, const std::string& b);

} // namespace store
} // namespace mz
