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
    memset(d, 0, sizeof(*d)); d->audio_stream = 0; d->spu_stream = -1;
    uint8_t pes[] = {0,0,1,0xbd,0,8,0x80,0,0,0x80,0,0,0,0};
    assert(!d->audio_seen);
    dvd_menu_filter(d, pes, sizeof(pes)); assert(d->audio_seen == 1 && pes[3] == 0xbd);
    d->audio_seen = 0; pes[3] = 0xbd; pes[9] = 0x89;
    dvd_menu_filter(d, pes, sizeof(pes)); assert(!d->audio_seen && pes[3] == 0xbe);
    pes[3] = 0xbd; pes[9] = 0x88;
    dvd_menu_filter(d, pes, sizeof(pes)); assert(d->audio_seen == -1);
    *d = fixture(); assert(dvd_spu_decode(d));
    for (int x = 0; x < 4; x++) { assert(d->indices[x] == 1); assert(d->indices[x+4] == 2); }
    *d = fixture(); d->spu[4] = 0xf1; assert(!dvd_spu_decode(d)); /* run > row */
    *d = fixture(); d->spu[4] = 0; assert(!dvd_spu_decode(d)); /* truncated extended run */
    *d = fixture(); d->spu[23] = 2; assert(!dvd_spu_decode(d)); /* y outside canvas */
    *d = fixture(); d->expected = 29; assert(!dvd_spu_decode(d)); /* missing command end */
    *d = fixture(); d->spu[5] = 0; assert(!dvd_spu_decode(d)); /* truncated second field */
    *d = fixture(); d->spu[11] = 7; assert(!dvd_spu_decode(d)); /* unsupported color command */
    assert(dvd_argb(0x108080, 0) == 0);
    assert(dvd_argb(0xeb8080, 15) == 0xffffffffu);
    memset(d, 0, sizeof(*d)); d->width = 4; d->height = 2; d->ex = 3; d->ey = 1;
    d->have_bitmap = 1; d->clut[1] = 0xeb8080; test_pci.hli.hl_gi.btn_ns = 1;
    dvd_dvdnav_get_current_nav_pci = test_dvd_pci;
    dvd_dvdnav_get_current_highlight = test_dvd_button;
    dvd_dvdnav_get_highlight_area = test_dvd_area;
    dvd_menu_highlight(d);
    assert(highlight_mode == 0 && menu_planes[1].visible[0] == 0xffffffffu);
    pthread_mutex_lock(&menu_lock); menu_close_plane(&menu_planes[1]); pthread_mutex_unlock(&menu_lock);
    /* No expired/unsupported request may execute a navigation operation. */
    atomic_store(&menu_stop, 0);
    dvd_menu_dispatch(d, (struct menu_input){.key = 4, .deadline_ns = 0});
    assert(atomic_load(&menu_key_result) == 0);
    free(d);
    puts("PASS: DVD SPU bounds, original pixels/colors, expired input");
    return 0;
}
