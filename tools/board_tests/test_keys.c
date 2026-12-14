// Real input state machine: debounce, ordered page events, no inherited wake release.
#include <assert.h>
#include <stdio.h>
#include "../../boards/metalio-e-ink4-plus/components/board/metalio_keys.h"
int main(void) {
    metalio_keys_t k;
    metalio_keys_reset(&k,0xffff,0);
    assert(!metalio_keys_needs_poll(&k));
    assert(metalio_keys_wait_ms(&k,true,true)==0);
    assert(metalio_keys_wait_ms(&k,true,false)==20); // Low shared IRQ cannot produce another falling edge.
    assert(metalio_keys_wait_ms(&k,false,true)==20); // Retry a read that consumed its interrupt.
    metalio_keys_sample(&k,0xfdff,10); // volume- bounce
    assert(metalio_keys_needs_poll(&k));
    metalio_keys_sample(&k,0xffff,20);
    metalio_keys_sample(&k,0xffff,60);
    assert(metalio_keys_take_page(&k)==0);
    assert(!metalio_keys_needs_poll(&k));
    metalio_keys_sample(&k,0xfdff,100); metalio_keys_sample(&k,0xfdff,140);
    assert(metalio_keys_needs_poll(&k)); // A held key still needs release sampling.
    assert(metalio_keys_wait_ms(&k,true,true)==20);
    metalio_keys_sample(&k,0xffff,160); metalio_keys_sample(&k,0xffff,200);
    metalio_keys_sample(&k,0xfeff,220); metalio_keys_sample(&k,0xfeff,260);
    assert(metalio_keys_take_page(&k)==1 && metalio_keys_take_page(&k)==-1 && metalio_keys_take_page(&k)==0);
    metalio_keys_reset(&k,0x7fff,300); // wake key is still down
    metalio_keys_sample(&k,0xffff,340); metalio_keys_sample(&k,0xffff,380);
    assert(!metalio_keys_take_power(&k));
    metalio_keys_sample(&k,0x7fff,400); metalio_keys_sample(&k,0x7fff,440);
    metalio_keys_sample(&k,0xffff,500); metalio_keys_sample(&k,0xffff,540);
    assert(metalio_keys_take_power(&k) && !metalio_keys_take_power(&k));
    metalio_keys_sample(&k,0x7fff,600); metalio_keys_sample(&k,0x7fff,640);
    metalio_keys_sample(&k,0xffff,2200); metalio_keys_sample(&k,0xffff,2240);
    assert(metalio_keys_take_power_kind(&k)==2 && metalio_keys_take_power_kind(&k)==0);
    metalio_keys_sample(&k,0x7fff,3000); metalio_keys_sample(&k,0x7fff,3040);
    metalio_keys_sample(&k,0xffff,6400); metalio_keys_sample(&k,0xffff,6440);
    assert(!metalio_keys_take_power(&k));
    metalio_keys_reset_unknown(&k,7000);
    assert(metalio_keys_needs_poll(&k));
    metalio_keys_sample(&k,0x7dff,7040); // first good read after a failed resume: held wake and volume-
    metalio_keys_sample(&k,0x7dff,7080);
    metalio_keys_sample(&k,0xffff,7120); metalio_keys_sample(&k,0xffff,7160);
    assert(!metalio_keys_take_power(&k) && metalio_keys_take_page(&k)==0);
    assert(!metalio_keys_needs_poll(&k));
    puts("Key debounce, ordered paging and wake-release suppression passed");
}
