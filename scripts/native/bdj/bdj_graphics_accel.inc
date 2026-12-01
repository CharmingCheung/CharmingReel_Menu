/* Original native BD-J 2D software rasterization acceleration for BDGraphicsBase.
 * Matches libbluray BDGraphicsBase.java Porter-Duff composite, XOR, clipping and
 * bilinear resampling semantics while eliminating interpreted per-pixel Java loops. */

#include <stdint.h>
#include <string.h>

#define BDJ_RULE_CLEAR 1
#define BDJ_RULE_SRC 2
#define BDJ_RULE_SRC_OVER 3

static inline uint32_t bdj_apply_composite(uint32_t rgb, float alpha) {
    if (alpha >= 1.0f) return rgb;
    if (alpha <= 0.0f) return rgb & 0x00ffffffu;
    int scaled = (int)((float)(rgb >> 24) * alpha);
    if (scaled < 0) scaled = 0;
    if (scaled > 255) scaled = 255;
    return ((uint32_t)scaled << 24) | (rgb & 0x00ffffffu);
}

static inline uint32_t bdj_alpha_blend(uint32_t dest, uint32_t src) {
    uint32_t as = src >> 24;
    if (as == 0u) return dest;
    if (as == 255u) return src;
    uint32_t ad = dest >> 24;
    if (ad == 0u) return src;
    uint32_t as255 = as * 255u;
    uint32_t ad_w = ad * (255u - as);
    uint32_t out_a_scaled = as255 + ad_w;
    uint32_t r = (((src >> 16) & 255u) * as255 + ((dest >> 16) & 255u) * ad_w) / out_a_scaled;
    uint32_t g = (((src >> 8) & 255u) * as255 + ((dest >> 8) & 255u) * ad_w) / out_a_scaled;
    uint32_t b = ((src & 255u) * as255 + (dest & 255u) * ad_w) / out_a_scaled;
    if (r > 255u) r = 255u;
    if (g > 255u) g = 255u;
    if (b > 255u) b = 255u;
    uint32_t out_a = out_a_scaled / 255u;
    if (out_a > 255u) out_a = 255u;
    return (out_a << 24) | (r << 16) | (g << 8) | b;
}

static inline void bdj_blend_pixel(uint32_t *dst, uint32_t src, int rule, float alpha,
                                   int xor_mode, uint32_t xor_rgb) {
    if (xor_mode) {
        *dst ^= xor_rgb ^ src;
        return;
    }
    switch (rule) {
        case BDJ_RULE_CLEAR:
            *dst = 0u;
            break;
        case BDJ_RULE_SRC:
            *dst = bdj_apply_composite(src, alpha);
            break;
        case BDJ_RULE_SRC_OVER:
            *dst = bdj_alpha_blend(*dst, bdj_apply_composite(src, alpha));
            break;
        default:
            break;
    }
}

static int bdj_clip_bounds(int dst_w, int dst_h, int clip_x, int clip_y, int clip_w, int clip_h,
                           int *out_x0, int *out_y0, int *out_x1, int *out_y1) {
    if (dst_w <= 0 || dst_h <= 0 || clip_w <= 0 || clip_h <= 0) return 0;
    int64_t x0 = clip_x > 0 ? (int64_t)clip_x : 0;
    int64_t y0 = clip_y > 0 ? (int64_t)clip_y : 0;
    int64_t x1 = (int64_t)clip_x + (int64_t)clip_w;
    int64_t y1 = (int64_t)clip_y + (int64_t)clip_h;
    if (x1 > (int64_t)dst_w) x1 = (int64_t)dst_w;
    if (y1 > (int64_t)dst_h) y1 = (int64_t)dst_h;
    if (x1 <= x0 || y1 <= y0) return 0;
    *out_x0 = (int)x0;
    *out_y0 = (int)y0;
    *out_x1 = (int)x1;
    *out_y1 = (int)y1;
    return 1;
}

