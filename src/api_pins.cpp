// Pins's controller: what ui/api_pins.dil's functions do (`global Pins
// controller`; the interface, ui::PinsController, is dilc's). Made from the
// native bodies the .dil had (tools/make_controllers.py, 2026-11-30).
#include "src/api.h"

#include "api_pins.dil.h"

#include "src/pins.h"

namespace mz {
namespace api {

namespace {

class PinsApi final : public ui::PinsController
{
public:
    void launch(const std::string& path, const std::string& screen) override { mz::pins::launch(path, screen); }
    void launchPin(const std::string& path, const std::string& screen) override { mz::pins::launch_pin(path, screen); }
    bool openWith(const std::string& path, const std::string& files, const std::string& screen) override { return mz::pins::open_with(path, files, screen); }
    void pinWindow(const std::string& screen, const std::string& key) override { mz::pins::pin_window(screen, key); }
    void unpin(const ui::PinRef& pin) override { mz::pins::unpin(pin.screen, pin.at, pin.token); }
    void unpinWindow(const std::string& screen, const std::string& key) override { mz::pins::unpin_window(screen, key); }
    void move(const ui::PinRef& from, const ui::PinRef& to) override { mz::pins::move(from.screen, from.at, from.token, to.at, to.token); }
    bool pinPathAt(const std::string& screen, const std::string& path, int at) override { return mz::pins::pin_path_at(screen, path, at); }
    void askPinProgram(const std::string& screen) override { mz::pins::ask_pin_program(screen); }
    bool isPinned(const std::string& screen, const std::string& key) const override { return mz::pins::is_pinned(screen, key); }
    bool canPinWindow(const std::string& key) const override { return mz::pins::can_pin_window(key); }
    void newGroup(const std::string& screen) override { mz::pins::ask_new_group(screen); }
    void renameGroup(const ui::PinRef& group) override { mz::pins::ask_rename_group(group.screen, group.at, group.token); }
    std::vector<std::string> groupNames(const std::string& screen) const override { return mz::pins::group_names(screen); }
    void moveIntoGroup(const ui::PinRef& app, int ordinal, const std::string& name) override { mz::pins::move_into_group(app.screen, app.at, app.token, ordinal, name); }
    void ungroup(const ui::PinRef& group) override { mz::pins::ungroup(group.screen, group.at, group.token); }
    void dropIntoGroup(const ui::PinRef& app, const ui::PinRef& group) override { mz::pins::drop_into_group(app.screen, app.at, app.token, group.at, group.token); }
    void groupApps(const ui::PinRef& app, const ui::PinRef& onto) override { mz::pins::group_apps(app.screen, app.at, app.token, onto.at, onto.token); }
    void dropIntoGroupFiles(const ui::PinRef& group, const std::string& files) override { mz::pins::add_files_to_group(group.screen, group.at, group.token, files); }
    void moveInGroup(const ui::PinRef& group, const ui::ChildRef& app, int to) override { mz::pins::move_in_group(group.screen, group.at, group.token, app.at, app.path, to); }
    void takeOutOfGroup(const ui::PinRef& group, const ui::ChildRef& app) override { mz::pins::take_out_of_group(group.screen, group.at, group.token, app.at, app.path); }
    void removeFromGroup(const ui::PinRef& group, const ui::ChildRef& app) override { mz::pins::remove_from_group(group.screen, group.at, group.token, app.at, app.path); }
    void setGroupCover(const ui::PinRef& group, const ui::ChildRef& app) override { mz::pins::set_group_cover(group.screen, group.at, group.token, app.at, app.path); }
    void askGroupIcon(const ui::PinRef& group) override { mz::pins::ask_group_icon(group.screen, group.at, group.token); }
    void resetGroupIcon(const ui::PinRef& group) override { mz::pins::reset_group_icon(group.screen, group.at, group.token); }
    void nameAnswered(int ticket, const std::string& text) override { mz::pins::name_answered(ticket, text); }
    void askOptions(const std::string& path) override { mz::pins::ask_options(path); }
    void browseOpenIn(int ticket, const std::string& start) override { mz::pins::browse_open_in(ticket, start); }
    void optionsAnswered(int ticket, bool ok, const std::string& name, const std::string& params, const std::string& dir, int place) override { mz::pins::options_answered(ticket, ok, name, params, dir, place); }
    void groupOptions(const ui::PinRef& group) override { mz::pins::ask_group_options(group.screen, group.at, group.token); }
    void groupOptionsAnswered(int ticket, bool ok, bool iconsOnly, int columns) override { mz::pins::group_options_answered(ticket, ok, iconsOnly, columns); }
};

PinsApi g_api;

} // namespace

void connect_pins() { ui::Pins::set_controller(&g_api); }

} // namespace api
} // namespace mz
