/* Original hostile-rectangle/transaction regression against the actual bridge. */
#include "android_host_probe.c"
#include <assert.h>

static int selected_result, activated_result, activated_count, selected_count;
static int press_result, release_result, top_result, input_count, top_count;
static int test_key(BLURAY *disc, int64_t pts, uint32_t key) {
    (void)disc; assert(pts == -1);
    const int keys[] = {BD_VK_UP, BD_VK_DOWN, BD_VK_LEFT, BD_VK_RIGHT, BD_VK_ENTER, BD_VK_POPUP,
        0, 0, BD_VK_RED, BD_VK_GREEN, BD_VL_YELLOW, BD_VK_BLUE};
    assert(key == (uint32_t)(keys[menu_keys[menu_head].key] |
        (input_count ? BD_VK_KEY_RELEASED : BD_VK_KEY_PRESSED)));
    return input_count++ ? release_result : press_result;
}
static int test_top(BLURAY *disc, int64_t pts) { (void)disc; assert(pts == -1); top_count++; return top_result; }
static void key_regression(void) {
    probe_bd_user_input = test_key; probe_bd_menu_call = test_top;
    atomic_store(&menu_stop, 0); atomic_store(&menu_running, 1);
    menu_count = menu_head = 0;
    assert(!Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_key(NULL, NULL, -1));
    assert(!Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_key(NULL, NULL, 7));
    assert(!Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_key(NULL, NULL, 12));
    for (int key = 0; key <= 11; key++) if (key != 7) for (int press = -1; press <= 1; press++)
        for (int release = -1; release <= 1; release++) {
            assert(Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_key(NULL, NULL, key));
            assert(Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_keyResult(NULL, NULL) == -2);
            assert(!Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_key(NULL, NULL, key));
            press_result = top_result = press; release_result = release; input_count = 0;
            menu_dispatch(NULL, menu_keys[menu_head], 0);
            assert(input_count == (key == 6 ? 0 : 2));
            assert(Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_keyResult(NULL, NULL) ==
                (key == 6 ? top_result > 0 : press >= 0 && release >= 0));
            menu_head = (menu_head + 1) % MENU_KEYS; menu_count--;
        }
}
static int test_select(BLURAY *disc, int64_t pts, uint16_t x, uint16_t y) {
    (void)disc; assert(pts == -1 && x == 1919 && y == 1079); selected_count++; return selected_result;
}

static void input_deadline_regression(void) {
    probe_bd_user_input = test_key; probe_bd_menu_call = test_top; probe_bd_mouse_select = test_select;
    atomic_store(&menu_stop, 0); atomic_store(&menu_running, 1);
    menu_count = menu_head = 0;
    int64_t expired = menu_monotonic_ns() - 1;
    assert(!Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_keyUntil(NULL, NULL, 4, 0));
    assert(!Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_keyUntil(NULL, NULL, 4, expired));
    assert(!Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_keyUntil(NULL, NULL, 4, INT64_MAX));
    assert(!Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_pointerUntil(NULL, NULL, 1919, 1079, expired));
    assert(!Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_pointerUntil(NULL, NULL, 1919, 1079, INT64_MAX));
    for (int key = 0; key <= 11; key++) {
        int64_t deadline = menu_monotonic_ns() + MENU_INPUT_TIMEOUT_NS;
        assert(key == 7 ?
            Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_pointerUntil(NULL, NULL, 1919, 1079, deadline) :
            Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_keyUntil(NULL, NULL, key, deadline));
        assert(menu_keys[menu_head].deadline_ns == deadline);
        /* Force queue expiry without a wall-clock sleep; no libbluray call may occur. */
        menu_keys[menu_head].deadline_ns = expired;
        input_count = top_count = selected_count = activated_count = 0;
        menu_dispatch(NULL, menu_keys[menu_head], 0);
        assert(!input_count && !top_count && !selected_count && !activated_count);
        assert(atomic_load(key == 7 ? &menu_pointer_result : &menu_key_result) == 0);
        menu_head = (menu_head + 1) % MENU_KEYS; menu_count--;
    }
    /* Stop after enqueue also rejects execution, even with a live deadline. */
    assert(Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_key(NULL, NULL, 4));
    atomic_store(&menu_stop, 1);
    menu_dispatch(NULL, menu_keys[menu_head], 0);
    assert(!input_count && atomic_load(&menu_key_result) == 0);
    menu_count = menu_head = 0;
    atomic_store(&menu_stop, 0);
}
static int test_activate(BLURAY *disc, int64_t pts, uint32_t key) {
    (void)disc; assert(pts == -1 && key == BD_VK_MOUSE_ACTIVATE); activated_count++; return activated_result;
}
static void pointer_regression(void) {
    probe_bd_mouse_select = test_select; probe_bd_user_input = test_activate;
    atomic_store(&menu_stop, 0); atomic_store(&menu_running, 1);
    menu_count = menu_head = 0;
    assert(!Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_pointer(NULL, NULL, -1, 0));
    assert(!Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_pointer(NULL, NULL, 1920, 0));
    assert(!Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_pointer(NULL, NULL, 0, 1080));
    for (int selected = -1; selected <= 1; selected++) for (int activated = -1; activated <= 0; activated++) {
        assert(Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_pointer(NULL, NULL, 1919, 1079));
        assert(Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_pointerResult(NULL, NULL) == -2);
        assert(!Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_pointer(NULL, NULL, 1919, 1079));
        selected_result = selected; activated_result = activated; activated_count = 0;
        menu_dispatch(NULL, menu_keys[menu_head], 0);
        assert(activated_count == (selected > 0 ? 1 : 0));
        assert(Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_pointerResult(NULL, NULL) == (selected > 0 && activated >= 0));
        menu_head = (menu_head + 1) % MENU_KEYS; menu_count--;
    }
    menu_count = MENU_KEYS;
    assert(!Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_pointer(NULL, NULL, 0, 0));
    menu_count = menu_head = 0;
    atomic_store(&menu_stop, 1);
    assert(!Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_pointer(NULL, NULL, 0, 0));
    atomic_store(&menu_running, 0);
    assert(!Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_pointer(NULL, NULL, 0, 0));
}