static void bdj_gfx_fill_rect(uint32_t *dst, int dst_len, int dst_w, int dst_h,
                              int x, int y, int w, int h, uint32_t rgb,
                              int rule, float alpha, int xor_mode, uint32_t xor_rgb) {
    if (!dst || dst_len <= 0 || dst_w <= 0 || dst_h <= 0) return;
    if ((int64_t)dst_w * (int64_t)dst_h > (int64_t)dst_len) return;
    int x0, y0, x1, y1;
    if (!bdj_clip_bounds(dst_w, dst_h, x, y, w, h, &x0, &y0, &x1, &y1)) return;
    int cw = x1 - x0;

    if (xor_mode) {
        uint32_t mask = xor_rgb ^ rgb;
        for (int row = y0; row < y1; row++) {
            uint32_t *p = dst + (size_t)row * (size_t)dst_w + (size_t)x0;
            for (int i = 0; i < cw; i++) p[i] ^= mask;
        }
        return;
    }

    if (rule == BDJ_RULE_CLEAR) {
        for (int row = y0; row < y1; row++) {
            memset(dst + (size_t)row * (size_t)dst_w + (size_t)x0, 0, (size_t)cw * sizeof(uint32_t));
        }
        return;
    }

    if (rule == BDJ_RULE_SRC) {
        uint32_t c = bdj_apply_composite(rgb, alpha);
        for (int row = y0; row < y1; row++) {
            uint32_t *p = dst + (size_t)row * (size_t)dst_w + (size_t)x0;
            for (int i = 0; i < cw; i++) p[i] = c;
        }
        return;
    }

    if (rule == BDJ_RULE_SRC_OVER) {
        uint32_t c = bdj_apply_composite(rgb, alpha);
        uint32_t as = c >> 24;
        if (as == 0u) return;
        if (as == 255u) {
            for (int row = y0; row < y1; row++) {
                uint32_t *p = dst + (size_t)row * (size_t)dst_w + (size_t)x0;
                for (int i = 0; i < cw; i++) p[i] = c;
            }
            return;
        }
        uint32_t as255 = as * 255u;
        uint32_t inv_as = 255u - as;
        uint32_t sr = ((c >> 16) & 255u) * as255;
        uint32_t sg = ((c >> 8) & 255u) * as255;
        uint32_t sb = (c & 255u) * as255;
        for (int row = y0; row < y1; row++) {
            uint32_t *p = dst + (size_t)row * (size_t)dst_w + (size_t)x0;
            for (int i = 0; i < cw; i++) {
                uint32_t dest = p[i];
                uint32_t ad = dest >> 24;
                if (ad == 0u) {
                    p[i] = c;
                    continue;
                }
                uint32_t ad_w = ad * inv_as;
                uint32_t out_a_scaled = as255 + ad_w;
                uint32_t r = (sr + ((dest >> 16) & 255u) * ad_w) / out_a_scaled;
                uint32_t g = (sg + ((dest >> 8) & 255u) * ad_w) / out_a_scaled;
                uint32_t b = (sb + (dest & 255u) * ad_w) / out_a_scaled;
                if (r > 255u) r = 255u;
                if (g > 255u) g = 255u;
                if (b > 255u) b = 255u;
                uint32_t out_a = out_a_scaled / 255u;
                if (out_a > 255u) out_a = 255u;
                p[i] = (out_a << 24) | (r << 16) | (g << 8) | b;
            }
        }
    }
}

