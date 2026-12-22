// AppsMenu's controller: what ui/api_apps.dil's functions do (`global AppsMenu
// controller`; the interface, ui::AppsMenuController, is dilc's). Made from the
// native bodies the .dil had (tools/make_controllers.py, 2026-11-30).
#include "src/api.h"

#include "api_apps.dil.h"

#include "src/apps.h"

namespace mz {
namespace api {

namespace {

class AppsMenuApi final : public ui::AppsMenuController
{
public:
    void toggle(const std::string& screen) override { mz::apps::toggle(screen); }
    void close() override { mz::apps::close(); }
    void search(const std::string& text) override { mz::apps::set_query(text); }
    void activate(const std::string& key) override { mz::apps::activate(key); }
    std::string firstKey() const override { return mz::apps::first_key(); }
    void pin(const std::string& key) override { mz::apps::pin(key); }
    void unpin(const std::string& key) override { mz::apps::unpin(key); }
    bool isPinned(const std::string& key) const override { return mz::apps::is_pinned(key); }
    void pinWindow(const std::string& screen, const std::string& key) override { mz::apps::pin_window(screen, key); }
    bool windowPinned(const std::string& screen, const std::string& key) const override { return mz::apps::window_pinned(screen, key); }
    void unpinWindow(const std::string& screen, const std::string& key) override { mz::apps::unpin_window(screen, key); }
    bool canPinToBar(const std::string& key) const override { return mz::apps::can_pin_to_bar(key); }
    bool barPinned(const std::string& key) const override { return mz::apps::bar_pinned(key); }
    void pinToBar(const std::string& key) override { mz::apps::pin_to_bar(key); }
    void unpinFromBar(const std::string& key) override { mz::apps::unpin_from_bar(key); }
    void action(ui::AppsAction what) override { mz::apps::action((int)what); }
};

AppsMenuApi g_api;

} // namespace

void connect_apps() { ui::AppsMenu::set_controller(&g_api); }

} // namespace api
} // namespace mz
