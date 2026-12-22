// Jumps's controller: what ui/api_jumps.dil's functions do (`global Jumps
// controller`; the interface, ui::JumpsController, is dilc's). Made from the
// native bodies the .dil had (tools/make_controllers.py, 2026-11-30).
#include "src/api.h"

#include "api_jumps.dil.h"

#include "src/jumps.h"

namespace mz {
namespace api {

namespace {

class JumpsApi final : public ui::JumpsController
{
public:
    ui::JumpList forWindow(const std::string& key) const override { return mz::jumps::for_window(key); }
    ui::JumpList forPath(const std::string& path) const override { return mz::jumps::for_path(path); }
    void open(const ui::JumpRow& row, const std::string& screen) override { mz::jumps::open(row, screen); }
    void prefetchPath(const std::string& path) override { mz::jumps::prefetch_path(path); }
};

JumpsApi g_api;

} // namespace

void connect_jumps() { ui::Jumps::set_controller(&g_api); }

} // namespace api
} // namespace mz
