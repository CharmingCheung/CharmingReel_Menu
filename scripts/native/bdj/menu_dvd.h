/* DVD VM adapter. Uses the same bounded Range/input/frame/decoder pipes as BD.
 * No title selection on open: First Play, menu commands and stills belong to
 * libdvdnav. Original disc SPU pixels supply highlights (plane 1) and timed
 * feature subtitles (plane 0), never drawn buttons. */
#include <dvdnav/dvdnav.h>
#include <dvdnav/dvdnav_events.h>
#include <dvdread/dvd_reader.h>
#include <dvdread/ifo_read.h>
#include <ctype.h>
#include <stdarg.h>

#define DVD_API(X) \
    X(dvdnav_open_stream2) X(dvdnav_open2) X(dvdnav_close) X(dvdnav_get_next_block) \
    X(dvdnav_set_readahead_flag) X(dvdnav_set_PGC_positioning_flag) \
    X(dvdnav_get_current_nav_pci) X(dvdnav_get_current_highlight) X(dvdnav_get_highlight_area) \
    X(dvdnav_upper_button_select) X(dvdnav_lower_button_select) X(dvdnav_left_button_select) \
    X(dvdnav_right_button_select) X(dvdnav_button_activate) X(dvdnav_menu_call) \
    X(dvdnav_mouse_activate) X(dvdnav_still_skip) X(dvdnav_wait_skip) \
    X(dvdnav_get_video_resolution) X(dvdnav_is_domain_vts) X(dvdnav_is_domain_vmgm) X(dvdnav_is_domain_vtsm) \
    X(dvdnav_current_title_info) \
    X(dvdnav_get_audio_logical_stream) X(dvdnav_get_spu_logical_stream) \
    X(dvdnav_get_audio_attr) X(dvdnav_audio_stream_to_lang) X(dvdnav_spu_stream_to_lang) \
    X(dvdnav_get_active_audio_stream) X(dvdnav_get_active_spu_stream) \
    X(dvdnav_describe_title_chapters) X(dvdnav_get_current_time) X(dvdnav_time_search)
#define DVD_DECLARE(n) static __typeof__(&n) dvd_##n;
DVD_API(DVD_DECLARE)
#undef DVD_DECLARE

static __typeof__(&DVDOpen) dvdread_DVDOpen;
static __typeof__(&DVDOpenStream) dvdread_DVDOpenStream;
static __typeof__(&DVDClose) dvdread_DVDClose;
static __typeof__(&ifoOpen) dvdread_ifoOpen;
static __typeof__(&ifoClose) dvdread_ifoClose;

struct dvd_menu {
    dvdnav_t *nav;
    struct range_transport *source;
    uint64_t position;
    uint32_t clut[16];
    uint8_t spu[65536], indices[720 * 576];
    unsigned used, expected, width, height, sx, sy, ex, ey;
    unsigned color, alpha;
    unsigned spu_start_delay, spu_stop_delay;
    int spu_has_stop, spu_forced;
    int64_t spu_pts;
    int spu_stream, spu_enabled, audio_stream, audio_pid, audio_sub;
    int user_audio_logical, user_spu_logical;
    int in_vts, title_number;
    uint64_t title_duration, anchor_start, anchor_in, anchor_out;
    int anchor_valid;
    int tracks_dirty, audio_switch_pending, seek_discontinuity_pending;
    int still, waiting, stopped, have_bitmap, resume_pending;
    int trace;
    unsigned spu_packets, private_packets;
    int spu_error;
};

static int dvd_api(const char *root) {
    char name[PATH_MAX];
    if (snprintf(name, sizeof(name), "%s/native/libdvdread.so", root) >= (int)sizeof(name)) return 0;
    void *dvdread = dlopen(name, RTLD_NOW | RTLD_GLOBAL);
    if (!dvdread) return 0;
    *(void **)(&dvdread_DVDOpen) = dlsym(dvdread, "DVDOpen");
    *(void **)(&dvdread_DVDOpenStream) = dlsym(dvdread, "DVDOpenStream");
    *(void **)(&dvdread_DVDClose) = dlsym(dvdread, "DVDClose");
    *(void **)(&dvdread_ifoOpen) = dlsym(dvdread, "ifoOpen");
    *(void **)(&dvdread_ifoClose) = dlsym(dvdread, "ifoClose");
    if (snprintf(name, sizeof(name), "%s/native/libdvdnav.so", root) >= (int)sizeof(name)) return 0;
    void *library = dlopen(name, RTLD_NOW | RTLD_LOCAL);
    if (!library) return 0;
#define DVD_RESOLVE(n) do { *(void **)(&dvd_##n) = dlsym(library, #n); if (!dvd_##n) return 0; } while (0);
    DVD_API(DVD_RESOLVE)
#undef DVD_RESOLVE
    return 1;
}

static int dvd_menu_seek(void *opaque, uint64_t position) {
    struct dvd_menu *d = opaque;
    if (position > d->source->size) return -1;
    d->position = position; return 0;
}

static int dvd_menu_read(void *opaque, void *buffer, int size) {
    struct dvd_menu *d = opaque;
    /* libdvdread probes the volume with small byte reads as well as sectors.
     * Preserve its byte cursor; the shared transport remains sector bounded. */
    if (size <= 0 || size > 8*1024*1024 || d->position > d->source->size ||
        (unsigned)size > d->source->size - d->position) return -1;
    unsigned done = 0;
    while (done < (unsigned)size) {
        uint64_t lba = d->position / 2048;
        if (lba > INT_MAX) return -1;
        unsigned offset = d->position % 2048, take = 2048 - offset;
        if (take > (unsigned)size - done) take = (unsigned)size - done;
        uint8_t sector[2048];
        if (range_blocks(d->source, sector, (int)lba, 1) != 1) return -1;
        memcpy((uint8_t *)buffer + done, sector + offset, take);
        d->position += take; done += take;
    }
    return size;
}

static void dvd_menu_log(void *opaque, dvdnav_logger_level_t level, const char *format, va_list args) {
    struct dvd_menu *d = opaque;
    if (d->trace) { printf("DVD_MENU_LOG %d ", level); vprintf(format, args); putchar('\n'); fflush(stdout); }
}

static unsigned dvd_u16(const uint8_t *p) { return (unsigned)p[0] * 256 + p[1]; }
static int dvd_nibble(const uint8_t *p, unsigned end, unsigned *position) {
    if (*position / 2 >= end) return -1;
    int value = (p[*position / 2] >> ((*position & 1) ? 0 : 4)) & 15;
    (*position)++; return value;
}

