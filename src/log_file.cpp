#include "src/log_file.h"

#include "src/mac/paths.h"

#include "dil/runtime/dil_log.h"

#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>

namespace mz {
namespace log_file {

namespace {

constexpr long long kMaxBytes = 2 * 1024 * 1024;

std::mutex  g_lock;   // any thread may log
FILE*       g_file = nullptr;
std::string g_path;
long long   g_size = 0;   // bytes in the file now
time_t      g_retry_at = 0;   // the file would not open: tried again from then

// The file opened again when it is not (it would not open after a
// rotation, a full disk, the folder gone): at most every kRetrySeconds, so a
// burst of lines does not try for each. Under g_lock.
constexpr time_t kRetrySeconds = 30;

void reopen_if_closed()
{
    if (g_file || g_path.empty())
        return;
    const time_t now = time(nullptr);
    if (now < g_retry_at)
        return;
    g_file = fopen(g_path.c_str(), "ab");
    if (g_file)
    {
        struct stat st{};
        g_size = fstat(fileno(g_file), &st) == 0 ? (long long)st.st_size : 0;
    }
    else
        g_retry_at = now + kRetrySeconds;
}

// maczee.log moved to maczee.log.1 (the one before dropped) once it is past
// kMaxBytes: at the start, and while it runs -- a bar runs for weeks.
void rotate_if_full()
{
    if (g_size <= kMaxBytes || g_path.empty())
        return;
    if (g_file)
        fclose(g_file);
    // Not moved (the one before cannot be replaced): emptied instead -- left
    // as it was, it was opened again past its size, and every line after
    // closed, failed to move and reopened it while it grew without end.
    if (rename(g_path.c_str(), (g_path + ".1").c_str()) != 0)
        if (FILE* f = fopen(g_path.c_str(), "wb"))
            fclose(f);
    g_file     = nullptr;
    g_size     = 0;
    g_retry_at = 0;
    reopen_if_closed();
}

const char* level_name(dil::LogLevel l)
{
    switch (l)
    {
    case dil::LogLevel::Debug: return "debug";
    case dil::LogLevel::Info: return "info";
    case dil::LogLevel::Warning: return "WARN";
    case dil::LogLevel::Error: return "ERROR";
    }
    return "?";
}

bool hook(dil::LogLevel level, const char* tag, const char* text)
{
    timeval tv{};
    gettimeofday(&tv, nullptr);
    tm t{};
    localtime_r(&tv.tv_sec, &t);
    char line[1200];
    const int n = snprintf(line, sizeof line, "%04d-%02d-%02d %02d:%02d:%02d.%03d %s %s: %s\n", t.tm_year + 1900,
                           t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec, (int)(tv.tv_usec / 1000),
                           level_name(level), tag ? tag : "", text ? text : "");
    if (n < 0)   // could not be made (an encoding error): nothing written of it
        return false;
    if (n >= (int)sizeof line)   // cut short: still ended
        memcpy(line + sizeof line - 2, "\n", 2);
    std::lock_guard<std::mutex> lock(g_lock);
    reopen_if_closed();
    if (g_file)
    {
        const size_t len = std::min((size_t)n, sizeof line - 1);   // what snprintf wrote: no strlen
        fwrite(line, 1, len, g_file);
        fflush(g_file);
        g_size += (long long)len;
        rotate_if_full();
    }
    return false;   // the system log too (Console.app), and stderr when run from a terminal
}

} // namespace

void start()
{
    const std::string path = paths::logs() + "/maczee.log";
    {
        std::lock_guard<std::mutex> lock(g_lock);
        g_path = path;
        struct stat st{};
        if (stat(path.c_str(), &st) == 0)
            g_size = (long long)st.st_size;
        rotate_if_full();
        reopen_if_closed();
    }
    dil::set_log_hook(&hook);
    dil::log_info("maczee", "started, pid %d", (int)getpid());
}

} // namespace log_file
} // namespace mz
