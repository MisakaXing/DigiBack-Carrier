#include "../qt/battery_runtime.h"
#include <cassert>
int main() {
    BatteryTelemetryDebounce poll;
    assert(poll.unavailable()); // No successful reading to retain.
    poll.success();
    assert(!poll.unavailable());
    assert(!poll.unavailable());
    poll.success();
    assert(!poll.unavailable());
    assert(!poll.unavailable());
    assert(poll.unavailable());
    poll.success();
    assert(!poll.unavailable());
}