/* Convert DVD 2-letter ISO-639-1 code to protocol v4 3-letter lowercase ASCII. */
static int dvd_lang_iso3(uint16_t code) {
    if (code == 0 || code == 0xffffu) return 0;
    unsigned c0 = (unsigned)tolower((code >> 8) & 0xffu);
    unsigned c1 = (unsigned)tolower(code & 0xffu);
    if (c0 < 'a' || c0 > 'z' || c1 < 'a' || c1 > 'z') return 0;
    static const struct { char iso1[2]; char iso2[3]; } map[] = {
        {"zh", "zho"}, {"cn", "zho"}, {"tw", "zho"}, {"hk", "zho"},
        {"en", "eng"}, {"ja", "jpn"}, {"ko", "kor"}, {"fr", "fre"},
        {"de", "ger"}, {"es", "spa"}, {"it", "ita"}, {"pt", "por"},
        {"ru", "rus"}, {"nl", "dut"}, {"pl", "pol"}, {"sv", "swe"},
        {"da", "dan"}, {"no", "nor"}, {"nb", "nob"}, {"fi", "fin"},
        {"cs", "cze"}, {"hu", "hun"}, {"el", "gre"}, {"tr", "tur"},
        {"he", "heb"}, {"iw", "heb"}, {"ar", "ara"}, {"th", "tha"},
        {"vi", "vie"}, {"id", "ind"}, {"in", "ind"}, {"ms", "may"},
        {"hi", "hin"}, {"ro", "rum"}, {"bg", "bul"}, {"hr", "hrv"},
        {"sr", "srp"}, {"sk", "slo"}, {"sl", "slv"}, {"uk", "ukr"},
        {"ca", "cat"}, {"fa", "per"}, {"ta", "tam"}, {"te", "tel"},
        {"tl", "tgl"}, {"is", "ice"}, {"et", "est"}, {"lv", "lav"},
        {"lt", "lit"}, {"eu", "baq"}, {"gl", "glg"}, {"sq", "alb"},
        {"mk", "mac"}, {"bn", "ben"}, {"pa", "pan"}, {"ur", "urd"},
        {"ml", "mal"}, {"kn", "kan"}, {"mr", "mar"}, {"gu", "guj"},
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if ((unsigned char)map[i].iso1[0] == c0 && (unsigned char)map[i].iso1[1] == c1) {
            return ((int)(unsigned char)map[i].iso2[0] << 16) |
                   ((int)(unsigned char)map[i].iso2[1] << 8) |
                   (int)(unsigned char)map[i].iso2[2];
        }
    }
    return 0;
}

static int dvd_audio_coding(unsigned audio_format) {
    switch (audio_format) {
        case 0: return 0x81; /* AC-3 */
        case 2: case 3: return 0x04; /* MPEG-1 / MPEG-2 */
        case 4: return 0x80; /* LPCM */
        case 6: return 0x82; /* DTS */
        default: return 0;
    }
}

static void dvd_close_subtitle_plane(void) {
    pthread_mutex_lock(&menu_lock);
    if (menu_planes[0].w) menu_close_plane(&menu_planes[0]);
    pthread_mutex_unlock(&menu_lock);
}

static void dvd_tracks_refresh(struct dvd_menu *d, int bump_revision) {
    if (!d->nav) return;
    if (bump_revision || !menu_tracks.revision) {
        if (menu_tracks.revision < INT_MAX) menu_tracks.revision++;
    }
    menu_tracks.count = 0;
    menu_tracks.audio = 0;
    menu_tracks.pg = 0xfff;
    if (!d->in_vts || d->title_number <= 0) {
        d->tracks_dirty = 1;
        return;
    }
    int active_audio_logical = -1;
    if (d->user_audio_logical >= 0 && d->user_audio_logical < 8) {
        active_audio_logical = d->user_audio_logical;
    } else if (d->user_audio_logical == -2) {
        menu_tracks.audio = 0xff;
    }
    for (int audioN = 0; audioN < 8 && menu_tracks.count < MENU_TRACKS; audioN++) {
        int phys = dvd_dvdnav_get_audio_logical_stream(d->nav, (uint8_t)audioN);
        if (phys < 0 || phys > 7) continue;
        audio_attr_t attr;
        memset(&attr, 0, sizeof(attr));
        int has_attr = dvd_dvdnav_get_audio_attr(d->nav, (uint8_t)audioN, &attr) == DVDNAV_STATUS_OK;
        int coding = has_attr ? dvd_audio_coding(attr.audio_format) : 0x81;
        int pid = (coding == 0x04) ? (0xc0 + phys) : 0xbd;
        uint16_t lang = dvd_dvdnav_audio_stream_to_lang(d->nav, (uint8_t)audioN);
        struct menu_track *t = &menu_tracks.entries[menu_tracks.count++];
        *t = (struct menu_track){
            .type = 0,
            .number = audioN + 1,
            .pid = pid,
            .coding = coding,
            .language = dvd_lang_iso3(lang),
            .supported = coding != 0,
        };
        if (d->user_audio_logical == -1 && phys == d->audio_stream && active_audio_logical < 0) {
            active_audio_logical = audioN;
        }
    }
    if (d->user_audio_logical != -2) {
        menu_tracks.audio = (active_audio_logical >= 0) ? (uint32_t)(active_audio_logical + 1) : 0u;
    }

    int active_spu_logical = -1;
    if (d->user_spu_logical >= 0 && d->user_spu_logical < 32) {
        active_spu_logical = d->user_spu_logical;
    }
    for (int subpN = 0; subpN < 32 && menu_tracks.count < MENU_TRACKS; subpN++) {
        int phys = dvd_dvdnav_get_spu_logical_stream(d->nav, (uint8_t)subpN);
        if (phys < 0 || phys > 31) continue;
        uint16_t lang = dvd_dvdnav_spu_stream_to_lang(d->nav, (uint8_t)subpN);
        struct menu_track *t = &menu_tracks.entries[menu_tracks.count++];
        *t = (struct menu_track){
            .type = 1,
            .number = subpN + 1,
            .pid = 0x20 + phys,
            .coding = 0x91, /* VobSub */
            .language = dvd_lang_iso3(lang),
            .supported = 1,
        };
        if (d->user_spu_logical == -1 && phys == d->spu_stream && active_spu_logical < 0) {
            active_spu_logical = subpN;
        }
    }
    if (d->spu_enabled && active_spu_logical >= 0) {
        menu_tracks.pg = 0x80000000u | (uint32_t)(active_spu_logical + 1);
    } else if (active_spu_logical >= 0) {
        menu_tracks.pg = (uint32_t)(active_spu_logical + 1);
    } else {
        menu_tracks.pg = 0xfff;
    }
    d->tracks_dirty = 1;
}

