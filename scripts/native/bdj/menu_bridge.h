/* Original bounded Debug menu bridge. No ART references enter HotSpot callbacks.
 * DRAW updates staging; only FLUSH publishes pixels. Transport consumers receive
 * accumulated dirty rectangles. Future FLUSH transactions own bounded copies
 * until the decoder clock reaches their video-grid timestamp. */
#include <libbluray/keys.h>
#include "menu_stream.h"
#include "menu_audio.h"
#include "menu_tracks.h"

#define MENU_WIDTH 1920
#define MENU_HEIGHT 1080
#define MENU_KEYS 32
#define MENU_HEADER 12
#define MENU_PRESENTATIONS 32
#define MENU_PRESENTATION_BYTES (32u * 1024u * 1024u)

struct menu_presentation {
    int64_t pts, epoch;
    unsigned x, y, w, h;
    uint32_t *pixels;
};

struct menu_plane {
    unsigned x, y, w, h;
    uint32_t *staging, *visible;
    unsigned px0, py0, px1, py1, rx0, ry0, rx1, ry1;
    int pending, ready, revision;
    struct menu_presentation queue[MENU_PRESENTATIONS];
    unsigned head, count;
};
static struct menu_plane menu_planes[2];
static size_t menu_presentation_bytes;
static pthread_mutex_t menu_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_int menu_stop;
static atomic_int menu_running;
static atomic_int menu_error;
struct menu_input { int key, x, y, revision; int64_t deadline_ns, epoch, time; };
static struct menu_input menu_keys[MENU_KEYS];
static int menu_head, menu_count;
/* -1 idle, -2 queued; result is published only by the navigation thread. */
static atomic_int menu_pointer_result = ATOMIC_VAR_INIT(-1);
static atomic_int menu_key_result = ATOMIC_VAR_INIT(-1);

#define MENU_INPUT_TIMEOUT_NS INT64_C(5000000000)
static int64_t menu_monotonic_ns(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) return -1;
    return (int64_t)now.tv_sec * INT64_C(1000000000) + now.tv_nsec;
}
static int menu_input_live(int64_t deadline_ns) {
    int64_t now = menu_monotonic_ns();
    return now >= 0 && deadline_ns > now && deadline_ns - now <= MENU_INPUT_TIMEOUT_NS;
}

JNIEXPORT jboolean JNICALL
Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_stillElapsed(JNIEnv *env, jobject self,
        jlong epoch, jlong deadline_ns) {
    (void)env; (void)self;
    pthread_mutex_lock(&menu_stream_lock);
    int accepted = menu_clock_enabled && epoch == menu_epoch && menu_still_seconds > 0 &&
        menu_still_elapsed_epoch < 0 && menu_input_live(deadline_ns) && !atomic_load(&menu_stop);
    if (accepted) { menu_still_elapsed_epoch = epoch; menu_still_deadline_ns = deadline_ns; }
    pthread_mutex_unlock(&menu_stream_lock);
    return accepted ? JNI_TRUE : JNI_FALSE;
}

/* Only the navigation thread invokes libbluray; repeated/infinite/retired/late
 * notifications cannot advance a different still or skip an interactive menu. */
static void menu_advance_still(BLURAY *disc) {
    pthread_mutex_lock(&menu_stream_lock);
    int advance = menu_still_elapsed_epoch == menu_epoch && menu_still_seconds > 0 &&
        menu_input_live(menu_still_deadline_ns) && !atomic_load(&menu_stop);
    if (advance) menu_still_seconds = -1;
    menu_still_elapsed_epoch = -1;
    pthread_mutex_unlock(&menu_stream_lock);
    if (advance) bd_read_skip_still(disc);
}

static void dirty(unsigned x, unsigned y, unsigned w, unsigned h,
                  unsigned *x0, unsigned *y0, unsigned *x1, unsigned *y1, int *present) {
    if (!*present) { *x0 = x; *y0 = y; *x1 = x + w; *y1 = y + h; }
    else {
        if (x < *x0) *x0 = x;
        if (y < *y0) *y0 = y;
        if (x + w > *x1) *x1 = x + w;
        if (y + h > *y1) *y1 = y + h;
    }
    *present = 1;
}

