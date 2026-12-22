// Maczee's own folders, made when first asked for. Any thread.
#pragma once

#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <string>

namespace mz {
namespace paths {

// $HOME, else the account's own home folder: started without one (a stripped
// environment), every folder below was made under "/Library" -- the
// machine's, not the user's.
inline std::string home()
{
    const char* h = getenv("HOME");
    if (h && *h)
        return h;
    // getpwuid_r: any thread may ask (getpwuid's answer is one for all).
    passwd  pw{};
    passwd* found = nullptr;
    char    buf[4096];
    if (getpwuid_r(getuid(), &pw, buf, sizeof buf, &found) == 0 && found && found->pw_dir)
        return found->pw_dir;
    return "";
}

inline std::string made(const std::string& dir)
{
    // There already (every call after the first): one stat, not a mkdir for
    // each folder of the path at every call.
    struct stat st{};
    if (stat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode))
        return dir;
    for (size_t i = 1; i <= dir.size(); ++i)
        if (i == dir.size() || dir[i] == '/')
            mkdir(dir.substr(0, i).c_str(), 0755);   // there already: fine
    return dir;
}

// The folder Maczee's own folders are made under: the home folder, or --
// none known at all -- a temporary one ($TMPDIR, else /tmp), never "" (the
// folders below were then made in the machine's /Library).
inline std::string base()
{
    const std::string h = home();
    if (!h.empty())
        return h;
    const char* t = getenv("TMPDIR");
    std::string tmp = t && *t ? t : "/tmp";
    while (tmp.size() > 1 && tmp.back() == '/')
        tmp.pop_back();
    return tmp + "/Maczee";
}

// ~/Library/Application Support/Maczee: maczee.db, backups.
inline std::string support() { return made(base() + "/Library/Application Support/Maczee"); }
// ~/Library/Logs/Maczee: maczee.log (Console.app lists it).
inline std::string logs() { return made(base() + "/Library/Logs/Maczee"); }
// ~/Library/Caches/Maczee: the icons' pictures (icons.mm). One place for the
// cache and the uninstall that takes it away: the cache asked AppKit for its
// folder and the uninstall built it from $HOME, which need not agree.
// `make`: made when missing (the uninstall only looks).
inline std::string caches(bool make = true)
{
    const std::string dir = base() + "/Library/Caches/Maczee";
    return make ? made(dir) : dir;
}

} // namespace paths
} // namespace mz