static void dvd_title_refresh(struct dvd_menu *d) {
    if (!d->nav) return;
    d->in_vts = dvd_dvdnav_is_domain_vts(d->nav) > 0;
    int32_t title = 0, part = 0;
    if (d->in_vts && dvd_dvdnav_current_title_info(d->nav, &title, &part) == DVDNAV_STATUS_OK && title > 0) {
        if (title != d->title_number || d->title_duration == 0) {
            uint64_t *times = NULL, duration = 0;
            uint32_t chapters = dvd_dvdnav_describe_title_chapters(d->nav, title, &times, &duration);
            free(times);
            d->title_number = title;
            d->title_duration = (chapters > 0 && duration > 0 && duration <= 0x1ffffffffULL) ? duration : 0;
        }
    } else {
        d->title_number = 0;
        d->title_duration = 0;
        d->anchor_valid = 0;
    }
}

static void dvd_anchor_update(struct dvd_menu *d) {
    if (!d->nav || !d->in_vts || d->title_duration == 0) {
        d->anchor_valid = 0;
        return;
    }
    pci_t *pci = dvd_dvdnav_get_current_nav_pci(d->nav);
    int64_t cur = dvd_dvdnav_get_current_time(d->nav);
    if (!pci || cur < 0 || (uint64_t)cur >= d->title_duration) return;
    uint64_t vobu_pts = (uint64_t)pci->pci_gi.vobu_s_ptm & 0x1ffffffffULL;
    uint64_t cur_u = (uint64_t)cur;
    int jump = !d->anchor_valid;
    if (!jump) {
        int64_t pts_delta = (int64_t)(((vobu_pts - d->anchor_in + (1ULL << 32)) & 0x1ffffffffULL) - (1ULL << 32));
        int64_t expected = (int64_t)cur_u - (int64_t)d->anchor_start;
        int64_t diff = pts_delta - expected;
        if (diff < 0) diff = -diff;
        if (diff > 180000) jump = 1; /* >2s PTS discontinuity across cell boundary */
    }
    if (jump) {
        uint64_t span = d->title_duration - cur_u;
        if (span > 0) {
            d->anchor_start = cur_u;
            d->anchor_in = vobu_pts;
            d->anchor_out = (vobu_pts + span) & 0x1ffffffffULL;
            d->anchor_valid = 1;
        }
    }
}

/* Decode two interlaced DVD SPU RLE fields; reject truncated/overflowing runs. */
static int dvd_spu_field(struct dvd_menu *d, unsigned offset, unsigned end, unsigned field) {
    unsigned nibble = offset * 2, width = d->ex - d->sx + 1;
    for (unsigned y = d->sy + field; y <= d->ey; y += 2) {
        unsigned x = 0;
        while (x < width) {
            int code = dvd_nibble(d->spu, end, &nibble);
            if (code < 0) {
                /* Some DVD subtitle encoders omit trailing transparent lines. */
                if (x == 0 && y > d->sy + field) return 1;
                return 0;
            }
            for (int threshold = 4; threshold <= 64 && code < threshold; threshold *= 4) {
                int next = dvd_nibble(d->spu, end, &nibble);
                if (next < 0) return 0;
                code = code * 16 + next;
            }
            unsigned run = (unsigned)code >> 2;
            if (!run) run = width - x;
            if (run > width - x) return 0;
            if (y < d->height && d->sx + x < d->width) {
                unsigned clip = run;
                if (d->sx + x + clip > d->width) clip = d->width - (d->sx + x);
                memset(d->indices + y * d->width + d->sx + x, code & 3, clip);
            }
            x += run;
        }
        nibble = (nibble + 1) & ~1u;
    }
    return 1;
}

static int dvd_spu_decode(struct dvd_menu *d) {
    d->spu_error = -1;
    d->spu_start_delay = 0;
    d->spu_stop_delay = 0;
    d->spu_has_stop = 0;
    d->spu_forced = 0;
    unsigned control = dvd_u16(d->spu + 2), at = control, fields[2] = {0};
    if (control < 4 || control + 4 > d->expected) { d->spu_error = -2; return 0; }
    int area = 0, offsets = 0, seen_stop = 0;
    for (unsigned sequence = 0; sequence < 64; sequence++) {
        if (at < control || at + 4 > d->expected) { d->spu_error = -3; return 0; }
        unsigned delay = dvd_u16(d->spu + at);
        unsigned next = dvd_u16(d->spu + at + 2), p = at + 4;
        int done = 0;
        int seq_start = 0, seq_forced = 0, seq_stop = 0;
        unsigned seq_color = d->color, seq_alpha = d->alpha;
        int has_seq_color = 0, has_seq_alpha = 0;
        while (p < d->expected && !done) {
            unsigned cmd = d->spu[p++], length;
            switch (cmd) {
                case 0: seq_forced = 1; seq_start = 1; length = 0; break;
                case 1: seq_start = 1; length = 0; break;
                case 2: seq_stop = 1; length = 0; break;
                case 3: case 4: length = 2; break;
                case 5: length = 6; break;
                case 6: length = 4; break;
                case 7:
                    if (p + 2 > d->expected) { d->spu_error = -4; return 0; }
                    length = dvd_u16(d->spu + p);
                    if (length < 2) { d->spu_error = -4; return 0; }
                    break;
                case 255: done = 1; length = 0; break;
                default: d->spu_error = (int)cmd; return 0;
            }
            if (p + length > d->expected) { d->spu_error = -5; return 0; }
            if (cmd == 3) { seq_color = dvd_u16(d->spu + p); has_seq_color = 1; }
            if (cmd == 4) { seq_alpha = dvd_u16(d->spu + p); has_seq_alpha = 1; }
            if (cmd == 5) {
                d->sx = d->spu[p] * 16 + (d->spu[p+1] >> 4);
                d->ex = (d->spu[p+1] & 15) * 256 + d->spu[p+2];
                d->sy = d->spu[p+3] * 16 + (d->spu[p+4] >> 4);
                d->ey = (d->spu[p+4] & 15) * 256 + d->spu[p+5]; area = 1;
            }
            if (cmd == 6) { fields[0] = dvd_u16(d->spu+p); fields[1] = dvd_u16(d->spu+p+2); offsets = 1; }
            p += length;
        }
        if (!done) { d->spu_error = -6; return 0; }
        /* Preserve color/alpha from display sequence; do not let a trailing STP_DSP
         * fade-out sequence zero out alpha before the subtitle is even rendered. */
        if (!seq_stop && !seen_stop) {
            if (has_seq_color) d->color = seq_color;
            if (has_seq_alpha) d->alpha = seq_alpha;
        }
        if (seq_start) d->spu_start_delay = delay;
        if (seq_forced) d->spu_forced = 1;
        if (seq_stop) { d->spu_stop_delay = delay; d->spu_has_stop = 1; seen_stop = 1; }
        if (next == at) break;
        if (next <= at) { d->spu_error = -7; return 0; }
        at = next;
    }
    if (!area || !offsets || d->sx > d->ex || d->sy > d->ey ||
        d->sx >= d->width || d->sy >= d->height ||
        (d->ex - d->sx + 1) > 720 || (d->ey - d->sy + 1) > 576 ||
        fields[0] < 4 || fields[1] < 4 ||
        fields[0] >= control || fields[1] >= control) { d->spu_error = -8; return 0; }
    memset(d->indices, 0, sizeof(d->indices));
    unsigned end0 = fields[0] < fields[1] ? fields[1] : control;
    unsigned end1 = fields[1] < fields[0] ? fields[0] : control;
    int decoded = dvd_spu_field(d, fields[0], end0, 0) && dvd_spu_field(d, fields[1], end1, 1);
    if (decoded) {
        if (d->ex >= d->width) d->ex = d->width - 1;
        if (d->ey >= d->height) d->ey = d->height - 1;
    }
    d->spu_error = decoded ? 0 : -9;
    return decoded;
}

