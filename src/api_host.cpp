// Host's controller: what ui/api_host.dil's functions do (`global Host
// controller`; the interface, ui::HostController, is dilc's).
#include "src/api.h"

#include "api_host.dil.h"

#include "src/app.h"
#include "src/apps.h"
#include "src/mac/system.h"
#include "dil/runtime/dil_log.h"
#include "dil/runtime/dil_screen.h"

#include <algorithm>
#include <cmath>

namespace mz {
namespace api {

namespace {

class HostApi final : public ui::HostController
{
public:
    void openSettings() override { mz::app::open_settings(); }
    void quit() override { mz::app::quit(); }
    void restart() override { mz::app::restart(); }
    void barsUp(int bars) override { mz::app::bars_up(bars); }
    void rebuildIcons() override { mz::app::rebuild_icons(); }
    void scanForApps() override { mz::apps::scan_disk_for_apps(); }
    void placeFloatingBar(const std::string& screen, double ratio) override { mz::app::place_floating_bar(screen, ratio); }
    void moveFloatingBar(const std::string& screen, double dx, double dy, double ratio, bool save) override { mz::app::move_floating_bar(screen, dx, dy, ratio, save); }
    void darkTitles(bool dark) override { mz::mac::set_app_dark(dark); }
    void toggleDock() override { mz::app::toggle_dock(); }
    void askWindowAccess() override { mz::app::ask_window_access(); }
    void uninstall() override { mz::app::uninstall(); }
    void textSizeIs(double want, double body) override
    {
        if (want <= 0 || body <= 0)
            return;
        // Body is the style's size times the scale now: the scale that makes
        // it `want`. Moved only past half a percent, so the binding that
        // calls this again with the new body settles at once.
        const float now  = dil::screen::app_font_scale();
        const float next = std::clamp(now * (float)(want / body), 0.5f, 3.0f);
        if (std::fabs(next - now) > 0.005f * now)
            dil::screen::set_app_font_scale(next);
    }
    void logLine(const std::string& text) override { dil::log_info("maczee", "[ui] %s", text.c_str()); }
};

HostApi g_api;

} // namespace

void connect_host() { ui::Host::set_controller(&g_api); }

} // namespace api
} // namespace mz
