/* Exercise the exact injected implementation, without a disc or playback. */
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#define BLURAY_AUDIO_STREAM 0
#define BLURAY_PG_TEXTST_STREAM 1
#define PSR_PRIMARY_AUDIO_ID 1
#define PSR_PG_STREAM 2
struct registers { uint32_t values[3]; int writes, reject; };
typedef struct {
    int mutex;
    struct { int primary_audio_change, pg_change, pg_enable_disable, time_search; } uo_mask;
    struct registers *regs;
    struct { uint64_t duration; } *title;
} BLURAY;
static int held;
static int seeks;
static uint64_t seek_tick;
static int64_t bd_seek_time(BLURAY *bd, uint64_t tick) { (void)bd; assert(held); seeks++; seek_tick = tick; return 0; }
static void bd_mutex_lock(int *m) { (void)m; assert(!held); held = 1; }
static void bd_mutex_unlock(int *m) { (void)m; assert(held); held = 0; }
static uint32_t bd_psr_read(struct registers *r, int id) { assert(held); return r->values[id]; }
static void bd_psr_write(struct registers *r, int id, uint32_t v) {
    assert(held); r->writes++; if (!r->reject) r->values[id] = v;
}
static void bd_psr_write_bits(struct registers *r, int id, uint32_t v, uint32_t mask) {
    bd_psr_write(r, id, (r->values[id] & ~mask) | (v & mask));
}
#include "checked_stream.inc"
int main(void) {
    struct registers regs = {0};
    BLURAY disc = {.regs = &regs};
    assert(bd_select_stream_checked(&disc, 0, 2, 1) && regs.values[1] == 2);
    disc.uo_mask.primary_audio_change = 1;
    int writes = regs.writes;
    assert(!bd_select_stream_checked(&disc, 0, 1, 1) && regs.writes == writes);
    disc.uo_mask.primary_audio_change = 0;
    assert(bd_select_stream_checked(&disc, 0, 0xff, 0) && regs.values[1] == 0xff);
    assert(!bd_select_stream_checked(&disc, 0, 33, 1));
    assert(bd_select_stream_checked(&disc, 1, 2, 1) && regs.values[2] == 0x80000002u);
    disc.uo_mask.pg_change = 1;
    assert(!bd_select_stream_checked(&disc, 1, 1, 1));
    assert(bd_select_stream_checked(&disc, 1, 2, 0) && regs.values[2] == 2);
    disc.uo_mask.pg_enable_disable = 1;
    assert(!bd_select_stream_checked(&disc, 1, 2, 1));
    disc.uo_mask.pg_change = disc.uo_mask.pg_enable_disable = 0;
    regs.reject = 1;
    assert(!bd_select_stream_checked(&disc, 1, 1, 1));
    assert(!bd_select_stream_checked(&disc, 2, 1, 1));
    assert(!bd_select_stream_checked(&disc, 1, 0, 1));
    assert(!bd_select_stream_checked(&disc, 1, 256, 1));
    assert(!bd_select_stream_checked(&disc, 1, 1, 2));
    assert(!held);
    assert(!bd_menu_seekable(&disc) && !bd_seek_time_checked(&disc, 0));
    disc.title = &(typeof(*disc.title)){.duration = 450000};
    assert(bd_menu_seekable(&disc) && bd_seek_time_checked(&disc, 720000));
    assert(seeks == 1 && seek_tick == 720000);
    assert(!bd_seek_time_checked(&disc, 900000) && seeks == 1);
    assert(!bd_seek_time_checked(&disc, UINT64_C(1) << 33) && seeks == 1);
    disc.uo_mask.time_search = 1;
    assert(bd_menu_seekable(&disc) && bd_seek_time_checked(&disc, 0));
    assert(seeks == 2 && seek_tick == 0);
    assert(!bd_seek_time_checked(&disc, 900000) && seeks == 2);
    assert(!bd_seek_time_checked(&disc, UINT64_C(1) << 33) && seeks == 2);
    disc.title->duration = 0;
    assert(!bd_menu_seekable(&disc) && !bd_seek_time_checked(&disc, 0) && seeks == 2);
    disc.title = NULL;
    assert(!bd_menu_seekable(&disc) && !bd_seek_time_checked(&disc, 0) && seeks == 2);
    puts("PASS: user seek ignores time-search UO only; bounds, selection UO and atomic readback");
}
