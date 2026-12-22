// The bars' strips kept clear of other apps' windows.
// macOS has no AppBar: nothing gives a strip of a screen up to a bar, and a
// window zoomed with the Dock hidden fills the screen down to its edge, under
// the bar. So each window that comes to lie over a docked bar -- opened,
// moved, resized, zoomed -- is moved off it, and shrunk when it must be, with
// the Accessibility API (engine::window_set_frame). A full-screen window
// (its own Space) is left alone. Frame thread.
#pragma once

namespace mz {
namespace workarea {

// Follows the tracker's windows (after tasks::start).
void start();
// keepWindowsOffBar: on, every window over a bar is moved now and as it comes.
void set_enabled(bool on);
// The bars docked, moved, or another thickness: every window looked at again.
void bars_changed();

} // namespace workarea
} // namespace mz
