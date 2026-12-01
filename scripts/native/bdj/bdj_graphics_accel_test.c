/* Standalone C regression tests for native BDGraphicsBase software rasterization. */
#define BDJ_GRAPHICS_ACCEL_CORE_ONLY 1
#include "bdj_graphics_accel.inc"
#include <assert.h>
#include <stdio.h>

static uint32_t ref_alpha_blend(uint32_t dest, uint32_t src) {
    uint32_t As = src >> 24;
    if (As == 0) return dest;
    if (As == 255) return src;
    uint32_t Ad = dest >> 24;
    if (Ad == 0) return src;
    uint32_t R = ((src >> 16) & 255) * As * 255;
    uint32_t G = ((src >> 8) & 255) * As * 255;
    uint32_t B = (src & 255) * As * 255;
    Ad = Ad * (255 - As);
    As = As * 255 + Ad;
    R = (R + ((dest >> 16) & 255) * Ad) / As;
    G = (G + ((dest >> 8) & 255) * Ad) / As;
    B = (B + (dest & 255) * Ad) / As;
    if (R > 255) R = 255;
    if (G > 255) G = 255;
    if (B > 255) B = 255;
    Ad = As / 255;
    if (Ad > 255) Ad = 255;
    return (Ad << 24) | (R << 16) | (G << 8) | B;
}

int main(void) {
    /* 1. Exact Porter-Duff SRC_OVER parity across opaque, transparent and semi-transparent inputs. */
    const uint32_t colors[] = {
        0x00000000u, 0x00112233u, 0x80ff0080u, 0x4020a0f0u, 0xc0fefedcu, 0xff123456u, 0xffffffffu
    };
    for (size_t i = 0; i < sizeof(colors) / sizeof(colors[0]); i++) {
        for (size_t j = 0; j < sizeof(colors) / sizeof(colors[0]); j++) {
            assert(bdj_alpha_blend(colors[i], colors[j]) == ref_alpha_blend(colors[i], colors[j]));
        }
    }

    /* 2. fillRect: CLEAR, SRC, SRC_OVER with alpha, XOR, and out-of-bounds clip safety. */
    uint32_t dst[16];
    memset(dst, 0, sizeof(dst));
    bdj_gfx_fill_rect(dst, 16, 4, 4, -1, -1, 3, 3, 0xff204060u, BDJ_RULE_SRC, 1.0f, 0, 0);
    assert(dst[0] == 0xff204060u && dst[1] == 0xff204060u && dst[2] == 0u);
    assert(dst[4] == 0xff204060u && dst[5] == 0xff204060u && dst[8] == 0u);

    bdj_gfx_fill_rect(dst, 16, 4, 4, 1, 1, 2, 2, 0xff80c040u, BDJ_RULE_SRC_OVER, 0.5f, 0, 0);
    uint32_t half = bdj_apply_composite(0xff80c040u, 0.5f);
    assert(dst[5] == ref_alpha_blend(0xff204060u, half));
    assert(dst[6] == half); /* Ad == 0 fast path */

    bdj_gfx_fill_rect(dst, 16, 4, 4, 0, 0, 1, 1, 0x00ff00ffu, BDJ_RULE_SRC, 1.0f, 1, 0x000f0f0fu);
    assert(dst[0] == (0xff204060u ^ 0x000f0f0fu ^ 0x00ff00ffu));

    bdj_gfx_fill_rect(dst, 16, 4, 4, 0, 0, 4, 4, 0xffffffffu, BDJ_RULE_CLEAR, 1.0f, 0, 0);
    for (int i = 0; i < 16; i++) assert(dst[i] == 0u);

    /* 3. blitRect: flipX, flipY, negative source offset clamping, and clip intersection. */
    uint32_t src[4] = { 0xff110000u, 0xff220000u, 0x80330000u, 0x00440000u };
    bdj_gfx_fill_rect(dst, 16, 4, 4, 0, 0, 4, 4, 0xff000080u, BDJ_RULE_SRC, 1.0f, 0, 0);
    bdj_gfx_blit_rect(dst, 16, 4, 4, 1, 1, 2, 2, 0, 0, 4, 4,
                      src, 4, 2, 0, 0, 1, 1, BDJ_RULE_SRC_OVER, 1.0f, 0, 0);
    /* flipY: row 0 -> dst_y=2, row 1 -> dst_y=1; flipX swaps within row. */
    assert(dst[2 * 4 + 1] == 0xff220000u);
    assert(dst[2 * 4 + 2] == 0xff110000u);
    assert(dst[1 * 4 + 1] == 0xff000080u); /* src[3] has alpha 0 -> dest preserved */
    assert(dst[1 * 4 + 2] == ref_alpha_blend(0xff000080u, 0x80330000u));

    /* Out-of-bounds negative src offset must clamp without reading before src[0]. */
    bdj_gfx_blit_rect(dst, 16, 4, 4, 0, 0, 4, 4, 0, 0, 4, 4,
                      src, 4, 2, -2, -2, 0, 0, BDJ_RULE_SRC, 1.0f, 0, 0);

    /* 4. blitScaleBilinear: 2x2 -> 4x4 + 1x1 solid fast path + 1D strip. */
    memset(dst, 0, sizeof(dst));
    uint32_t quad[4] = { 0xffff0000u, 0xff00ff00u, 0xff0000ffu, 0xffffffffu };
    bdj_gfx_blit_scale_bilinear(dst, 16, 4, 4, 0, 0, 4, 4, 0, 0, 4, 4,
                                quad, 4, 0, 2, 2, 2, 0, 0, BDJ_RULE_SRC, 1.0f, 0, 0);
    assert(dst[0] == 0xffff0000u);
    assert((dst[1] >> 24) == 0xffu);
    assert((dst[15] >> 24) == 0xffu);

    memset(dst, 0, sizeof(dst));
    bdj_gfx_blit_scale_bilinear(dst, 16, 4, 4, 1, 1, 2, 2, 0, 0, 4, 4,
                                quad, 4, 2, 2, 1, 1, 0, 0, BDJ_RULE_SRC, 1.0f, 0, 0);
    assert(dst[5] == 0xff0000ffu && dst[6] == 0xff0000ffu && dst[9] == 0xff0000ffu && dst[10] == 0xff0000ffu);

    /* 5. Glyph blend with clipping and dirty rect output. */
    memset(dst, 0, sizeof(dst));
    const uint8_t glyph[4] = { 0, 255, 128, 64 };
    int dirty[4] = {0, 0, 0, 0};
    assert(bdj_gfx_blend_glyph(dst, 16, 4, 4, 1, 1, glyph, 2, 2, 2, 0, 0, 3, 3,
                               0xffff8040u, BDJ_RULE_SRC_OVER, 1.0f, 0, 0, dirty));
    assert(dirty[0] == 1 && dirty[1] == 1 && dirty[2] == 3 && dirty[3] == 3);
    assert(dst[5] == 0u);
    assert(dst[6] == 0xffff8040u);
    assert(dst[9] == 0x80ff8040u);
    assert(dst[10] == 0x40ff8040u);

    puts("PASS: BDGraphicsBase native rasterization parity and bounds");
    return 0;
}
