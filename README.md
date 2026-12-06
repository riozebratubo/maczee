# Maczee

A lightweight taskbar for macOS, written in C++ with its own UI framework. It is [Winzee](https://github.com/riozebratubo/winzee)'s taskbar, brought to the Mac.

Maczee draws a bar along an edge of every screen, with a button for each window, pinned apps, an apps menu and a clock. It's a single app that only uses public macOS APIs: nothing is injected into other apps or the system. While it runs, it keeps the Dock out of sight by auto-hiding it with a long delay, and it puts your Dock back exactly as it was when you exit or uninstall Maczee.

## Download

Get it here: https://github.com/riozebratubo/maczee/releases/download/0.9.0/Maczee-0.9.0.dmg.

<!-- TODO: screenshot(s) here, e.g. ![Maczee](images/maczee.png) -->

## Features

**The bar**
- Top, bottom, left, right or floating (a free bar you drag anywhere on the main screen)
- A bar on every screen or on the main one only, each bar showing its own screen's windows or every window
- Keeps windows off the bar: macOS has no room reserved for a bar, so a window that's moved or zoomed over it is moved back off it
- Size from 50 % to 250 %, plus its own thickness, button widths and icon sizes

**Task buttons**
- One button per window, with the app's icon and the window's title
- Drag to reorder, and stack buttons by dropping one onto another
- Each app keeps its place, remembered between runs
- A menu for each window: pin, new window, minimize, close, hide the app, quit or force quit it
- Middle click to close, Shift+click for a new instance, and markers for minimized windows
- Animated buttons as windows open and close

**Pinned apps**
- Pin apps on the bar and in the apps menu, with a separate list for each screen if you like
- Pinned groups, with their own order, names and icons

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
- **Open at login** lets Maczee start when you log in. You can turn it off in Maczee's settings or in **System Settings → General → Login Items**.

**Uninstall:** right-click an empty spot on the bar and choose **Uninstall Maczee...**. The Dock comes back as it was, Maczee is removed from your login items, and Maczee and its settings go to the Trash.

**Where things are kept:** settings, pins and the apps list in `~/Library/Application Support/Maczee/maczee.db`, an icon cache in `~/Library/Caches/Maczee/`, and a log in `~/Library/Logs/Maczee/maczee.log`.

## Backup and restore

- To export: right-click an empty spot on the bar, choose **Settings...**, open the **Backup** page and click **Export...**. Pick where to save the file.
- To import: on the same page, click **Import...** and pick the file. It replaces your current settings, pinned apps and groups, and task button order, so export first if you want to keep them.

Paths inside your home folder are saved so another user or Mac finds them in its own, so the file can be shared with others or carried across machines.

## Licence

Maczee is **free for personal use**. There are no ads, no trial period, no sign-up and no telemetry. Maczee never connects to the internet on its own, not even for update checks. Don't take my word for it: watch it with your firewall or any network monitor, or use AI tools on the Maczee binary to check any of those claims yourself.

**At work**
- Using Maczee at work or in an organisation isn't allowed yet. A commercial licence may come in the future.

**You may**
- use Maczee on as many computers of your own as you like;
- decompile Maczee to analyse it;
- copy it and share the unmodified app with anyone, as long as you don't charge for it.

**You may not**
- sell Maczee, or bundle it with something you sell, without permission;
- modify or repackage the app, or hand it out under another name;
- remove or change the About page or its third-party licence notices.

**No warranty. This is important.** Maczee is provided "as is", without warranty of any kind. The author is not liable for lost data or any other damage that comes from using it.

Copyright © 2026 riozebratubo. All rights reserved.

## Third-party code

Maczee is written in C++ on macOS' own APIs, with its own UI framework. These pieces of third-party code are built into it, and each keeps its own licence:

- [SQLite](https://sqlite.org) (public domain), for the settings database
- [stb_truetype](https://github.com/nothings/stb) (MIT or public domain), for font rendering
- Unicode Character Database tables (Unicode License v3), for text handling

The full licence texts are in **Settings → About**.

## Donations are welcome

If you like Maczee and want to support its development, you can buy me a coffee. Any amount is fine and appreciated, and your support means a lot to me. Thank you!

[PayPal donation](https://www.paypal.com/donate/?business=NUHKNZCBCPCLQ&no_recurring=0&currency_code=USD)

![PayPal QR code](donations/paypal_qrcode.png)

## Check out my other projects

- [Winzee](https://github.com/riozebratubo/winzee): a lightweight taskbar replacement for Windows 11
- [Filo](https://github.com/riozebratubo/filo): a fast, lean file explorer for Windows
- [Tilecopy](https://github.com/riozebratubo/tilecopy): a local delta file copy tool for Windows that supports folders and raw drives
