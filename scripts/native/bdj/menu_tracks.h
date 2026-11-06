/* Navigation-owned STN snapshot. No PID, ordinal or selection is inferred from
 * PMT order. A revision binds GUI actions to this exact clip/angle/table. */
static struct menu_track_snapshot menu_tracks;

/* Numeric, bounded diagnostics only; never alter or consume subtitle payload. */
static void menu_trace_pg(const uint8_t *bytes, int count) {
    static uint64_t packets;
    static int64_t next_log;
    static unsigned logs;
    unsigned pid = 0;
    int number = menu_tracks.pg & 0xfff;
    for (int i = 0; i < menu_tracks.count; i++) {
        const struct menu_track *track = &menu_tracks.entries[i];
        if (track->type == 1 && track->number == number) { pid = track->pid; break; }
    }
    if (pid) for (int offset = 0; offset + 192 <= count; offset += 192) {
        const uint8_t *ts = bytes + offset + 4;
        if (ts[0] == 0x47 && (((unsigned)(ts[1] & 0x1f) << 8) | ts[2]) == pid) packets++;
    }
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) return;
    int64_t ns = (int64_t)now.tv_sec * INT64_C(1000000000) + now.tv_nsec;
    if (logs < 128 && ns >= next_log) {
        printf("BDJ_PG_STREAM %u %u %llu\n", menu_tracks.pg, pid, (unsigned long long)packets);
        fflush(stdout);
        next_log = ns + INT64_C(5000000000); logs++;
    }
}

static void menu_tracks_add(int type, const BLURAY_STREAM_INFO *streams, unsigned count) {
    if (!streams) return;
    unsigned limit = type ? 255 : 32;
    if (count > limit) count = limit;
    for (unsigned i = 0; i < count; i++) {
        const BLURAY_STREAM_INFO *s = &streams[i];
        struct menu_track *t = &menu_tracks.entries[menu_tracks.count++];
        *t = (struct menu_track){.type = type, .number = i + 1, .pid = s->pid, .coding = s->coding_type};
        for (unsigned c = 0; c < 3; c++) {
            unsigned ch = s->lang[c];
            if (ch < 'a' || ch > 'z') { t->language = 0; break; }
            t->language = (t->language << 8) | ch;
        }
        t->supported = s->pid > 0 && s->pid < 0x1fff &&
            (type ? s->coding_type == 0x90 : s->subpath_id == 0xff &&
                (s->coding_type == 0x03 || s->coding_type == 0x04 ||
                 (s->coding_type >= 0x80 && s->coding_type <= 0x86)));
    }
}

static int menu_tracks_update(const struct menu_audio *audio, const BD_EVENT *event) {
    switch (event->event) {
        case BD_EVENT_TITLE: case BD_EVENT_PLAYLIST: case BD_EVENT_PLAYITEM:
        case BD_EVENT_ANGLE: case BD_EVENT_AUDIO_STREAM: case BD_EVENT_PG_TEXTST_STREAM:
        case BD_EVENT_PG_TEXTST: case BD_EVENT_PLAYLIST_STOP:
        case BD_EVENT_SEEK: case BD_EVENT_DISCONTINUITY: break;
        default: return 0;
    }
    /* A selection update is not a new STN table. In particular, paired PG
     * enable/stream events must not invalidate an otherwise valid paused UI
     * selection while their media-ordered snapshots wait behind backpressure. */
    int selection = event->event == BD_EVENT_AUDIO_STREAM || event->event == BD_EVENT_PG_TEXTST_STREAM ||
                    event->event == BD_EVENT_PG_TEXTST;
    if (!selection || !menu_tracks.revision) {
        if (menu_tracks.revision == INT_MAX) return -1;
        menu_tracks.revision++;
    }
    menu_tracks.count = 0;
    menu_tracks.audio = audio->stream;
    menu_tracks.pg = audio->pg_stream | (audio->pg_enabled ? 0x80000000u : 0);
    if (audio->has_playlist && audio->has_playitem && audio->info && audio->info->clips &&
        audio->playitem < audio->info->clip_count) {
        const BLURAY_CLIP_INFO *clip = &audio->info->clips[audio->playitem];
        menu_tracks_add(0, clip->audio_streams, clip->audio_stream_count);
        menu_tracks_add(1, clip->pg_streams, clip->pg_stream_count);
    }
    return 1;
}

/* Runs only on the navigation thread, immediately before calling libbluray.
 * Native can be ahead of the decoder queue; reject stale GUI actions. */
static int menu_track_select(BLURAY *disc, int type, int number, int64_t epoch, int revision) {
    if (epoch != menu_epoch || revision != menu_tracks.revision || !menu_tracks.count) return 0;
    if (number) {
        int found = 0;
        for (int i = 0; i < menu_tracks.count; i++) {
            struct menu_track *t = &menu_tracks.entries[i];
            if (t->type == type && t->number == number && t->supported) found++;
        }
        if (found != 1) return 0;
    }
    unsigned id = number ? (unsigned)number : type ? (menu_tracks.pg & 0xfff) : 0xff;
    if (type && !number && !id) id = 0xfff;
    return bd_select_stream_checked(disc, type, id, number != 0) > 0;
}
