#include "src/engine/fuzzy.h"

#include <CoreFoundation/CoreFoundation.h>

#include <algorithm>
#include <climits>
#include <cwctype>
#include <unordered_map>

namespace mz {
namespace engine {

namespace {

// Unicode's classes, as CoreFoundation knows them (wchar_t is UTF-32 here).
bool in_set(CFCharacterSetPredefinedSet which, wchar_t c)
{
    return CFCharacterSetIsLongCharacterMember(CFCharacterSetGetPredefined(which), (UTF32Char)c);
}
bool alnum(wchar_t c) { return in_set(kCFCharacterSetAlphaNumeric, c); }
bool upper(wchar_t c) { return in_set(kCFCharacterSetUppercaseLetter, c); }
bool lower(wchar_t c) { return in_set(kCFCharacterSetLowercaseLetter, c); }

// Decomposed (é -> e + U+0301) and folded as CoreFoundation folds text for a
// comparison that ignores case, accents and width -- full-width "ＡＢＣ" is
// "abc", as Finder's search finds it -- as one string. (Lower-cased only, a
// full-width name was found by full-width letters alone.)
std::wstring decompose_lower(const wchar_t* src, size_t len)
{
    CFStringRef in = CFStringCreateWithBytes(nullptr, (const UInt8*)src, (CFIndex)(len * sizeof(wchar_t)),
                                             kCFStringEncodingUTF32LE, false);
    if (!in)
        return std::wstring(src, len);
    CFMutableStringRef m = CFStringCreateMutableCopy(nullptr, 0, in);
    CFRelease(in);
    if (!m)
        return std::wstring(src, len);
    CFStringNormalize(m, kCFStringNormalizationFormD);
    CFStringFold(m, kCFCompareCaseInsensitive | kCFCompareDiacriticInsensitive | kCFCompareWidthInsensitive, nullptr);
    const CFIndex n = CFStringGetLength(m);
    std::wstring out((size_t)n, L'\0');
    CFIndex used = 0;
    CFStringGetBytes(m, CFRangeMake(0, n), kCFStringEncodingUTF32LE, '?', false, (UInt8*)out.data(),
                     (CFIndex)(out.size() * sizeof(wchar_t)), &used);
    out.resize((size_t)used / sizeof(wchar_t));
    CFRelease(m);
    return out;
}

// Whether a word starts at s[i]: after a non-letter, at a lower -> upper step
// ("visualStudio"), at the last capital of a run that a lower-case letter
// follows ("VSCode": the C), and where digits begin or end. Meaningful only
// on the name as written: folded, every letter is lower case.
bool word_start(const std::wstring& s, size_t i)
{
    if (i == 0)
        return true;
    wchar_t a = s[i - 1], b = s[i];
    if (!alnum(a))
        return alnum(b);
    if (lower(a) && upper(b))
        return true;
    if (upper(a) && upper(b) && i + 1 < s.size() && lower(s[i + 1]))
        return true;
    return (iswdigit(a) != 0) != (iswdigit(b) != 0);
}

// The combining diacritics (their blocks: plain accents, not the vowel signs
// of the scripts that write vowels as marks, which tell words apart). Only
// U+0300..U+036F were dropped: the extended and supplementary blocks' marks
// were kept, and a name with one was not found without it.
bool is_mark(wchar_t c)
{
    return (c >= 0x0300 && c <= 0x036F) || (c >= 0x1AB0 && c <= 0x1AFF) || (c >= 0x1DC0 && c <= 0x1DFF) ||
           (c >= 0x20D0 && c <= 0x20FF) || (c >= 0xFE20 && c <= 0xFE2F);
}

// One character of `src`, decomposed, its marks dropped and lower-cased,
// appended to `out`. ASCII, the common case, without CoreFoundation; any
// other character folded once and kept (per thread): a CFString was made,
// normalized and folded for every accented or non-Latin letter of every
// app's name each time the list was made again.
void fold_into(const wchar_t* src, int len, std::wstring& out)
{
    if (len == 1 && src[0] < 0x80)
    {
        out.push_back((wchar_t)towlower(src[0]));
        return;
    }
    thread_local std::unordered_map<wchar_t, std::wstring> t_folded;
    if (len == 1)
    {
        auto it = t_folded.find(src[0]);
        if (it == t_folded.end())
        {
            std::wstring f;
            for (wchar_t c : decompose_lower(src, 1))
                if (!is_mark(c))
                    f.push_back(c);
            it = t_folded.emplace(src[0], std::move(f)).first;
        }
        out += it->second;
        return;
    }
    for (wchar_t c : decompose_lower(src, (size_t)len))
        if (!is_mark(c))
            out.push_back(c);
}

// The letters-in-order pass's two rows, kept from one call to the next: two
// vectors of the name's length were made for every app at every key typed.
// Per thread, as the search may run on any.
thread_local std::vector<int> t_prev, t_cur;

int score(const std::wstring& name, const std::vector<bool>& starts, uint64_t chars, const std::wstring& needle,
          bool partial)
{
    if (needle.empty())
        return 1;
    auto start_at = [&](size_t i) { return i < starts.size() && starts[i]; };
    // Held as written: the best place it is held at.
    int    best = 0;
    size_t at   = name.find(needle);
    // A query of one letter counts only at the start of the name or of one
    // of its words, as each one-letter word of a longer query does (below):
    // held anywhere, "a" matched nearly every app (2026-11-29 review). Its
    // letters-in-order pass needs a word start too (kStrictLen).
    const bool one = needle.size() == 1;
    while (at != std::wstring::npos)
    {
        if (one && at != 0 && !start_at(at))
        {
            at = name.find(needle, at + 1);
            continue;
        }
        int sc = 10000;
        if (at == 0)
            sc += needle.size() == name.size() ? 4000 : 2000;
        else if (start_at(at))
            sc += 1000;
        sc -= (int)std::min<size_t>(at, 200) * 3;
        sc -= (int)std::min<size_t>(name.size() - needle.size(), 300);
        best = std::max(best, sc);
        at   = name.find(needle, at + 1);
    }
    if (best > 0)
        return best;
    // Several words, each held as written somewhere, in any order: "studio
    // visual" finds Visual Studio, "visual " (a space typed after) still
    // finds it (2026-11-29 review). Scored just under the "anywhere" range
    // (9000..9099, match_kind 1; "anywhere" goes down to 9100), by its
    // weakest word: under the query held as one piece, however far into a
    // long name that is, over its letters merely in order.
    if (needle.find(L' ') != std::wstring::npos)
    {
        int    weakest = INT_MAX, words = 0;
        size_t from    = 0;
        while (from < needle.size())
        {
            const size_t a = needle.find_first_not_of(L' ', from);
            if (a == std::wstring::npos)
                break;
            const size_t       b    = needle.find(L' ', a);
            const std::wstring word = needle.substr(a, b == std::wstring::npos ? std::wstring::npos : b - a);
            int                w    = score(name, starts, chars, word, false);
            // A word of one letter counts only at the start of one of the
            // name's words ("visual s": Studio's s): held anywhere, nearly
            // every name has it, and "v s" ranked nearly every app as a match
            // (2026-11-29 review). Over 10000 is the name's start or a word's
            // (the ranges in match_kind).
            if (word.size() == 1 && w <= 10000)
                w = 0;
            if (w <= 0)
            {
                weakest = 0;
                break;
            }
            weakest = std::min(weakest, w);
            ++words;
            from = b == std::wstring::npos ? needle.size() : b;
        }
        if (words > 0 && weakest > 0)
            return 9000 + std::clamp((weakest - 9100) / 50, 0, 99);
    }
    if (!partial)
        return 0;
    // Its letters in order: side by side and at word starts count most --
    // the best placing of them, not the leftmost (which took "vsc"'s s from
    // "Visual" rather than "Studio" and lost the word-start points). A small
    // dynamic program: cur[i] the best score with the needle's letter k at
    // name[i] (kNone: it cannot be there).
    //
    // Letters skipped between two matched ones cost kGap each, and letters
    // before the first kLead each (up to kLeadMax): without that every
    // scattered placing scored the same as a tight one, and a short query
    // matched nearly every long name alike (2026-11-26 review). A query of
    // up to kStrictLen letters must also start at a word start ("np"
    // scattered through "Snipping Tool" no more); its later letters may land
    // anywhere, paying for the gap, a word start scoring more ("ps" finds
    // "Windows PowerShell" first, and "Photoshop" too -- with word starts
    // only for every letter it did not). Longer ones may start anywhere.
    const size_t n = name.size(), m = needle.size();
    if (m > n || (char_mask(needle) & ~chars) != 0)
        return 0;   // too long, or a letter the name has not got
    constexpr int    kNone      = INT_MIN / 4;
    constexpr int    kGap       = 2;
    constexpr int    kLead      = 1;
    constexpr size_t kLeadMax   = 20;
    constexpr size_t kStrictLen = 2;
    const bool       strict     = m <= kStrictLen;
    std::vector<int>& prev = t_prev;
    std::vector<int>& cur  = t_cur;
    prev.assign(n, kNone);
    cur.assign(n, kNone);
    for (size_t k = 0; k < m; ++k)
    {
        // The best of prev[j] + kGap * j for j <= i - 2: a gapped step from j
        // to i scores prev[j] - kGap * (i - j - 1), the same less kGap * (i - 1).
        int best_before = kNone;
        for (size_t i = 0; i < n; ++i)
        {
            cur[i] = kNone;
            if (k > 0 && i >= 2 && prev[i - 2] != kNone)
                best_before = std::max(best_before, prev[i - 2] + kGap * (int)(i - 2));
            if (name[i] != needle[k])
                continue;
            const bool ws   = start_at(i);
            const int  here = 10 + (ws ? 15 : 0);
            if (k == 0)
            {
                if (!strict || ws)
                    cur[i] = here - kLead * (int)std::min(i, kLeadMax);
            }
            else
            {
                int from = kNone;
                if (i >= 1 && prev[i - 1] != kNone)
                    from = prev[i - 1] + 20;
                if (best_before != kNone)
                    from = std::max(from, best_before - kGap * (int)(i - 1));
                if (from != kNone)
                    cur[i] = from + here;
            }
        }
        std::swap(prev, cur);
    }
    const int sc = n ? *std::max_element(prev.begin(), prev.end()) : kNone;
    // Kept positive (0 is "no match"), and below every held-as-written score
    // however long the query: a long one (45 a letter at most) went past
    // 9000 and was taken for its words in any order (match_kind 1).
    return sc == kNone ? 0 : std::clamp(sc + 200, 1, 8999);
}

} // namespace

uint64_t char_mask(const std::wstring& s)
{
    uint64_t m = 0;
    for (wchar_t c : s)
    {
        unsigned bit;
        if (c >= L'a' && c <= L'z')
            bit = (unsigned)(c - L'a');
        else if (c >= L'0' && c <= L'9')
            bit = 26 + (unsigned)(c - L'0');
        else
            bit = 36 + (unsigned)c % 28;
        m |= 1ull << bit;
    }
    return m;
}

std::wstring fold(const std::wstring& s)
{
    if (s.empty())
        return s;
    // Decomposed (é -> e + U+0301), lower case, then the marks dropped.
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t c : decompose_lower(s.data(), s.size()))
        if (!is_mark(c))
            out.push_back(c);
    return out;
}

FoldedName fold_name(const std::wstring& s)
{
    // Character by character, so each folded character knows whether a word
    // starts at the character it came from -- judged on the name as written,
    // where its capitals still are.
    FoldedName f;
    f.text.reserve(s.size());
    f.starts.reserve(s.size());
    for (size_t i = 0; i < s.size();)
    {
        const int    len   = 1;   // UTF-32: a character is one unit
        const bool   start = word_start(s, i);
        const size_t from  = f.text.size();
        fold_into(s.data() + i, len, f.text);
        for (size_t k = from; k < f.text.size(); ++k)
            f.starts.push_back(k == from && start);
        i += (size_t)len;
    }
    f.chars = char_mask(f.text);
    return f;
}

int match_kind(int sc)
{
    // score()'s ranges, held as written: the whole name 14000; its start
    // 12000 less the letters left over (at most 300); a word's start 11000
    // less 3 a place (at most 600) and the letters left over; anywhere 10000
    // less the same (down to 9100); its words in any order 9000..9099. Letters in order stay
    // in the hundreds.
    return sc >= 14000 ? 4 : sc >= 11700 ? 3 : sc >= 10100 ? 2 : sc >= 9000 ? 1 : 0;
}

int match_score(const FoldedName& name, const std::wstring& needle, bool partial)
{
    return score(name.text, name.starts, name.chars, needle, partial);
}

int match_score(const std::wstring& name, const std::wstring& needle, bool partial)
{
    // Word starts as the folded text shows them (no capitals left).
    std::vector<bool> starts(name.size());
    for (size_t i = 0; i < name.size(); ++i)
        starts[i] = word_start(name, i);
    return score(name, starts, char_mask(name), needle, partial);
}

} // namespace engine
} // namespace mz
