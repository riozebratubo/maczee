// Window previews over task buttons (showThumbnails): the window captured as
// the mouse rests on its button, shown by it with its title (thumbs.mm).
// Needs the Screen Recording permission and macOS 14. Frame thread.
#pragma once

#include <string>

namespace mz {
namespace thumbs {

// The mouse came onto a task button / left it (TaskButton's hover).
void hover(const std::string& key, const std::string& screen);
void unhover(const std::string& key);
// At once: a click, a menu opening.
void hide();
// The windows changed (tasks.cpp's refresh).
void windows_changed();

} // namespace thumbs
} // namespace mz
