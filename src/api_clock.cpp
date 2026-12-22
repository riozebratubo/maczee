// Clock's controller: what ui/api_clock.dil's functions do (`global Clock
// controller`; the interface, ui::ClockController, is dilc's). Made from the
// native bodies the .dil had (tools/make_controllers.py, 2026-11-30).
#include "src/api.h"

#include "api_clock.dil.h"

#include "src/clock.h"

namespace mz {
namespace api {

namespace {

class ClockApi final : public ui::ClockController
{
public:
    int delay(const std::string& pattern, bool seconds) const override { return mz::clock::ms_to_next_tick(pattern, seconds); }
    void wantSeconds(bool on) override { mz::clock::want_seconds(on); }
    std::string format(const std::string& pattern, bool isTime) const override { return mz::clock::format(pattern, isTime); }
    std::string language() const override { return mz::clock::language(); }
    void openCalendar() override { mz::clock::open_calendar(); }
    std::string longDate() const override { return mz::clock::long_date(); }
    std::string timeWithSeconds() const override { return mz::clock::time_with_seconds(); }
    void openNotifications() override { mz::clock::open_notifications(); }
    void openDateTimeSettings() override { mz::clock::open_date_time_settings(); }
    bool dismissWindowsFlyout() override { return mz::clock::dismiss_windows_flyout(); }
    std::vector<std::string> languages() const override { return mz::clock::languages(); }
    int currentLanguage() const override { return mz::clock::current_language(); }
    void setLanguage(int index) override { mz::clock::set_language(index); }
    void languageSettings() override { mz::clock::open_language_settings(); }
};

ClockApi g_api;

} // namespace

void connect_clock() { ui::Clock::set_controller(&g_api); }

} // namespace api
} // namespace mz
