// SettingsUi's controller: what ui/api_settings.dil's functions do (`global SettingsUi
// controller`; the interface, ui::SettingsUiController, is dilc's). Made from the
// native bodies the .dil had (tools/make_controllers.py, 2026-11-30).
#include "src/api.h"

#include "api_settings.dil.h"

#include "src/backup.h"
#include "src/settings_ui.h"
#include "src/tr.h"

namespace mz {
namespace api {

namespace {

class SettingsUiApi final : public ui::SettingsUiController
{
public:
    void windowShown() override { mz::settings_ui::window_shown(); }
    void windowHidden() override { mz::settings_ui::window_hidden(); }
    std::vector<std::string> categories() const override { return mz::settings_ui::categories(); }
    void showCategory(const std::string& name) override { mz::settings_ui::show_category(name); }
    void search(const std::string& text) override { mz::settings_ui::search(text); }
    void setBool(const std::string& key, bool v) override { mz::settings_ui::set_bool(key, v); }
    void setInt(const std::string& key, int v) override { mz::settings_ui::set_int(key, v); }
    void setText(const std::string& key, const std::string& v) override { mz::settings_ui::set_text(key, v); }
    void setColor(const std::string& key, dil::Color colour) override { mz::settings_ui::set_color(key, colour.u32()); }
    void resetAll() override { mz::settings_ui::reset_all(); }
    void reset(const std::string& key) override { mz::settings_ui::reset(key); }
    ui::SettingsPage pageOf(const std::string& category) const override { return mz::settings_ui::page_of(category); }
    std::string tenthsText(int v) const override { return mz::settings_ui::tenths_text(v); }
    int parseTenths(const std::string& text) const override { return mz::settings_ui::parse_tenths(text); }
    void exportSettings() override { mz::backup::export_ask(); }
    void importSettings() override { mz::backup::import_ask(); }
    void importConfirmed() override { mz::backup::import_confirmed(); }
    void importCanceled() override { mz::backup::import_canceled(); }
    void checkPermissions() override { mz::settings_ui::check_permissions(); }
    void askPermission(const std::string& which) override { mz::settings_ui::ask_permission(which); }
    void openPermissionPane(const std::string& which) override { mz::settings_ui::open_permission_pane(which); }
    std::string version() const override { return mz::settings_ui::version(); }
    std::string thirdPartyNotices() const override { return mz::settings_ui::third_party_notices(); }
    std::string trText(const std::string& source) const override { return mz::tr(source.c_str()); }
};

SettingsUiApi g_api;

} // namespace

void connect_settings() { ui::SettingsUi::set_controller(&g_api); }

} // namespace api
} // namespace mz