static void menu_close_plane(struct menu_plane *p) {
    for (unsigned i = 0; i < p->count; i++) {
        struct menu_presentation *frame = &p->queue[(p->head + i) % MENU_PRESENTATIONS];
        menu_presentation_bytes -= (size_t)frame->w * frame->h * sizeof(uint32_t);
        free(frame->pixels);
    }
    free(p->staging); free(p->visible);
    int revision = p->revision + 1;
    memset(p, 0, sizeof(*p));
    p->ready = 1; p->revision = revision;
}

/* menu_lock is held. Clock state is only read under its own lock; the clock
 * mailbox never takes menu_lock, so ART and navigation have one lock order. */
static void menu_present_due(struct menu_plane *p) {
    pthread_mutex_lock(&menu_stream_lock);
    int64_t epoch = menu_epoch, pts = menu_clock_pts;
    int clock = menu_clock_enabled;
    pthread_mutex_unlock(&menu_stream_lock);
    while (p->count) {
        struct menu_presentation *frame = &p->queue[p->head];
        int stale = frame->epoch != epoch;
        if (!stale && clock && frame->pts >= 0 && (pts < 0 || frame->pts > pts)) break;
        if (!stale) {
            for (unsigned y = 0; y < frame->h; y++)
                memcpy(p->visible + (size_t)(frame->y + y) * p->w + frame->x,
                       frame->pixels + (size_t)y * frame->w, frame->w * sizeof(uint32_t));
            dirty(frame->x, frame->y, frame->w, frame->h,
                  &p->rx0, &p->ry0, &p->rx1, &p->ry1, &p->ready);
            p->revision++;
        }
        menu_presentation_bytes -= (size_t)frame->w * frame->h * sizeof(uint32_t);
        free(frame->pixels); frame->pixels = NULL;
        p->head = (p->head + 1) % MENU_PRESENTATIONS; p->count--;
    }
}

static void menu_flush_plane(struct menu_plane *p, int64_t pts) {
    menu_present_due(p);
    if (!p->pending) return;
    unsigned w = p->px1 - p->px0, h = p->py1 - p->py0;
    pthread_mutex_lock(&menu_stream_lock);
    int64_t epoch = menu_epoch;
    int due = !menu_clock_enabled || pts < 0 || (menu_clock_pts >= 0 && pts <= menu_clock_pts);
    pthread_mutex_unlock(&menu_stream_lock);
    /* BD-J's untimed interactive updates keep the direct-copy path. Do not
     * allocate a second full-screen image for an immediately visible FLUSH. */
    if (!p->count && due) {
        for (unsigned y = p->py0; y < p->py1; y++)
            memcpy(p->visible + (size_t)y * p->w + p->px0,
                   p->staging + (size_t)y * p->w + p->px0, w * sizeof(uint32_t));
        dirty(p->px0, p->py0, w, h, &p->rx0, &p->ry0, &p->rx1, &p->ry1, &p->ready);
        p->pending = 0; p->revision++;
        return;
    }
    size_t bytes = (size_t)w * h * sizeof(uint32_t);
    if (p->count == MENU_PRESENTATIONS || bytes > MENU_PRESENTATION_BYTES - menu_presentation_bytes) {
        atomic_store(&menu_error, 9); atomic_store(&menu_stop, 1); return;
    }
    uint32_t *pixels = malloc(bytes);
    if (!pixels) { atomic_store(&menu_error, 9); atomic_store(&menu_stop, 1); return; }
    for (unsigned y = 0; y < h; y++)
        memcpy(pixels + (size_t)y * w, p->staging + (size_t)(p->py0 + y) * p->w + p->px0,
               w * sizeof(uint32_t));
    p->queue[(p->head + p->count) % MENU_PRESENTATIONS] = (struct menu_presentation){
        .pts = pts, .epoch = epoch, .x = p->px0, .y = p->py0, .w = w, .h = h, .pixels = pixels};
    p->count++; menu_presentation_bytes += bytes; p->pending = 0;
    menu_present_due(p);
}

