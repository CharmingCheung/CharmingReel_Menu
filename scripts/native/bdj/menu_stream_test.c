/* Regression for actual bounded handoff; no disc, decoder or playback clock. */
#include "android_host_probe.c"
#include <assert.h>

static int simulated_stop, simulated_count, close_count;
static int seek_calls, seek_result = 1;
static int still_calls;
static int test_skip_still(BLURAY *bd) { (void)bd; still_calls++; return 1; }
static void still_regression(void) {
    probe_bd_read_skip_still = test_skip_still;
    atomic_store(&menu_stop, 0);
    menu_clock_enabled = 1; menu_epoch = 50;
    menu_stream_head = menu_stream_count = 0;
    BD_EVENT event = {BD_EVENT_PLAYITEM, 0};
    assert(menu_stream_put(&event, NULL, 0) && menu_epoch == 51);
    int64_t deadline = menu_monotonic_ns() + MENU_INPUT_TIMEOUT_NS;
    assert(!Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_stillElapsed(NULL, NULL, 51, deadline));
    event = (BD_EVENT){BD_EVENT_STILL_TIME, 0};
    assert(menu_stream_put(&event, NULL, 0));
    assert(!Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_stillElapsed(NULL, NULL, 51, deadline));
    event = (BD_EVENT){BD_EVENT_PLAYITEM, 1};
    assert(menu_stream_put(&event, NULL, 0) && menu_epoch == 52);
    event = (BD_EVENT){BD_EVENT_STILL_TIME, 2};
    assert(menu_stream_put(&event, NULL, 0));
    assert(!Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_stillElapsed(NULL, NULL, 51, deadline));
    assert(!Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_stillElapsed(NULL, NULL, 52, menu_monotonic_ns() - 1));
    assert(Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_stillElapsed(NULL, NULL, 52, deadline));
    assert(!Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_stillElapsed(NULL, NULL, 52, deadline));
    menu_advance_still(NULL); menu_advance_still(NULL);
    assert(still_calls == 1);
    // A pending notification expires or retires without any library call.
    menu_still_seconds = 2;
    assert(Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_stillElapsed(NULL, NULL, 52, deadline));
    menu_still_deadline_ns = menu_monotonic_ns() - 1;
    menu_advance_still(NULL); assert(still_calls == 1);
    assert(Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_stillElapsed(NULL, NULL, 52, deadline));
    event = (BD_EVENT){BD_EVENT_SEEK, 0};
    assert(menu_stream_put(&event, NULL, 0));
    menu_advance_still(NULL); assert(still_calls == 1);
    event = (BD_EVENT){BD_EVENT_STILL_TIME, 2};
    assert(menu_stream_put(&event, NULL, 0));
    assert(Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_stillElapsed(NULL, NULL, 53, deadline));
    event = (BD_EVENT){BD_EVENT_END_OF_TITLE, 0};
    assert(menu_stream_put(&event, NULL, 0));
    menu_advance_still(NULL); assert(still_calls == 1);
    menu_still_seconds = 2;
    assert(Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_stillElapsed(NULL, NULL, 53, deadline));
    atomic_store(&menu_stop, 1);
    menu_advance_still(NULL); assert(still_calls == 1);
    menu_stream_head = menu_stream_count = 0;
}
static int test_seek(BLURAY *bd, uint64_t ticks) { (void)bd; assert(ticks == 5400000); seek_calls++; return seek_result; }
static void seek_regression(void) {
    probe_bd_seek_time_checked = test_seek;
    atomic_store(&menu_stop, 0); atomic_store(&menu_running, 1);
    menu_epoch = 20; menu_tracks.revision = 5; menu_seek_serial = 0;
    menu_stream_count = 2; menu_stream_head = 0;
    struct menu_input input = {.key = 13, .time = 5400000, .x = 1, .epoch = 20, .revision = 5,
        .deadline_ns = menu_monotonic_ns() - 1};
    menu_dispatch(NULL, input, 0);
    assert(!seek_calls && menu_stream_count == 2);
    input.deadline_ns = menu_monotonic_ns() + MENU_INPUT_TIMEOUT_NS;
    input.epoch = 19; menu_dispatch(NULL, input, 0); assert(!seek_calls);
    input.epoch = 20; input.revision = 4; menu_dispatch(NULL, input, 0); assert(!seek_calls);
    input.revision = 5; seek_result = 0; menu_dispatch(NULL, input, 0);
    assert(seek_calls == 1 && menu_stream_count == 2 && !menu_seek_serial);
    seek_result = 1; menu_dispatch(NULL, input, 0);
    assert(seek_calls == 2 && menu_epoch == 21 && menu_seek_serial == 1 && menu_stream_count == 1);
    assert(menu_stream_packets[0].event == BD_EVENT_SEEK && menu_stream_packets[0].epoch == 21);
    assert(menu_stream_packets[0].seek_serial == 1 && menu_clock_pts == -1);
    assert(!menu_clock_offer(20, 90000, 0));
    uint8_t encoded[8]; menu_stream_u64(encoded, UINT64_C(0x0102030405060708));
    assert(!memcmp(encoded, (uint8_t[]){1,2,3,4,5,6,7,8}, 8));
    menu_stream_head = menu_stream_count = 0;
}
static int pg_result = 1, pg_calls, play_calls;
static uint32_t simulated_event;
static BLURAY *test_init(void) { return (BLURAY *)(uintptr_t)1; }
static int test_setting(BLURAY *bd, uint32_t setting, const char *value) {
    (void)bd; (void)setting; (void)value; return 1;
}
static int test_open(BLURAY *bd, const char *path, const char *key) {
    (void)bd; (void)path; (void)key; return 1;
}
static void test_overlay(BLURAY *bd, void *handle, bd_argb_overlay_proc_f callback, struct bd_argb_buffer_s *buffer) {
    (void)bd; (void)handle; (void)callback; (void)buffer;
}
static void test_hdmv_overlay(BLURAY *bd, void *handle, bd_overlay_proc_f callback) {
    (void)bd; (void)handle;
    assert(callback == menu_hdmv_overlay);
}
static int test_pg_setting(BLURAY *bd, uint32_t setting, uint32_t value) {
    (void)bd;
    assert(setting == BLURAY_PLAYER_SETTING_DECODE_PG && value == 1 && !play_calls);
    pg_calls++;
    return pg_result;
}
static int test_play(BLURAY *bd) { (void)bd; assert(pg_calls == 1); play_calls++; return 1; }
static void test_close(BLURAY *bd) { (void)bd; close_count++; }
static int test_read(BLURAY *bd, unsigned char *buffer, int size, BD_EVENT *event) {
    (void)bd; (void)buffer; (void)size;
    *event = (BD_EVENT){simulated_event, 0};
    atomic_store(&menu_stop, simulated_stop);
    return simulated_count;
}

