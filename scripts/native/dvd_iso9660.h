/* Original bounded ISO9660 DVD file lookup for libdvdread's stream backend.
 * Included after DVDReadLBUDF. UDF discs keep their existing implementation.
 * Only ordinary contiguous, non-interleaved VIDEO_TS files are accepted. */
#include <stdint.h>
#include <string.h>

static uint32_t cr_iso_le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}
static uint32_t cr_iso_be32(const uint8_t *p) {
    return (uint32_t)p[3] | (uint32_t)p[2]<<8 | (uint32_t)p[1]<<16 | (uint32_t)p[0]<<24;
}
static int cr_iso_number(const uint8_t *p, uint32_t *out) {
    *out = cr_iso_le32(p); return *out == cr_iso_be32(p+4);
}
static int cr_iso_name(const uint8_t *p, unsigned length, const char *wanted) {
    unsigned n = 0;
    while (n < length && p[n] != ';') n++;
    if (strlen(wanted) != n) return 0;
    for (unsigned i = 0; i < n; i++) {
        unsigned c = p[i];
        if (c >= 'a' && c <= 'z') c -= 'a'-'A';
        if (c != (unsigned char)wanted[i]) return 0;
    }
    return n == length || (length-n == 2 && p[n+1] == '1');
}
static int cr_iso_record(const uint8_t *record, unsigned available, uint32_t volume,
                         uint32_t *extent, uint32_t *length) {
    unsigned size = record[0];
    if (size < 34 || size > available || 33u+record[32] > size || record[1] ||
        record[26] || record[27] || (record[25]&0x80) ||
        !cr_iso_number(record+2, extent) || !cr_iso_number(record+10, length) ||
        !*extent || *extent >= volume || !*length ||
        ((uint64_t)*length+2047)/2048 > volume-*extent) return 0;
    return 1;
}
static int cr_iso_directory(dvd_reader_t *ctx, uint32_t volume, uint32_t directory,
                            uint32_t size, const char *name, int folder,
                            uint32_t *extent, uint32_t *length) {
    if (size > 16u*1024*1024) return 0;
    uint8_t sector[2048];
    int found = 0;
    for (uint32_t block = 0; (uint64_t)block*2048 < size; block++) {
        if (DVDReadLBUDF(ctx, directory+block, 1, sector, 0) != 1) return 0;
        unsigned limit = size-(uint64_t)block*2048 < 2048 ? (unsigned)(size-(uint64_t)block*2048) : 2048;
        for (unsigned p = 0; p < limit && sector[p];) {
            uint32_t start, bytes;
            if (!cr_iso_record(sector+p, limit-p, volume, &start, &bytes)) return 0;
            if (cr_iso_name(sector+p+33, sector[p+32], name)) {
                if (found || !!(sector[p+25]&2) != !!folder) return 0;
                found = 1; *extent = start; *length = bytes;
            }
            p += sector[p];
        }
    }
    return found;
}
static uint32_t cr_iso_find_file(dvd_reader_t *ctx, const char *filename,
                                 uint32_t *filesize, int *iso_only) {
    uint8_t sector[2048], pvd[2048];
    int has_pvd = 0, udf = 0;
    *iso_only = 0;
    /* VRS can follow the ISO terminator, so inspect the bounded VRS window. */
    for (unsigned block = 16; block < 32; block++) {
        if (DVDReadLBUDF(ctx, block, 1, sector, 0) != 1) return 0;
        if (!memcmp(sector+1, "NSR02", 5) || !memcmp(sector+1, "NSR03", 5)) udf = 1;
        if (sector[0] == 1 && !memcmp(sector+1, "CD001", 5) && sector[6] == 1) {
            if (has_pvd) return 0;
            memcpy(pvd, sector, sizeof(pvd)); has_pvd = 1;
        }
    }
    if (udf || !has_pvd) return 0;
    *iso_only = 1; *filesize = 0;
    uint32_t volume, root, root_size, video, video_size, extent, size;
    if (!cr_iso_number(pvd+80, &volume) || !volume ||
        pvd[128] != 0 || pvd[129] != 8 || pvd[130] != 8 || pvd[131] != 0 ||
        !cr_iso_record(pvd+156, 2048-156, volume, &root, &root_size) || !(pvd[181]&2)) return 0;
    if (strncmp(filename, "/VIDEO_TS/", 10)) return 0;
    const char *name = filename+10;
    size_t n = strlen(name);
    if (!n || n > 32 || !strcmp(name, ".") || !strcmp(name, "..")) return 0;
    for (size_t i = 0; i < n; i++) if (!((name[i] >= 'A' && name[i] <= 'Z') ||
        (name[i] >= '0' && name[i] <= '9') || name[i] == '_' || name[i] == '.')) return 0;
    if (!cr_iso_directory(ctx, volume, root, root_size, "VIDEO_TS", 1, &video, &video_size) ||
        !cr_iso_directory(ctx, volume, video, video_size, name, 0, &extent, &size)) return 0;
    *filesize = size; return extent;
}