static void menu_overlay(void *unused, const BD_ARGB_OVERLAY *event) {
    (void)unused;
    pthread_mutex_lock(&menu_lock);
    if (!event) {
        for (int i = 0; i < 2; i++) menu_close_plane(&menu_planes[i]);
        pthread_mutex_unlock(&menu_lock);
        return;
    }
    if (event->plane > 1) { pthread_mutex_unlock(&menu_lock); return; }
    struct menu_plane *p = &menu_planes[event->plane];
    switch (event->cmd) {
        case BD_ARGB_OVERLAY_INIT: {
            menu_close_plane(p);
            if (!event->w || !event->h || event->w > MENU_WIDTH || event->h > MENU_HEIGHT ||
                event->x + event->w > MENU_WIDTH || event->y + event->h > MENU_HEIGHT) {
                atomic_store(&menu_error, 8); atomic_store(&menu_stop, 1); break;
            }
            size_t bytes = (size_t)event->w * event->h * sizeof(uint32_t);
            p->staging = calloc(1, bytes); p->visible = calloc(1, bytes);
            if (!p->staging || !p->visible) {
                menu_close_plane(p); atomic_store(&menu_error, 9); atomic_store(&menu_stop, 1); break;
            }
            p->x = event->x; p->y = event->y; p->w = event->w; p->h = event->h;
            p->rx1 = p->w; p->ry1 = p->h;
            break;
        }
        case BD_ARGB_OVERLAY_CLOSE: menu_close_plane(p); break;
        case BD_ARGB_OVERLAY_DRAW:
            if (!p->staging || !event->argb || !event->w || !event->h ||
                event->stride < event->w || event->x + event->w > p->w || event->y + event->h > p->h) break;
            for (unsigned y = 0; y < event->h; y++)
                memcpy(p->staging + (size_t)(event->y + y) * p->w + event->x,
                       event->argb + (size_t)y * event->stride, event->w * sizeof(uint32_t));
            dirty(event->x, event->y, event->w, event->h, &p->px0, &p->py0, &p->px1, &p->py1, &p->pending);
            break;
        case BD_ARGB_OVERLAY_FLUSH:
            menu_flush_plane(p, event->pts);
            if (event->plane == 1 && p->ready) atomic_store(&menu_stream_no_menu, 0);
            break;
    }
    pthread_mutex_unlock(&menu_lock);
}

#include "menu_hdmv_overlay.h"

/* Called only on ART threads. Local copies cross the pipe, not Binder pixels. */
JNIEXPORT jintArray JNICALL
Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_nextFrame(JNIEnv *env, jobject self) {
    (void)self;
    pthread_mutex_lock(&menu_lock);
    jintArray result = NULL;
    for (int i = 0; i < 2; i++) {
        struct menu_plane *p = &menu_planes[i];
        menu_present_due(p);
        if (!p->ready) continue;
        unsigned w = p->rx1 - p->rx0, h = p->ry1 - p->ry0;
        result = (*env)->NewIntArray(env, MENU_HEADER + w * h);
        if (!result) break;
        pthread_mutex_lock(&menu_stream_lock);
        int64_t epoch = menu_epoch;
        pthread_mutex_unlock(&menu_stream_lock);
        jint header[MENU_HEADER] = {i, p->x, p->y, p->w, p->h, p->rx0, p->ry0, w, h, p->revision,
            (jint)((uint64_t)epoch >> 32), (jint)epoch};
        (*env)->SetIntArrayRegion(env, result, 0, MENU_HEADER, header);
        for (unsigned y = 0; y < h && !(*env)->ExceptionCheck(env); y++)
            (*env)->SetIntArrayRegion(env, result, MENU_HEADER + y * w, w,
                    (const jint *)(p->visible + (size_t)(y + p->ry0) * p->w + p->rx0));
        if (!(*env)->ExceptionCheck(env)) p->ready = 0;
        break;
    }
    pthread_mutex_unlock(&menu_lock);
    return result;
}

