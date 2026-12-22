// The apps menu's macOS side: see apps_mac.h.
#include "src/mac/apps_mac.h"

#include "dil/runtime/dil_after.h"
#include "dil/runtime/dil_log.h"

#import <CoreServices/CoreServices.h>
#import <Foundation/Foundation.h>

namespace mz {
namespace mac {

namespace {

// The one watch: its callback, called on the frame thread.
std::function<void()>* g_changed = nullptr;

void on_events(ConstFSEventStreamRef, void*, size_t, void*, const FSEventStreamEventFlags*,
               const FSEventStreamEventId*)
{
    // On the stream's own queue: handed to the frame thread.
    dil::post([] {
        if (g_changed && *g_changed)
            (*g_changed)();
    });
}

} // namespace

bool watch_app_folders(const std::vector<std::string>& roots, std::function<void()> changed)
{
    if (g_changed)
        return true;   // watched already
    @autoreleasepool
    {
        NSMutableArray<NSString*>* paths = [NSMutableArray array];
        for (const std::string& r : roots)
            [paths addObject:[NSString stringWithUTF8String:r.c_str()]];
        // A second's latency: an install (or an app updating itself) writes
        // hundreds of files, coalesced into a few callbacks; apps.cpp waits
        // for the burst to settle before it scans.
        FSEventStreamRef stream =
            FSEventStreamCreate(nullptr, &on_events, nullptr, (__bridge CFArrayRef)paths, kFSEventStreamEventIdSinceNow,
                                1.0, kFSEventStreamCreateFlagNoDefer | kFSEventStreamCreateFlagWatchRoot);
        if (!stream)
        {
            dil::log_warning("maczee", "apps: FSEvents refused to watch the app folders");
            return false;
        }
        // Set before the stream starts: its first events could come before
        // the line after the start, and were dropped.
        g_changed = new std::function<void()>(std::move(changed));   // for the life of the app
        FSEventStreamSetDispatchQueue(stream, dispatch_queue_create("maczee.apps.watch", DISPATCH_QUEUE_SERIAL));
        if (!FSEventStreamStart(stream))
        {
            dil::log_warning("maczee", "apps: FSEvents could not start watching the app folders");
            FSEventStreamInvalidate(stream);
            FSEventStreamRelease(stream);
            delete g_changed;
            g_changed = nullptr;
            return false;
        }
        return true;
    }
}

void sort_names(std::vector<std::string>& names)
{
    @autoreleasepool
    {
        // Each name made an NSString once, not two for every comparison.
        NSMutableArray<NSString*>* all = [NSMutableArray arrayWithCapacity:names.size()];
        for (size_t i = 0; i < names.size(); ++i)
            [all addObject:[NSString stringWithUTF8String:names[i].c_str()] ?: @""];
        // Stable, as the names' byte order breaks ties (the caller's).
        NSMutableArray<NSNumber*>* order = [NSMutableArray arrayWithCapacity:names.size()];
        for (NSUInteger i = 0; i < names.size(); ++i)
            [order addObject:@(i)];
        [order sortWithOptions:NSSortStable
               usingComparator:^NSComparisonResult(NSNumber* a, NSNumber* b) {
                   return [all[a.unsignedIntegerValue] localizedStandardCompare:all[b.unsignedIntegerValue]];
               }];
        std::vector<std::string> sorted;
        sorted.reserve(names.size());
        for (NSNumber* i in order)
            sorted.push_back(std::move(names[i.unsignedIntegerValue]));
        names = std::move(sorted);
    }
}

} // namespace mac
} // namespace mz
