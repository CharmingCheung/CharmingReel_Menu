/* DVD VM adapter. Uses the same bounded Range/input/frame/decoder pipes as BD.
 * No title selection on open: First Play, menu commands and stills belong to
 * libdvdnav. Original disc SPU pixels supply highlights, never drawn buttons. */
#include <dvdnav/dvdnav.h>
#include <dvdnav/dvdnav_events.h>
#include <stdarg.h>

#define DVD_API(X) \
    X(dvdnav_open_stream2) X(dvdnav_open2) X(dvdnav_close) X(dvdnav_get_next_block) \
    X(dvdnav_set_readahead_flag) X(dvdnav_set_PGC_positioning_flag) \
    X(dvdnav_get_current_nav_pci) X(dvdnav_get_current_highlight) X(dvdnav_get_highlight_area) \
    X(dvdnav_upper_button_select) X(dvdnav_lower_button_select) X(dvdnav_left_button_select) \
    X(dvdnav_right_button_select) X(dvdnav_button_activate) X(dvdnav_menu_call) \
    X(dvdnav_mouse_activate) X(dvdnav_still_skip) X(dvdnav_wait_skip) \
    X(dvdnav_get_video_resolution) X(dvdnav_is_domain_vts) X(dvdnav_current_title_info)
#define DVD_DECLARE(n) static __typeof__(&n) dvd_##n;
DVD_API(DVD_DECLARE)
#undef DVD_DECLARE

struct dvd_menu {
    dvdnav_t *nav;
    struct range_transport *source;
    uint64_t position;
    uint32_t clut[16];
    uint8_t spu[65536], indices[720 * 576];
    unsigned used, expected, width, height, sx, sy, ex, ey;
    unsigned color, alpha;
    int spu_stream, audio_stream, audio_pid, audio_sub, still, waiting, stopped, have_bitmap, resume_pending;
    int trace;
    unsigned spu_packets, private_packets;
    int spu_error;
};

