/* Original bounded SPU fixture, not media from a real DVD. */
#include "android_host_probe.c"
#include <assert.h>

static pci_t test_pci;
static int highlight_mode = -1;
static pci_t *test_dvd_pci(dvdnav_t *nav) { (void)nav; return &test_pci; }
static dvdnav_status_t test_dvd_button(dvdnav_t *nav, int32_t *button) { (void)nav; *button = 1; return 1; }
static dvdnav_status_t test_dvd_area(pci_t *pci, int32_t button, int32_t mode, dvdnav_highlight_area_t *area) {
    (void)pci; (void)button; highlight_mode = mode;
    *area = (dvdnav_highlight_area_t){.ex = 3, .ey = 1, .palette = mode == 0 ? 0x1111ffffu : 0};
    return 1;
}

static struct dvd_menu fixture(void) {
    struct dvd_menu d = {.width = 4, .height = 2, .expected = 30};
    const uint8_t packet[] = {
        0,30,0,6, 0x11,0x12, /* Four color-1 pixels, then four color-2 pixels. */
        0,0,0,6, 0, /* Forced start; self-linked control block. */
        3,0x32,0x10, 4,0xff,0xf0,
        5,0,0,3,0,0,1, /* Bounds x=0..3, y=0..1. */
        6,0,4,0,5,255
    };
    memcpy(d.spu, packet, sizeof(packet));
    return d;
}

