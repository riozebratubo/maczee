// Tasks's controller: what ui/api_tasks.dil's functions do (`global Tasks
// controller`; the interface, ui::TasksController, is dilc's).
#include "src/api.h"

#include "api_tasks.dil.h"

#include "src/tasks.h"
#include "src/thumbs.h"
#include "src/jumps.h"

#include "src/mac/system.h"   // shift_held

namespace mz {
namespace api {

namespace {

class TasksApi final : public ui::TasksController
{
public:
    void activate(const std::string& key) override { mz::tasks::activate(key); }
    void activateButton(const std::string& key) override { mz::tasks::activate_button(key); }
    void launchNew(const std::string& key, const std::string& screen) override { mz::tasks::launch_new(key, screen); }
    bool shiftHeld() const override { return mz::mac::shift_held(); }
    void bringForward(const std::string& key) override { mz::tasks::bring_forward(key); }
    int mouseHoverTime() const override { return mz::tasks::mouse_hover_ms(); }
    void close(const std::string& key) override { mz::tasks::close(key); }
    void minimize(const std::string& key) override { mz::tasks::minimize(key); }
    void hideApp(const std::string& key) override { mz::tasks::hide_app(key); }
    void quitApp(const std::string& key) override { mz::tasks::quit_app(key); }
    bool isMinimized(const std::string& key) const override { return mz::tasks::is_minimized(key); }
    std::string frontKey(const std::string& key) const override { return mz::tasks::front_key(key); }
    bool isPrimaryScreen(const std::string& screen) const override { return mz::tasks::is_primary(screen); }
    bool pointerOnOwnPopup() const override { return mz::tasks::pointer_on_own_popup(); }
    void move(const std::string& from, const std::string& to) override { mz::tasks::move(from, to); }
    void stackOnto(const std::string& from, const std::string& onto) override { mz::tasks::stack_onto(from, onto); }
    void stackMove(const std::string& key, int to) override { mz::tasks::stack_move(key, to); }
    void stackDrop(const std::string& key, const std::string& screen) override { mz::tasks::stack_drop(key, screen); }
    void breakStack(const std::string& key) override { mz::tasks::break_stack(key); }
    void stackPop(const std::string& key, bool first) override { mz::tasks::stack_pop(key, first); }
    void stackOpenAll(const std::string& key) override { mz::tasks::stack_open_all(key); }
    void stackHideAll(const std::string& key) override { mz::tasks::stack_hide_all(key); }
    void stackCloseAll(const std::string& key) override { mz::tasks::stack_close_all(key); }
    void placed(const std::string& key, const std::string& screen, double x, double y, double w, double h, double ratio) override { mz::tasks::placed(key, screen, x, y, w, h, ratio); }
    void ghostsGone(const std::string& screen) override { mz::tasks::ghosts_gone(screen); }
    void arrivalsDone(const std::string& screen) override { mz::tasks::arrivals_done(screen); }
    void hover(const std::string& key, const std::string& screen) override { mz::thumbs::hover(key, screen); mz::jumps::prefetch_window(key); }
    void unhover(const std::string& key) override { mz::thumbs::unhover(key); }
    void hideThumbnail() override { mz::thumbs::hide(); }
    std::string endTaskTarget(const std::string& key) override { return mz::tasks::end_task_target(key); }
    void endTask(const std::string& target) override { mz::tasks::end_task(target); }
};

TasksApi g_api;

} // namespace

void connect_tasks() { ui::Tasks::set_controller(&g_api); }

} // namespace api
} // namespace mz
