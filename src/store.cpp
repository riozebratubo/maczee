#include "src/store.h"

#include "maczee.qry.h"

#include "dil/runtime/dil_log.h"

#include "src/mac/paths.h"

#include <CoreFoundation/CoreFoundation.h>   // CFStringCompare (same_path)

#include <strings.h>   // strcasecmp (same_path)

#include <cmath>
#include <cstdio>   // rename (a damaged file set aside)
#include <ctime>
#include <map>
#include <optional>
#include <set>
#include <utility>

namespace mz {
namespace store {

namespace {

dil::sql::Database g_db;
std::string        g_folder;
int                g_problems = 0;        // warn()s so far: problems()
unsigned           g_read_failures = 0;   // read_failures()

void warn(const char* what, const std::string& detail)
{
    ++g_problems;
    dil::log_warning("maczee", "store: %s: %s", what, detail.c_str());
}

// The lists whose last read failed, by name. What a caller was handed then
// was empty, and its write -- the list it read with a pin added -- would put
// that one pin in place of the user's whole list (not caching a failed read
// is not enough: the caller still writes what it was handed). Such a write is
// refused; the next read that works (each refresh reads) lets writes through
// again. (winzee 2026-12-11 review)
std::set<std::string> g_unread;

template <typename Result>
bool read_list_ok(const std::string& list, Result& r)
{
    if (r.success)
    {
        g_unread.erase(list);
        return true;
    }
    ++g_read_failures;
    g_unread.insert(list);
    warn(list.c_str(), r.summary());
    return false;
}

bool may_write(const std::string& list)
{
    if (!g_unread.count(list))
        return true;
    warn("not written: it could not be read", list);
    return false;
}

// Whether a setter's transaction began. One that did not (maczee.db busy
// past its wait, the disk refusing) left each statement after it to be kept
// on its own: the list emptied and only part of it written back, or all of
// it written and then said to have failed. Nothing is written without it.
bool began(const dil::sql::Transaction& t)
{
    if (t.ok())
        return true;
    warn("not written: no transaction", g_db.error());
    return false;
}

std::string pins_name(int list, const std::string& monitor)
{
    return "pins " + std::to_string(list) + " '" + monitor + "'";
}

} // namespace

std::string narrow(const std::wstring& w)
{
    std::string s;
    s.reserve(w.size());
    for (wchar_t wc : w)
    {
        uint32_t c = (uint32_t)wc;
        // No character (a surrogate, past U+10FFFF): U+FFFD, not bytes that
        // are no UTF-8 (as widen() reads them back).
        if ((c >= 0xD800 && c <= 0xDFFF) || c > 0x10FFFF)
            c = 0xFFFD;
        if (c < 0x80)
            s += (char)c;
        else if (c < 0x800)
            s += (char)(0xC0 | (c >> 6)), s += (char)(0x80 | (c & 0x3F));
        else if (c < 0x10000)
            s += (char)(0xE0 | (c >> 12)), s += (char)(0x80 | ((c >> 6) & 0x3F)), s += (char)(0x80 | (c & 0x3F));
        else
            s += (char)(0xF0 | (c >> 18)), s += (char)(0x80 | ((c >> 12) & 0x3F)),
                s += (char)(0x80 | ((c >> 6) & 0x3F)), s += (char)(0x80 | (c & 0x3F));
    }
    return s;
}

std::wstring widen(const std::string& s)
{
    // Text that is not UTF-8 (a stray continuation byte, a sequence cut
    // short, an overlong form, a surrogate, past U+10FFFF) gives U+FFFD for
    // each bad byte or sequence: a lone byte was kept as a code point of its
    // own (0x80..0xFF, control characters), a cut one as half a character.
    constexpr wchar_t kBad = 0xFFFD;
    std::wstring      w;
    w.reserve(s.size());
    for (size_t i = 0; i < s.size();)
    {
        const unsigned char c = (unsigned char)s[i++];
        if (c < 0x80)
        {
            w += (wchar_t)c;
            continue;
        }
        uint32_t cp = 0, least = 0;
        int      more = 0;
        if (c >= 0xC2 && c <= 0xDF)
            cp = c & 0x1F, more = 1, least = 0x80;
        else if (c >= 0xE0 && c <= 0xEF)
            cp = c & 0x0F, more = 2, least = 0x800;
        else if (c >= 0xF0 && c <= 0xF4)
            cp = c & 0x07, more = 3, least = 0x10000;
        else
        {
            w += kBad;   // a continuation byte alone, or a lead no UTF-8 has
            continue;
        }
        int got = 0;
        for (; got < more && i < s.size() && ((unsigned char)s[i] & 0xC0) == 0x80; ++got, ++i)
            cp = (cp << 6) | ((unsigned char)s[i] & 0x3F);
        if (got < more || cp < least || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
            w += kBad;
        else
            w += (wchar_t)cp;
    }
    return w;
}

bool same_path(const std::string& a, const std::string& b)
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

namespace {

// The schema this build's statements were checked against: the highest
// Migration of maczee.qry.
constexpr int64_t kSchemaVersion = 12;

OpenProblem g_open_problem = OpenProblem::None;

// SQLITE_CORRUPT (11) or SQLITE_NOTADB (26), extended codes included: the
// file is no database any more -- not one merely busy or unwritable.
bool damaged(int code) { return (code & 0xff) == 11 || (code & 0xff) == 26; }

// One try: opened and brought up to date. `code`: SQLite's, on a failure.
bool open_once(const std::string& path, int& code)
{
    code = 0;
    if (!g_db.open(path.c_str()))
    {
        code = g_db.error_code();
        warn("open", g_db.error());
        return false;
    }
    auto m = qry::maczee::migrate(g_db);
    if (!m.success)
    {
        code = g_db.error_code();
        warn("migrate", m.summary());
        g_db.close();
        return false;
    }
    return true;
}

} // namespace

bool open()
{
    if (g_db.is_open())
        return true;

    g_open_problem = OpenProblem::None;
    g_folder = paths::support();
    std::string path = g_folder + "/maczee.db";
    int code = 0;
    if (!open_once(path, code))
    {
        g_open_problem = OpenProblem::Failed;
        if (!damaged(code))
            return false;
        // Damaged: set aside under another name (nothing of it is thrown
        // away) and a new one started -- else every start ran with nothing
        // kept, for good, and only the log said so.
        const std::string aside = path + ".damaged-" + std::to_string((long long)time(nullptr));
        if (rename(path.c_str(), aside.c_str()) != 0)
            return false;
        for (const char* ext : { "-wal", "-shm" })
            rename((path + ext).c_str(), (aside + ext).c_str());
        dil::log_warning("maczee", "store: maczee.db is damaged: kept as %s, a new one started", aside.c_str());
        if (!open_once(path, code))
            return false;
        g_open_problem = OpenProblem::Replaced;
        return true;
    }
    // Written by a later Maczee (a schema this build's statements were never
    // checked against): left alone, not read or written as if it were ours.
    if (g_db.user_version() > kSchemaVersion)
    {
        warn("open", "maczee.db is from a newer Maczee (schema " + std::to_string((long long)g_db.user_version()) + ")");
        g_db.close();
        g_open_problem = OpenProblem::Newer;
        return false;
    }
    return true;
}

OpenProblem open_problem() { return g_open_problem; }

void close()
{
    forget_cached();
    if (g_db.is_open())
        g_db.close();
}

bool is_open() { return g_db.is_open(); }

dil::sql::Database& db() { return g_db; }

std::string folder() { return g_folder; }

int problems() { return g_problems; }

unsigned read_failures() { return g_read_failures; }

std::string meta(const char* k)
{
    if (!is_open())
        return {};
    // A failed read is "unset" to the caller, and -- as the lists' -- its
    // write is refused until a read works: else the Dock's saved state (or
    // the crash marker) was written over by what was made from nothing.
    auto r = qry::Meta::GetMeta().set_k(k).run(g_db);
    if (!read_list_ok(std::string("meta ") + k, r))
        return {};
    return r.scalar ? *r.scalar : std::string();
}

void set_meta(const char* k, const std::string& v)
{
    if (!is_open() || !may_write(std::string("meta ") + k))
        return;
    auto r = qry::Meta::SetMeta().set_k(k).set_v(v).run(g_db);
    if (!r.success)
        warn("set_meta", r.summary());
}

// Each pinned list once read, kept until it is written (set_pins is the only
// writer): the bar's pins are read again on every window change while they
// step aside for running apps.
namespace {
std::map<std::pair<int, std::string>, std::vector<std::string>> g_pins;
// Each list's monitors, as read (list_key asks on every pins refresh); gone
// with any write to that list.
std::map<int, std::vector<std::string>> g_pin_monitors;
} // namespace

const std::vector<std::string>& pins(PinList list, const std::string& monitor)
{
    static const std::vector<std::string> none;
    if (!is_open())
        return none;
    const auto key = std::make_pair((int)list, monitor);
    auto       it  = g_pins.find(key);
    if (it == g_pins.end())
    {
        // A read that failed is not kept as an empty list: the next pin
        // added to it would have written that list, the others lost.
        auto r = qry::Pins::PinsOf().set_list((int)list).set_monitor(monitor).run(g_db);
        if (!read_list_ok(pins_name((int)list, monitor), r))
            return none;
        it = g_pins.emplace(key, std::move(r.values)).first;
    }
    return it->second;
}

const std::vector<std::string>& pin_monitors(PinList list)
{
    static const std::vector<std::string> none;
    if (!is_open())
        return none;
    auto it = g_pin_monitors.find((int)list);
    if (it == g_pin_monitors.end())
    {
        auto r = qry::Pins::PinMonitors().set_list((int)list).run(g_db);
        if (!read_list_ok("pin_monitors " + std::to_string((int)list), r))
            return none;
        it = g_pin_monitors.emplace((int)list, std::move(r.values)).first;
    }
    return it->second;
}

void set_pins(PinList list, const std::string& monitor, const std::vector<std::string>& given)
{
    if (!is_open() || !may_write(pins_name((int)list, monitor)))
        return;
    // A copy: `given` may be the kept list itself (pins() hands it out), gone
    // with the next line.
    const std::vector<std::string> paths = given;
    g_pins.erase(std::make_pair((int)list, monitor));
    g_pin_monitors.erase((int)list);
    dil::sql::Transaction t(g_db);
    if (!began(t))
        return;
    bool ok = true;   // every statement went in: else nothing is kept
    ok = qry::Pins::ClearPins().set_list((int)list).set_monitor(monitor).run(g_db).success && ok;
    int pos = 0;
    for (const auto& p : paths)
        ok = qry::Pins::AddPin().set_list((int)list).set_monitor(monitor).set_pos(pos++).set_path(p).run(g_db).success && ok;
    if (!ok || !t.commit())
        warn("set_pins", ok ? g_db.error() : std::string("a statement failed"));
}

// The pins' options, read once (every launch of a pin asks) and kept; the
// setters below are their only writers.
namespace {
std::optional<std::map<std::string, std::string>> g_open_in;

// A read that failed is said and not kept (read again next time), as the
// pins' lists: kept as an empty map, every pin's option was gone until a
// restart -- and a backup made meanwhile held none.
const std::map<std::string, std::string>& open_ins()
{
    static const std::map<std::string, std::string> none;
    if (!g_open_in)
    {
        auto r = qry::PinOptions::AllPinOpenIn().run(g_db);
        if (!r.success)
        {
            ++g_read_failures;   // a backup made now would hold none (backup.cpp)
            warn("pin_open_in", r.summary());
            return none;
        }
        g_open_in.emplace();
        for (const auto& [path, dir] : r.values)
            if (!dir.empty())
                (*g_open_in)[path] = dir;
    }
    return *g_open_in;
}
} // namespace

std::string pin_open_in(const std::string& path)
{
    if (!is_open() || path.empty())
        return {};
    const auto& all = open_ins();
    auto        it  = all.find(path);
    return it == all.end() ? std::string() : it->second;
}

void set_pin_open_in(const std::string& path, const std::string& dir)
{
    if (!is_open() || path.empty())
        return;
    g_open_in.reset();
    dil::sql::Transaction t(g_db);
    if (!began(t))
        return;
    auto r = qry::PinOptions::SetPinOpenIn().set_path(path).set_open_in(dir).run(g_db);
    if (!r.success)
    {
        warn("set_pin_open_in", r.summary());
        return;   // nothing kept: the transaction is rolled back as it ends
    }
    bool ok = true;   // every statement went in: else nothing is kept
    if (dir.empty())
        ok = qry::PinOptions::DropEmptyPinOptions().run(g_db).success && ok;
    if (!ok || !t.commit())
        warn("set_pin_open_in", ok ? g_db.error() : std::string("a statement failed"));
}

std::map<std::string, std::string> pin_open_ins()
{
    if (!is_open())
        return {};
    return open_ins();
}

void set_pin_open_ins(const std::map<std::string, std::string>& all)
{
    if (!is_open())
        return;
    g_open_in.reset();
    dil::sql::Transaction t(g_db);
    if (!began(t))
        return;
    bool ok = true;   // every statement went in: else nothing is kept
    ok = qry::PinOptions::ClearPinOpenIns().run(g_db).success && ok;
    for (const auto& [path, dir] : all)
        if (!path.empty() && !dir.empty())
            ok = qry::PinOptions::SetPinOpenIn().set_path(path).set_open_in(dir).run(g_db).success && ok;
    ok = qry::PinOptions::DropEmptyPinOptions().run(g_db).success && ok;
    if (!ok || !t.commit())
        warn("set_pin_open_ins", ok ? g_db.error() : std::string("a statement failed"));
}

// The pins' window layouts, kept as the folders are.
namespace {
std::optional<std::map<std::string, std::string>> g_place;

const std::map<std::string, std::string>& places()
{
    static const std::map<std::string, std::string> none;
    if (!g_place)
    {
        auto r = qry::PinOptions::AllPinPlace().run(g_db);
        if (!r.success)
        {
            ++g_read_failures;   // a backup made now would hold none (backup.cpp)
            warn("pin_place", r.summary());
            return none;   // not kept: read again next time (open_ins)
        }
        g_place.emplace();
        for (const auto& [path, place] : r.values)
            if (!place.empty())
                (*g_place)[path] = place;
    }
    return *g_place;
}
} // namespace

std::string pin_place(const std::string& path)
{
    if (!is_open() || path.empty())
        return {};
    const auto& all = places();
    auto        it  = all.find(path);
    return it == all.end() ? std::string() : it->second;
}

void set_pin_place(const std::string& path, const std::string& place)
{
    if (!is_open() || path.empty())
        return;
    g_place.reset();
    dil::sql::Transaction t(g_db);
    if (!began(t))
        return;
    auto r = qry::PinOptions::SetPinPlace().set_path(path).set_place(place).run(g_db);
    if (!r.success)
    {
        warn("set_pin_place", r.summary());
        return;   // nothing kept: the transaction is rolled back as it ends
    }
    bool ok = true;   // every statement went in: else nothing is kept
    if (place.empty())
        ok = qry::PinOptions::DropEmptyPinOptions().run(g_db).success && ok;
    if (!ok || !t.commit())
        warn("set_pin_place", ok ? g_db.error() : std::string("a statement failed"));
}

std::map<std::string, std::string> pin_places()
{
    if (!is_open())
        return {};
    return places();
}

void set_pin_places(const std::map<std::string, std::string>& all)
{
    if (!is_open())
        return;
    g_place.reset();
    dil::sql::Transaction t(g_db);
    if (!began(t))
        return;
    bool ok = true;   // every statement went in: else nothing is kept
    ok = qry::PinOptions::ClearPinPlaces().run(g_db).success && ok;
    for (const auto& [path, place] : all)
        if (!path.empty() && !place.empty())
            ok = qry::PinOptions::SetPinPlace().set_path(path).set_place(place).run(g_db).success && ok;
    ok = qry::PinOptions::DropEmptyPinOptions().run(g_db).success && ok;
    if (!ok || !t.commit())
        warn("set_pin_places", ok ? g_db.error() : std::string("a statement failed"));
}

// The pins' display names, kept as the folders are.
namespace {
std::optional<std::map<std::string, std::string>> g_pin_names;

const std::map<std::string, std::string>& names()
{
    static const std::map<std::string, std::string> none;
    if (!g_pin_names)
    {
        auto r = qry::PinOptions::AllPinName().run(g_db);
        if (!r.success)
        {
            ++g_read_failures;   // a backup made now would hold none (backup.cpp)
            warn("pin_name", r.summary());
            return none;   // not kept: read again next time (open_ins)
        }
        g_pin_names.emplace();
        for (const auto& [path, name] : r.values)
            if (!name.empty())
                (*g_pin_names)[path] = name;
    }
    return *g_pin_names;
}
} // namespace

std::string pin_name(const std::string& path)
{
    if (!is_open() || path.empty())
        return {};
    const auto& all = names();
    auto        it  = all.find(path);
    return it == all.end() ? std::string() : it->second;
}

void set_pin_name(const std::string& path, const std::string& name)
{
    if (!is_open() || path.empty())
        return;
    g_pin_names.reset();
    dil::sql::Transaction t(g_db);
    if (!began(t))
        return;
    auto r = qry::PinOptions::SetPinName().set_path(path).set_name(name).run(g_db);
    if (!r.success)
    {
        warn("set_pin_name", r.summary());
        return;   // nothing kept: the transaction is rolled back as it ends
    }
    bool ok = true;   // every statement went in: else nothing is kept
    if (name.empty())
        ok = qry::PinOptions::DropEmptyPinOptions().run(g_db).success && ok;
    if (!ok || !t.commit())
        warn("set_pin_name", ok ? g_db.error() : std::string("a statement failed"));
}

std::map<std::string, std::string> pin_names()
{
    if (!is_open())
        return {};
    return names();
}

void set_pin_names(const std::map<std::string, std::string>& all)
{
    if (!is_open())
        return;
    g_pin_names.reset();
    dil::sql::Transaction t(g_db);
    if (!began(t))
        return;
    bool ok = true;   // every statement went in: else nothing is kept
    ok = qry::PinOptions::ClearPinNames().run(g_db).success && ok;
    for (const auto& [path, name] : all)
        if (!path.empty() && !name.empty())
            ok = qry::PinOptions::SetPinName().set_path(path).set_name(name).run(g_db).success && ok;
    ok = qry::PinOptions::DropEmptyPinOptions().run(g_db).success && ok;
    if (!ok || !t.commit())
        warn("set_pin_names", ok ? g_db.error() : std::string("a statement failed"));
}

// The pins' parameters, kept as the folders are.
namespace {
std::optional<std::map<std::string, std::string>> g_pin_params;

const std::map<std::string, std::string>& params_by_path()
{
    static const std::map<std::string, std::string> none;
    if (!g_pin_params)
    {
        auto r = qry::PinOptions::AllPinParams().run(g_db);
        if (!r.success)
        {
            ++g_read_failures;   // a backup made now would hold none (backup.cpp)
            warn("pin_params", r.summary());
            return none;   // not kept: read again next time (open_ins)
        }
        g_pin_params.emplace();
        for (const auto& [path, params] : r.values)
            if (!params.empty())
                (*g_pin_params)[path] = params;
    }
    return *g_pin_params;
}
} // namespace

std::string pin_params(const std::string& path)
{
    if (!is_open() || path.empty())
        return {};
    const auto& all = params_by_path();
    auto        it  = all.find(path);
    return it == all.end() ? std::string() : it->second;
}

void set_pin_params(const std::string& path, const std::string& params)
{
    if (!is_open() || path.empty())
        return;
    g_pin_params.reset();
    dil::sql::Transaction t(g_db);
    if (!began(t))
        return;
    auto r = qry::PinOptions::SetPinParams().set_path(path).set_params(params).run(g_db);
    if (!r.success)
    {
        warn("set_pin_params", r.summary());
        return;   // nothing kept: the transaction is rolled back as it ends
    }
    bool ok = true;   // every statement went in: else nothing is kept
    if (params.empty())
        ok = qry::PinOptions::DropEmptyPinOptions().run(g_db).success && ok;
    if (!ok || !t.commit())
        warn("set_pin_params", ok ? g_db.error() : std::string("a statement failed"));
}

std::map<std::string, std::string> all_pin_params()
{
    if (!is_open())
        return {};
    return params_by_path();
}

void set_all_pin_params(const std::map<std::string, std::string>& all)
{
    if (!is_open())
        return;
    g_pin_params.reset();
    dil::sql::Transaction t(g_db);
    if (!began(t))
        return;
    bool ok = true;   // every statement went in: else nothing is kept
    ok = qry::PinOptions::ClearPinParams().run(g_db).success && ok;
    for (const auto& [path, params] : all)
        if (!path.empty() && !params.empty())
            ok = qry::PinOptions::SetPinParams().set_path(path).set_params(params).run(g_db).success && ok;
    ok = qry::PinOptions::DropEmptyPinOptions().run(g_db).success && ok;
    if (!ok || !t.commit())
        warn("set_all_pin_params", ok ? g_db.error() : std::string("a statement failed"));
}

void note_launch(const std::string& path)
{
    if (!is_open() || path.empty())
        return;
    const int64_t unix_s = (int64_t)time(nullptr);
    // Its score as of its last launch, decayed to now, and this one added:
    // one read (two before) and the write, in one transaction -- one sync of
    // the file, and the score written is the one read.
    dil::sql::Transaction t(g_db);
    if (!began(t))
        return;
    const auto was = qry::Launches::LaunchOf().set_path(path).run(g_db);
    // A read that failed is no "never launched": its score written as 1
    // lost all the use before it.
    if (!was.success)
    {
        warn("note_launch", was.summary());
        return;
    }
    const double now = (was.row ? launch_score_now(was.row->score, was.row->last, unix_s) : 0.0) + 1.0;
    auto r = qry::Launches::NoteLaunch().set_path(path).set_at(unix_s).set_score(now).run(g_db);
    if (!r.success)
        warn("note_launch", r.summary());
    else if (!t.commit())
        warn("note_launch", g_db.error());
}

double launch_score_now(double score, int64_t last, int64_t now)
{
    if (score <= 0)
        return 0;
    const double days = now > last ? (double)(now - last) / 86400.0 : 0.0;
    return score * std::exp2(-days / kLaunchHalfLifeDays);
}

void drop_old_launches()
{
    if (!is_open())
        return;
    // Two years: long past where "how lately" still counts for anything
    // (apps.cpp usage_of gives its least after half a year).
    constexpr int64_t kKeptSeconds = 2LL * 365 * 24 * 60 * 60;
    const int64_t unix_s = (int64_t)time(nullptr);
    auto r = qry::Launches::DropLaunchesBefore().set_at(unix_s - kKeptSeconds).run(g_db);
    if (!r.success)
        warn("drop_old_launches", r.summary());
}

std::vector<Launch> launches()
{
    std::vector<Launch> out;
    if (!is_open())
        return out;
    auto r = qry::Launches::AllLaunches().run(g_db);
    if (!r.success)
    {
        ++g_read_failures;   // a backup made now would hold none (backup.cpp)
        warn("launches", r.summary());
    }
    out.reserve(r.rows.size());
    for (auto& row : r.rows)
    {
        if (!row.path)
            continue;
        Launch l;
        l.path  = std::move(*row.path);
        l.count = row.count;
        l.last  = row.last;
        l.score = row.score;
        out.push_back(std::move(l));
    }
    return out;
}

void set_launches(const std::vector<Launch>& all)
{
    if (!is_open())
        return;
    dil::sql::Transaction t(g_db);
    if (!began(t))
        return;
    bool ok = true;   // every statement went in: else nothing is kept
    ok = qry::Launches::ClearLaunches().run(g_db).success && ok;
    for (const auto& l : all)
        if (!l.path.empty() && l.count > 0)
            ok = qry::Launches::PutLaunch().set_path(l.path).set_count(l.count).set_at(l.last).set_score(l.score).run(g_db).success && ok;
    if (!ok || !t.commit())
        warn("set_launches", ok ? g_db.error() : std::string("a statement failed"));
}

// The tray lists are read on every tray change (each icon update): kept here
// once read, and read again after a write -- every writer goes through the
// setters below (the tray, the settings window, backup, the Winzee import).
namespace {
std::optional<std::vector<std::string>> g_tray_order, g_tray_hidden, g_tray_removed, g_task_order;

// A list read into `cache` once; a read that failed is said and not kept
// (read again next time), as the pins' lists.
template <class Query>
std::vector<std::string> cached_list(std::optional<std::vector<std::string>>& cache, Query query, const char* what)
{
    if (!is_open())
        return {};
    if (!cache)
    {
        auto r = query.run(g_db);
        if (!read_list_ok(what, r))
            return {};
        cache = std::move(r.values);
    }
    return *cache;
}
} // namespace

std::vector<std::string> tray_order()
{
    return cached_list(g_tray_order, qry::TrayOrder::TrayOrderAll(), "tray_order");
}

void set_tray_order(const std::vector<std::string>& keys)
{
    if (!is_open() || !may_write("tray_order"))
        return;
    g_tray_order.reset();
    dil::sql::Transaction t(g_db);
    if (!began(t))
        return;
    bool ok = true;   // every statement went in: else nothing is kept
    ok = qry::TrayOrder::ClearTrayOrder().run(g_db).success && ok;
    int pos = 0;
    for (const auto& k : keys)
        ok = qry::TrayOrder::AddTrayOrder().set_pos(pos++).set_key(k).run(g_db).success && ok;
    if (!ok || !t.commit())
        warn("set_tray_order", ok ? g_db.error() : std::string("a statement failed"));
}

std::vector<std::string> task_order()
{
    return cached_list(g_task_order, qry::TaskOrder::TaskOrderAll(), "task_order");
}

void set_task_order(const std::vector<std::string>& keys)
{
    if (!is_open() || !may_write("task_order"))
        return;
    g_task_order.reset();
    dil::sql::Transaction t(g_db);
    if (!began(t))
        return;
    bool ok = true;   // every statement went in: else nothing is kept
    ok = qry::TaskOrder::ClearTaskOrder().run(g_db).success && ok;
    int pos = 0;
    for (const auto& k : keys)
        ok = qry::TaskOrder::AddTaskOrder().set_pos(pos++).set_key(k).run(g_db).success && ok;
    if (!ok || !t.commit())
        warn("set_task_order", ok ? g_db.error() : std::string("a statement failed"));
}

std::vector<std::string> tray_hidden()
{
    return cached_list(g_tray_hidden, qry::TrayHidden::TrayHiddenAll(), "tray_hidden");
}

void set_tray_hidden(const std::vector<std::string>& keys)
{
    if (!is_open() || !may_write("tray_hidden"))
        return;
    g_tray_hidden.reset();
    dil::sql::Transaction t(g_db);
    if (!began(t))
        return;
    bool ok = true;   // every statement went in: else nothing is kept
    ok = qry::TrayHidden::ClearTrayHidden().run(g_db).success && ok;
    for (const auto& k : keys)
        ok = qry::TrayHidden::AddTrayHidden().set_key(k).run(g_db).success && ok;
    if (!ok || !t.commit())
        warn("set_tray_hidden", ok ? g_db.error() : std::string("a statement failed"));
}

std::vector<std::string> tray_removed()
{
    return cached_list(g_tray_removed, qry::TrayRemoved::TrayRemovedAll(), "tray_removed");
}

void set_tray_removed(const std::vector<std::string>& keys)
{
    if (!is_open() || !may_write("tray_removed"))
        return;
    g_tray_removed.reset();
    dil::sql::Transaction t(g_db);
    if (!began(t))
        return;
    bool ok = true;   // every statement went in: else nothing is kept
    ok = qry::TrayRemoved::ClearTrayRemoved().run(g_db).success && ok;
    for (const auto& k : keys)
        ok = qry::TrayRemoved::AddTrayRemoved().set_key(k).run(g_db).success && ok;
    if (!ok || !t.commit())
        warn("set_tray_removed", ok ? g_db.error() : std::string("a statement failed"));
}

void forget_cached()
{
    g_pins.clear();
    g_pin_monitors.clear();
    g_open_in.reset();
    g_place.reset();
    g_pin_names.reset();
    g_pin_params.reset();
    g_tray_order.reset();
    g_tray_hidden.reset();
    g_tray_removed.reset();
    g_task_order.reset();
}

} // namespace store
} // namespace mz