static uint32_t dvd_argb(uint32_t ycrcb, unsigned alpha) {
    int y = (int)((ycrcb >> 16) & 255) - 16;
    int cr = (int)((ycrcb >> 8) & 255) - 128, cb = (int)(ycrcb & 255) - 128;
    int r = (298*y + 409*cr + 128) >> 8;
    int g = (298*y - 100*cb - 208*cr + 128) >> 8;
    int b = (298*y + 516*cb + 128) >> 8;
    r = r < 0 ? 0 : r > 255 ? 255 : r; g = g < 0 ? 0 : g > 255 ? 255 : g;
    b = b < 0 ? 0 : b > 255 ? 255 : b;
    return (alpha * 17u << 24) | (unsigned)r << 16 | (unsigned)g << 8 | (unsigned)b;
}

/* Present a timed DVD feature subtitle onto plane 0 (PG plane). */
static void dvd_menu_present_subtitle(struct dvd_menu *d) {
    if (!d->have_bitmap || !d->width || !d->height) return;
    if (!(d->spu_enabled || d->spu_forced)) return;
    int64_t show_pts = (d->spu_pts >= 0) ? ((d->spu_pts + (int64_t)d->spu_start_delay * 1024) & 0x1ffffffffLL) : -1;
    int64_t hide_pts = (d->spu_has_stop && d->spu_pts >= 0)
        ? ((d->spu_pts + (int64_t)d->spu_stop_delay * 1024) & 0x1ffffffffLL) : -1;
    pthread_mutex_lock(&menu_lock);
    struct menu_plane *plane = &menu_planes[0];
    if (plane->w != d->width || plane->h != d->height) {
        menu_close_plane(plane);
        size_t bytes = (size_t)d->width * d->height * sizeof(uint32_t);
        plane->staging = calloc(1, bytes);
        plane->visible = calloc(1, bytes);
        if (!plane->staging || !plane->visible) {
            menu_close_plane(plane);
            pthread_mutex_unlock(&menu_lock);
            return;
        }
        plane->w = d->width;
        plane->h = d->height;
    }
    /* Evict oldest queued subtitle frames if queue approaches capacity so rapid
     * DVD subtitles never abort the host with a fatal memory error. */
    while (plane->count >= MENU_PRESENTATIONS - 2 ||
           menu_presentation_bytes + (size_t)d->width * d->height * sizeof(uint32_t) * 2 > MENU_PRESENTATION_BYTES) {
        if (!plane->count) break;
        struct menu_presentation *old = &plane->queue[plane->head];
        menu_presentation_bytes -= (size_t)old->w * old->h * sizeof(uint32_t);
        free(old->pixels); old->pixels = NULL;
        plane->head = (plane->head + 1) % MENU_PRESENTATIONS;
        plane->count--;
    }
    memset(plane->staging, 0, (size_t)plane->w * plane->h * sizeof(uint32_t));
    for (unsigned y = d->sy; y <= d->ey; y++) {
        for (unsigned x = d->sx; x <= d->ex; x++) {
            unsigned index = d->indices[y * d->width + x];
            plane->staging[y * plane->w + x] = dvd_argb(
                d->clut[(d->color >> (index * 4)) & 15],
                (d->alpha >> (index * 4)) & 15);
        }
    }
    plane->px0 = 0; plane->py0 = 0; plane->px1 = plane->w; plane->py1 = plane->h; plane->pending = 1;
    menu_flush_plane(plane, show_pts);
    if (hide_pts >= 0 && hide_pts != show_pts && menu_clock_enabled) {
        memset(plane->staging, 0, (size_t)plane->w * plane->h * sizeof(uint32_t));
        plane->px0 = 0; plane->py0 = 0; plane->px1 = plane->w; plane->py1 = plane->h; plane->pending = 1;
        menu_flush_plane(plane, hide_pts);
    }
    pthread_mutex_unlock(&menu_lock);
}

static void dvd_menu_highlight(struct dvd_menu *d) {
    pci_t *pci = dvd_dvdnav_get_current_nav_pci(d->nav);
    int32_t button = 0;
    dvdnav_highlight_area_t highlight = {0};
    int has_buttons = pci && (pci->hli.hl_gi.btn_ns & 63);
    if (has_buttons) atomic_store(&menu_stream_no_menu, 0);
    int active = d->have_bitmap && has_buttons &&
        dvd_dvdnav_get_current_highlight(d->nav, &button) && button > 0 &&
        /* libdvdread nav_types.h: palette slot 0 selects; slot 1 activates.
         * An activation palette may deliberately be fully transparent. */
        dvd_dvdnav_get_highlight_area(pci, button, 0, &highlight);
    pthread_mutex_lock(&menu_lock);
    struct menu_plane *plane = &menu_planes[1];
    if (!active) { if (plane->w) menu_close_plane(plane); pthread_mutex_unlock(&menu_lock); return; }
    if (plane->w != d->width || plane->h != d->height) {
        menu_close_plane(plane);
        plane->w = d->width; plane->h = d->height;
        plane->visible = calloc((size_t)d->width * d->height, sizeof(uint32_t));
        if (!plane->visible) { menu_close_plane(plane); atomic_store(&menu_stop, 1); pthread_mutex_unlock(&menu_lock); return; }
    }
    memset(plane->visible, 0, (size_t)d->width*d->height*sizeof(uint32_t));
    for (unsigned y = d->sy; y <= d->ey; y++) for (unsigned x = d->sx; x <= d->ex; x++) {
        unsigned index = d->indices[y*d->width+x], color = d->color, alpha = d->alpha;
        if (x >= highlight.sx && x <= highlight.ex && y >= highlight.sy && y <= highlight.ey) {
            color = highlight.palette >> 16; alpha = highlight.palette & 65535;
        }
        plane->visible[y*d->width+x] = dvd_argb(d->clut[(color >> (index*4)) & 15], (alpha >> (index*4)) & 15);
    }
    plane->rx0 = plane->ry0 = 0; plane->rx1 = plane->w; plane->ry1 = plane->h;
    plane->ready = 1; plane->revision++;
    pthread_mutex_unlock(&menu_lock);
}

