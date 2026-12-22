// The handle types winzee's modules were written with, given macOS meanings,
// so the logic copied from winzee (orders, stacks, pins) reads as it did:
// types only -- no Win32 call is imitated; each module calls src/mac/
// for what it needs.
//
//   HWND      a window: its CGWindowID (the window server's number, which
//             the Accessibility API maps to with _AXUIElementGetWindow).
//   HMONITOR  a screen: its CGDirectDisplayID.
#pragma once

#include <cstdint>

struct MzWindow;
struct MzMonitor;
using HWND     = MzWindow*;
using HMONITOR = MzMonitor*;

using DWORD     = uint32_t;
using UINT      = unsigned int;
using ULONGLONG = uint64_t;

struct RECT
{
    long left = 0, top = 0, right = 0, bottom = 0;
};

namespace mz {

inline HWND     hwnd_of_id(uint32_t id) { return (HWND)(uintptr_t)id; }
inline uint32_t id_of_hwnd(HWND h) { return (uint32_t)(uintptr_t)h; }
inline HMONITOR monitor_of_id(uint32_t id) { return (HMONITOR)(uintptr_t)id; }
inline uint32_t id_of_monitor(HMONITOR m) { return (uint32_t)(uintptr_t)m; }

} // namespace mz
