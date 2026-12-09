#include "../qt/battery_runtime.h"
#include <cassert>
int main() {
    BatteryTelemetryDebounce poll;
    assert(poll.unavailable());
    poll.success();
    for(int i=0;i<4;++i) assert(!poll.unavailable());
    assert(poll.unavailable());
    poll.success();
    assert(!poll.unavailable());
    BatteryRuntime clock;
    clock.update(80,5,true,false,0);
    assert(!clock.expired(19999));
    assert(clock.expired(20000));
}
