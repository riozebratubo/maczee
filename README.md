# Maczee

Did macOS just got better? Let's see!

A lightweight, open source taskbar for macOS, written in C++ with its own UI framework. It is [Winzee](https://github.com/riozebratubo/winzee)'s taskbar, brought to the Mac.

Maczee draws a bar along an edge of every screen, with a button for each window, pinned apps, an apps menu and a clock. It's a single app that works from the outside: nothing is injected into other apps or the system. Most of what it does goes through public macOS APIs (Accessibility above all), plus a few undocumented system calls where there is no public one, such as bringing a single window forward, telling which Space a window is on and switching the Dock's auto-hide. While it runs, it keeps the Dock out of sight by auto-hiding it with a long delay, and it puts your Dock back exactly as it was when you exit or uninstall Maczee.

## Download

Get it here: https://github.com/riozebratubo/maczee/releases/download/0.9.3/Maczee-0.9.3.dmg.

<!-- TODO: screenshot(s) here, e.g. ![Maczee](images/maczee.png) -->

## Features

**The bar**
- Top, bottom, left, right or floating
- A bar on every screen or on the main one only, shared buttons or per-monitor
- Keeps windows off the bar: macOS has no room reserved for a bar, so a window that's moved or zoomed over it is moved back off it
- Size from 50 % to 250 %, plus its own thickness, button widths and icon sizes

**Task buttons**
- One button per window, with the app's icon and the window's title
- Smooth drag to reorder, and stack buttons by dropping one onto another
- Each app keeps its place, remembered between runs
- A menu for each window: pin, new window, minimize, close, hide the app, quit or force quit it
- Middle click to close, Shift+click for a new instance
- Markers for minimized windows
- Animated buttons as windows open and close

**Pinned apps**
- Pin apps on the bar and in the apps menu, with a separate list for each screen if you like
- Pinned groups, with their own order, names and icons
- Options for each pinned app: its name, the parameters it starts with, and where its window goes

**Apps menu**
- Opens with a global hotkey of your choice (⌥Space by default), on the screen in front or under the mouse
- List, grid or classic two-column layout
- Keyboard navigation and search as you type, with partial matches ("vsc" finds Visual Studio Code)
- A sidebar with Finder, System Settings and the power menu (lock, log out, sleep, restart, shut down)

**The Dock**
- Hidden while Maczee runs, on the edge you choose
- Shown when you ask: from the bar's menu, with a hotkey of your own, or by resting the pointer on its edge
- Put back as you had it on exit or uninstall, and after a crash too

**Clock**
- Clock with your own time and date formats, sizes and colours
- A calendar when you click it
- Optional input language indicator, to switch input sources

**And**
- Lots of settings, all searchable, that apply at once
- Themes, including one that follows macOS' light or dark mode and accent colour
- Backup and restore of the whole setup to a file
- Opens at login, and uninstalls itself cleanly from its own menu

## Requirements

- macOS 12 (Monterey) or later

## Install

1. Download the latest release and open the `.dmg`.
2. Drag **Maczee** onto the **Applications** folder, then open it from there.
3. On its first start Maczee adds itself to your login items, hides the Dock and shows its bar. It also asks for the **Accessibility** permission (see below).

Maczee isn't notarized by Apple, so macOS may refuse to open it the first time. If it does, open **System Settings → Privacy & Security**, scroll down and click **Open Anyway** next to Maczee, if you trust the download.

**Permissions:** macOS asks you before an app may see or move other apps' windows. Maczee's **Settings → Permissions** page shows what it uses and lets you allow each one:
- **Accessibility** is needed for a button per window with its title, for bringing windows forward, minimizing and closing them, and for keeping windows off the bar. Without it, the bar shows one button per window titled by its app, and clicks only bring the app forward.
- **Open at login** lets Maczee start when you log in. You can turn it off in Maczee's settings or in **System Settings → General → Login Items**. (On macOS 12, which has no such list for apps, Maczee keeps a launch agent of its own for it, `~/Library/LaunchAgents/br.com.maczee.login.plist`; turn it off in Maczee's settings.)

**Uninstall:** right-click an empty spot on the bar and choose **Uninstall Maczee…**. The Dock comes back as it was, Maczee is removed from your login items, and Maczee and its settings go to the Trash.

**Where things are kept:** settings, pins and the apps list in `~/Library/Application Support/Maczee/maczee.db`, an icon cache in `~/Library/Caches/Maczee/`, and a log in `~/Library/Logs/Maczee/maczee.log`.

## Backup and restore

- To export: right-click an empty spot on the bar, choose **Settings…**, open the **Backup** page and click **Export…**. Pick where to save the file.
- To import: on the same page, click **Import…** and pick the file. It replaces your current settings, pinned apps and groups, and task button order, so export first if you want to keep them.

Paths inside your home folder are saved so another user or Mac finds them in its own, so the file can be shared with others or carried across machines.

