// The window server's own word on windows (CoreGraphics), for what the
// tracker's list leaves out: a window on a Space not in front is missing from
// its app's Accessibility list, yet open. Header only (no Objective-C), for
// tasks.cpp and pins.cpp. Any thread; each call is one message to the window
// server.
#pragma once

#include "src/mac/compat.h"

#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CGWindow.h>

#include <dlfcn.h>

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace mz {
namespace window_server {

namespace detail {

inline int number_in(CFDictionaryRef d, CFStringRef key)
{
    int        v = 0;
    const auto n = (CFNumberRef)CFDictionaryGetValue(d, key);
    if (n && CFGetTypeID(n) == CFNumberGetTypeID())
        CFNumberGetValue(n, kCFNumberIntType, &v);
    return v;
}

} // namespace detail

// Of `windows`, those the window server still knows -- on any Space,
// minimized, hidden -- each with its owner's process ID. One it no longer
// knows is closed. (The array holds the numbers themselves as its values:
// pointer-sized each, not a CGWindowID array cast.)
inline std::unordered_map<HWND, int> owners(const std::vector<HWND>& windows)
{
    std::unordered_map<HWND, int> out;
    if (windows.empty())
        return out;
    std::vector<const void*> values;
    values.reserve(windows.size());
    for (HWND h : windows)
        values.push_back((const void*)(uintptr_t)id_of_hwnd(h));
    CFArrayRef ids = CFArrayCreate(nullptr, values.data(), (CFIndex)values.size(), nullptr);
    if (!ids)
        return out;
    if (CFArrayRef info = CGWindowListCreateDescriptionFromArray(ids))
    {
        for (CFIndex i = 0, n = CFArrayGetCount(info); i < n; ++i)
        {
            const auto d = (CFDictionaryRef)CFArrayGetValueAtIndex(info, i);
            if (!d || CFGetTypeID(d) != CFDictionaryGetTypeID())
                continue;
            if (const int id = detail::number_in(d, kCGWindowNumber))
                out.emplace(hwnd_of_id((uint32_t)id), detail::number_in(d, kCGWindowOwnerPID));
        }
        CFRelease(info);
    }
    CFRelease(ids);
    return out;
}

// Whether the window server has `window` on a Space -- any, not only the one
// in front: 1 yes, 0 none (a window its app ordered out, closed but kept for
// later, hidden), -1 it cannot say. The call is the window server's private
// one (CGSCopySpacesForWindows), looked up at run time: missing, -1, never a
// failed link.
inline int on_a_space(HWND window)
{
    using Connection = int (*)();
    using Spaces     = CFArrayRef (*)(int, int, CFArrayRef);
    static const Connection connection = (Connection)dlsym(RTLD_DEFAULT, "CGSMainConnectionID");
    static const Spaces     spaces     = (Spaces)dlsym(RTLD_DEFAULT, "CGSCopySpacesForWindows");
    if (!connection || !spaces)
        return -1;
    const int   id  = (int)id_of_hwnd(window);
    CFNumberRef num = CFNumberCreate(nullptr, kCFNumberIntType, &id);
    if (!num)
        return -1;
    const void* value = num;
    CFArrayRef  ids   = CFArrayCreate(nullptr, &value, 1, &kCFTypeArrayCallBacks);
    CFRelease(num);
    if (!ids)
        return -1;
    constexpr int kAllSpaces = 0x7;   // the current, the others, the user's
    CFArrayRef    found      = spaces(connection(), kAllSpaces, ids);
    CFRelease(ids);
    if (!found)
        return -1;
    const int out = CFArrayGetCount(found) > 0 ? 1 : 0;
    CFRelease(found);
    return out;
}

// Every window the window server knows now, on every Space. Their numbers
// alone (CGWindowListCreate: the array's values are the numbers themselves),
// not a dictionary of each window's owner, name, bounds and the rest made
// for every window on the Mac and thrown away.
inline std::vector<HWND> all_windows()
{
    std::vector<HWND> out;
    if (CFArrayRef ids = CGWindowListCreate(kCGWindowListOptionAll, kCGNullWindowID))
    {
        const CFIndex n = CFArrayGetCount(ids);
        out.reserve((size_t)n);
        for (CFIndex i = 0; i < n; ++i)
            if (const auto id = (uint32_t)(uintptr_t)CFArrayGetValueAtIndex(ids, i))
                out.push_back(hwnd_of_id(id));
        CFRelease(ids);
    }
    return out;
}

} // namespace window_server
} // namespace mz
