// Jump lists: macOS keeps no list of an app's tasks and recent files that
// another app can read (an app's Dock menu is its own, asked of it by the
// Dock alone). Every list is empty: the menus show their other items.
#include "src/jumps.h"

namespace mz {
namespace jumps {

ui::JumpList for_window(const std::string&) { return ui::JumpList(); }
ui::JumpList for_path(const std::string&) { return ui::JumpList(); }
void         prefetch_window(const std::string&) {}
void         prefetch_path(const std::string&) {}
void         open(const ui::JumpRow&, const std::string&) {}

} // namespace jumps
} // namespace mz
