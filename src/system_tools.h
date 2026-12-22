// The system tools the apps menu's search finds besides the apps (Winzee's
// SystemTools.cpp kSystemTools, appMenuSearchSystem), for macOS: a name, what
// opens it, and words it is known by -- a Windows user's words among them
// ("task manager" finds Activity Monitor, "control panel" System Settings).
//
// What opens it is an app bundle's path -- an app the scan lists (the
// Utilities, and the ones macOS keeps in CoreServices), found here by the
// words it is known by -- or a pane of System Settings, by its
// x-apple.systempreferences: URL (its extension's bundle identifier, as
// /System/Library/ExtensionKit/Extensions has them on macOS 13 and later).
#pragma once

#include "src/tr.h"

#include <string>   // is_settings_url

namespace mz {
namespace apps {

struct SystemTool
{
    const char* name;
    const char* command;
    const char* keywords;
};

#define MZ_PANE "x-apple.systempreferences:"
#define MZ_UTIL "/System/Applications/Utilities/"
#define MZ_CORE "/System/Library/CoreServices/Applications/"

inline constexpr SystemTool kSystemTools[] = {
    // Utilities (an app of the list: shown as that app, found by these words too).
    { WZ_TR_NOOP("Activity Monitor"),       MZ_UTIL "Activity Monitor.app",   "activity monitor task manager processes performance cpu memory resource" },
    { WZ_TR_NOOP("Terminal"),               MZ_UTIL "Terminal.app",           "terminal command prompt cmd console shell powershell" },
    { WZ_TR_NOOP("Disk Utility"),           MZ_UTIL "Disk Utility.app",       "disk utility management partition format volume drive" },
    { WZ_TR_NOOP("Console"),                MZ_UTIL "Console.app",            "console logs event viewer crash reports" },
    { WZ_TR_NOOP("System Information"),     MZ_UTIL "System Information.app", "system information specs msinfo hardware device manager" },
    { WZ_TR_NOOP("Script Editor"),          MZ_UTIL "Script Editor.app",      "script editor applescript automation" },
    { WZ_TR_NOOP("Audio MIDI Setup"),       MZ_UTIL "Audio MIDI Setup.app",   "audio midi setup sound devices" },
    { WZ_TR_NOOP("ColorSync Utility"),      MZ_UTIL "ColorSync Utility.app",  "colorsync color profiles" },
    { WZ_TR_NOOP("Screenshot"),             MZ_UTIL "Screenshot.app",         "screenshot snipping tool capture" },
    { WZ_TR_NOOP("Screen Sharing"),         MZ_UTIL "Screen Sharing.app",     "screen sharing remote desktop connection rdp vnc" },
    { WZ_TR_NOOP("Migration Assistant"),    MZ_UTIL "Migration Assistant.app","migration assistant transfer" },
    // Kept out of /Applications (CoreServices'): the scan lists them under
    // Utilities (app_scanner.mm), so they show as those apps too.
    { WZ_TR_NOOP("Keychain Access"),        MZ_CORE "Keychain Access.app",    "keychain access passwords certificates certificate manager" },
    { WZ_TR_NOOP("Directory Utility"),      MZ_CORE "Directory Utility.app",  "directory utility users groups ldap root" },
    { WZ_TR_NOOP("Archive Utility"),        MZ_CORE "Archive Utility.app",    "archive utility zip unzip compress" },
    { WZ_TR_NOOP("Wireless Diagnostics"),   MZ_CORE "Wireless Diagnostics.app","wireless diagnostics wifi network" },
    { WZ_TR_NOOP("Ticket Viewer"),          MZ_CORE "Ticket Viewer.app",      "ticket viewer kerberos" },
    { WZ_TR_NOOP("About This Mac"),         MZ_CORE "About This Mac.app",     "about this mac system properties version specs" },
    // System Settings' panes.
    { WZ_TR_NOOP("System Settings"),        MZ_PANE,                                                  "system settings preferences control panel" },
    { WZ_TR_NOOP("Wi-Fi"),                  MZ_PANE "com.apple.wifi-settings-extension",               "wifi wi-fi wireless network" },
    { WZ_TR_NOOP("Network"),                MZ_PANE "com.apple.Network-Settings.extension",            "network connections adapter ethernet firewall proxy" },
    { WZ_TR_NOOP("VPN"),                    MZ_PANE "com.apple.NetworkExtensionSettingsUI.NESettingsUIExtension", "vpn virtual private network" },
    { WZ_TR_NOOP("Bluetooth"),              MZ_PANE "com.apple.BluetoothSettings",                     "bluetooth devices pair headphones" },
    { WZ_TR_NOOP("Displays"),               MZ_PANE "com.apple.Displays-Settings.extension",           "displays resolution screen monitor night shift" },
    { WZ_TR_NOOP("Sound"),                  MZ_PANE "com.apple.Sound-Settings.extension",              "sound audio volume output input microphone" },
    { WZ_TR_NOOP("Keyboard"),               MZ_PANE "com.apple.Keyboard-Settings.extension",           "keyboard shortcuts input sources layout" },
    { WZ_TR_NOOP("Mouse"),                  MZ_PANE "com.apple.Mouse-Settings.extension",              "mouse pointer buttons cursor scrolling" },
    { WZ_TR_NOOP("Trackpad"),               MZ_PANE "com.apple.Trackpad-Settings.extension",           "trackpad touchpad gestures tap click" },
    { WZ_TR_NOOP("Privacy & Security"),     MZ_PANE "com.apple.settings.PrivacySecurity.extension",    "privacy security permissions accessibility screen recording filevault" },
    { WZ_TR_NOOP("Login Items"),            MZ_PANE "com.apple.LoginItems-Settings.extension",         "login items startup apps autostart background" },
    { WZ_TR_NOOP("Software Update"),        MZ_PANE "com.apple.Software-Update-Settings.extension",    "software update windows update upgrade" },
    { WZ_TR_NOOP("Storage"),                MZ_PANE "com.apple.settings.Storage",                      "storage disk space free cleanup" },
    { WZ_TR_NOOP("Battery"),                MZ_PANE "com.apple.Battery-Settings.extension",            "battery power options energy sleep" },
    { WZ_TR_NOOP("Date & Time"),            MZ_PANE "com.apple.Date-Time-Settings.extension",          "date time clock timezone" },
    { WZ_TR_NOOP("Language & Region"),      MZ_PANE "com.apple.Localization-Settings.extension",       "language region locale format" },
    { WZ_TR_NOOP("Users & Groups"),         MZ_PANE "com.apple.Users-Groups-Settings.extension",       "users groups accounts" },
    { WZ_TR_NOOP("Desktop & Dock"),         MZ_PANE "com.apple.Desktop-Settings.extension",            "desktop dock mission control hot corners stage manager" },
    { WZ_TR_NOOP("Appearance"),             MZ_PANE "com.apple.Appearance-Settings.extension",         "appearance dark mode light accent colour color" },
    { WZ_TR_NOOP("Wallpaper"),              MZ_PANE "com.apple.Wallpaper-Settings.extension",          "wallpaper background desktop picture" },
    { WZ_TR_NOOP("Notifications"),          MZ_PANE "com.apple.Notifications-Settings.extension",      "notifications alerts banners" },
    { WZ_TR_NOOP("Focus"),                  MZ_PANE "com.apple.Focus-Settings.extension",              "focus do not disturb" },
    { WZ_TR_NOOP("Accessibility"),          MZ_PANE "com.apple.Accessibility-Settings.extension",      "accessibility voiceover zoom on screen keyboard" },
    { WZ_TR_NOOP("Control Center"),         MZ_PANE "com.apple.ControlCenter-Settings.extension",      "control center menu bar" },
    { WZ_TR_NOOP("Lock Screen"),            MZ_PANE "com.apple.Lock-Screen-Settings.extension",        "lock screen saver password sleep" },
    { WZ_TR_NOOP("Touch ID & Password"),    MZ_PANE "com.apple.Touch-ID-Settings.extension",           "touch id password fingerprint sign in" },
    { WZ_TR_NOOP("Printers & Scanners"),    MZ_PANE "com.apple.Print-Scan-Settings.extension",         "printers scanners print devices" },
    { WZ_TR_NOOP("Sharing"),                MZ_PANE "com.apple.Sharing-Settings.extension",            "sharing file sharing remote login ssh shared folders" },
    { WZ_TR_NOOP("Time Machine"),           MZ_PANE "com.apple.Time-Machine-Settings.extension",       "time machine backup restore" },
    { WZ_TR_NOOP("Screen Time"),            MZ_PANE "com.apple.Screen-Time-Settings.extension",        "screen time parental controls usage" },
    { WZ_TR_NOOP("Internet Accounts"),      MZ_PANE "com.apple.Internet-Accounts-Settings.extension",  "internet accounts mail email calendar" },
    { WZ_TR_NOOP("Startup Disk"),           MZ_PANE "com.apple.Startup-Disk-Settings.extension",       "startup disk boot" },
    { WZ_TR_NOOP("Transfer or Reset"),      MZ_PANE "com.apple.Transfer-Reset-Settings.extension",     "transfer reset erase factory" },
    { WZ_TR_NOOP("Spotlight"),              MZ_PANE "com.apple.Spotlight-Settings.extension",          "spotlight search index" },
};

#undef MZ_PANE
#undef MZ_UTIL
#undef MZ_CORE

// Whether a tool's command (or a menu pin) is a pane of System Settings,
// opened as a URL, not a file.
inline bool is_settings_url(const std::string& command)
{
    return command.compare(0, 26, "x-apple.systempreferences:") == 0;
}

// The app whose icon a pane's row draws: System Settings'.
inline constexpr char kSystemSettingsApp[] = "/System/Applications/System Settings.app";

} // namespace apps
} // namespace mz
