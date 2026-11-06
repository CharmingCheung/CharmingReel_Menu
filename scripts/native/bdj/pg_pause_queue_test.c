/* Original dense-PG transactions on a paused, real bridge clock. No media. */
#include "android_host_probe.c"
#include <assert.h>

int main(void) {
    menu_clock_enabled = 1; menu_epoch = 1; menu_clock_pts = 0;
    atomic_store(&menu_error, 0); atomic_store(&menu_stop, 0);
    BD_OVERLAY event = {.plane = 0, .cmd = BD_OVERLAY_INIT, .w = 1920, .h = 1080};
    menu_hdmv_overlay(NULL, &event);
    BD_PG_PALETTE_ENTRY palette[256] = {0};
    palette[0] = (BD_PG_PALETTE_ENTRY){.Y = 235, .Cr = 128, .Cb = 128, .T = 255};
    BD_PG_RLE_ELEM rows[100];
    for (unsigned row = 0; row < 100; row++) rows[row] = (BD_PG_RLE_ELEM){600, 0};
    for (unsigned cue = 0; cue < 6 && !atomic_load(&menu_error); cue++) {
        event = (BD_OVERLAY){.plane = 0, .cmd = BD_OVERLAY_DRAW, .x = 600, .y = 900,
            .w = 600, .h = 100, .palette = palette, .img = rows};
        menu_hdmv_overlay(NULL, &event);
        event.cmd = BD_OVERLAY_FLUSH; event.pts = 90000 + cue * 180000;
        menu_hdmv_overlay(NULL, &event);
        event.cmd = BD_OVERLAY_WIPE; event.pts = -1;
        menu_hdmv_overlay(NULL, &event);
        event.cmd = BD_OVERLAY_HIDE;
        menu_hdmv_overlay(NULL, &event);
        event.cmd = BD_OVERLAY_FLUSH; event.pts = 135000 + cue * 180000;
        menu_hdmv_overlay(NULL, &event);
        event.cmd = BD_OVERLAY_HIDE;
        menu_hdmv_overlay(NULL, &event);
    }
#ifdef EXPECT_FULL_CLEAR_FAILURE
    assert(atomic_load(&menu_error) == 9 && atomic_load(&menu_stop));
    puts("REPRODUCED: HIDE expanded paused PG dirty regions and exhausted the unchanged 32MiB cap");
#else
    assert(!atomic_load(&menu_error) && !atomic_load(&menu_stop));
    assert(menu_planes[0].count == 12 && menu_presentation_bytes == 12u * 600 * 100 * 4);
    menu_clock_pts = 90000;
    menu_present_due(&menu_planes[0]);
    assert(menu_planes[0].visible[900 * 1920 + 600] == 0xffffffff);
    menu_clock_pts = 135000;
    menu_present_due(&menu_planes[0]);
    assert(!menu_planes[0].visible[900 * 1920 + 600]);
    menu_clock_pts = 2000000;
    menu_present_due(&menu_planes[0]);
    assert(!menu_planes[0].count && !menu_presentation_bytes);
    puts("PASS: six dense PG cues held while paused, exact bounded rectangles, timed show/clear, full cleanup");
#endif
    menu_overlay(NULL, NULL);
    assert(!menu_presentation_bytes);
    return 0;
}