static void hdmv_regression(void) {
    BD_OVERLAY event = {.plane = 1, .cmd = BD_OVERLAY_INIT, .x = 30, .y = 10, .w = 4, .h = 2};
    menu_hdmv_overlay(NULL, &event);
    struct menu_plane *p = &menu_planes[1];
    p->ready = 0;
    BD_PG_PALETTE_ENTRY palette[256] = {0};
    palette[0] = (BD_PG_PALETTE_ENTRY){.Y = 235, .Cb = 128, .Cr = 128, .T = 255};
    palette[1] = (BD_PG_PALETTE_ENTRY){.Y = 16, .Cb = 128, .Cr = 128, .T = 128};
    palette[255] = palette[0]; /* Index 255 must stay transparent. */
    BD_PG_RLE_ELEM runs[] = {{2, 0}, {2, 255}, {0, 0}, {4, 1}};
    event = (BD_OVERLAY){.plane = 1, .cmd = BD_OVERLAY_DRAW, .w = 4, .h = 2,
        .palette = palette, .img = runs};
    menu_hdmv_overlay(NULL, &event);
    assert(!p->ready && !p->visible[0] && p->staging[0] == 0xffffffff && !p->staging[2]);
    event.cmd = BD_OVERLAY_FLUSH;
    menu_hdmv_overlay(NULL, &event);
    assert(p->ready && p->visible[0] == 0xffffffff && p->visible[4] == 0x80000000 && !p->visible[3]);
    /* Palette animation reuses image with changed colors, without mutating visible until FLUSH. */
    palette[0].T = 0;
    event.cmd = BD_OVERLAY_DRAW; event.palette_update_flag = 1;
    menu_hdmv_overlay(NULL, &event);
    assert(!p->staging[0] && p->visible[0] == 0xffffffff);
    event.cmd = BD_OVERLAY_WIPE; event.x = 1; event.y = 1; event.w = 2; event.h = 1;
    menu_hdmv_overlay(NULL, &event);
    event.cmd = BD_OVERLAY_FLUSH;
    menu_hdmv_overlay(NULL, &event);
    assert(!p->visible[0] && p->visible[4] == 0x80000000 && !p->visible[5] && !p->visible[6]);
    /* Invalid rectangles and RLE must never publish a partial drawing. */
    event.cmd = BD_OVERLAY_DRAW; event.x = 3;
    int revision = p->revision;
    menu_hdmv_overlay(NULL, &event);
    assert(!p->pending && p->revision == revision);
    BD_PG_RLE_ELEM bad[] = {{3, 0}};
    event.x = 0; event.img = bad;
    menu_hdmv_overlay(NULL, &event);
    assert(!p->pending && p->staging[4] == 0x80000000 && atomic_load(&menu_error) == 8);
    atomic_store(&menu_error, 0); atomic_store(&menu_stop, 0);
    /* WIPE/CLEAR stage transparency. HIDE is the empty-staging hint; it must
     * not publish the clear before FLUSH. CLOSE only clears its own plane. */
    event.cmd = BD_OVERLAY_WIPE; event.x = event.y = 0; event.w = 4; event.h = 2;
    menu_hdmv_overlay(NULL, &event);
    event.cmd = BD_OVERLAY_HIDE;
    menu_hdmv_overlay(NULL, &event);
    assert(p->pending && p->visible[4] == 0x80000000);
    event.cmd = BD_OVERLAY_FLUSH;
    menu_hdmv_overlay(NULL, &event);
    for (int i = 0; i < 8; i++) assert(!p->visible[i]);
    event.cmd = BD_OVERLAY_CLEAR;
    menu_hdmv_overlay(NULL, &event);
    assert(p->pending);
    menu_hdmv_overlay(NULL, NULL);
    assert(!p->staging && p->ready);
    /* Matrix branches, clipping and non-premultiplied alpha. */
    BD_PG_PALETTE_ENTRY red = {.Y = 81, .Cb = 90, .Cr = 240, .T = 128};
    assert(menu_palette_color(&red, 0) == 0x80ff0000);
    assert(menu_palette_color(&red, 1) == 0x80ff1800);
}