static void bdj_gfx_blit_rect(uint32_t *dst, int dst_len, int dst_w, int dst_h,
                              int dx, int dy, int w, int h,
                              int clip_x, int clip_y, int clip_w, int clip_h,
                              const uint32_t *src, int src_len, int src_stride, int src_x, int src_y,
                              int flip_x, int flip_y, int rule, float alpha,
                              int xor_mode, uint32_t xor_rgb) {
    if (!dst || !src || dst_len <= 0 || src_len <= 0 || dst_w <= 0 || dst_h <= 0 || w <= 0 || h <= 0) return;
    if ((int64_t)dst_w * (int64_t)dst_h > (int64_t)dst_len) return;
    int cx0, cy0, cx1, cy1;
    if (!bdj_clip_bounds(dst_w, dst_h, clip_x, clip_y, clip_w, clip_h, &cx0, &cy0, &cx1, &cy1)) return;
    int full_alpha = alpha >= 1.0f;

    for (int row = 0; row < h; row++) {
        int64_t dst_y = flip_y ? ((int64_t)dy + (int64_t)h - 1 - (int64_t)row) : ((int64_t)dy + (int64_t)row);
        if (dst_y < (int64_t)cy0 || dst_y >= (int64_t)cy1) continue;

        int64_t src_off = (int64_t)(row + src_y) * (int64_t)src_stride + (int64_t)src_x;
        int64_t row_x = (int64_t)dx;
        int64_t len = (int64_t)w;
        if (src_off + len > (int64_t)src_len) len = (int64_t)src_len - src_off;
        if (src_off < 0) {
            len += src_off;
            row_x -= src_off;
            src_off = 0;
        }
        if (len <= 0) continue;

        int64_t x0 = row_x > (int64_t)cx0 ? row_x : (int64_t)cx0;
        int64_t x1 = (row_x + len) < (int64_t)cx1 ? (row_x + len) : (int64_t)cx1;
        if (x1 <= x0) continue;

        src_off += x0 - row_x;
        int count = (int)(x1 - x0);
        if (src_off < 0 || src_off + (int64_t)count > (int64_t)src_len) continue;
        uint32_t *dp = dst + (size_t)dst_y * (size_t)dst_w + (size_t)x0;
        const uint32_t *sp = src + (size_t)src_off;

        if (xor_mode) {
            if (flip_x) {
                for (int i = 0; i < count; i++) dp[count - 1 - i] ^= xor_rgb ^ sp[i];
            } else {
                for (int i = 0; i < count; i++) dp[i] ^= xor_rgb ^ sp[i];
            }
            continue;
        }

        switch (rule) {
            case BDJ_RULE_CLEAR:
                memset(dp, 0, (size_t)count * sizeof(uint32_t));
                break;
            case BDJ_RULE_SRC:
                if (full_alpha && !flip_x) {
                    memcpy(dp, sp, (size_t)count * sizeof(uint32_t));
                } else if (full_alpha) {
                    for (int i = 0; i < count; i++) dp[count - 1 - i] = sp[i];
                } else if (flip_x) {
                    for (int i = 0; i < count; i++) dp[count - 1 - i] = bdj_apply_composite(sp[i], alpha);
                } else {
                    for (int i = 0; i < count; i++) dp[i] = bdj_apply_composite(sp[i], alpha);
                }
                break;
            case BDJ_RULE_SRC_OVER:
                if (full_alpha && !flip_x) {
                    for (int i = 0; i < count; i++) {
                        uint32_t s = sp[i];
                        uint32_t as = s >> 24;
                        if (as == 0u) continue;
                        if (as == 255u) { dp[i] = s; continue; }
                        dp[i] = bdj_alpha_blend(dp[i], s);
                    }
                } else if (full_alpha) {
                    for (int i = 0; i < count; i++) {
                        uint32_t s = sp[i];
                        uint32_t as = s >> 24;
                        if (as == 0u) continue;
                        if (as == 255u) { dp[count - 1 - i] = s; continue; }
                        dp[count - 1 - i] = bdj_alpha_blend(dp[count - 1 - i], s);
                    }
                } else if (flip_x) {
                    for (int i = 0; i < count; i++) {
                        dp[count - 1 - i] = bdj_alpha_blend(dp[count - 1 - i], bdj_apply_composite(sp[i], alpha));
                    }
                } else {
                    for (int i = 0; i < count; i++) {
                        dp[i] = bdj_alpha_blend(dp[i], bdj_apply_composite(sp[i], alpha));
                    }
                }
                break;
            default:
                break;
        }
    }
}

