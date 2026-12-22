// What the apps menu (apps.cpp) asks of macOS besides system.h: the app
// folders watched for changes, and names sorted in Finder's order
// (apps_mac.mm). Plain C++ in.
#pragma once

#include <functional>
#include <string>
#include <vector>

namespace mz {
namespace mac {

// `changed` (frame thread) after something changed under any of `roots` --
// an app installed, removed, renamed or updated in place: FSEvents, on the
// folders and everything under them, a second's changes reported as one.
// Started once for the life of the app; false when FSEvents refused (the
// list is then read again only as the app starts).
bool watch_app_folders(const std::vector<std::string>& roots, std::function<void()> changed);

// `names` (UTF-8) put in Finder's order (NSString localizedStandardCompare:):
// the user's language's, case and accents as it treats them, "App 2" before
// "App 10". Stable; an NSString made for each name once, not two for every
// comparison of a sort.
void sort_names(std::vector<std::string>& names);

} // namespace mac
} // namespace mz