static int metadata_reads, metadata_frees;
static BLURAY_STREAM_INFO audio_streams_a[] = {
    {.pid = 0x1103, .coding_type = 0x81, .subpath_id = 0xff}, {.pid = 0x1100, .coding_type = 0x82, .subpath_id = 0xff}};
static BLURAY_STREAM_INFO audio_streams_b[] = {{.pid = 0x1107, .coding_type = 0x81, .subpath_id = 0xff}};
static BLURAY_CLIP_INFO audio_clips[] = {
    {.audio_stream_count = 2, .audio_streams = audio_streams_a},
    {.audio_stream_count = 1, .audio_streams = audio_streams_b}};
static BLURAY_TITLE_INFO audio_info = {.clip_count = 2, .clips = audio_clips};
static BLURAY_TITLE_INFO *test_info(BLURAY *disc, uint32_t playlist, unsigned angle) {
    (void)disc;
    assert(playlist == 42 && angle <= 1);
    metadata_reads++;
    return &audio_info;
}
static void test_free_info(BLURAY_TITLE_INFO *info) {
    assert(info == &audio_info);
    metadata_frees++;
}

static void audio_mapping_regression(void) {
    probe_bd_get_playlist_info = test_info;
    probe_bd_free_title_info = test_free_info;
    struct menu_audio audio = {0};
    assert(menu_audio_pid(&audio) == -1);
    BD_EVENT event = {BD_EVENT_PLAYLIST, 42};
    menu_audio_update(&audio, NULL, &event);
    assert(menu_audio_pid(&audio) == -1 && metadata_reads == 1);
    event = (BD_EVENT){BD_EVENT_AUDIO_STREAM, 2};
    menu_audio_update(&audio, NULL, &event);
    assert(menu_audio_pid(&audio) == -1); // No clip identity yet.
    event = (BD_EVENT){BD_EVENT_PLAYITEM, 0};
    menu_audio_update(&audio, NULL, &event);
    assert(menu_audio_pid(&audio) == 0x1100); // STN entry 2, not PID order.
    event = (BD_EVENT){BD_EVENT_AUDIO_STREAM, 1};
    menu_audio_update(&audio, NULL, &event);
    assert(menu_audio_pid(&audio) == 0x1103 && metadata_reads == 1);
    event = (BD_EVENT){BD_EVENT_PLAYITEM, 1};
    menu_audio_update(&audio, NULL, &event);
    assert(menu_audio_pid(&audio) == 0x1107 && metadata_reads == 1);
    audio.stream = 2; assert(menu_audio_pid(&audio) == -1);
    audio.stream = 0xff; assert(menu_audio_pid(&audio) == 0);
    audio.stream = 1; audio.playitem = 2; assert(menu_audio_pid(&audio) == -1);
    audio.playitem = 0;
    audio_streams_a[0].subpath_id = 0; assert(menu_audio_pid(&audio) == -1);
    audio_streams_a[0].subpath_id = 0xff;
    audio_streams_a[0].pid = 0x1fff; assert(menu_audio_pid(&audio) == -1);
    audio_streams_a[0].pid = 0x1103;
    event = (BD_EVENT){BD_EVENT_ANGLE, 2};
    menu_audio_update(&audio, NULL, &event);
    assert(menu_audio_pid(&audio) == 0x1103 && metadata_reads == 2 && metadata_frees == 1);
    event = (BD_EVENT){BD_EVENT_TITLE, 0};
    menu_audio_update(&audio, NULL, &event);
    assert(menu_audio_pid(&audio) == -1 && metadata_frees == 2 && !audio.info);
    menu_audio_clear(&audio);
    assert(metadata_frees == 2);

    menu_stream_head = menu_stream_count = 0;
    event = (BD_EVENT){BD_EVENT_AUDIO_STREAM, 1};
    assert(!menu_stream_put_audio(&event, NULL, 0, -2));
    assert(!menu_stream_put_audio(&event, NULL, 0, 0x1fff));
    assert(menu_stream_put_audio(&event, NULL, 0, 0x1103));
    assert(menu_stream_packets[0].audio_pid == 0x1103);
    menu_stream_head = menu_stream_count = 0;
}

