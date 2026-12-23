// Maczee's work off the frame thread: one way to start it (winzee's
// src/work.h, on pthreads).
//
// The frame thread draws the bars and must never wait on the disk, so a scan
// of the apps and the like each run on a thread of their own, started by
// work::run(). Never by `std::thread(...).detach()`: a detached thread is
// nobody's -- not counted, not named, still running as the process's statics
// go -- and one that cannot be started ends Maczee (the build has no
// exceptions: std::thread's failure is an abort).
//
// work::run() starts the thread and keeps track of it:
//   - named, so the log can say which work did not start or did not end;
//   - a thread that cannot be started is said and the work skipped, Maczee
//     goes on;
//   - counted, so the end (work::finish, main.cpp) waits a little for what is
//     still running before the process's statics go;
//   - none started once Maczee is ending.
//
// A piece of work that may last (a search of the whole disk) says so with
// `Lasting`: the end does not wait for it.
#pragma once

#include <functional>

namespace mz {
namespace work {

enum Kind
{
    Brief,     // over soon: the end waits for it (a little)
    Lasting,   // may run for as long as the disk takes: not waited for
};

// Runs `task` on a thread of its own. `name`: a literal, for the log ("apps:
// scan"). False when it was not started (Maczee is ending, or the system gave
// no thread: said in the log) -- the task is then not run at all, and
// whatever it captured is let go.
bool run(const char* name, std::function<void()> task, Kind kind = Brief);

// How many pieces of work are running now (both kinds).
int running();

// Maczee is ending (finish() was called): what a worker hands back to the
// frame thread is not wanted any more.
bool ending();

// The end: no new work starts, and the Brief work still running is waited
// for, `wait_ms` at most. What is left then is said in the log.
void finish(unsigned wait_ms = 3000);

} // namespace work
} // namespace mz
