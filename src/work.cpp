#include "src/work.h"

#include "dil/runtime/dil_log.h"

#include <pthread.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <utility>

namespace mz {
namespace work {

namespace {

struct Task
{
    const char*           name = "";
    std::function<void()> fn;
    Kind                  kind = Brief;
};

std::atomic<long> g_brief{ 0 };     // Brief work running
std::atomic<long> g_lasting{ 0 };   // Lasting work running
std::atomic<bool> g_ending{ false };

std::atomic<long>& count_of(Kind kind) { return kind == Brief ? g_brief : g_lasting; }

void* entry(void* param)
{
    Task* t = static_cast<Task*>(param);
#ifdef __APPLE__
    pthread_setname_np(t->name);   // shown by a debugger and in a crash report
#endif
    t->fn();
    t->fn = nullptr;   // what it captured, let go on this thread, before it is counted out
    count_of(t->kind).fetch_sub(1);
    delete t;
    return nullptr;
}

} // namespace

bool run(const char* name, std::function<void()> task, Kind kind)
{
    if (!task)
        return false;
    if (g_ending.load())
    {
        dil::log_info("maczee", "work: %s not started: Maczee is ending", name);
        return false;
    }
    Task* t = new Task;
    t->name = name;
    t->fn   = std::move(task);
    t->kind = kind;
    // Counted before it runs: finish() must not see "none" between the start
    // and the thread's first instruction.
    count_of(kind).fetch_add(1);
    pthread_attr_t attr;
    int            err = pthread_attr_init(&attr);
    if (err == 0)
    {
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        pthread_t thread;
        err = pthread_create(&thread, &attr, &entry, t);
        pthread_attr_destroy(&attr);
    }
    if (err != 0)
    {
        count_of(kind).fetch_sub(1);
        delete t;
        dil::log_warning("maczee", "work: %s could not be started (%d, %s): skipped", name, err, strerror(err));
        return false;
    }
    return true;
}

int running() { return (int)(g_brief.load() + g_lasting.load()); }

bool ending() { return g_ending.load(); }

void finish(unsigned wait_ms)
{
    g_ending.store(true);
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
    while (g_brief.load() > 0 && std::chrono::steady_clock::now() < until)
        usleep(10 * 1000);
    const long brief = g_brief.load(), lasting = g_lasting.load();
    if (brief > 0)
        dil::log_warning("maczee", "work: %ld piece(s) of work still running after %u ms as Maczee ends", brief, wait_ms);
    else if (lasting > 0)
        dil::log_info("maczee", "work: %ld lasting piece(s) of work left running as Maczee ends", lasting);
}

} // namespace work
} // namespace mz
