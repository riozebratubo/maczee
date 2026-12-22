// The log kept: every dil::log line (DIL's own and maczee's) also
// written to ~/Library/Logs/Maczee/maczee.log, with the time -- an app
// started at login has no terminal to read stderr in.
//
// The file is started afresh past 2 MB, the old one kept as maczee.log.1.
#pragma once

namespace mz {
namespace log_file {

// Before anything logs (app::start's first step).
void start();

} // namespace log_file
} // namespace mz