static void bdj_gfx_blit_scale_bilinear(uint32_t *dst, int dst_len, int dst_w, int dst_h,
                                        int dx, int dy, int dw, int dh,
                                        int clip_x, int clip_y, int clip_w, int clip_h,
                                        const uint32_t *src, int src_len, int src_offset,
                                        int scansize, int sw, int sh,
                                        int flip_x, int flip_y, int rule, float alpha,
                                        int xor_mode, uint32_t xor_rgb) {
    if (!dst || !src || dst_len <= 0 || src_len <= 0 || dst_w <= 0 || dst_h <= 0) return;
    if ((int64_t)dst_w * (int64_t)dst_h > (int64_t)dst_len) return;
    if (dw <= 0 || dh <= 0 || sw < 1 || sh < 1 || src_offset < 0 || src_offset >= src_len) return;

    if (sh == 1) {
        if ((int64_t)src_offset + (int64_t)sw > (int64_t)src_len) {
            sw = src_len - src_offset;
        }
    } else {
        if (scansize <= 0) return;
        if ((int64_t)src_offset + (int64_t)scansize * (int64_t)sh > (int64_t)src_len) {
            sh = (int)(((int64_t)src_len - (int64_t)src_offset) / (int64_t)scansize);
        }
    }
    if (sw < 1 || sh < 1) return;

    int cx0, cy0, cx1, cy1;
    if (!bdj_clip_bounds(dst_w, dst_h, clip_x, clip_y, clip_w, clip_h, &cx0, &cy0, &cx1, &cy1)) return;

    int64_t rx0 = (int64_t)dx > (int64_t)cx0 ? (int64_t)dx : (int64_t)cx0;
    int64_t rx1 = ((int64_t)dx + (int64_t)dw) < (int64_t)cx1 ? ((int64_t)dx + (int64_t)dw) : (int64_t)cx1;
    if (rx1 <= rx0) return;

    if (sw == 1 && sh == 1) {
        int64_t ry0 = (int64_t)dy > (int64_t)cy0 ? (int64_t)dy : (int64_t)cy0;
        int64_t ry1 = ((int64_t)dy + (int64_t)dh) < (int64_t)cy1 ? ((int64_t)dy + (int64_t)dh) : (int64_t)cy1;
        if (ry1 > ry0) {
            bdj_gfx_fill_rect(dst, dst_len, dst_w, dst_h, (int)rx0, (int)ry0,
                              (int)(rx1 - rx0), (int)(ry1 - ry0), src[src_offset],
                              rule, alpha, xor_mode, xor_rgb);
        }
        return;
    }

    float x_ratio = sw > 1 ? ((float)(sw - 1)) / (float)dw : 0.0f;
    float y_ratio = sh > 1 ? ((float)(sh - 1)) / (float)dh : 0.0f;
    int span_len = (int)(rx1 - rx0);
    int j_start = (int)(rx0 - (int64_t)dx);

    for (int i = 0; i < dh; i++) {
        int64_t dst_y = flip_y ? ((int64_t)dy + (int64_t)dh - 1 - (int64_t)i) : ((int64_t)dy + (int64_t)i);
        if (dst_y < (int64_t)cy0 || dst_y >= (int64_t)cy1) continue;

        int sy = sh > 1 ? (int)(y_ratio * (float)i) : 0;
        if (sy < 0) sy = 0;
        if (sy >= sh) sy = sh - 1;
        float y_diff = sh > 1 ? (y_ratio * (float)i) - (float)sy : 0.0f;
        int sy1 = (sy + 1 < sh) ? (sy + 1) : sy;
        int64_t row0 = (int64_t)src_offset + (int64_t)sy * (int64_t)scansize;
        int64_t row1 = (int64_t)src_offset + (int64_t)sy1 * (int64_t)scansize;
        uint32_t *dp = dst + (size_t)dst_y * (size_t)dst_w + (size_t)rx0;

        for (int k = 0; k < span_len; k++) {
            int j = j_start + k;
            int sx = sw > 1 ? (int)(x_ratio * (float)j) : 0;
            if (sx < 0) sx = 0;
            if (sx >= sw) sx = sw - 1;
            float x_diff = sw > 1 ? (x_ratio * (float)j) - (float)sx : 0.0f;
            int sx1 = (sx + 1 < sw) ? (sx + 1) : sx;

            int64_t i00 = row0 + (int64_t)sx;
            int64_t i01 = row0 + (int64_t)sx1;
            int64_t i10 = row1 + (int64_t)sx;
            int64_t i11 = row1 + (int64_t)sx1;
            if (i00 < 0 || i11 >= (int64_t)src_len || i01 >= (int64_t)src_len || i10 >= (int64_t)src_len) {
                continue;
            }
            uint32_t a = src[i00];
            uint32_t b = src[i01];
            uint32_t c = src[i10];
            uint32_t d = src[i11];
            uint32_t aA = a >> 24;
            uint32_t bA = b >> 24;
            uint32_t cA = c >> 24;
            uint32_t dA = d >> 24;

            uint32_t pixel = 0u;
            if (aA + bA + cA + dA >= 1u) {
                float aFactor = (1.0f - x_diff) * (1.0f - y_diff) * (float)aA;
                float bFactor = x_diff * (1.0f - y_diff) * (float)bA;
                float cFactor = (1.0f - x_diff) * y_diff * (float)cA;
                float dFactor = x_diff * y_diff * (float)dA;
                float out_alpha = aFactor + bFactor + cFactor + dFactor;
                if (out_alpha > 0.0f) {
                    float blue = ((float)(a & 0xffu) * aFactor + (float)(b & 0xffu) * bFactor +
                                  (float)(c & 0xffu) * cFactor + (float)(d & 0xffu) * dFactor) / out_alpha;
                    float green = ((float)((a >> 8) & 0xffu) * aFactor + (float)((b >> 8) & 0xffu) * bFactor +
                                   (float)((c >> 8) & 0xffu) * cFactor + (float)((d >> 8) & 0xffu) * dFactor) / out_alpha;
                    float red = ((float)((a >> 16) & 0xffu) * aFactor + (float)((b >> 16) & 0xffu) * bFactor +
                                 (float)((c >> 16) & 0xffu) * cFactor + (float)((d >> 16) & 0xffu) * dFactor) / out_alpha;
                    pixel = ((((uint32_t)(int)out_alpha) << 24) & 0xff000000u) |
                            ((((uint32_t)(int)red) << 16) & 0x00ff0000u) |
                            ((((uint32_t)(int)green) << 8) & 0x0000ff00u) |
                            (((uint32_t)(int)blue) & 0x000000ffu);
                }
            }
            int dst_idx = flip_x ? (span_len - 1 - k) : k;
            bdj_blend_pixel(&dp[dst_idx], pixel, rule, alpha, xor_mode, xor_rgb);
        }
    }
}

