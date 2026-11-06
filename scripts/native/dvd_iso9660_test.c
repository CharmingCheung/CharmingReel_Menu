/* Original synthetic ISO directory fixture; no third-party media. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
typedef struct { uint8_t sectors[40][2048]; } dvd_reader_t;
static int DVDReadLBUDF(dvd_reader_t *ctx, uint32_t sector, size_t count, unsigned char *out, int encrypted) {
    (void)encrypted;
    if (count != 1 || sector >= 40) return -1;
    memcpy(out, ctx->sectors[sector], 2048); return 1;
}
#include "dvd_iso9660.h"
static void number(uint8_t *p, uint32_t n) {
    for (unsigned i = 0; i < 4; i++) { p[i] = n >> (i*8); p[4+i] = n >> (24-i*8); }
}
static void record(uint8_t *p, uint32_t extent, uint32_t length, const char *name, int folder) {
    unsigned n = strlen(name);
    memset(p, 0, 64); p[0] = 33+n+(n%2 == 0); p[25] = folder ? 2 : 0;
    number(p+2, extent); number(p+10, length); p[32] = n; memcpy(p+33, name, n);
}
static void fixture(dvd_reader_t *d) {
    memset(d, 0, sizeof(*d)); uint8_t *p = d->sectors[16];
    p[0] = 1; memcpy(p+1, "CD001", 5); p[6] = 1; number(p+80, 40);
    p[129] = p[130] = 8;
    record(p+156, 20, 2048, "R", 1);
    record(d->sectors[20], 21, 2048, "VIDEO_TS", 1);
    record(d->sectors[21], 27, 4096, "VIDEO_TS.IFO;1", 0);
}
int main(void) {
    dvd_reader_t *d = malloc(sizeof(*d)); assert(d);
    uint32_t length = 0; int only;
    fixture(d); assert(cr_iso_find_file(d, "/VIDEO_TS/VIDEO_TS.IFO", &length, &only) == 27 && length == 4096 && only);
    memcpy(d->sectors[19]+1, "NSR02", 5);
    assert(!cr_iso_find_file(d, "/VIDEO_TS/VIDEO_TS.IFO", &length, &only) && !only);
    fixture(d); d->sectors[21][6] ^= 1;
    assert(!cr_iso_find_file(d, "/VIDEO_TS/VIDEO_TS.IFO", &length, &only) && only);
    fixture(d); number(d->sectors[21]+10, 30*2048);
    assert(!cr_iso_find_file(d, "/VIDEO_TS/VIDEO_TS.IFO", &length, &only));
    fixture(d); d->sectors[21][25] = 128;
    assert(!cr_iso_find_file(d, "/VIDEO_TS/VIDEO_TS.IFO", &length, &only));
    fixture(d); d->sectors[21][0] = 34;
    assert(!cr_iso_find_file(d, "/VIDEO_TS/VIDEO_TS.IFO", &length, &only));
    fixture(d); d->sectors[21][26] = 1;
    assert(!cr_iso_find_file(d, "/VIDEO_TS/VIDEO_TS.IFO", &length, &only));
    fixture(d); assert(!cr_iso_find_file(d, "/VIDEO_TS/../VIDEO_TS.IFO", &length, &only));
    fixture(d); record(d->sectors[21]+d->sectors[21][0], 28, 4096, "VIDEO_TS.IFO;1", 0);
    assert(!cr_iso_find_file(d, "/VIDEO_TS/VIDEO_TS.IFO", &length, &only));
    free(d); puts("PASS: ISO9660 lookup, UDF isolation, bounds/endian/multi-extent/interleave/duplicate rejection");
    return 0;
}