static int selected_type, selected_number, selected_enable, selection_result = 1, selection_calls;
static int test_select(BLURAY *disc, uint32_t type, uint32_t number, uint32_t enable) {
    (void)disc; selected_type = type; selected_number = number; selected_enable = enable;
    selection_calls++; return selection_result;
}
static void track_selection_regression(void) {
    probe_bd_select_stream_checked = test_select;
    memset(&menu_tracks, 0, sizeof(menu_tracks));
    BLURAY_STREAM_INFO pg[] = {
        {.pid = 0x1200, .coding_type = 0x90, .lang = {'z', 'h', 'o', 0}, .subpath_id = 0xff},
        {.pid = 0x1201, .coding_type = 0x92, .subpath_id = 0xff}};
    audio_clips[0].pg_stream_count = 2;
    audio_clips[0].pg_streams = pg;
    struct menu_audio audio = {.info = &audio_info, .has_playlist = 1, .has_playitem = 1,
        .stream = 2, .pg_stream = 1, .pg_enabled = 1};
    BD_EVENT event = {BD_EVENT_PLAYITEM, 0};
    assert(menu_tracks_update(&audio, &event) == 1 && menu_tracks.revision == 1);
    assert(menu_tracks.count == 4 && menu_tracks.audio == 2 && menu_tracks.pg == 0x80000001u);
    assert(menu_tracks.entries[0].number == 1 && menu_tracks.entries[0].pid == 0x1103);
    assert(menu_tracks.entries[2].type == 1 && menu_tracks.entries[2].language == 0x7a686f);
    assert(menu_tracks.entries[2].supported && !menu_tracks.entries[3].supported);
    audio.pg_enabled = 0;
    event = (BD_EVENT){BD_EVENT_PG_TEXTST, 0};
    assert(menu_tracks_update(&audio, &event) == 1 && menu_tracks.revision == 1 && menu_tracks.pg == 1);
    audio.pg_enabled = 1;
    event = (BD_EVENT){BD_EVENT_PG_TEXTST_STREAM, 1};
    assert(menu_tracks_update(&audio, &event) == 1 && menu_tracks.revision == 1 && menu_tracks.pg == 0x80000001u);
    event = (BD_EVENT){BD_EVENT_PLAYITEM, 0};
    menu_epoch = 12;
    assert(!menu_track_select(NULL, 0, 1, 11, 1));
    assert(!menu_track_select(NULL, 0, 1, 12, 2));
    assert(!menu_track_select(NULL, 0, 3, 12, 1) && !selection_calls);
    assert(!menu_track_select(NULL, 1, 2, 12, 1)); // TextST is not presented as PG support.
    assert(menu_track_select(NULL, 1, 1, 12, 1) && selected_type == 1 && selected_enable == 1);
    assert(menu_track_select(NULL, 0, 2, 12, 1));
    assert(selected_type == 0 && selected_number == 2 && selected_enable == 1);
    assert(menu_track_select(NULL, 0, 0, 12, 1) && selected_number == 0xff);
    assert(menu_track_select(NULL, 1, 0, 12, 1) && selected_number == 1 && !selected_enable);
    selection_result = 0;
    assert(!menu_track_select(NULL, 0, 1, 12, 1)); // UO/readback rejection is not success.
    selection_result = 1;
    menu_tracks.entries[0].supported = 0;
    assert(!menu_track_select(NULL, 0, 1, 12, 1));
    int calls = selection_calls;
    struct menu_input input = {.key = 12, .x = 0, .y = 2, .epoch = 12, .revision = 1,
        .deadline_ns = menu_monotonic_ns() - 1};
    atomic_store(&menu_stop, 0);
    menu_dispatch(NULL, input, 0);
    assert(selection_calls == calls && atomic_load(&menu_key_result) == 0);
    input.deadline_ns = menu_monotonic_ns() + MENU_INPUT_TIMEOUT_NS;
    menu_dispatch(NULL, input, 0);
    assert(selection_calls == calls + 1 && atomic_load(&menu_key_result) == 1);
    audio.playitem = 1;
    assert(menu_tracks_update(&audio, &event) == 1 && menu_tracks.revision == 2 && menu_tracks.count == 1);
    assert(!menu_track_select(NULL, 0, 1, 12, 1)); // Same epoch but replaced angle/table.
    menu_stream_head = menu_stream_count = 0;
    assert(menu_stream_put_tracks(&event, NULL, 0, -1, &menu_tracks));
    assert(menu_stream_packets[0].tracks.revision == 2 && menu_stream_packets[0].tracks.entries[0].pid == 0x1107);
    menu_tracks.count = MENU_TRACKS + 1;
    assert(!menu_stream_put_tracks(&event, NULL, 0, -1, &menu_tracks));
    menu_stream_head = menu_stream_count = 0;
    audio_clips[0].pg_stream_count = 0;
    audio_clips[0].pg_streams = NULL;
}