static int bdj_gfx_blend_glyph(uint32_t *dst, int dst_len, int dst_w, int dst_h,
                               int gx, int gy, const uint8_t *bitmap, int gw, int gh, int pitch,
                               int clip_x, int clip_y, int clip_w, int clip_h,
                               uint32_t rgb, int rule, float alpha, int xor_mode, uint32_t xor_rgb,
                               int *dirty_bounds) {
    if (!dst || !bitmap || dst_len <= 0 || dst_w <= 0 || dst_h <= 0 || gw <= 0 || gh <= 0 || pitch < gw) return 0;
    if ((int64_t)dst_w * (int64_t)dst_h > (int64_t)dst_len) return 0;
    int cx0, cy0, cx1, cy1;
    if (!bdj_clip_bounds(dst_w, dst_h, clip_x, clip_y, clip_w, clip_h, &cx0, &cy0, &cx1, &cy1)) return 0;

    int64_t x0 = (int64_t)gx > (int64_t)cx0 ? (int64_t)gx : (int64_t)cx0;
    int64_t y0 = (int64_t)gy > (int64_t)cy0 ? (int64_t)gy : (int64_t)cy0;
    int64_t x1 = ((int64_t)gx + (int64_t)gw) < (int64_t)cx1 ? ((int64_t)gx + (int64_t)gw) : (int64_t)cx1;
    int64_t y1 = ((int64_t)gy + (int64_t)gh) < (int64_t)cy1 ? ((int64_t)gy + (int64_t)gh) : (int64_t)cy1;
    if (x1 <= x0 || y1 <= y0) return 0;

    uint32_t base_a = rgb >> 24;
    uint32_t base_c = rgb & 0x00ffffffu;
    int skip_zero = !xor_mode && rule == BDJ_RULE_SRC_OVER;

    for (int64_t y = y0; y < y1; y++) {
        const uint8_t *brow = bitmap + (size_t)(y - (int64_t)gy) * (size_t)pitch + (size_t)(x0 - (int64_t)gx);
        uint32_t *drow = dst + (size_t)y * (size_t)dst_w + (size_t)x0;
        int count = (int)(x1 - x0);
        for (int i = 0; i < count; i++) {
            uint32_t cov = brow[i];
            if (skip_zero && cov == 0u) continue;
            uint32_t pixel = (((base_a * cov) / 255u) << 24) | base_c;
            bdj_blend_pixel(&drow[i], pixel, rule, alpha, xor_mode, xor_rgb);
        }
    }

    if (dirty_bounds) {
        if (dirty_bounds[2] <= dirty_bounds[0]) {
            dirty_bounds[0] = (int)x0;
            dirty_bounds[1] = (int)y0;
            dirty_bounds[2] = (int)x1;
            dirty_bounds[3] = (int)y1;
        } else {
            if ((int)x0 < dirty_bounds[0]) dirty_bounds[0] = (int)x0;
            if ((int)y0 < dirty_bounds[1]) dirty_bounds[1] = (int)y0;
            if ((int)x1 > dirty_bounds[2]) dirty_bounds[2] = (int)x1;
            if ((int)y1 > dirty_bounds[3]) dirty_bounds[3] = (int)y1;
        }
    }
    return 1;
}

