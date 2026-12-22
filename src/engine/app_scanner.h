// What the apps menu lists: every app bundle under
// /Applications, /System/Applications, ~/Applications and the Cryptexes
// Safari lives in, with the folders they are in (Utilities, a vendor's
// folder), as Launchpad lists them -- and Finder, the system's utilities
// in /System/Library/CoreServices/Applications (in Utilities), and the
// apps "Scan disk for new unregistered apps" found elsewhere. An app's `aumid` is its bundle
// identifier; `mtime` its Info.plist's last write. Any thread (a worker: it
// walks folders).
#pragma once

#include "maczee.qry.h"   // mz::db::App

#include <cstdint>
#include <string>
#include <vector>

namespace mz {
namespace engine {

// Every app, `scan` set to `pass`. Sorted by folder, then name.
//
// `previous`: the list as the last scan left it. An app there whose Info.plist
// has the same write time is taken from it, not read again. `extra`: app
// bundles outside the app folders to list too (find_unregistered_apps'),
// each in a folder named after the top folder it is in; one gone is skipped.
std::vector<mz::db::App> scan_apps(int64_t pass, const std::vector<mz::db::App>& previous = {},
                                   const std::vector<std::string>& extra = {});

// Mac apps on the disk that are in none of app_roots() and not in `known`
// (paths): Spotlight's index asked (the home folder walked without it), and
// left out what is no app to start from a menu -- system helpers, bundles
// inside others, other volumes, the Trash and library folders, builds'
// outputs and source trees (a folder with .git), iOS apps, background-only
// ones. Slow: a worker thread.
std::vector<std::string> find_unregistered_apps(const std::vector<std::string>& known);

// The folders scan_apps() walks: what apps.cpp watches for changes.
std::vector<std::string> app_roots();

// The user's languages, in their order ("en-GB,pt-PT"): what the names
// scan_apps() reads are localized for. A list named in other languages is no
// `previous` to take names from (apps.cpp keeps this in maczee.db's meta).
std::string name_languages();

} // namespace engine
} // namespace mz