static int dvd_api(const char *root) {
    char name[PATH_MAX];
    if (snprintf(name, sizeof(name), "%s/native/libdvdread.so", root) >= (int)sizeof(name) ||
        !dlopen(name, RTLD_NOW | RTLD_GLOBAL)) return 0;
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

/* Decode two interlaced DVD SPU RLE fields; reject truncated/overflowing runs. */
static int dvd_spu_field(struct dvd_menu *d, unsigned offset, unsigned end, unsigned field) {
    unsigned nibble = offset * 2, width = d->ex - d->sx + 1;
    for (unsigned y = d->sy + field; y <= d->ey; y += 2) {
        unsigned x = 0;
        while (x < width) {
            int code = dvd_nibble(d->spu, end, &nibble);
            if (code < 0) return 0;
            for (int threshold = 4; threshold <= 64 && code < threshold; threshold *= 4) {
                int next = dvd_nibble(d->spu, end, &nibble);
                if (next < 0) return 0;
                code = code * 16 + next;
            }
            unsigned run = (unsigned)code >> 2;
            if (!run) run = width - x;
            if (run > width - x) return 0;
            memset(d->indices + y * d->width + d->sx + x, code & 3, run);
            x += run;
        }
        nibble = (nibble + 1) & ~1u;
    }
    return 1;
}

static int dvd_spu_decode(struct dvd_menu *d) {
    d->spu_error = -1;
    unsigned control = dvd_u16(d->spu + 2), at = control, fields[2] = {0};
    if (control < 4 || control + 4 > d->expected) return 0;
    int area = 0, offsets = 0;
    for (unsigned sequence = 0; sequence < 64; sequence++) {
        if (at < control || at + 4 > d->expected) return 0;
        unsigned next = dvd_u16(d->spu + at + 2), p = at + 4;
        int done = 0;
        while (p < d->expected && !done) {
            unsigned cmd = d->spu[p++], length;
            switch (cmd) {
                case 0: case 1: case 2: length = 0; break;
                case 3: case 4: length = 2; break;
                case 5: length = 6; break;
                case 6: length = 4; break;
                case 7:
                    if (p + 2 > d->expected) return 0;
                    length = dvd_u16(d->spu + p);
                    if (length < 2) return 0;
                    break;
                case 255: done = 1; length = 0; break;
                default: d->spu_error = (int)cmd; return 0;
            }
            if (p + length > d->expected) return 0;
            if (cmd == 3) d->color = dvd_u16(d->spu + p);
            if (cmd == 4) d->alpha = dvd_u16(d->spu + p);
            if (cmd == 5) {
                d->sx = d->spu[p] * 16 + (d->spu[p+1] >> 4);
                d->ex = (d->spu[p+1] & 15) * 256 + d->spu[p+2];
                d->sy = d->spu[p+3] * 16 + (d->spu[p+4] >> 4);
                d->ey = (d->spu[p+4] & 15) * 256 + d->spu[p+5]; area = 1;
            }
            if (cmd == 6) { fields[0] = dvd_u16(d->spu+p); fields[1] = dvd_u16(d->spu+p+2); offsets = 1; }
            p += length;
        }
        if (!done) return 0;
        if (next == at) break;
        if (next <= at) return 0;
        at = next;
    }
    if (!area || !offsets || d->sx > d->ex || d->sy > d->ey ||
        d->ex >= d->width || d->ey >= d->height || fields[0] < 4 || fields[1] < 4 ||
        fields[0] >= control || fields[1] >= control) return 0;
    memset(d->indices, 0, sizeof(d->indices));
    unsigned end0 = fields[0] < fields[1] ? fields[1] : control;
    unsigned end1 = fields[1] < fields[0] ? fields[0] : control;
    int decoded = dvd_spu_field(d, fields[0], end0, 0) && dvd_spu_field(d, fields[1], end1, 1);
    if (decoded) d->spu_error = 0;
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

static void dvd_menu_highlight(struct dvd_menu *d) {
    pci_t *pci = dvd_dvdnav_get_current_nav_pci(d->nav);
    int32_t button = 0;
    dvdnav_highlight_area_t highlight = {0};
    int active = d->have_bitmap && pci && (pci->hli.hl_gi.btn_ns & 63) &&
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

static void dvd_menu_spu(struct dvd_menu *d, const uint8_t *p, unsigned length) {
    if (!length) return;
    if (!d->used) {
        if (length < 4) return;
        d->expected = dvd_u16(p);
        if (d->expected < 4) return;
    }
    if (length > d->expected - d->used) length = d->expected - d->used;
    memcpy(d->spu + d->used, p, length); d->used += length;
    if (d->used == d->expected) {
        d->have_bitmap = dvd_spu_decode(d); d->used = 0;
        if (d->spu_packets++ < 128) {
            pci_t *pci = dvd_dvdnav_get_current_nav_pci(d->nav);
            printf("DVD_MENU_SPU %u %d %d %d %u\n", d->expected, d->have_bitmap, d->spu_error,
                d->spu_stream, pci ? pci->hli.hl_gi.btn_ns & 63u : 0); fflush(stdout);
        }
        dvd_menu_highlight(d);
    }
}

/* Keep PS pack/PES framing. Padding replaces unselected/unsupported audio and SPU so
 * DvdMenuPsExtractor receives only the disc-selected audio track for the current epoch. */
static int dvd_supported_private_audio(unsigned sub) {
    unsigned group = sub & 0xf8u;
    return group == 0x80u || group == 0x88u || group == 0xa0u;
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
                if ((sub & 0xe0) == 0x20 && (int)(sub & 31) == d->spu_stream)
                    dvd_menu_spu(d, bytes+payload+1, at+size-payload-1);
                int keep = 0;
                if (dvd_supported_private_audio(sub) &&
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
            if (id <= 0xc7 && (int)(id & 31) == d->audio_stream &&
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

static void dvd_menu_dispatch(struct dvd_menu *d, struct menu_input input) {
    if (input.key < 0) return;
    int result = 0;
    if (menu_input_live(input.deadline_ns) && !atomic_load(&menu_stop)) {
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
            default: break; /* No invented color/seek/track mapping. */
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

static int dvd_menu_main(const char *root, struct range_transport *source, const char *directory) {
    if (!dvd_api(root)) { printf("DVD_MENU_API 0\n"); fflush(stdout); return 140; }
    struct dvd_menu *d = calloc(1, sizeof(*d));
    if (!d) return 141;
    d->source = source; d->audio_stream = d->spu_stream = d->audio_pid = d->audio_sub = -1;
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
    printf("DVD_MENU_OPEN 1\n"); fflush(stdout);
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
                if (d->resume_pending) { out.event = BD_EVENT_DISCONTINUITY; d->resume_pending = 0; }
                dvd_menu_filter(d, bytes, (unsigned)length);
                count = length; break;
            case DVDNAV_VTS_CHANGE: case DVDNAV_HOP_CHANNEL: {
                d->used = d->have_bitmap = d->still = d->waiting = d->stopped = d->resume_pending = 0;
                d->audio_pid = d->audio_sub = -1;
                dvd_dvdnav_get_video_resolution(d->nav, &d->width, &d->height);
                if (!d->width || d->width > 720 || !d->height || d->height > 576) { result = 145; break; }
                out.event = BD_EVENT_DISCONTINUITY;
                pthread_mutex_lock(&menu_lock); menu_close_plane(&menu_planes[1]); pthread_mutex_unlock(&menu_lock);
                break;
            }
            case DVDNAV_SPU_STREAM_CHANGE:
                if (length >= (int)sizeof(dvdnav_spu_stream_change_event_t)) {
                    dvdnav_spu_stream_change_event_t change; memcpy(&change, bytes, sizeof(change));
                    d->spu_stream = change.physical_wide & 31; d->used = d->have_bitmap = 0;
                    printf("DVD_MENU_SPU_STREAM %d %d %d\n", change.physical_wide,
                        change.physical_letterbox, change.physical_pan_scan); fflush(stdout);
                } break;
            case DVDNAV_AUDIO_STREAM_CHANGE:
                if (length >= (int)sizeof(dvdnav_audio_stream_change_event_t)) {
                    dvdnav_audio_stream_change_event_t change; memcpy(&change, bytes, sizeof(change));
                    if (d->audio_pid >= 0 && change.physical != d->audio_stream)
                        out.event = BD_EVENT_DISCONTINUITY;
                    d->audio_stream = change.physical; d->audio_pid = d->audio_sub = -1;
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
        /* A selected VM register does not imply audio exists in a silent still.
         * Advertise the audio stream ID only after its selected PES is actually present. */
        if (!menu_stream_put_audio(&out, bytes, count, d->audio_pid)) { result = 146; break; }
    }
    atomic_store(&menu_running, 0);
    printf("DVD_MENU_RESULT %d %d %d\n", result, event, length); fflush(stdout);
    dvd_dvdnav_close(d->nav); free(d);
    return result;
}