#ifndef BDJ_GRAPHICS_ACCEL_CORE_ONLY

JNIEXPORT void JNICALL
Java_java_awt_BDGraphics_fillRectN(JNIEnv *env, jobject obj,
                                   jintArray dstArr, jint dstWidth, jint dstHeight,
                                   jint x, jint y, jint w, jint h,
                                   jint rgb, jint rule, jfloat alpha,
                                   jboolean xorMode, jint xorRgb) {
    (void)obj;
    if (!dstArr || w <= 0 || h <= 0 || dstWidth <= 0 || dstHeight <= 0) return;
    jsize dstLen = (*env)->GetArrayLength(env, dstArr);
    uint32_t *dst = (uint32_t *)(*env)->GetPrimitiveArrayCritical(env, dstArr, NULL);
    if (!dst) return;
    bdj_gfx_fill_rect(dst, (int)dstLen, (int)dstWidth, (int)dstHeight,
                      (int)x, (int)y, (int)w, (int)h, (uint32_t)rgb,
                      (int)rule, (float)alpha, xorMode == JNI_TRUE, (uint32_t)xorRgb);
    (*env)->ReleasePrimitiveArrayCritical(env, dstArr, dst, 0);
}

JNIEXPORT jboolean JNICALL
Java_java_awt_BDGraphics_blitRectN(JNIEnv *env, jobject obj,
                                   jintArray dstArr, jint dstWidth, jint dstHeight,
                                   jint dx, jint dy, jint w, jint h,
                                   jint clipX, jint clipY, jint clipW, jint clipH,
                                   jintArray srcArr, jint srcStride, jint srcX, jint srcY,
                                   jboolean flipX, jboolean flipY,
                                   jint rule, jfloat alpha,
                                   jboolean xorMode, jint xorRgb) {
    (void)obj;
    if (!dstArr || !srcArr || w <= 0 || h <= 0 || dstWidth <= 0 || dstHeight <= 0) return JNI_TRUE;
    if ((*env)->IsSameObject(env, dstArr, srcArr)) return JNI_FALSE;
    jsize dstLen = (*env)->GetArrayLength(env, dstArr);
    jsize srcLen = (*env)->GetArrayLength(env, srcArr);
    uint32_t *dst = (uint32_t *)(*env)->GetPrimitiveArrayCritical(env, dstArr, NULL);
    if (!dst) return JNI_FALSE;
    uint32_t *src = (uint32_t *)(*env)->GetPrimitiveArrayCritical(env, srcArr, NULL);
    if (!src) {
        (*env)->ReleasePrimitiveArrayCritical(env, dstArr, dst, JNI_ABORT);
        return JNI_FALSE;
    }
    bdj_gfx_blit_rect(dst, (int)dstLen, (int)dstWidth, (int)dstHeight,
                      (int)dx, (int)dy, (int)w, (int)h,
                      (int)clipX, (int)clipY, (int)clipW, (int)clipH,
                      src, (int)srcLen, (int)srcStride, (int)srcX, (int)srcY,
                      flipX == JNI_TRUE, flipY == JNI_TRUE,
                      (int)rule, (float)alpha, xorMode == JNI_TRUE, (uint32_t)xorRgb);
    (*env)->ReleasePrimitiveArrayCritical(env, srcArr, src, JNI_ABORT);
    (*env)->ReleasePrimitiveArrayCritical(env, dstArr, dst, 0);
    return JNI_TRUE;
}

