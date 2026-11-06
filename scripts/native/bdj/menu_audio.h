/* Navigation-thread-only primary audio mapping. Stream numbers belong to a
 * playlist STN table, not PMT order or a language preference. Cache metadata
 * only for the active playlist/angle; never perform a metadata read per packet. */
struct menu_audio {
    BLURAY_TITLE_INFO *info;
    uint32_t playlist, playitem, stream, angle;
    int has_playlist, has_playitem;
    uint32_t pg_stream, pg_enabled;
};

static void menu_audio_clear(struct menu_audio *audio) {
    if (audio->info) bd_free_title_info(audio->info);
    memset(audio, 0, sizeof(*audio));
}

static void menu_audio_update(struct menu_audio *audio, BLURAY *disc, const BD_EVENT *event) {
    switch (event->event) {
        case BD_EVENT_TITLE:
        case BD_EVENT_PLAYLIST_STOP:
            menu_audio_clear(audio);
            break;
        case BD_EVENT_PLAYLIST:
            if (audio->info) bd_free_title_info(audio->info);
            audio->playlist = event->param;
            audio->has_playlist = 1;
            audio->has_playitem = 0;
            audio->stream = 0;
            audio->pg_stream = audio->pg_enabled = 0;
            audio->info = bd_get_playlist_info(disc, audio->playlist, audio->angle);
            break;
        case BD_EVENT_PLAYITEM:
            audio->playitem = event->param;
            audio->has_playitem = audio->has_playlist;
            break;
        case BD_EVENT_ANGLE:
            /* libbluray events use 1..N; metadata takes a zero-based angle. */
            audio->angle = event->param ? event->param - 1 : 0;
            if (audio->has_playlist) {
                if (audio->info) bd_free_title_info(audio->info);
                audio->info = bd_get_playlist_info(disc, audio->playlist, audio->angle);
            }
            break;
        case BD_EVENT_PG_TEXTST_STREAM:
            audio->pg_stream = event->param;
            break;
        case BD_EVENT_PG_TEXTST:
            audio->pg_enabled = event->param != 0;
            break;
        case BD_EVENT_AUDIO_STREAM:
            audio->stream = event->param;
            break;
    }
}

/* -1 = not yet mapped/unsupported; 0 = explicitly no primary audio. Positive
 * values are the actual current-clip PID. A subpath cannot be decoded by the
 * main M2TS pipe, so it must not accidentally select a same-numbered main PID. */
static int menu_audio_pid(const struct menu_audio *audio) {
    if (audio->stream == 0xff) return 0;
    if (!audio->has_playlist || !audio->has_playitem || !audio->info || !audio->info->clips ||
        audio->playitem >= audio->info->clip_count || !audio->stream) return -1;
    const BLURAY_CLIP_INFO *clip = &audio->info->clips[audio->playitem];
    if (!clip->audio_streams || audio->stream > clip->audio_stream_count) return -1;
    const BLURAY_STREAM_INFO *stream = &clip->audio_streams[audio->stream - 1];
    if (stream->subpath_id != 0xff || !stream->pid || stream->pid >= 0x1fff) return -1;
    return stream->pid;
}
