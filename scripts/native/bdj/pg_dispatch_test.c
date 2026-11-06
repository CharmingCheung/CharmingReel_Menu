/* Original one-pixel PGS fixture. Link the actual locked libbluray objects:
 * a standard PID and an STN-selected PID outside the legacy range must decode
 * the same composition. No media, accounts or third-party subtitle text. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "libbluray/register.h"
#include "libbluray/decoders/graphics_controller.h"
#include "libbluray/decoders/overlay.h"

struct evidence { unsigned draws, flushes; int64_t pts; };
static void overlay(void *opaque, const BD_OVERLAY *event) {
    struct evidence *e = opaque;
    if (!event) return;
    if (event->cmd == BD_OVERLAY_DRAW) {
        assert(event->plane == 0 && event->w == 1 && event->h == 1);
        assert(event->palette && event->palette[1].T == 255 && event->img);
        assert(event->palette[1].Y == 235 && event->palette[1].Cr == 128 && event->palette[1].Cb == 128);
        assert(event->img[0].len == 1 && event->img[0].color == 1);
        e->draws++;
    }
    if (event->cmd == BD_OVERLAY_FLUSH) { e->flushes++; e->pts = event->pts; }
}

static void fixture(uint8_t *unit, unsigned pid) {
    static const uint8_t segments[] = {
        /* PCS: 1920x1080, epoch start, one object at (10,20). */
        0x16,0,19, 7,128,4,56,0x10, 0,0,0x80,0,0,1, 0,0,0,0,0,10,0,20,
        /* WDS: one 1x1 window. */
        0x17,0,10, 1,0,0,10,0,20,0,1,0,1,
        /* PDS: opaque neutral white, palette entry 1. */
        0x14,0,7, 0,0,1,235,128,128,255,
        /* ODS: complete 1x1 object, one pixel and EOL. */
        0x15,0,14, 0,0,0,0xc0,0,0,7,0,1,0,1,1,0,0,
        0x80,0,0,
    };
    memset(unit, 0xff, 6144);
    for (unsigned i = 0; i < 32; i++) {
        uint8_t *p = unit + i * 192;
        memset(p, 0, 4); p[4] = 0x47; p[5] = 0x1f; p[6] = 0xff; p[7] = 0x10;
    }
    /* Blu-ray puts each PGS segment in its own PES. Exact-length payloads
     * use adaptation padding, rather than subtitle-byte stuffing. */
    unsigned packet = 0;
    for (unsigned offset = 0; offset < sizeof(segments); packet++) {
        unsigned size = 3 + ((unsigned)segments[offset + 1] << 8) + segments[offset + 2];
        assert(offset + size <= sizeof(segments) && size + 14 < 183);
        uint8_t *ts = unit + packet * 192 + 4;
        ts[1] = 0x40 | (pid >> 8); ts[2] = pid & 0xff;
        ts[3] = 0x30 | packet; ts[4] = 183 - (14 + size); ts[5] = 0;
        uint8_t *pes = ts + 5 + ts[4];
        const unsigned length = size + 8;
        const uint8_t header[] = {0,0,1,0xbd,length >> 8,length & 0xff,0x80,0x80,5,
                                 0x21,0,5,0xbf,0x21}; /* 90000 ticks */
        memcpy(pes, header, sizeof(header));
        memcpy(pes + sizeof(header), segments + offset, size);
        offset += size;
    }
}

static void check(unsigned pid, int typed, unsigned expected) {
    uint8_t unit[6144]; fixture(unit, pid);
    struct evidence e = {0};
    BD_REGISTERS *regs = bd_registers_init(); assert(regs);
    bd_psr_write(regs, PSR_PG_STREAM, 0x80000001u);
    GRAPHICS_CONTROLLER *gc = gc_init(regs, &e, overlay); assert(gc);
    int decoded = typed ? gc_decode_pg_ts(gc, pid, unit, 1, -1) : gc_decode_ts(gc, pid, unit, 1, -1);
    assert(decoded == (expected ? 1 : -1));
    if (decoded > 0) gc_run(gc, GC_CTRL_PG_UPDATE, 0, NULL);
    assert(e.draws == expected && e.flushes == expected);
    if (expected) assert(e.pts == 90000);
    gc_free(&gc); bd_registers_free(regs);
}

int main(void) {
    check(0x1200, 0, 1);
    check(0x1200, 1, 1);
    check(0x12a0, 0, 0); /* Original PID-based dispatch cannot decode this. */
    check(0x12a0, 1, 1); /* STN-validated PGS must reach the real decoder. */
    assert(gc_decode_pg_ts(NULL, 0x12a0, NULL, 0, -1) == -1);
    puts("PASS: actual PG decoder, standard/nonlegacy PID, identical pixels/PTS, unchanged legacy dispatch");
}