JNIEXPORT jboolean JNICALL
Java_java_awt_BDGraphics_blitScaleBilinearN(JNIEnv *env, jobject obj,
                                            jintArray dstArr, jint dstWidth, jint dstHeight,
                                            jint dx, jint dy, jint dw, jint dh,
                                            jint clipX, jint clipY, jint clipW, jint clipH,
                                            jintArray srcArr, jint srcOffset, jint srcStride,
                                            jint sw, jint sh,
                                            jboolean flipX, jboolean flipY,
                                            jint rule, jfloat alpha,
                                            jboolean xorMode, jint xorRgb) {
    (void)obj;
    if (!dstArr || !srcArr || dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0 || dstWidth <= 0 || dstHeight <= 0) return JNI_TRUE;
    if ((*env)->IsSameObject(env, dstArr, srcArr)) return JNI_FALSE;
    jsize dstLen = (*env)->GetArrayLength(env, dstArr);
    jsize srcLen = (*env)->GetArrayLength(env, srcArr);
    uint32_t *dst = (uint32_t *)(*env)->GetPrimitiveArrayCritical(env, dstArr, NULL);
    if (!dst) return JNI_FALSE;
    uint32_t *src = (uint32_t *)(*env)->GetPrimitiveArrayCritical(env, srcArr, NULL);
    if (!src) {
        (*env)->ReleasePrimitiveArrayCritical(env, dstArr, dst, JNI_ABORT);
        return JNI_FALSE;
    }
    bdj_gfx_blit_scale_bilinear(dst, (int)dstLen, (int)dstWidth, (int)dstHeight,
                                (int)dx, (int)dy, (int)dw, (int)dh,
                                (int)clipX, (int)clipY, (int)clipW, (int)clipH,
                                src, (int)srcLen, (int)srcOffset, (int)srcStride, (int)sw, (int)sh,
                                flipX == JNI_TRUE, flipY == JNI_TRUE,
                                (int)rule, (float)alpha, xorMode == JNI_TRUE, (uint32_t)xorRgb);
    (*env)->ReleasePrimitiveArrayCritical(env, srcArr, src, JNI_ABORT);
    (*env)->ReleasePrimitiveArrayCritical(env, dstArr, dst, 0);
    return JNI_TRUE;
}

