#include "src/engine/fuzzy.h"

#include "dil/search/dil_search.h"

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

// The menu's rules, of DIL's shared engine (dil/search): the name's start
// before a word's start before anywhere, the query's words in any order, one
// letter only at a word's start, and -- when `partial` -- its letters in
// order, a query of up to two beginning at a word's start, always scored
// under a query held as written.
const dil::search::Options kSearch = dil::search::Options::launcher();

int score(const std::wstring& name, const std::vector<bool>& starts, uint64_t chars, const std::wstring& needle,
          bool partial)
{
    dil::search::Folded<wchar_t> n;
    n.text   = name.data();
    n.length = (int)name.size();
    n.starts = &starts;
    n.mask   = chars;
    return dil::search::score(n, needle.data(), (int)needle.size(), partial, kSearch);
}

} // namespace

uint64_t char_mask(const std::wstring& s) { return dil::search::letter_mask(s.data(), s.size()); }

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
