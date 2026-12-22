/* Original bounded navigation-to-decoder handoff. M2TS bytes are unchanged.
 * V4: 80-byte big-endian header: magic|event, parameter, M2TS length,
 * primary audio PID; epoch and playlist duration/start/in/out (five u64),
 * seek permission/serial, table revision/count, selected audio/PG registers.
 * Count -1 retains the previous table; otherwise 0..287 six-int STN records
 * precede M2TS. The marker rejects old bridges before payload reads.
 * Events and data from the same bd_read_ext call stay in the same packet.
 * A full queue prevents further disc reads; control input can still be polled.
 * This is transport only: no synthetic clock or playback-success inference. */
#define MENU_STREAM_BYTES 6144
#define MENU_STREAM_PACKETS 64
#define MENU_STREAM_HEADER 80
#define MENU_STREAM_MAGIC 0x43540000u
#define MENU_STREAM_NO_MENU 0x4000u
#include <stdatomic.h>
#include <time.h>

#define MENU_TRACKS 287
struct menu_track { int type, number, pid, coding, language, supported; };
struct menu_track_snapshot {
    int revision, count;
    uint32_t audio, pg;
    struct menu_track entries[MENU_TRACKS];
};
struct menu_timeline { uint64_t duration, start, in, out; int seekable; };
struct menu_stream_packet {
    uint32_t event, param;
    int length;
    int audio_pid;
    struct menu_track_snapshot tracks;
    struct menu_timeline timeline;
    int64_t epoch;
    int seek_serial;
    uint8_t bytes[MENU_STREAM_BYTES];
};
static struct menu_stream_packet menu_stream_packets[MENU_STREAM_PACKETS];
static int menu_stream_head, menu_stream_count, menu_stream_enabled, menu_stream_program;
static _Atomic int menu_stream_no_menu;
static pthread_mutex_t menu_stream_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t menu_stream_space = PTHREAD_COND_INITIALIZER;

/* Only the navigation thread calls libbluray. ART supplies a bounded mailbox;
 * ordered transition counters reject callbacks from a retired decoder. */
static int menu_clock_enabled, menu_drain_wait, menu_drain_done, menu_clock_pending, menu_end_seen;
static int64_t menu_epoch, menu_clock_pts = -1;
static int menu_seek_serial;
static int menu_still_seconds = -1;
static int64_t menu_still_elapsed_epoch = -1, menu_still_deadline_ns;

static int menu_transition(uint32_t event) {
    return event == 5 || event == 6 || event == 7 || event == 22 || event == 23 || event == 24;
}

static int menu_clock_offer(int64_t epoch, int64_t pts, int drained) {
    pthread_mutex_lock(&menu_stream_lock);
    int accepted = menu_clock_enabled && epoch == menu_epoch && pts >= -1 &&
                   (pts < 0 || pts >= menu_clock_pts);
    if (accepted) {
        if (pts >= 0) { menu_clock_pts = pts; menu_clock_pending = 1; }
        if (drained && menu_drain_wait) menu_drain_done = 1;
    }
    pthread_mutex_unlock(&menu_stream_lock);
    return accepted;
}

JNIEXPORT jboolean JNICALL
Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_clock(JNIEnv *env, jobject self,
        jlong epoch, jlong pts, jboolean drained) {
    (void)env; (void)self;
    return menu_clock_offer(epoch, pts, drained == JNI_TRUE) ? JNI_TRUE : JNI_FALSE;
}

static int menu_stream_has_space(void) {
    pthread_mutex_lock(&menu_stream_lock);
    int space = menu_stream_count < MENU_STREAM_PACKETS;
    pthread_mutex_unlock(&menu_stream_lock);
    return space;
}

/* Wake as soon as the consumer frees a slot, while retaining a bounded
 * control/Stop poll interval if the decoder is paused or has disappeared. */
static void menu_stream_wait_for_space(void) {
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_nsec += 10000000;
    if (deadline.tv_nsec >= 1000000000) { deadline.tv_sec++; deadline.tv_nsec -= 1000000000; }
    pthread_mutex_lock(&menu_stream_lock);
    if (menu_stream_count == MENU_STREAM_PACKETS)
        pthread_cond_timedwait(&menu_stream_space, &menu_stream_lock, &deadline);
    pthread_mutex_unlock(&menu_stream_lock);
}