JNIEXPORT jboolean JNICALL
Java_java_awt_BDGraphics_drawStringAccelN(JNIEnv *env, jobject obj,
                                          jlong ftFace, jstring string,
                                          jint x, jint y, jint rgb,
                                          jintArray dstArr, jint dstWidth, jint dstHeight,
                                          jint clipX, jint clipY, jint clipW, jint clipH,
                                          jint rule, jfloat alpha,
                                          jboolean xorMode, jint xorRgb,
                                          jintArray dirtyOut) {
    (void)obj;
#ifdef HAVE_FT2
    FT_Face face = (FT_Face)(intptr_t)ftFace;
    if (!face || !string || !dstArr || dstWidth <= 0 || dstHeight <= 0) return JNI_FALSE;
    jsize length = (*env)->GetStringLength(env, string);
    if (length <= 0) return JNI_FALSE;
    jsize dstLen = (*env)->GetArrayLength(env, dstArr);
    const jchar *chars = (*env)->GetStringChars(env, string, NULL);
    if (!chars) return JNI_FALSE;

    int dirty_bounds[4] = {0, 0, 0, 0};
    int drew = 0;
    for (jsize i = 0; i < length; i++) {
        if (FT_Load_Char(face, chars[i], FT_LOAD_RENDER) == 0) {
            FT_GlyphSlot glyph = face->glyph;
            int gw = (int)glyph->bitmap.width;
            int gh = (int)glyph->bitmap.rows;
            int pitch = glyph->bitmap.pitch;
            if (gw > 0 && gh > 0 && pitch >= gw && glyph->bitmap.buffer) {
                uint32_t *dst = (uint32_t *)(*env)->GetPrimitiveArrayCritical(env, dstArr, NULL);
                if (dst) {
                    drew |= bdj_gfx_blend_glyph(dst, (int)dstLen, (int)dstWidth, (int)dstHeight,
                                                (int)x + glyph->bitmap_left, (int)y - glyph->bitmap_top,
                                                glyph->bitmap.buffer, gw, gh, pitch,
                                                (int)clipX, (int)clipY, (int)clipW, (int)clipH,
                                                (uint32_t)rgb, (int)rule, (float)alpha,
                                                xorMode == JNI_TRUE, (uint32_t)xorRgb, dirty_bounds);
                    (*env)->ReleasePrimitiveArrayCritical(env, dstArr, dst, 0);
                }
            }
            x += (jint)(glyph->metrics.horiAdvance >> 6);
        }
    }
    (*env)->ReleaseStringChars(env, string, chars);

    if (drew && dirtyOut && (*env)->GetArrayLength(env, dirtyOut) >= 4) {
        jint rect[4] = {
            (jint)dirty_bounds[0],
            (jint)dirty_bounds[1],
            (jint)(dirty_bounds[2] - dirty_bounds[0]),
            (jint)(dirty_bounds[3] - dirty_bounds[1]),
        };
        (*env)->SetIntArrayRegion(env, dirtyOut, 0, 4, rect);
        return JNI_TRUE;
    }
    return JNI_FALSE;
#else
    (void)ftFace; (void)string; (void)x; (void)y; (void)rgb;
    (void)dstArr; (void)dstWidth; (void)dstHeight;
    (void)clipX; (void)clipY; (void)clipW; (void)clipH;
    (void)rule; (void)alpha; (void)xorMode; (void)xorRgb; (void)dirtyOut;
    return JNI_FALSE;
#endif
}

#endif /* BDJ_GRAPHICS_ACCEL_CORE_ONLY */