static void cancelled_read_regression(void) {
    probe_bd_init = test_init;
    probe_bd_set_player_setting_str = test_setting;
    probe_bd_set_player_setting = test_pg_setting;
    probe_bd_open_disc = test_open;
    probe_bd_register_argb_overlay_proc = test_overlay;
    probe_bd_register_overlay_proc = test_hdmv_overlay;
    probe_bd_play = test_play;
    probe_bd_close = test_close;
    probe_bd_read_ext = test_read;
    char *args[] = {"probe", "synthetic", "jre", "jars", "storage"};
    /* A rejected decoder setting closes the disc without starting playback. */
    pg_result = 0; pg_calls = play_calls = close_count = 0;
    assert(menu_main(5, args, NULL) == 6);
    assert(pg_calls == 1 && !play_calls && close_count == 1);
    pg_result = 1;
    const uint32_t events[] = {BD_EVENT_READ_ERROR, BD_EVENT_ERROR, BD_EVENT_ENCRYPTED, BD_EVENT_NONE};
    for (int stop = 0; stop <= 1; stop++) for (unsigned i = 0; i < sizeof(events) / sizeof(events[0]); i++) {
        if (!stop && events[i] == BD_EVENT_NONE) continue;
        for (int count = -1; count <= 1; count++) {
            simulated_stop = stop; simulated_event = events[i]; simulated_count = count;
            atomic_store(&menu_stop, 0); atomic_store(&menu_error, 0);
            menu_count = menu_head = menu_stream_count = 0;
            menu_stream_enabled = 0;
            close_count = 0;
            pg_calls = play_calls = 0;
            assert(menu_main(5, args, NULL) == (stop ? 0 : count < 0 ? 7 : 11));
            assert(pg_calls == 1 && play_calls == 1);
            assert(close_count == 1 && !atomic_load(&menu_running) && !menu_stream_count);
        }
    }
}