static int menu_stream_put_state(const BD_EVENT *event, const uint8_t *bytes, int length, int audio_pid,
                                const struct menu_track_snapshot *tracks, const struct menu_timeline *timeline) {
    if (length < 0 || length > MENU_STREAM_BYTES || (length && !bytes)) return 0;
    if (audio_pid < -1 || audio_pid >= 0x1fff) return 0;
    if (tracks && (tracks->count < 0 || tracks->count > MENU_TRACKS || tracks->revision <= 0)) return 0;
    /* IDLE is a poll hint, not EOF or an ordered decoder transition. */
    if (!length && (event->event == BD_EVENT_NONE || event->event == BD_EVENT_IDLE)) return 1;
    pthread_mutex_lock(&menu_stream_lock);
    int accepted = menu_stream_count < MENU_STREAM_PACKETS;
    if (accepted) {
        struct menu_stream_packet *p = &menu_stream_packets[
                (menu_stream_head + menu_stream_count) % MENU_STREAM_PACKETS];
        if (menu_transition(event->event)) {
            menu_epoch++; menu_clock_pts = -1; menu_clock_pending = 0;
            menu_drain_wait = menu_drain_done = menu_end_seen = 0;
            menu_still_seconds = -1; menu_still_elapsed_epoch = -1;
        }
        if (event->event == BD_EVENT_STILL_TIME && menu_still_seconds < 0 && event->param <= 300)
            menu_still_seconds = (int)event->param;
        if (event->event == BD_EVENT_END_OF_TITLE) {
            menu_still_seconds = -1; menu_still_elapsed_epoch = -1;
        }
        if (event->event == BD_EVENT_END_OF_TITLE && menu_clock_enabled && !menu_end_seen) {
            menu_end_seen = 1; menu_drain_wait = 1; menu_drain_done = 0;
        }
        p->event = event->event; p->param = event->param; p->length = length;
        p->audio_pid = audio_pid;
        p->epoch = menu_epoch; p->seek_serial = menu_seek_serial;
        p->timeline = timeline ? *timeline : (struct menu_timeline){0};
        p->tracks.count = -1;
        p->tracks.revision = p->tracks.audio = p->tracks.pg = 0;
        if (tracks) p->tracks = *tracks;
        if (length) memcpy(p->bytes, bytes, length);
        menu_stream_count++;
    }
    pthread_mutex_unlock(&menu_stream_lock);
    return accepted;
}

static inline int menu_stream_put_tracks(const BD_EVENT *event, const uint8_t *bytes, int length, int audio_pid,
                                         const struct menu_track_snapshot *tracks) {
    return menu_stream_put_state(event, bytes, length, audio_pid, tracks, NULL);
}

static inline int menu_stream_put_audio(const BD_EVENT *event, const uint8_t *bytes, int length, int audio_pid) {
    return menu_stream_put_tracks(event, bytes, length, audio_pid, NULL);
}

static inline int menu_stream_put(const BD_EVENT *event, const uint8_t *bytes, int length) {
    return menu_stream_put_audio(event, bytes, length, -1);
}

static void menu_stream_u32(uint8_t *out, uint32_t value) {
    out[0] = value >> 24; out[1] = value >> 16; out[2] = value >> 8; out[3] = value;
}
static void menu_stream_u64(uint8_t *out, uint64_t value) {
    menu_stream_u32(out, value >> 32); menu_stream_u32(out + 4, (uint32_t)value);
}

JNIEXPORT jbyteArray JNICALL
Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_nextStreamPacket(JNIEnv *env, jobject self) {
    (void)self;
    pthread_mutex_lock(&menu_stream_lock);
    jbyteArray result = NULL;
    if (menu_stream_count) {
        struct menu_stream_packet *p = &menu_stream_packets[menu_stream_head];
        uint8_t header[MENU_STREAM_HEADER];
        menu_stream_u32(header, MENU_STREAM_MAGIC | (menu_stream_program ? 0x8000u : 0) |
            (atomic_load(&menu_stream_no_menu) ? MENU_STREAM_NO_MENU : 0) | p->event);
        menu_stream_u32(header + 4, p->param);
        menu_stream_u32(header + 8, (uint32_t)p->length);
        menu_stream_u32(header + 12, (uint32_t)p->audio_pid);
        menu_stream_u64(header + 16, p->epoch);
        menu_stream_u64(header + 24, p->timeline.duration);
        menu_stream_u64(header + 32, p->timeline.start);
        menu_stream_u64(header + 40, p->timeline.in);
        menu_stream_u64(header + 48, p->timeline.out);
        menu_stream_u32(header + 56, p->timeline.seekable);
        menu_stream_u32(header + 60, p->seek_serial);
        menu_stream_u32(header + 64, p->tracks.revision);
        menu_stream_u32(header + 68, (uint32_t)p->tracks.count);
        menu_stream_u32(header + 72, p->tracks.audio);
        menu_stream_u32(header + 76, p->tracks.pg);
        int metadata_size = p->tracks.count > 0 ? p->tracks.count * 24 : 0;
        result = (*env)->NewByteArray(env, MENU_STREAM_HEADER + metadata_size + p->length);
        if (result) {
            (*env)->SetByteArrayRegion(env, result, 0, MENU_STREAM_HEADER, (const jbyte *)header);
            for (int i = 0; i < p->tracks.count && !(*env)->ExceptionCheck(env); i++) {
                struct menu_track *t = &p->tracks.entries[i];
                uint8_t entry[24];
                menu_stream_u32(entry, t->type); menu_stream_u32(entry + 4, t->number);
                menu_stream_u32(entry + 8, t->pid); menu_stream_u32(entry + 12, t->coding);
                menu_stream_u32(entry + 16, t->language); menu_stream_u32(entry + 20, t->supported);
                (*env)->SetByteArrayRegion(env, result, MENU_STREAM_HEADER + i * 24, 24, (const jbyte *)entry);
            }
            if (p->length && !(*env)->ExceptionCheck(env))
                (*env)->SetByteArrayRegion(env, result, MENU_STREAM_HEADER + metadata_size, p->length, (const jbyte *)p->bytes);
            if (!(*env)->ExceptionCheck(env)) {
                menu_stream_head = (menu_stream_head + 1) % MENU_STREAM_PACKETS;
                menu_stream_count--;
                pthread_cond_signal(&menu_stream_space);
            }
        }
    }
    pthread_mutex_unlock(&menu_stream_lock);
    return result;
}