static void dvd_menu_spu(struct dvd_menu *d, const uint8_t *p, unsigned length, int64_t pts) {
    if (!length) return;
    /* In DVD PS, the first PES packet of a new SPU carries a PTS; continuation PES
     * packets omit PTS. Reset framing on a fresh PTS so partial/interrupted SPUs never stick. */
    if (pts >= 0 && d->used > 0) d->used = 0;
    if (!d->used) {
        if (length < 4) return;
        d->expected = dvd_u16(p);
        if (d->expected < 4) return;
        d->spu_pts = pts;
    }
    if (length > d->expected - d->used) length = d->expected - d->used;
    memcpy(d->spu + d->used, p, length); d->used += length;
    if (d->used == d->expected) {
        d->have_bitmap = dvd_spu_decode(d); d->used = 0;
        pci_t *pci = d->nav ? dvd_dvdnav_get_current_nav_pci(d->nav) : NULL;
        unsigned buttons = pci ? (pci->hli.hl_gi.btn_ns & 63u) : 0u;
        if (d->spu_packets++ < 128) {
            printf("DVD_MENU_SPU %u %d %d %d %u\n", d->expected, d->have_bitmap, d->spu_error,
                d->spu_stream, buttons); fflush(stdout);
        }
        if (buttons > 0) {
            dvd_menu_highlight(d);
        } else {
            dvd_menu_highlight(d); /* closes menu_planes[1] if still open */
            dvd_menu_present_subtitle(d);
        }
    }
}

/* Keep PS pack/PES framing. Padding replaces unselected/unsupported audio and SPU so
 * DvdMenuPsExtractor receives only the disc-selected audio track for the current epoch. */
static int dvd_supported_private_audio(unsigned sub) {
    unsigned group = sub & 0xf8u;
    return group == 0x80u || group == 0x88u || group == 0xa0u;
}

static int64_t dvd_pes_pts(const uint8_t *pes, unsigned size) {
    if (size < 14 || (pes[6] & 0xc0u) != 0x80u || !(pes[7] & 0x80u) || pes[8] < 5) return -1;
    const uint8_t *p = pes + 9;
    if (!(p[0] & 1u) || !(p[2] & 1u) || !(p[4] & 1u)) return -1;
    return (((int64_t)(p[0] & 0x0eu)) << 29) |
           (((int64_t)p[1]) << 22) |
           (((int64_t)(p[2] & 0xfeu)) << 14) |
           (((int64_t)p[3]) << 7) |
           ((int64_t)(p[4] >> 1));
}

static void dvd_menu_filter(struct dvd_menu *d, uint8_t *bytes, unsigned length) {
    for (unsigned at = 0; at + 6 <= length;) {
        if (bytes[at] || bytes[at+1] || bytes[at+2] != 1) { at++; continue; }
        unsigned id = bytes[at+3], size;
        if (id == 0xba) { if (at+14 > length) break; at += 14 + (bytes[at+13]&7); continue; }
        size = dvd_u16(bytes+at+4) + 6;
        if (size < 6 || size > length-at) break;
        if (id == 0xbd && size >= 10) {
            unsigned payload = at + 9 + bytes[at+8];
            if (payload < at+size) {
                unsigned sub = bytes[payload];
                if ((sub & 0xe0) == 0x20 && d->private_packets++ < 32) {
                    printf("DVD_MENU_PRIVATE %u %d %u\n", sub, d->spu_stream, at+size-payload-1); fflush(stdout);
                }
                if ((sub & 0xe0) == 0x20 && d->spu_stream >= 0 && (int)(sub & 31) == d->spu_stream) {
                    int64_t pts = dvd_pes_pts(bytes + at, size);
                    dvd_menu_spu(d, bytes+payload+1, at+size-payload-1, pts);
                }
                int keep = 0;
                if (dvd_supported_private_audio(sub) &&
                    d->audio_stream >= 0 &&
                    (int)(sub & 7) == d->audio_stream &&
                    at + size - payload >= 4) {
                    unsigned group = sub & 0xf8u;
                    if (d->audio_pid < 0 || (d->audio_pid == 0xbd && d->audio_sub == (int)group)) {
                        d->audio_pid = 0xbd;
                        d->audio_sub = (int)group;
                        keep = 1;
                    }
                }
                if (!keep) bytes[at+3] = 0xbe;
            } else {
                bytes[at+3] = 0xbe;
            }
        } else if (id >= 0xc0 && id <= 0xdf) {
            int keep = 0;
            if (id <= 0xc7 && d->audio_stream >= 0 && (int)(id & 31) == d->audio_stream &&
                (d->audio_pid < 0 || d->audio_pid == (int)id)) {
                d->audio_pid = (int)id;
                d->audio_sub = -1;
                keep = 1;
            }
            if (!keep) bytes[at+3] = 0xbe;
        }
        at += size;
    }
}

static int dvd_select_track(struct dvd_menu *d, int type, int number, int64_t epoch, int revision) {
    if (!d->nav || !d->in_vts || epoch != menu_epoch || revision != menu_tracks.revision || !menu_tracks.count)
        return 0;
    if (type == 0) {
        if (number == 0) {
            d->user_audio_logical = -2;
            d->audio_stream = -1;
            d->audio_pid = -1;
            d->audio_sub = -1;
            d->audio_switch_pending = 1;
            dvd_tracks_refresh(d, 0);
            return 1;
        }
        int found = 0;
        for (int i = 0; i < menu_tracks.count; i++) {
            if (menu_tracks.entries[i].type == 0 && menu_tracks.entries[i].number == number &&
                menu_tracks.entries[i].supported) found++;
        }
        if (found != 1) return 0;
        int logical = number - 1;
        int phys = dvd_dvdnav_get_audio_logical_stream(d->nav, (uint8_t)logical);
        if (phys < 0 || phys > 7) return 0;
        int changed = phys != d->audio_stream || d->user_audio_logical == -2;
        d->user_audio_logical = logical;
        d->audio_stream = phys;
        if (changed) {
            d->audio_pid = -1;
            d->audio_sub = -1;
            d->audio_switch_pending = 1;
        }
        dvd_tracks_refresh(d, 0);
        return 1;
    }
    if (type == 1) {
        if (number == 0) {
            d->user_spu_logical = -2;
            d->spu_enabled = 0;
            d->spu_stream = -1;
            d->used = d->have_bitmap = 0;
            dvd_close_subtitle_plane();
            dvd_tracks_refresh(d, 0);
            return 1;
        }
        int found = 0;
        for (int i = 0; i < menu_tracks.count; i++) {
            if (menu_tracks.entries[i].type == 1 && menu_tracks.entries[i].number == number &&
                menu_tracks.entries[i].supported) found++;
        }
        if (found != 1) return 0;
        int logical = number - 1;
        int phys = dvd_dvdnav_get_spu_logical_stream(d->nav, (uint8_t)logical);
        if (phys < 0 || phys > 31) return 0;
        d->user_spu_logical = logical;
        d->spu_enabled = 1;
        d->spu_stream = phys;
        d->used = d->have_bitmap = 0;
        dvd_close_subtitle_plane();
        dvd_tracks_refresh(d, 0);
        return 1;
    }
    return 0;
}