int main(void) {
    struct range_transport *source = calloc(1, sizeof(*source)); assert(source);
    source->fd = -1; source->size = source->window_length = RANGE_WINDOW_BYTES;
    for (unsigned i = 0; i < RANGE_WINDOW_BYTES; i++) source->window[i] = (uint8_t)i;
    struct dvd_menu *reader = calloc(1, sizeof(*reader)); assert(reader); reader->source = source;
    uint8_t bytes[32];
    assert(!dvd_menu_seek(reader, 7) && dvd_menu_read(reader, bytes, 31) == 31 && reader->position == 38);
    for (unsigned i = 0; i < 31; i++) assert(bytes[i] == (uint8_t)(i+7));
    assert(!dvd_menu_seek(reader, 2040) && dvd_menu_read(reader, bytes, 32) == 32);
    for (unsigned i = 0; i < 32; i++) assert(bytes[i] == (uint8_t)(i+2040));
    assert(!dvd_menu_seek(reader, source->size) && dvd_menu_read(reader, bytes, 1) == -1);
    assert(dvd_menu_seek(reader, source->size+1) == -1);
    free(reader); free(source);
    struct dvd_menu *d = malloc(sizeof(*d)); assert(d);
    memset(d, 0, sizeof(*d)); d->audio_stream = 0; d->spu_stream = -1; d->audio_pid = d->audio_sub = -1;
    uint8_t pes[] = {0,0,1,0xbd,0,8,0x80,0,0,0x80,0,0,0,0};
    assert(d->audio_pid == -1);
    dvd_menu_filter(d, pes, sizeof(pes)); assert(d->audio_pid == 0xbd && d->audio_sub == 0x80 && pes[3] == 0xbd);
    /* Conflicting private codec in the same epoch is padded rather than mixed. */
    pes[3] = 0xbd; pes[9] = 0x88;
    dvd_menu_filter(d, pes, sizeof(pes)); assert(d->audio_pid == 0xbd && d->audio_sub == 0x80 && pes[3] == 0xbe);
    /* Unselected private stream is padded. */
    d->audio_pid = d->audio_sub = -1; pes[3] = 0xbd; pes[9] = 0x89;
    dvd_menu_filter(d, pes, sizeof(pes)); assert(d->audio_pid == -1 && pes[3] == 0xbe);
    /* DTS (0x88) and LPCM (0xa0) private streams are preserved. */
    d->audio_pid = d->audio_sub = -1; pes[3] = 0xbd; pes[9] = 0x88;
    dvd_menu_filter(d, pes, sizeof(pes)); assert(d->audio_pid == 0xbd && d->audio_sub == 0x88 && pes[3] == 0xbd);
    d->audio_pid = d->audio_sub = -1; pes[3] = 0xbd; pes[9] = 0xa0;
    dvd_menu_filter(d, pes, sizeof(pes)); assert(d->audio_pid == 0xbd && d->audio_sub == 0xa0 && pes[3] == 0xbd);
    /* Unsupported private audio (SDDS 0x90) is padded cleanly without aborting. */
    d->audio_pid = d->audio_sub = -1; pes[3] = 0xbd; pes[9] = 0x90;
    dvd_menu_filter(d, pes, sizeof(pes)); assert(d->audio_pid == -1 && pes[3] == 0xbe);
    /* MPEG audio (0xc0..0xc7) keeps selected track and pads unselected tracks. */
    uint8_t mpeg_pes[] = {0,0,1,0xc0,0,6,0x80,0,0,0xff,0xfd,0x00};
    d->audio_pid = d->audio_sub = -1;
    dvd_menu_filter(d, mpeg_pes, sizeof(mpeg_pes)); assert(d->audio_pid == 0xc0 && mpeg_pes[3] == 0xc0);
    mpeg_pes[3] = 0xc1;
    dvd_menu_filter(d, mpeg_pes, sizeof(mpeg_pes)); assert(d->audio_pid == 0xc0 && mpeg_pes[3] == 0xbe);
    *d = fixture(); assert(dvd_spu_decode(d));
    for (int x = 0; x < 4; x++) { assert(d->indices[x] == 1); assert(d->indices[x+4] == 2); }
    *d = fixture(); d->spu[4] = 0xf1; assert(!dvd_spu_decode(d)); /* run > row */
    *d = fixture(); d->spu[4] = 0; assert(!dvd_spu_decode(d)); /* truncated extended run */
    *d = fixture(); d->spu[21] = 0; d->spu[22] = 0x20; d->spu[23] = 2; assert(!dvd_spu_decode(d)); /* sy outside canvas */
    /* Shifted subtitle rect extending past bottom edge clips cleanly without overflow (common on NTSC DVDs). */
    *d = fixture(); d->spu[21] = 0; d->spu[22] = 0x10; d->spu[23] = 2; /* sy=1, ey=2 on 4x2 */
    assert(dvd_spu_decode(d) && d->sy == 1 && d->ey == 1 && d->indices[4] == 1 && d->indices[0] == 0);
    *d = fixture(); d->expected = 29; assert(!dvd_spu_decode(d)); /* missing command end */
    *d = fixture(); d->spu[5] = 0; assert(!dvd_spu_decode(d)); /* truncated second field */
    *d = fixture(); d->spu[11] = 8; assert(!dvd_spu_decode(d)); /* unknown command */
    /* CHG_COLCON (cmd 7) skips its big-endian length block cleanly; length < 2 fails. */
    {
        struct dvd_menu colcon = {.width = 4, .height = 2, .expected = 35};
        const uint8_t packet[] = {
            0,35,0,6, 0x11,0x12,
            0,0,0,6, 0,
            7,0,4,0xaa,0xbb,
            3,0x32,0x10, 4,0xff,0xf0,
            5,0,0,3,0,0,1,
            6,0,4,0,5,255
        };
        memcpy(colcon.spu, packet, sizeof(packet));
        assert(dvd_spu_decode(&colcon));
        colcon.spu[13] = 1; /* invalid length < 2 */
        assert(!dvd_spu_decode(&colcon));
    }
    assert(dvd_argb(0x108080, 0) == 0);
    assert(dvd_argb(0xeb8080, 15) == 0xffffffffu);
    memset(d, 0, sizeof(*d)); d->width = 4; d->height = 2; d->ex = 3; d->ey = 1;
    d->have_bitmap = 1; d->clut[1] = 0xeb8080; test_pci.hli.hl_gi.btn_ns = 1;
    dvd_dvdnav_get_current_nav_pci = test_dvd_pci;
    dvd_dvdnav_get_current_highlight = test_dvd_button;
    dvd_dvdnav_get_highlight_area = test_dvd_area;
    atomic_store(&menu_stream_no_menu, 1);
    dvd_menu_highlight(d);
    assert(highlight_mode == 0 && menu_planes[1].visible[0] == 0xffffffffu);
    assert(atomic_load(&menu_stream_no_menu) == 0);
    pthread_mutex_lock(&menu_lock); menu_close_plane(&menu_planes[1]); pthread_mutex_unlock(&menu_lock);
    /* No expired/unsupported request may execute a navigation operation. */
    atomic_store(&menu_stop, 0);
    dvd_menu_dispatch(d, (struct menu_input){.key = 4, .deadline_ns = 0});
    assert(atomic_load(&menu_key_result) == 0);
    /* DVD language mapping converts 2-letter ISO-639-1 to protocol v4 3-letter codes. */
    assert(dvd_lang_iso3(('z' << 8) | 'h') == 0x7a686f);
    assert(dvd_lang_iso3(('e' << 8) | 'n') == 0x656e67);
    assert(dvd_lang_iso3(('j' << 8) | 'a') == 0x6a706e);
    assert(dvd_lang_iso3(0xffffu) == 0);
    /* Feature subtitle SPU with STA_DSP + STP_DSP preserves visible alpha and renders to plane 0. */
    {
        struct dvd_menu sub = {.width = 4, .height = 2, .expected = 36, .spu_enabled = 1, .spu_pts = 90000};
        const uint8_t packet[] = {
            0,36,0,6, 0x11,0x12,
            0,0,0,30, 1, /* STA_DSP at delay 0, next=30 */
            3,0x32,0x10, 4,0xff,0xf0,
            5,0,0,3,0,0,1,
            6,0,4,0,5,255,
            0,100,0,30, 4,0x00,0x00, 2, 255 /* STP_DSP at delay 100 with zero alpha */
        };
        /* Patch packet size/control for exact offsets: seq0 at 6..29 (24 bytes), seq1 at 30..38 (9 bytes) */
        (void)packet;
        sub.expected = 39;
        const uint8_t timed[] = {
            0,39,0,6, 0x11,0x12,
            0,0,0,30, 1,
            3,0x32,0x10, 4,0xff,0xf0,
            5,0,0,3,0,0,1,
            6,0,4,0,5,255,
            0,100,0,30, 4,0x00,0x00, 2, 255
        };
        memcpy(sub.spu, timed, sizeof(timed));
        sub.clut[1] = 0xeb8080; sub.clut[2] = 0xeb8080;
        sub.have_bitmap = dvd_spu_decode(&sub);
        assert(sub.have_bitmap);
        assert(sub.alpha == 0xfff0u);
        assert(sub.spu_has_stop && sub.spu_stop_delay == 100);
        menu_clock_enabled = 1; menu_clock_pts = 90000;
        dvd_menu_present_subtitle(&sub);
        assert(menu_planes[0].w == 4 && menu_planes[0].h == 2 && menu_planes[0].visible[0] == 0xffffffffu);
        menu_clock_pts = 90000 + 100 * 1024;
        pthread_mutex_lock(&menu_lock);
        menu_present_due(&menu_planes[0]);
        assert(menu_planes[0].visible[0] == 0u);
        menu_close_plane(&menu_planes[0]);
        pthread_mutex_unlock(&menu_lock);
        menu_clock_enabled = 0; menu_clock_pts = -1;
    }
    free(d);
    puts("PASS: DVD SPU bounds, original pixels/colors, subtitles, languages, expired input");
    return 0;
}
