/* Original HDMV indexed-overlay adapter. libbluray owns callback data; copy it
 * synchronously, retaining neither palette nor reference-counted RLE pointers.
 * Both producers share the same bounded planes and DRAW/FLUSH transaction. */
static unsigned menu_color_clamp(int value) {
    return value < 0 ? 0 : value > 255 ? 255 : (unsigned)value;
}

static uint32_t menu_palette_color(const BD_PG_PALETTE_ENTRY *color, int hd) {
    if (!color->T) return 0;
    int y = 298 * ((int)color->Y - 16);
    int cr = (int)color->Cr - 128, cb = (int)color->Cb - 128;
    /* Limited-range SDR defaults: BT.709 for HD, BT.601 for SD. The overlay
     * API has no matrix field; HDR/custom video matrices require separate work. */
    unsigned r = menu_color_clamp((y + (hd ? 459 : 409) * cr + 128) / 256);
    unsigned g = menu_color_clamp((y - (hd ? 55 : 100) * cb - (hd ? 136 : 208) * cr + 128) / 256);
    unsigned b = menu_color_clamp((y + (hd ? 541 : 516) * cb + 128) / 256);
    return (uint32_t)color->T << 24 | r << 16 | g << 8 | b;
}

static void menu_hdmv_overlay(void *unused, const BD_OVERLAY *event) {
    if (!event) { menu_overlay(unused, NULL); return; }
    if (event->plane > 1) return;
    /* Bounded numeric evidence for the experimental host. Distinguish decoded
     * PG transactions from a selected register with no subtitle output. */
    static unsigned pg_events;
    if (event->plane == 0 && pg_events++ < 128) {
        pthread_mutex_lock(&menu_stream_lock);
        int64_t epoch = menu_epoch, clock = menu_clock_pts;
        pthread_mutex_unlock(&menu_stream_lock);
        printf("BDJ_PG_OVERLAY %u %lld %lld %lld %u %u\n", event->cmd,
               (long long)event->pts, (long long)epoch, (long long)clock, event->w, event->h);
        fflush(stdout);
    }
    if (event->cmd == BD_OVERLAY_INIT || event->cmd == BD_OVERLAY_CLOSE || event->cmd == BD_OVERLAY_FLUSH) {
        BD_ARGB_OVERLAY argb = {.pts = event->pts, .plane = event->plane, .cmd = event->cmd,
            .x = event->x, .y = event->y, .w = event->w, .h = event->h};
        menu_overlay(unused, &argb);
        return;
    }
    /* libbluray's PG renderer sends WIPE followed by this empty-plane hint
     * after each composition. The next FLUSH commits that staged clear at its
     * own PTS. HIDE must neither publish early nor expand a small WIPE to a
     * full-screen future snapshot (which exhausts the paused queue). */
    if (event->cmd == BD_OVERLAY_HIDE) return;
    pthread_mutex_lock(&menu_lock);
    struct menu_plane *p = &menu_planes[event->plane];
    if (!p->staging) { pthread_mutex_unlock(&menu_lock); return; }
    unsigned x = event->x, y = event->y, w = event->w, h = event->h;
    int clear = event->cmd == BD_OVERLAY_CLEAR;
    if (clear) { x = y = 0; w = p->w; h = p->h; }
    if (!w || !h || x > p->w || y > p->h || w > p->w - x || h > p->h - y) {
        pthread_mutex_unlock(&menu_lock); return;
    }
    if (clear || event->cmd == BD_OVERLAY_WIPE) {
        for (unsigned row = 0; row < h; row++)
            memset(p->staging + (size_t)(y + row) * p->w + x, 0, w * sizeof(uint32_t));
    } else if (event->cmd == BD_OVERLAY_DRAW && event->palette && event->img) {
        /* Upstream sends the image even for palette_update_flag. Decode afresh
         * so palette-only animation replaces every affected pixel. Index 255
         * is transparent regardless of its supplied palette alpha. */
        uint32_t palette[256];
        for (unsigned i = 0; i < 255; i++) palette[i] = menu_palette_color(&event->palette[i], p->h > 576);
        palette[255] = 0;
        size_t total = (size_t)w * h, count = 0, runs = 0;
        uint32_t *pixels = malloc(total * sizeof(uint32_t));
        if (!pixels) {
            atomic_store(&menu_error, 9); atomic_store(&menu_stop, 1);
            pthread_mutex_unlock(&menu_lock); return;
        }
        /* libbluray supplies validated RLE without a buffer-length field.
         * Bound work to at most one run/pixel plus one optional EOL/row.
         * Validate the whole rectangle before changing staging. */
        while (count < total && runs < total + h) {
            BD_PG_RLE_ELEM run = event->img[runs++];
            if (!run.len) {
                if (count % w) break;
                continue;
            }
            if (run.color > 255 || run.len > w - count % w) break;
            for (unsigned i = 0; i < run.len; i++) pixels[count++] = palette[run.color];
        }
        if (count != total) {
            free(pixels); atomic_store(&menu_error, 8); atomic_store(&menu_stop, 1);
            pthread_mutex_unlock(&menu_lock); return;
        }
        for (unsigned row = 0; row < h; row++)
            memcpy(p->staging + (size_t)(y + row) * p->w + x, pixels + (size_t)row * w, w * sizeof(uint32_t));
        free(pixels);
    } else { pthread_mutex_unlock(&menu_lock); return; }
    dirty(x, y, w, h, &p->px0, &p->py0, &p->px1, &p->py1, &p->pending);
    pthread_mutex_unlock(&menu_lock);
}
