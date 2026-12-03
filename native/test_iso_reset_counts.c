#include "firewire.c"
#include <assert.h>
int main(void) {
    P1Fw f = {.valid=1,.generation=20,.completed=128,.consumed=64};
    struct fw_cdev_event_bus_reset event = {.generation=21};
    assert(check_reset(&f,&event,sizeof event)==-1);
    assert(!f.valid);
    assert(strstr(f.error,"generation 20 -> 21"));
    assert(strstr(f.error,"completed=128 consumed=64"));
    f=(P1Fw){.valid=1,.generation=20,.completed=1,.consumed=0};
    assert(check_reset(&f,&event,sizeof event)==-1);
    assert(strstr(f.error,"completed=1 consumed=0"));
    puts("PASS: reset invalidates generation and preserves completed/consumed evidence");
}