static void timing_regression(void) {
    menu_overlay(NULL, NULL);
    menu_clock_enabled = 1; menu_epoch = 10; menu_clock_pts = -1;
    BD_OVERLAY event = {.plane = 0, .cmd = BD_OVERLAY_INIT, .w = 2, .h = 1, .pts = -1};
    menu_hdmv_overlay(NULL, &event);
    struct menu_plane *p = &menu_planes[0];
    p->ready = 0;
    BD_PG_PALETTE_ENTRY palette[256] = {0};
    palette[0] = (BD_PG_PALETTE_ENTRY){.Y = 235, .Cb = 128, .Cr = 128, .T = 255};
    BD_PG_RLE_ELEM run = {1, 0};
    event = (BD_OVERLAY){.plane = 0, .cmd = BD_OVERLAY_DRAW, .w = 1, .h = 1,
        .palette = palette, .img = &run};
    menu_hdmv_overlay(NULL, &event);
    event.cmd = BD_OVERLAY_FLUSH; event.pts = 90000;
    menu_hdmv_overlay(NULL, &event);
    assert(!p->ready && !p->visible[0] && p->count == 1);
    /* Later drawing and upstream buffer mutation cannot recolor a queued FLUSH. */
    palette[0].Y = 16;
    event.cmd = BD_OVERLAY_DRAW; event.x = 1;
    menu_hdmv_overlay(NULL, &event);
    event.cmd = BD_OVERLAY_FLUSH; event.pts = 180000;
    menu_hdmv_overlay(NULL, &event);
    assert(p->count == 2 && !p->visible[1]);
    assert(!menu_clock_offer(9, 90000, 0));
    assert(menu_clock_offer(10, 89999, 0));
    menu_present_due(p);
    assert(!p->ready && p->count == 2);
    assert(menu_clock_offer(10, 90000, 0));
    menu_present_due(p);
    assert(p->ready && p->visible[0] == 0xffffffff && !p->visible[1] && p->count == 1);
    p->ready = 0;
    assert(!menu_clock_offer(10, 89999, 0));
    assert(menu_clock_offer(10, 180000, 0));
    menu_present_due(p);
    assert(p->ready && p->visible[1] == 0xff000000 && !p->count && !menu_presentation_bytes);
    /* Untimed interaction is immediate with an empty clock. */
    menu_clock_pts = -1;
    event.cmd = BD_OVERLAY_CLEAR;
    menu_hdmv_overlay(NULL, &event);
    event.cmd = BD_OVERLAY_FLUSH; event.pts = -1;
    menu_hdmv_overlay(NULL, &event);
    assert(!p->visible[0] && !p->visible[1] && !p->count);
    /* Decoder transitions retire queued transactions, not the last displayed frame. */
    event.cmd = BD_OVERLAY_DRAW; event.x = 0; event.w = 1;
    menu_hdmv_overlay(NULL, &event);
    event.cmd = BD_OVERLAY_FLUSH; event.pts = 270000;
    menu_hdmv_overlay(NULL, &event);
    assert(p->count == 1);
    menu_epoch++;
    menu_present_due(p);
    assert(!p->count && !p->visible[0] && !menu_presentation_bytes);
    /* A paused decoder cannot cause unbounded allocation or silently drop frames. */
    for (unsigned i = 0; i < MENU_PRESENTATIONS; i++) {
        event.cmd = BD_OVERLAY_DRAW;
        menu_hdmv_overlay(NULL, &event);
        event.cmd = BD_OVERLAY_FLUSH;
        menu_hdmv_overlay(NULL, &event);
    }
    assert(p->count == MENU_PRESENTATIONS);
    event.cmd = BD_OVERLAY_DRAW;
    menu_hdmv_overlay(NULL, &event);
    event.cmd = BD_OVERLAY_FLUSH;
    menu_hdmv_overlay(NULL, &event);
    assert(p->count == MENU_PRESENTATIONS && atomic_load(&menu_stop) && atomic_load(&menu_error) == 9);
    menu_overlay(NULL, NULL);
    assert(!menu_presentation_bytes);
    menu_clock_enabled = 0; menu_epoch = 0; menu_clock_pts = -1;
    atomic_store(&menu_error, 0); atomic_store(&menu_stop, 0);
}