JNIEXPORT jboolean JNICALL
Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_keyUntil(JNIEnv *env, jobject self, jint key, jlong deadline_ns) {
    (void)env; (void)self;
    if (key < 0 || key == 7 || key > 11 || !atomic_load(&menu_running) || !menu_input_live(deadline_ns)) return JNI_FALSE;
    pthread_mutex_lock(&menu_lock);
    int accepted = menu_count < MENU_KEYS && !atomic_load(&menu_stop) && atomic_load(&menu_key_result) != -2;
    if (accepted) {
        atomic_store(&menu_key_result, -2);
        menu_keys[(menu_head + menu_count) % MENU_KEYS] = (struct menu_input){.key = key, .deadline_ns = deadline_ns}; menu_count++;
    }
    pthread_mutex_unlock(&menu_lock);
    return accepted ? JNI_TRUE : JNI_FALSE;
}

/* Track commands share the key ACK slot and absolute input deadline. */
JNIEXPORT jboolean JNICALL
Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_selectTrackUntil(
        JNIEnv *env, jobject self, jint type, jint number, jlong epoch, jint revision, jlong deadline_ns) {
    (void)env; (void)self;
    if (type < 0 || type > 1 || number < 0 || number > (type ? 255 : 32) || epoch < 0 || revision <= 0 ||
        !atomic_load(&menu_running) || !menu_input_live(deadline_ns)) return JNI_FALSE;
    pthread_mutex_lock(&menu_lock);
    int accepted = menu_count < MENU_KEYS && !atomic_load(&menu_stop) && atomic_load(&menu_key_result) != -2;
    if (accepted) {
        atomic_store(&menu_key_result, -2);
        menu_keys[(menu_head + menu_count) % MENU_KEYS] = (struct menu_input){
            .key = 12, .x = type, .y = number, .epoch = epoch, .revision = revision, .deadline_ns = deadline_ns};
        menu_count++;
    }
    pthread_mutex_unlock(&menu_lock);
    return accepted ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_seekUntil(
        JNIEnv *env, jobject self, jlong ticks, jint serial, jlong epoch, jint revision, jlong deadline_ns) {
    (void)env; (void)self;
    if (ticks < 0 || ((uint64_t)ticks >> 33) || serial <= 0 || epoch < 0 || revision <= 0 ||
        !atomic_load(&menu_running) || !menu_input_live(deadline_ns)) return JNI_FALSE;
    pthread_mutex_lock(&menu_lock);
    int accepted = menu_count < MENU_KEYS && !atomic_load(&menu_stop) && atomic_load(&menu_key_result) != -2;
    if (accepted) {
        atomic_store(&menu_key_result, -2);
        menu_keys[(menu_head + menu_count) % MENU_KEYS] = (struct menu_input){
            .key = 13, .x = serial, .time = ticks, .epoch = epoch, .revision = revision, .deadline_ns = deadline_ns};
        menu_count++;
    }
    pthread_mutex_unlock(&menu_lock);
    return accepted ? JNI_TRUE : JNI_FALSE;
}

/* Direct original probes use a bounded local deadline; Binder callers must
 * preserve the client's deadline through keyUntil/pointerUntil. */
JNIEXPORT jboolean JNICALL
Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_key(JNIEnv *env, jobject self, jint key) {
    return Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_keyUntil(
        env, self, key, menu_monotonic_ns() + MENU_INPUT_TIMEOUT_NS);
}

JNIEXPORT jint JNICALL
Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_keyResult(JNIEnv *env, jobject self) {
    (void)env; (void)self;
    return atomic_load(&menu_key_result);
}

JNIEXPORT jboolean JNICALL
Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_pointerUntil(JNIEnv *env, jobject self, jint x, jint y, jlong deadline_ns) {
    (void)env; (void)self;
    if (x < 0 || x >= MENU_WIDTH || y < 0 || y >= MENU_HEIGHT || !atomic_load(&menu_running) || !menu_input_live(deadline_ns)) return JNI_FALSE;
    pthread_mutex_lock(&menu_lock);
    int accepted = menu_count < MENU_KEYS && !atomic_load(&menu_stop) && atomic_load(&menu_pointer_result) != -2;
    if (accepted) {
        atomic_store(&menu_pointer_result, -2);
        menu_keys[(menu_head + menu_count) % MENU_KEYS] = (struct menu_input){.key = 7, .x = x, .y = y, .deadline_ns = deadline_ns};
        menu_count++;
    }
    pthread_mutex_unlock(&menu_lock);
    return accepted ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_pointer(JNIEnv *env, jobject self, jint x, jint y) {
    return Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_pointerUntil(
        env, self, x, y, menu_monotonic_ns() + MENU_INPUT_TIMEOUT_NS);
}

JNIEXPORT jint JNICALL
Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_pointerResult(JNIEnv *env, jobject self) {
    (void)env; (void)self;
    return atomic_load(&menu_pointer_result);
}

/* All libbluray calls stay on the navigation thread, never the Binder/ART thread. */
static void menu_dispatch(BLURAY *disc, struct menu_input input, int trace) {
    if (input.key < 0) return;
    /* Check on the navigation thread immediately before executing. Client-side
     * timeout/late-ACK rejection alone cannot prevent a delayed Confirm action.
     * Once a press has begun, always release it even if that call runs late. */
    if (!menu_input_live(input.deadline_ns) || atomic_load(&menu_stop)) {
        atomic_store(input.key == 7 ? &menu_pointer_result : &menu_key_result, 0);
        return;
    }
    if (input.key == 12) {
        atomic_store(&menu_key_result, menu_track_select(disc, input.x, input.y, input.epoch, input.revision));
        return;
    }
    if (input.key == 13) {
        int accepted = input.epoch == menu_epoch && input.revision == menu_tracks.revision &&
            input.x > menu_seek_serial && bd_seek_time_checked(disc, input.time);
        if (accepted) {
            pthread_mutex_lock(&menu_lock);
            menu_close_plane(&menu_planes[0]);
            pthread_mutex_lock(&menu_stream_lock);
            menu_stream_head = menu_stream_count = 0;
            menu_seek_serial = input.x;
            pthread_mutex_unlock(&menu_stream_lock);
            pthread_mutex_unlock(&menu_lock);
            BD_EVENT seek = {.event = BD_EVENT_SEEK, .param = (uint32_t)(input.time / 2)};
            /* Explicit ordered discontinuity retires decoder/clock generations
             * even when seeking within the same clip. libbluray's own events follow. */
            accepted = menu_stream_put_tracks(&seek, NULL, 0, -1, NULL);
        }
        atomic_store(&menu_key_result, accepted);
        return;
    }
    const int keys[] = {BD_VK_UP, BD_VK_DOWN, BD_VK_LEFT, BD_VK_RIGHT, BD_VK_ENTER, BD_VK_POPUP,
        0, 0, BD_VK_RED, BD_VK_GREEN, BD_VL_YELLOW, BD_VK_BLUE};
    if (input.key == 7) {
        /* bd_mouse_select has no effect for BD-J. Never activate the previously
         * focused button when hit testing failed or the click is outside a button. */
        int selected = bd_mouse_select(disc, -1, input.x, input.y);
        int activated = selected > 0 && bd_user_input(disc, -1, BD_VK_MOUSE_ACTIVATE) >= 0;
        atomic_store(&menu_pointer_result, activated);
    } else if (input.key == 6) {
        int opened = bd_menu_call(disc, -1);
        atomic_store(&menu_key_result, opened > 0);
        if (trace) { printf("BDJ_RANGE_NAV_TOP_MENU %d\n", opened); fflush(stdout); }
    } else if ((input.key >= 0 && input.key < 6) || (input.key >= 8 && input.key <= 11)) {
        int pressed = bd_user_input(disc, -1, keys[input.key] | BD_VK_KEY_PRESSED);
        /* Always release, even after a rejected press, to avoid stuck BD-J keys. */
        int released = bd_user_input(disc, -1, keys[input.key] | BD_VK_KEY_RELEASED);
        atomic_store(&menu_key_result, pressed >= 0 && released >= 0);
    }
}

JNIEXPORT void JNICALL
Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_stopMenu(JNIEnv *env, jobject self) {
    (void)env; (void)self;
    atomic_store(&menu_stop, 1);
    range_interrupt();
}

static int bd_detect_no_menu(BLURAY *disc) {
#ifdef bd_get_disc_info
    if (!probe_bd_get_disc_info) return 0;
#endif
    const BLURAY_DISC_INFO *info = bd_get_disc_info(disc);
    if (!info) return 0;
    if (info->no_menu_support || !info->top_menu_supported) return 1;
    if (info->bdj_detected) return 0;
#ifdef bd_get_titles
    if (!probe_bd_get_titles || !probe_bd_get_title_info || !probe_bd_free_title_info) return 0;
#endif
    uint32_t titles = bd_get_titles(disc, TITLES_ALL, 0);
    if (!titles || titles > 64) return 0;
    for (uint32_t i = 0; i < titles; i++) {
        BLURAY_TITLE_INFO *ti = bd_get_title_info(disc, i, 0);
        if (!ti) return 0;
        int has_ig = 0;
        for (uint32_t c = 0; c < ti->clip_count && !has_ig; c++) {
            if (ti->clips[c].ig_stream_count > 0) has_ig = 1;
        }
        bd_free_title_info(ti);
        if (has_ig) return 0;
    }
    return 1;
}

static int menu_main(int argc, char **argv, struct range_transport *source) {
    if (argc != 5 || setenv("LIBBLURAY_CP", argv[3], 1)) return 2;
    menu_stream_program = 0;
    atomic_store(&menu_stream_no_menu, 0);
    BLURAY *disc = bd_init();
    if (!disc) return 3;
    bd_set_player_setting_str(disc, BLURAY_PLAYER_JAVA_HOME, argv[2]);
    bd_set_player_setting_str(disc, BLURAY_PLAYER_PERSISTENT_ROOT, argv[4]);
    bd_set_player_setting_str(disc, BLURAY_PLAYER_CACHE_ROOT, argv[4]);
    int opened;
#ifdef MENU_DIRECTORY_ENABLED
    if(directory_active) opened=bd_open_files(disc,directory_active,directory_open_dir,directory_open_file);
    else
#endif
    opened=source ? bd_open_stream(disc,source,range_blocks) : bd_open_disc(disc,argv[1],NULL);
#ifdef MENU_DVD_ENABLED
    int try_dvd=source && !source->failed;
#ifdef MENU_DIRECTORY_ENABLED
    if(directory_active)try_dvd=1;
#endif
    const BLURAY_DISC_INFO *detected=(try_dvd && opened)?bd_get_disc_info(disc):NULL;
    if(try_dvd && (!detected || !detected->bluray_detected)) {
        bd_close(disc);
        /* argv[1] is root/disc; derive only from the trusted host path. */
        char root[PATH_MAX];
        size_t n=strlen(argv[2]);
        if(n<4||strcmp(argv[2]+n-4,"/jre")||n-4>=sizeof(root))return 4;
        memcpy(root,argv[2],n-4);root[n-4]=0;
        return dvd_menu_main(root,source,source?NULL:argv[1]);
    }
#endif
    if (!opened) { bd_close(disc); return 4; }
    int no_menu = bd_detect_no_menu(disc);
    atomic_store(&menu_stream_no_menu, no_menu);
    printf("BDJ_DISC_MENU_SUPPORT no_menu=%d\n", no_menu);
    fflush(stdout);
    if (source) {
        const BLURAY_DISC_INFO *info = bd_get_disc_info(disc);
        printf("BDJ_RANGE_NAV_OPEN %u %u\n", info ? info->bdj_detected : 0, info ? info->bdj_handled : 0);
        fflush(stdout);
    }
    bd_register_overlay_proc(disc, NULL, menu_hdmv_overlay);
    bd_register_argb_overlay_proc(disc, NULL, menu_overlay, NULL);
    /* libbluray starts with PG decoding disabled. Decode the disc-selected
     * subtitle into plane 0 through the same timed overlay path as HDMV;
     * BD-J/interactive graphics remain on plane 1. Enable before first play,
     * then let the disc's PG stream/display registers control selection.
     * Media3 text stays disabled to avoid an independent subtitle owner. */
    if (!bd_set_player_setting(disc, BLURAY_PLAYER_SETTING_DECODE_PG, 1) || !bd_play(disc)) {
        bd_close(disc); return 6;
    }
    struct menu_audio audio = {0};
    memset(&menu_tracks, 0, sizeof(menu_tracks));
    atomic_store(&menu_running, 1);
    unsigned events = 0, scr_updates = 0, drained_titles = 0;
    while (!atomic_load(&menu_stop)) {
        struct menu_input input = {.key = -1};
        pthread_mutex_lock(&menu_lock);
        if (menu_count) { input = menu_keys[menu_head]; menu_head = (menu_head + 1) % MENU_KEYS; menu_count--; }
        pthread_mutex_unlock(&menu_lock);
        menu_dispatch(disc, input, source != NULL);
        menu_advance_still(disc);
        pthread_mutex_lock(&menu_stream_lock);
        int64_t scr = menu_clock_pts;
        int update_scr = menu_clock_pending;
        menu_clock_pending = 0;
        int draining = menu_drain_wait && !menu_drain_done;
        if (menu_drain_done && menu_drain_wait) { menu_drain_wait = 0; drained_titles++; }
        pthread_mutex_unlock(&menu_stream_lock);
        if (update_scr) { bd_set_scr(disc, scr); scr_updates++; }
        /* END_OF_TITLE means the producer finished, not the decoder. Preserve
         * the final picture and keep Stop/input/SCR active while it drains. */
        // Poll control events even during drain: Xlets may asynchronously
        // replace a playlist. A zero-length read does not signal playlist EOF.
        BD_EVENT event;
        uint8_t bytes[MENU_STREAM_BYTES];
        // Backpressure must not discard bytes, reorder events, or block Stop/input.
        if (menu_stream_enabled && !menu_stream_has_space()) { menu_stream_wait_for_space(); continue; }
        int count = bd_read_ext(disc, bytes, draining ? 0 : sizeof(bytes), &event);
        // Stop shuts down the Range socket. libbluray can report that cancelled
        // read as READ_ERROR with count == 0, rather than a negative return.
        // Do not publish cancellation as a decoder event or navigation failure.
        if (atomic_load(&menu_stop)) break;
        if (count < 0) {
            atomic_store(&menu_running, 0); menu_audio_clear(&audio); bd_close(disc);
            return atomic_load(&menu_stop) ? atomic_load(&menu_error) : 7;
        }
        if (event.event == BD_EVENT_POPUP && event.param != 0) {
            atomic_store(&menu_stream_no_menu, 0);
        }
        int tracks_changed = 0;
        if (menu_stream_enabled) {
            menu_audio_update(&audio, disc, &event);
            tracks_changed = menu_tracks_update(&audio, &event);
            menu_trace_pg(bytes, count);
        }
        struct menu_timeline timeline = {0};
        if (audio.has_playlist && audio.has_playitem && audio.info && audio.info->clips &&
            audio.playitem < audio.info->clip_count) {
            const BLURAY_CLIP_INFO *clip = &audio.info->clips[audio.playitem];
            timeline = (struct menu_timeline){.duration = audio.info->duration,
                .start = clip->start_time, .in = clip->in_time, .out = clip->out_time,
                .seekable = bd_menu_seekable(disc)};
        }
        if (menu_stream_enabled && (tracks_changed < 0 || !menu_stream_put_state(&event, bytes, count,
                menu_audio_pid(&audio), tracks_changed ? &menu_tracks : NULL, &timeline))) {
            atomic_store(&menu_running, 0); menu_audio_clear(&audio); bd_close(disc); return 10;
        }
        if (event.event == BD_EVENT_ERROR || event.event == BD_EVENT_ENCRYPTED ||
            event.event == BD_EVENT_READ_ERROR) {
            atomic_store(&menu_running, 0); menu_audio_clear(&audio); bd_close(disc); return 11;
        }
        if (source && event.event && events++ < 256) {
            printf("BDJ_RANGE_NAV_EVENT %u %u\n", event.event, event.param);
            fflush(stdout);
        }
        // Only idle polls need pacing. Sleeping after every 6 KiB read caps
        // delivery below ordinary Blu-ray bitrates; the stream queue bounds it.
        if (!count) usleep(event.event == BD_EVENT_IDLE ? 40000 : 10000);
    }
    printf("BDJ_CLOCK_SUMMARY %u %u\n", scr_updates, drained_titles); fflush(stdout);
    atomic_store(&menu_running, 0);
    menu_audio_clear(&audio);
    bd_close(disc);
    return atomic_load(&menu_error);
}
