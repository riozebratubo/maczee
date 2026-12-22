// Jump lists in the task buttons' and the pinned apps' menus: none on
// macOS (jumps.cpp), every list empty; the calls the bar makes are kept.
#pragma once

#include "api_jumps.dil.h"

#include <string>
#include <vector>

namespace mz {
namespace jumps {

// The jump list of a task button's window (its key) or of a pinned app (its
// path), as its menu shows it: no rows when it has none.
ui::JumpList for_window(const std::string& task_key);
ui::JumpList for_path(const std::string& path);

// The same lists read ahead while the mouse is on a task button or a pin
// (winzee's: the first read of an app's list took ~50 ms). Nothing to read
// on macOS: kept for the bar's calls.
void prefetch_window(const std::string& task_key);
void prefetch_path(const std::string& path);

// Opens a row of a list read (a heading: nothing), from the bar on `screen`.
// Every list is empty here: nothing to open.
void open(const ui::JumpRow& row, const std::string& screen);

} // namespace jumps
} // namespace mz