int main(void) {
    key_regression();
    pointer_regression();
    input_deadline_regression();
    hdmv_regression();
    timing_regression();
    BD_ARGB_OVERLAY event = {.plane = 1, .cmd = BD_ARGB_OVERLAY_INIT, .x = 100, .y = 50, .w = 8, .h = 4};
    menu_overlay(NULL, &event);
    struct menu_plane *p = &menu_planes[1];
    assert(p->w == 8 && p->h == 4 && p->x == 100 && p->y == 50);
    p->ready = 0;
    /* Padding must be skipped; transparent pixels must overwrite old values. */
    uint32_t pixels[] = {0xff00ff00, 0xff00ff00, 0xdeadbeef, 0xff112233, 0, 0xdeadbeef};
    event = (BD_ARGB_OVERLAY){.plane = 1, .cmd = BD_ARGB_OVERLAY_DRAW,
            .x = 2, .y = 1, .w = 2, .h = 2, .stride = 3, .argb = pixels};
    menu_overlay(NULL, &event);
    assert(!p->ready && !p->visible[10] && p->staging[10] == pixels[0]);
    event.cmd = BD_ARGB_OVERLAY_FLUSH;
    menu_overlay(NULL, &event);
    assert(p->ready && p->visible[10] == pixels[0] && p->visible[18] == pixels[3] && !p->visible[19]);
    assert(p->rx0 == 2 && p->ry0 == 1 && p->rx1 == 4 && p->ry1 == 3);
    int revision = p->revision;
    event.cmd = BD_ARGB_OVERLAY_DRAW; event.x = 7; event.w = 2;
    menu_overlay(NULL, &event);
    assert(!p->pending && p->revision == revision); /* Reject overrun, not partial writes. */
    event.x = 0; event.w = 1; event.h = 1; event.stride = 0;
    menu_overlay(NULL, &event);
    assert(!p->pending); /* Reject too-short source row. */
    event.stride = 3;
    menu_overlay(NULL, &event);
    event.cmd = BD_ARGB_OVERLAY_FLUSH;
    menu_overlay(NULL, &event);
    assert(p->rx0 == 0 && p->ry0 == 1 && p->rx1 == 4 && p->ry1 == 3);
    assert(p->visible[8] == pixels[0] && p->visible[18] == pixels[3]); /* Union retains prior unsent update. */
    event = (BD_ARGB_OVERLAY){.plane = 0, .cmd = BD_ARGB_OVERLAY_INIT, .w = 4, .h = 2};
    menu_overlay(NULL, &event);
    event.cmd = BD_ARGB_OVERLAY_CLOSE;
    menu_overlay(NULL, &event);
    assert(!menu_planes[0].visible && p->visible);
    event = (BD_ARGB_OVERLAY){.plane = 1, .cmd = BD_ARGB_OVERLAY_INIT, .w = 65535, .h = 65535};
    menu_overlay(NULL, &event);
    assert(!p->visible && !p->w && p->ready); /* Unsupported canvas cannot allocate arbitrarily. */
    assert(atomic_load(&menu_error) == 8 && atomic_load(&menu_stop));
    menu_overlay(NULL, NULL);
    assert(!menu_planes[0].visible && !menu_planes[1].visible);
    assert(!Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_key(NULL, NULL, 7));
    atomic_store(&menu_stop, 0);
    atomic_store(&menu_running, 1);
    menu_count = MENU_KEYS;
    assert(!Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_key(NULL, NULL, 3));
    menu_count = 0;
    assert(Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_key(NULL, NULL, 3));
    Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_stopMenu(NULL, NULL);
    assert(!Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_key(NULL, NULL, 3));
    puts("PASS: staged/flush/stride/dirty union/alpha/planes/close/bounds/input overflow/stop/pointer; navigation execution ACK/rejection/key release; HDMV RLE/palette animation/transparency/wipe/hide/matrices/invalid run; timed FLUSH/owned snapshots/clock rejection/epoch/queue cap/cleanup");
    return 0;
}