static int dvd_seek(struct dvd_menu *d, int64_t ticks, int serial, int64_t epoch, int revision) {
    if (!d->nav || !d->in_vts || d->title_duration == 0 || ticks < 0 ||
        (uint64_t)ticks >= d->title_duration || epoch != menu_epoch ||
        revision != menu_tracks.revision || serial <= menu_seek_serial) return 0;
    if (dvd_dvdnav_time_search(d->nav, (uint64_t)ticks) != DVDNAV_STATUS_OK) return 0;
    pthread_mutex_lock(&menu_lock);
    menu_close_plane(&menu_planes[0]);
    pthread_mutex_lock(&menu_stream_lock);
    menu_stream_head = menu_stream_count = 0;
    menu_seek_serial = serial;
    pthread_mutex_unlock(&menu_stream_lock);
    pthread_mutex_unlock(&menu_lock);
    d->used = d->have_bitmap = d->still = d->waiting = d->stopped = d->resume_pending = 0;
    d->audio_pid = d->audio_sub = -1;
    d->anchor_valid = 0;
    BD_EVENT seek = {.event = BD_EVENT_SEEK, .param = (uint32_t)(ticks / 2)};
    struct menu_timeline timeline = {0};
    if (d->title_duration > 0) {
        uint64_t cur = (uint64_t)ticks;
        timeline = (struct menu_timeline){
            .duration = d->title_duration,
            .start = cur,
            .in = 0,
            .out = d->title_duration - cur,
            .seekable = 1,
        };
    }
    int ok = menu_stream_put_state(&seek, NULL, 0, -1, menu_tracks.revision ? &menu_tracks : NULL, &timeline);
    d->tracks_dirty = 0;
    return ok;
}

static void dvd_menu_dispatch(struct dvd_menu *d, struct menu_input input) {
    if (input.key < 0) return;
    int result = 0;
    if (menu_input_live(input.deadline_ns) && !atomic_load(&menu_stop)) {
        if (input.key == 12) {
            result = dvd_select_track(d, input.x, input.y, input.epoch, input.revision);
            atomic_store(&menu_key_result, result ? 1 : 0);
            return;
        }
        if (input.key == 13) {
            result = dvd_seek(d, input.time, input.x, input.epoch, input.revision);
            atomic_store(&menu_key_result, result ? 1 : 0);
            return;
        }
        pci_t *pci = dvd_dvdnav_get_current_nav_pci(d->nav);
        switch (input.key) {
            case 0: if (pci) result = dvd_dvdnav_upper_button_select(d->nav, pci); break;
            case 1: if (pci) result = dvd_dvdnav_lower_button_select(d->nav, pci); break;
            case 2: if (pci) result = dvd_dvdnav_left_button_select(d->nav, pci); break;
            case 3: if (pci) result = dvd_dvdnav_right_button_select(d->nav, pci); break;
            case 4: if (pci) result = dvd_dvdnav_button_activate(d->nav, pci); break;
            case 5: result = dvd_dvdnav_menu_call(d->nav, DVD_MENU_Root); break;
            case 6: result = dvd_dvdnav_menu_call(d->nav, DVD_MENU_Title); break;
            /* Presentation already mapped into the active SPU canvas. */
            case 7:
                if (pci && input.x >= 0 && input.y >= 0 && (unsigned)input.x < d->width && (unsigned)input.y < d->height)
                    result = dvd_dvdnav_mouse_activate(d->nav, pci, input.x, input.y);
                break;
            default: break;
        }
        if (result) {
            if (input.key >= 4 && input.key <= 7) {
                d->still = d->waiting = d->stopped = 0;
                d->resume_pending = 1;
            }
            dvd_menu_highlight(d);
        }
    }
    atomic_store(input.key == 7 ? &menu_pointer_result : &menu_key_result, result == DVDNAV_STATUS_OK);
}

static int dvd_pgci_ut_has_cells(const pgci_ut_t *ut) {
    if (!ut || !ut->lu) return 0;
    for (int i = 0; i < (int)ut->nr_of_lus; i++) {
        const pgcit_t *pgcit = ut->lu[i].pgcit;
        if (!pgcit || !pgcit->pgci_srp) continue;
        for (int j = 0; j < (int)pgcit->nr_of_pgci_srp; j++) {
            const pgc_t *pgc = pgcit->pgci_srp[j].pgc;
            if (pgc && pgc->nr_of_cells > 0) return 1;
        }
    }
    return 0;
}

static int dvd_detect_no_menu(struct range_transport *source, const char *directory) {
    if (!dvdread_DVDClose || !dvdread_ifoOpen || !dvdread_ifoClose) return 0;
    dvd_reader_t *reader = NULL;
    struct dvd_menu probe = {0};
    dvd_reader_stream_cb rcb = {.pf_seek = dvd_menu_seek, .pf_read = dvd_menu_read};
    if (directory) {
        if (!dvdread_DVDOpen) return 0;
        reader = dvdread_DVDOpen(directory);
    } else if (source) {
        if (!dvdread_DVDOpenStream) return 0;
        probe.source = source;
        reader = dvdread_DVDOpenStream(&probe, &rcb);
    }
    if (!reader) return 0;
    int no_menu = 0;
    ifo_handle_t *vmgi = dvdread_ifoOpen(reader, 0);
    if (vmgi && vmgi->vmgi_mat) {
        int has_menu = vmgi->vmgi_mat->vmgm_vobs > 0 && dvd_pgci_ut_has_cells(vmgi->pgci_ut);
        uint16_t num_vts = vmgi->vmgi_mat->vmg_nr_of_title_sets;
        if (!has_menu && num_vts > 0 && num_vts <= 32) {
            int complete = 1;
            for (int t = 1; t <= (int)num_vts && !has_menu; t++) {
                ifo_handle_t *vtsi = dvdread_ifoOpen(reader, t);
                if (!vtsi || !vtsi->vtsi_mat) {
                    if (vtsi) dvdread_ifoClose(vtsi);
                    complete = 0;
                    break;
                }
                if (vtsi->vtsi_mat->vtsm_vobs > 0 && dvd_pgci_ut_has_cells(vtsi->pgci_ut)) has_menu = 1;
                dvdread_ifoClose(vtsi);
            }
            if (complete && !has_menu) no_menu = 1;
        }
    }
    if (vmgi) dvdread_ifoClose(vmgi);
    dvdread_DVDClose(reader);
    return no_menu;
}

