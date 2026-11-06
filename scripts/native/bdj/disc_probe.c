/* Original synthetic libbluray Xlet/ARGB/input probe. No real media or volume. */
#include <libbluray/bluray.h>
#include <libbluray/overlay.h>
#include <libbluray/keys.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static atomic_uint colors;
static atomic_uint flushes;
static atomic_uint pending_colors[2];

static void overlay(void *unused, const BD_ARGB_OVERLAY *event) {
    (void)unused;
    if (!event || event->plane > 1) return;
    if (event->cmd == BD_ARGB_OVERLAY_FLUSH) {
        atomic_fetch_or(&colors, atomic_exchange(&pending_colors[event->plane], 0));
        atomic_fetch_add(&flushes, 1);
    }
    if (event->cmd != BD_ARGB_OVERLAY_DRAW || !event->argb ||
        event->w > 1920 || event->h > 1080 || event->stride < event->w) return;
    unsigned found = 0;
    for (unsigned y = 0; y < event->h; ++y) {
        for (unsigned x = 0; x < event->w; ++x) {
            uint32_t pixel = event->argb[(size_t)y * event->stride + x];
            if (pixel == 0xffffc800u) found |= 1;
            if (pixel == 0xff00ff00u) found |= 2;
        }
    }
    atomic_fetch_or(&pending_colors[event->plane], found);
}

static double now(void) {
    struct timespec value;
    clock_gettime(CLOCK_MONOTONIC, &value);
    return value.tv_sec + value.tv_nsec / 1000000000.0;
}

int main(int argc, char **argv) {
    if (argc != 5) {
        fputs("Usage: disc_probe <synthetic-disc> <jre-root> <java-jar-dir/> <private-storage>\n", stderr);
        return 2;
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    if (setenv("LIBBLURAY_CP", argv[3], 1)) return 2;
    BLURAY *disc = bd_init();
    if (!disc) return 3;
    bd_set_player_setting_str(disc, BLURAY_PLAYER_JAVA_HOME, argv[2]);
    bd_set_player_setting_str(disc, BLURAY_PLAYER_PERSISTENT_ROOT, argv[4]);
    bd_set_player_setting_str(disc, BLURAY_PLAYER_CACHE_ROOT, argv[4]);
    if (!bd_open_disc(disc, argv[1], NULL)) { bd_close(disc); return 4; }
    const BLURAY_DISC_INFO *info = bd_get_disc_info(disc);
    if (!info || !info->bdj_detected || !info->bdj_handled) {
        printf("BDJ_DISC_PROBE_RUNTIME_UNAVAILABLE %u %u\n",
               info ? info->bdj_detected : 0, info ? info->bdj_handled : 0);
        bd_close(disc);
        return 5;
    }
    bd_register_argb_overlay_proc(disc, NULL, overlay, NULL);
    if (!bd_play(disc)) { bd_close(disc); return 6; }
    puts("BDJ_DISC_PROBE_STARTED");
    double deadline = now() + 60;
    int sent = 0, passed = 0;
    while (now() < deadline) {
        BD_EVENT event;
        uint8_t bytes[6144];
        bd_read_ext(disc, bytes, sizeof(bytes), &event);
        if (!sent && (atomic_load(&colors) & 1) && atomic_load(&flushes)) {
            puts("BDJ_DISC_PROBE_INITIAL_ARGB");
            bd_user_input(disc, -1, BD_VK_RIGHT | BD_VK_KEY_PRESSED);
            bd_user_input(disc, -1, BD_VK_RIGHT | BD_VK_KEY_RELEASED);
            sent = 1;
        }
        if (sent && (atomic_load(&colors) & 2) && atomic_load(&flushes) >= 2) {
            passed = 1;
            break;
        }
        usleep(50000);
    }
    puts(passed ? "BDJ_DISC_PROBE_KEY_ARGB_PASSED" : "BDJ_DISC_PROBE_FAILED");
    bd_close(disc);
    return passed ? 0 : 7;
}