**Treat a backup from someone else as you would a program from them:** a pin can start anything, under any name, with any parameters. Before anything is replaced, Maczee shows what the chosen file would do, and what in it to look at before saying yes -- the pins it names itself and the ones it starts with parameters among them. Import only files you made yourself or trust.

**A backup is plain text.** It holds the parameters of your pinned apps exactly as you typed them. If one of them carries a password or a key, so does the file: keep it as you would keep that password. The same parameters are in `maczee.db`.

## Built with

Maczee is written in C++ on macOS' own APIs, with its UI built on [DIL](https://github.com/riozebratubo/dil), my own UI framework (MIT). These pieces of third-party code are built into it, and each keeps its own licence:

- [SQLite](https://sqlite.org) (public domain), for the settings database
- [stb_truetype](https://github.com/nothings/stb) (MIT or public domain), for font rendering
- Unicode Character Database tables (Unicode License v3), for text handling

The full licence texts are in **Settings → About**.

### Open source

Maczee is **free and open source**, under the [MIT License](LICENSE): you may use it anywhere, at home or at work, and copy, modify and share it, as long as the copyright and licence notice stay with it.

There are no ads, no trial period, no sign-up and no telemetry. Maczee never connects to the internet on its own, not even for update checks. Don't take my word for it: read the source, or watch it with your firewall or any network monitor.

To build it yourself, see [Building Maczee](#building-maczee).

**No warranty. This is important.** Maczee is provided "as is", without warranty of any kind. The author is not liable for lost data or any other damage that comes from using it.

Third-party code built into Maczee keeps its own licence.

Copyright © 2026 riozebratubo.

## Building Maczee

Maczee is a macOS app built with [DIL](https://github.com/riozebratubo/dil), and it is DIL's build script that builds it. So you set up DIL first, then point Maczee's `build.sh` at it.

**1. Get DIL and Maczee, side by side.**

```sh
git clone https://github.com/riozebratubo/dil
git clone https://github.com/riozebratubo/maczee
```

**2. Set up the Mac (once).** DIL has a script that installs what its macOS builds need: Xcode's command-line tools (the compiler and the macOS SDK), CMake and Ninja. It uses [Homebrew](https://brew.sh), and stops to say so if it is missing.

```sh
cd dil
./install-deps-macos.sh --no-android     # add --dry-run to see what it would do first
```

`--no-android` skips the JDK and the Android SDK, which Maczee does not need. If you already have Xcode's command-line tools, CMake and Ninja, you can skip this step. To do it by hand, see DIL's [BUILD_ENVIRONMENT.md](https://github.com/riozebratubo/dil/blob/main/docs/BUILD_ENVIRONMENT.md).

**3. Build Maczee, from the Maczee folder.**

```sh
cd ../maczee
echo ../dil > dil-root.txt
./build.sh
```

The result is `out/Maczee.app`. Add `--run` to start it once it is built, `--dmg` to also make the disk image, `--arch universal` for both Apple silicon and Intel (the default is this Mac's own), or `--clean` to build from scratch. `./rebuild.sh` builds, then replaces `/Applications/Maczee.app` with the new build and opens it.

`dil-root.txt` says where your DIL checkout is: its first line is the path, relative to this folder or full (it is in `.gitignore`). Maczee's folder need not be beside DIL's; setting `DIL_ROOT` in the environment works too, and it is also what an IDE or `cmake` run by hand goes by. Maczee builds against that checkout as it is.

The first build makes a self-signed certificate named "Maczee Local Signing", in a keychain of its own, and every build is signed with it (`sign.sh`). macOS keeps the Accessibility permission by the app's signature, so the permission you give once holds for the builds after. It is for local builds only: the certificate never leaves your Mac.

`./github_release.sh` makes the release itself: it asks for the version, builds the disk image (`./build.sh --arch universal --dmg`), tags the current commit and drafts the GitHub release with the image and the list of commits since the previous one. It needs the [GitHub CLI](https://cli.github.com), logged in.

`tests/` holds Maczee's automated tests, a CMake project of its own built with DIL's test framework: see `tests/README.md`.

## Donations are welcome

If you like Maczee and want to support its development, you can buy me a coffee. Any amount is fine and appreciated, and your support means a lot to me. Thank you!

[PayPal donation](https://www.paypal.com/donate/?business=NUHKNZCBCPCLQ&no_recurring=0&currency_code=USD)

![PayPal QR code](donations/paypal_qrcode.png)

## Check out my other projects

- [Winzee](https://github.com/riozebratubo/winzee): a lightweight taskbar replacement for Windows 11
- [Filo](https://github.com/riozebratubo/filo): a fast, lean file explorer for Windows, Linux and macOS
- [Tilecopy](https://github.com/riozebratubo/tilecopy): a local delta file copy tool for Windows that supports folders and raw drives