static int dvd_menu_main(const char *root, struct range_transport *source, const char *directory) {
    if (!dvd_api(root)) { printf("DVD_MENU_API 0\n"); fflush(stdout); return 140; }
    struct dvd_menu *d = calloc(1, sizeof(*d));
    if (!d) return 141;
    d->source = source;
    d->audio_stream = d->spu_stream = d->audio_pid = d->audio_sub = -1;
    d->user_audio_logical = d->user_spu_logical = -1;
    d->spu_pts = -1;
    char trace[PATH_MAX];
    d->trace = snprintf(trace, sizeof(trace), "%s/navigation-trace", root) < (int)sizeof(trace) && access(trace, F_OK) == 0;
    dvdnav_stream_cb callbacks = {.pf_seek = dvd_menu_seek, .pf_read = dvd_menu_read};
    dvdnav_logger_cb logger = {.pf_log = dvd_menu_log};
    int opened;
#ifdef MENU_DIRECTORY_ENABLED
    if(directory) {
        char library[PATH_MAX];
        if(snprintf(library,sizeof(library),"%s/native/libdvdread.so",root)>=(int)sizeof(library)){free(d);return 140;}
        void *handle=dlopen(library,RTLD_NOW|RTLD_GLOBAL);
        void (*set_open)(int (*)(const char *))=NULL;
        if(handle)*(void **)(&set_open)=dlsym(handle,"dvdread_charming_set_proxy_open");
        if(!set_open){free(d);return 140;}
        set_open(directory_dvd_open);opened=dvd_dvdnav_open2(&d->nav,d,&logger,directory);
    }else
#else
    (void)directory;
#endif
    opened=dvd_dvdnav_open_stream2(&d->nav,d,&logger,&callbacks);
    if (!opened) {
        printf("DVD_MENU_OPEN_FAILURE %d %llu\n", source ? source->failed : 0, (unsigned long long)d->position); fflush(stdout);
        free(d); return 142;
    }
    dvd_dvdnav_set_readahead_flag(d->nav, 0);
    dvd_dvdnav_set_PGC_positioning_flag(d->nav, 1);
    int no_menu = dvd_detect_no_menu(source, directory);
    atomic_store(&menu_stream_no_menu, no_menu);
    printf("DVD_MENU_OPEN 1 no_menu=%d\n", no_menu); fflush(stdout);
    memset(&menu_tracks, 0, sizeof(menu_tracks));
    menu_stream_program = 1;
    atomic_store(&menu_running, 1);
    int result = 0, event = 0, length = 0;
    unsigned events = 0;
    while (!atomic_load(&menu_stop)) {
        struct menu_input input = {.key = -1};
        pthread_mutex_lock(&menu_lock);
        if (menu_count) { input = menu_keys[menu_head]; menu_head = (menu_head+1)%MENU_KEYS; menu_count--; }
        pthread_mutex_unlock(&menu_lock);
        dvd_menu_dispatch(d, input);
        if (!menu_stream_has_space()) { menu_stream_wait_for_space(); continue; }
        /* Flush pending user track selection immediately (even while paused/still). */
        if (d->tracks_dirty && (d->audio_switch_pending || d->waiting || d->still || d->stopped)) {
            BD_EVENT track_ev = {.event = d->audio_switch_pending ? BD_EVENT_DISCONTINUITY : BD_EVENT_PG_TEXTST, .param = 0};
            d->audio_switch_pending = 0;
            struct menu_timeline tl = {0};
            if (d->in_vts && d->title_duration > 0 && d->anchor_valid) {
                tl = (struct menu_timeline){.duration = d->title_duration, .start = d->anchor_start,
                    .in = d->anchor_in, .out = d->anchor_out, .seekable = 1};
            }
            if (!menu_stream_put_state(&track_ev, NULL, 0, d->audio_pid,
                    menu_tracks.revision ? &menu_tracks : NULL, &tl)) { result = 146; break; }
            d->tracks_dirty = 0;
            continue;
        }
        pthread_mutex_lock(&menu_stream_lock);
        int drained = menu_drain_done;
        int elapsed = menu_still_elapsed_epoch == menu_epoch && menu_input_live(menu_still_deadline_ns);
        menu_still_elapsed_epoch = -1;
        pthread_mutex_unlock(&menu_stream_lock);
        if (d->waiting || d->still || d->stopped) {
            int resume = 0;
            if (d->waiting && drained) { dvd_dvdnav_wait_skip(d->nav); d->waiting = 0; resume = 1; }
            else if (d->still && elapsed) { dvd_dvdnav_still_skip(d->nav); d->still = 0; resume = 1; }
            else { usleep(10000); continue; }
            if (resume) {
                /* WAIT may lead directly to an indefinite still. Keep the
                 * drained decoder's final picture until new media really arrives. */
                d->resume_pending = 1;
                continue;
            }
        }
        uint8_t bytes[2048];
        if (!dvd_dvdnav_get_next_block(d->nav, bytes, &event, &length) || (source && source->failed)) {
            result = atomic_load(&menu_stop) ? 0 : 143; break;
        }
        if (atomic_load(&menu_stop)) break;
        if (event != DVDNAV_BLOCK_OK && events++ < 128) {
            printf("DVD_MENU_EVENT %d %d\n", event, length); fflush(stdout);
        }
        BD_EVENT out = {0};
        int count = 0;
        switch (event) {
            case DVDNAV_BLOCK_OK: case DVDNAV_NAV_PACKET:
                if (length != 2048) { result = 144; break; }
                if (event == DVDNAV_NAV_PACKET) {
                    if (dvd_dvdnav_is_domain_vmgm(d->nav) > 0 || dvd_dvdnav_is_domain_vtsm(d->nav) > 0)
                        atomic_store(&menu_stream_no_menu, 0);
                    int prev_vts = d->in_vts, prev_title = d->title_number;
                    dvd_title_refresh(d);
                    if (d->in_vts != prev_vts || d->title_number != prev_title ||
                        (d->in_vts && menu_tracks.count == 0)) {
                        if (d->in_vts && d->user_audio_logical == -1 && d->audio_stream < 0) {
                            int act_a = dvd_dvdnav_get_active_audio_stream(d->nav);
                            if (act_a >= 0) d->audio_stream = act_a & 7;
                        }
                        if (d->in_vts && d->user_spu_logical == -1 && d->spu_stream < 0) {
                            int act_s = dvd_dvdnav_get_active_spu_stream(d->nav);
                            if (act_s >= 0) { d->spu_stream = act_s & 31; d->spu_enabled = (act_s & 0x80) == 0; }
                        }
                        dvd_tracks_refresh(d, 1);
                    }
                    dvd_anchor_update(d);
                }
                if (d->resume_pending || d->audio_switch_pending) {
                    out.event = BD_EVENT_DISCONTINUITY;
                    d->resume_pending = 0;
                    d->audio_switch_pending = 0;
                }
                dvd_menu_filter(d, bytes, (unsigned)length);
                count = length; break;
            case DVDNAV_VTS_CHANGE: case DVDNAV_HOP_CHANNEL: {
                d->used = d->have_bitmap = d->still = d->waiting = d->stopped = d->resume_pending = 0;
                d->audio_pid = d->audio_sub = -1;
                d->anchor_valid = 0;
                if (event == DVDNAV_VTS_CHANGE) {
                    d->user_audio_logical = -1;
                    d->user_spu_logical = -1;
                    d->spu_enabled = 0;
                }
                dvd_dvdnav_get_video_resolution(d->nav, &d->width, &d->height);
                if (!d->width || d->width > 720 || !d->height || d->height > 576) { result = 145; break; }
                dvd_title_refresh(d);
                if (d->in_vts) {
                    if (d->user_audio_logical >= 0) {
                        int phys = dvd_dvdnav_get_audio_logical_stream(d->nav, (uint8_t)d->user_audio_logical);
                        if (phys >= 0) d->audio_stream = phys;
                        else { d->user_audio_logical = -1; d->audio_stream = dvd_dvdnav_get_active_audio_stream(d->nav); }
                    } else if (d->user_audio_logical == -1) {
                        int act_a = dvd_dvdnav_get_active_audio_stream(d->nav);
                        if (act_a >= 0) d->audio_stream = act_a & 7;
                    }
                    if (d->user_spu_logical >= 0) {
                        int phys = dvd_dvdnav_get_spu_logical_stream(d->nav, (uint8_t)d->user_spu_logical);
                        if (phys >= 0) { d->spu_stream = phys; d->spu_enabled = 1; }
                        else { d->user_spu_logical = -1; d->spu_enabled = 0; }
                    } else if (d->user_spu_logical == -1) {
                        int act_s = dvd_dvdnav_get_active_spu_stream(d->nav);
                        if (act_s >= 0) { d->spu_stream = act_s & 31; d->spu_enabled = (act_s & 0x80) == 0; }
                    }
                }
                dvd_tracks_refresh(d, 1);
                out.event = BD_EVENT_DISCONTINUITY;
                pthread_mutex_lock(&menu_lock);
                menu_close_plane(&menu_planes[0]);
                menu_close_plane(&menu_planes[1]);
                pthread_mutex_unlock(&menu_lock);
                break;
            }
            case DVDNAV_CELL_CHANGE: {
                int prev_title = d->title_number;
                dvd_title_refresh(d);
                d->anchor_valid = 0;
                if (d->title_number != prev_title) dvd_tracks_refresh(d, 1);
                break;
            }
            case DVDNAV_SPU_STREAM_CHANGE:
                if (length >= (int)sizeof(dvdnav_spu_stream_change_event_t)) {
                    dvdnav_spu_stream_change_event_t change; memcpy(&change, bytes, sizeof(change));
                    if (!d->in_vts) {
                        d->spu_stream = change.physical_wide >= 0 ? (change.physical_wide & 31) : -1;
                        d->spu_enabled = 0;
                        d->used = d->have_bitmap = 0;
                    } else if (d->user_spu_logical == -1) {
                        if (change.physical_wide >= 0) {
                            d->spu_stream = change.physical_wide & 31;
                            d->spu_enabled = (change.physical_wide & 0x80) == 0;
                        } else {
                            d->spu_stream = -1;
                            d->spu_enabled = 0;
                        }
                        d->used = d->have_bitmap = 0;
                        dvd_tracks_refresh(d, 0);
                    }
                    printf("DVD_MENU_SPU_STREAM %d %d %d\n", change.physical_wide,
                        change.physical_letterbox, change.physical_pan_scan); fflush(stdout);
                } break;
            case DVDNAV_AUDIO_STREAM_CHANGE:
                if (length >= (int)sizeof(dvdnav_audio_stream_change_event_t)) {
                    dvdnav_audio_stream_change_event_t change; memcpy(&change, bytes, sizeof(change));
                    if (!d->in_vts || d->user_audio_logical == -1) {
                        if (d->audio_pid >= 0 && change.physical != d->audio_stream)
                            out.event = BD_EVENT_DISCONTINUITY;
                        d->audio_stream = change.physical; d->audio_pid = d->audio_sub = -1;
                        if (d->in_vts) dvd_tracks_refresh(d, 0);
                    }
                } break;
            case DVDNAV_SPU_CLUT_CHANGE: if (length >= 64) memcpy(d->clut, bytes, 64); break;
            case DVDNAV_HIGHLIGHT: dvd_menu_highlight(d); break;
            case DVDNAV_STILL_FRAME:
                if (length >= (int)sizeof(dvdnav_still_event_t)) {
                    dvdnav_still_event_t still; memcpy(&still, bytes, sizeof(still));
                    d->still = 1; out.event = BD_EVENT_STILL_TIME; out.param = still.length == 255 ? 0 : (uint32_t)still.length;
                } break;
            case DVDNAV_WAIT: d->waiting = 1; out.event = BD_EVENT_END_OF_TITLE; break;
            case DVDNAV_STOP: d->stopped = 1; out.event = BD_EVENT_END_OF_TITLE; break;
            default: break;
        }
        if (result) break;
        struct menu_timeline timeline = {0};
        if (d->in_vts && d->title_duration > 0 && d->anchor_valid) {
            timeline = (struct menu_timeline){
                .duration = d->title_duration,
                .start = d->anchor_start,
                .in = d->anchor_in,
                .out = d->anchor_out,
                .seekable = 1,
            };
        }
        int send_tracks = menu_tracks.revision > 0 && (d->tracks_dirty || menu_transition(out.event));
        if (send_tracks && !count && out.event == BD_EVENT_NONE) {
            out.event = BD_EVENT_PG_TEXTST;
        }
        /* A selected VM register does not imply audio exists in a silent still.
         * Advertise the audio stream ID only after its selected PES is actually present. */
        if (!menu_stream_put_state(&out, bytes, count, d->audio_pid,
                send_tracks ? &menu_tracks : NULL, &timeline)) { result = 146; break; }
        if (send_tracks) d->tracks_dirty = 0;
    }
    atomic_store(&menu_running, 0);
    printf("DVD_MENU_RESULT %d %d %d\n", result, event, length); fflush(stdout);
    dvd_dvdnav_close(d->nav); free(d);
    return result;
}
