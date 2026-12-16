// Real sleep coordinator with scripted IRQs: reject unrelated sources and bound a stuck line.
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include "../../boards/metalio-e-ink4-plus/components/board/metalio_sleep.c"
typedef struct { int scenario,reads,sleeps,delays; bool slept; int64_t now; } fake_t;
static bool read_irq(void* p, bool* power, bool* motion, bool* idle) {
    fake_t* f=p; f->reads++;
    *power=false; *motion=false; *idle=true;
    if (f->scenario==0) *idle=false;
    if (f->scenario==1) return false;
    if (f->slept) {
        *power=f->scenario==2 || (f->scenario==3 && f->sleeps>=2);
        *motion=f->scenario==3 || f->scenario==4;
        f->slept=false; // reading the motion source acknowledges its hardware latch
    }
    return true;
}
// 时间跟着动作走：每次等待加 ms，每次真睡加 5 秒，带时限的浅睡因此会到点。/ Time follows the actions: each wait adds
// ms and each real sleep 5 s, so a timed sleep comes due.
static bool sleep_now(void* p) { fake_t* f=p; f->sleeps++; f->slept=true; f->now+=5000; return f->scenario!=5; }
static void delay(void* p,unsigned ms) { fake_t* f=p; f->delays+=ms; f->now+=ms; }
static int64_t fake_now(void* p) { return ((fake_t*)p)->now; }
typedef struct { int64_t now; int scenario; } locked_t;
static bool locked_read(void* p,uint16_t* input) {
    locked_t* s=p;
    assert(s->now<7000); // A fresh short press must eventually unlock.
    if (s->scenario==1 && s->now<3000) return false;
    const bool initial_hold=s->scenario==0 && s->now<4000;
    const bool fresh_press=s->now>=5000 && s->now<5120;
    // Volume held/IRQ stuck never substitutes for a power press.
    *input=(uint16_t)(0xffff & ~0x0100 & ((initial_hold || fresh_press) ? ~0x8000 : 0xffff));
    return true;
}
static int64_t locked_now(void* p) { return ((locked_t*)p)->now; }
static void locked_delay(void* p,unsigned ms) { assert(ms>=20);((locked_t*)p)->now+=ms; }
int main(void) {
    for (int i=0;i<3;i++) {
        locked_t s={.scenario=i};
        const metalio_lock_io_t io={&s,locked_read,locked_now,locked_delay};
        metalio_sleep_poll_key(&io);
        assert(s.now>=5140); // No timer, initial hold, I/O error or volume press unlocks.
    }
    for (int i=0;i<6;i++) {
        fake_t f={.scenario=i}; const metalio_sleep_io_t io={&f,read_irq,sleep_now,delay,fake_now};
        const metalio_wake_t result=metalio_sleep_wait(&io,i==4,0);
        if (i==2 || i==3) assert(result==METALIO_WAKE_KEY);
        else if (i==4) assert(result==METALIO_WAKE_PICKUP);
        else assert(result==METALIO_SLEEP_ERROR);
        if (i==0) assert(f.delays<=1600 && f.sleeps==0);
        if (i==1) assert(f.sleeps==0);
        if (i==3) assert(f.sleeps==2); // motion with pickup off must not unlock
    }
    // 带时限的浅睡：睡下去一次就到点返回，静默的 IRQ 不会让它提前结束。/ A timed sleep returns as due after one
    // sleep, without ending early on a quiet IRQ.
    {
        fake_t f={.scenario=6,.now=0};
        const metalio_sleep_io_t io={&f,read_irq,sleep_now,delay,fake_now};
        assert(metalio_sleep_wait(&io,false,5000)==METALIO_WAKE_TIMEOUT);
        assert(f.sleeps==1);
    }
    puts("Sleep IRQ filtering, stuck-low timeout and failure recovery passed");
}
