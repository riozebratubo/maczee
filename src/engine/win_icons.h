// The icons on the bars and in the apps menu, as image providers drawn on
// DIL's picture worker (asynchronous: true), at the size an Image asks for
// (icons.mm). A Mac window has no icon of its own: a task button shows its
// app's, as the Dock does.
//
// The cache, as winzee keeps its pictures: each icon drawn once per file and
// size, kept in memory by DIL's own picture cache (by source and size, under
// its byte budget) and on disk here (~/Library/Caches/Maczee/icons/), the disk
// copy taken while the file (an app's Info.plist) has the same modification
// time. "Rebuild icon cache" forgets both (a new generation in every source).
#pragma once

#include "src/mac/compat.h"

#include <cstdint>
#include <string>
#include <vector>

namespace mz {
namespace engine {

// Registers the providers ("mzfile", "mzwin"; a ghost shows its window's
// "mzwin" source). Once, before the bars show.
void start_window_icons();

// A window's icon: its app's. Frame thread (the tracker says the app).
std::string window_icon_source(HWND hwnd, uint32_t gen);

// A file's own icon (an app bundle, a document, a folder):
// "image://mzfile/<gen>/<path>".
std::string file_icon_source(const std::string& path_utf8);

// winzee's closing-button copies: the app's icon stays drawable after its
// window is gone, so a ghost shows the same source. Kept for the callers.
inline void        keep_button_pictures(bool) {}
std::string        ghost_icon_source(HWND hwnd, int ghost);
inline void        drop_ghost_icons(const std::vector<int>&) {}
inline void        keep_window_pictures(const std::vector<HWND>&) {}
inline void        forget_missing_app_ids() {}

// "Rebuild icon cache": the caches emptied and every source changed once, so
// DIL loads each picture afresh. The rows holding them are made again by
// their modules.
void bump_icon_generation();

// macOS gone light or dark: icons are drawn as the system's appearance has
// them (an app's icon may have a dark variant) and kept apart by it on disk.
// True when it changed -- every source changed then, the rows made again by
// their modules. Frame thread.
bool icons_follow_system_appearance();

} // namespace engine
} // namespace mz
