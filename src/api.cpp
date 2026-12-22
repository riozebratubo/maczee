#include "src/api.h"

namespace mz {
namespace api {

void connect()
{
    connect_host();
    connect_tasks();
    connect_jumps();
    connect_pins();
    connect_clock();
    connect_apps();
    connect_settings();
}

} // namespace api
} // namespace mz