int main(void) {
    audio_mapping_regression();
    track_selection_regression();
    uint8_t bytes[MENU_STREAM_BYTES];
    memset(bytes, 0x5a, sizeof(bytes));
    BD_EVENT event = {BD_EVENT_IDLE, 0};
    assert(menu_stream_put(&event, NULL, 0) && !menu_stream_count);
    event.event = BD_EVENT_NONE;
    assert(menu_stream_put(&event, NULL, 0) && !menu_stream_count);
    assert(!menu_stream_put(&event, bytes, MENU_STREAM_BYTES + 1));
    assert(!menu_stream_put(&event, NULL, 192));
    assert(!menu_stream_put(&event, bytes, -1));
    for (int cycle = 0; cycle < 3; cycle++) {
        for (int i = 0; i < MENU_STREAM_PACKETS; i++) {
            event = (BD_EVENT){i ? BD_EVENT_NONE : BD_EVENT_PLAYLIST, (uint32_t)(i + cycle * 16)};
            bytes[0] = (uint8_t)i;
            assert(menu_stream_put(&event, bytes, sizeof(bytes)));
        }
        assert(!menu_stream_has_space());
        event = (BD_EVENT){BD_EVENT_SEEK, 1234};
        assert(!menu_stream_put(&event, NULL, 0));
        // Full queue still accepts Stop and prevents subsequent input.
        atomic_store(&menu_running, 1);
        atomic_store(&menu_key_result, -1);
        assert(Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_key(NULL, NULL, 3));
        for (int i = 0; i < MENU_STREAM_PACKETS; i++) {
            struct menu_stream_packet *p = &menu_stream_packets[menu_stream_head];
            assert(p->event == (uint32_t)(i ? BD_EVENT_NONE : BD_EVENT_PLAYLIST));
            assert(p->param == (uint32_t)(i + cycle * 16));
            assert(p->length == MENU_STREAM_BYTES && p->bytes[0] == (uint8_t)i);
            assert(p->bytes[MENU_STREAM_BYTES - 1] == 0x5a);
            menu_stream_head = (menu_stream_head + 1) % MENU_STREAM_PACKETS;
            menu_stream_count--;
        }
        assert(menu_stream_has_space());
    }
    event = (BD_EVENT){BD_EVENT_PLAYLIST_STOP, 0};
    assert(menu_stream_put(&event, NULL, 0));
    assert(menu_stream_packets[menu_stream_head].event == BD_EVENT_PLAYLIST_STOP);
    assert(menu_stream_packets[menu_stream_head].length == 0);
    uint8_t encoded[4];
    menu_stream_u32(encoded, 0x1234abcd);
    assert(!memcmp(encoded, (uint8_t[]){0x12, 0x34, 0xab, 0xcd}, 4));
    Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_stopMenu(NULL, NULL);
    assert(atomic_load(&menu_stop));
    assert(!Java_app_charmingreel_android_feature_playback_disc_DiscMenuNative_key(NULL, NULL, 3));
    cancelled_read_regression();
    menu_clock_enabled = 1;
    menu_stream_head = menu_stream_count = 0;
    menu_epoch = 40;
    event = (BD_EVENT){BD_EVENT_PLAYLIST, 1};
    assert(menu_stream_put(&event, NULL, 0) && menu_epoch == 41);
    assert(!menu_clock_offer(40, 90000, 0));
    assert(menu_clock_offer(41, 90000, 0));
    assert(menu_clock_pts == 90000 && menu_clock_pending);
    assert(!menu_clock_offer(41, 89999, 0));
    event = (BD_EVENT){BD_EVENT_END_OF_TITLE, 0};
    assert(menu_stream_put(&event, NULL, 0) && menu_drain_wait && !menu_drain_done);
    assert(!menu_clock_offer(40, -1, 1) && !menu_drain_done);
    assert(menu_clock_offer(41, -1, 1) && menu_drain_done);
    menu_drain_wait = 0;
    assert(menu_stream_put(&event, NULL, 0) && !menu_drain_wait); // Duplicate EOF must not re-arm.
    event = (BD_EVENT){BD_EVENT_SEEK, 0};
    assert(menu_stream_put(&event, NULL, 0) && menu_epoch == 42);
    assert(!menu_drain_wait && !menu_drain_done && !menu_clock_pending && menu_clock_pts == -1);
    assert(menu_clock_offer(42, 45000, 0)); // New timeline may start earlier.
    assert(!menu_clock_offer(41, 180000, 0) && menu_clock_pts == 45000);
    assert(!menu_clock_offer(42, -2, 0));
    seek_regression();
    still_regression();
    puts("PASS: bounded M2TS/event handoff, seek/UO ACK boundary, retired clocks, order, endian, stop/input");
    return 0;
}
