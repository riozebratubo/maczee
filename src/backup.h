// Backup (the settings window's Backup page): Maczee's whole setup -- every
// setting, the pinned lists of the bars and the apps menu, the pins'
// options, the task buttons' order of apps, the launch history -- written
// to a JSON file and read back, through macOS' Save and Open panels (modal,
// on the frame thread). Frame thread.
//
//   { "maczee": 2,
//     "settings":    { "<key>": true | 12 | "#RRGGBB" | "text", ... },
//     "pins":        { "bar":  { "<monitor or \"\">": ["<token>", ...], ... },
//                      "menu": { ... } },
//     "pinOpenIn":   { "<path>": "<folder>", ... },
//     "pinPlace":    { "<path>": "max" | "left" | ..., ... },
//     "pinName":     { "<path>": "<name>", ... },
//     "pinParams":   { "<path>": "<parameters>", ... },
//     "trayOrder":   ["exeName|uID", ...],   // winzee's lists: nothing on macOS
//     "trayHidden":  [...],                  // reads them; written and read back
//     "trayRemoved": [...],                  // as they are. (A winzee backup is
//                                            // not taken: import wants "maczee".)
//     "taskOrder":   ["<app key>", ...],
//     "monitors":    { "<monitor id>": { "x": 0, "y": 0, "primary": true }, ... },
//     "launches":    { "<path>": [count, last, score], ... } }
//
// Format 2 writes paths in the user's home as %HOME%/..., expanded on import.
// An import replaces: settings the file leaves out go back to their default,
// the pinned lists it holds replace those of the same name (others are
// emptied). Keys this Maczee does not know are skipped.
#pragma once

#include <string>

namespace mz {
namespace backup {

// Asks where (a Save dialog), then writes. What happened goes to
// SettingsUi.backupStatus.
void export_ask();
// Asks which file (an Open dialog), reads it and says what it would do
// (SettingsUi.importAsked) -- nothing is changed until import_confirmed(),
// the user's yes to that; import_canceled() is their no.
void import_ask();
void import_confirmed();
void import_canceled();

// The work itself, frame thread: "" when it went well, else why not.
std::string export_to(const std::wstring& path);
std::string import_from(const std::wstring& path);

} // namespace backup
} // namespace mz
