// SPDX-License-Identifier: Apache-2.0

#include "private/music_jpeg.h"

#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#ifdef RAYLIB_LITE_GAME_NATIVE
#include "esp_heap_caps.h"
#include "esp_jpeg_dec.h"
#include "esp_log.h"
static const char *TAG = "music_jpeg";
#endif

static uint16_t *alloc_rgb565(size_t pixel_count)
{
#ifdef RAYLIB_LITE_GAME_NATIVE
    size_t bytes = pixel_count * sizeof(uint16_t);
    return heap_caps_aligned_alloc(16, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    return calloc(pixel_count, sizeof(uint16_t));
#endif
}

static inline uint16_t pack_rgb565(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((uint16_t)(r >> 3) << 11) | ((uint16_t)(g >> 2) << 5) | (uint16_t)(b >> 3));
}

#ifdef RAYLIB_LITE_GAME_NATIVE
esp_err_t music_jpeg_decode_rgb565(const uint8_t *jpeg_data,
                                   size_t jpeg_size,
                                   music_rgb565_tex_t *out)
{
    if (!jpeg_data || jpeg_size < 4u || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));

    jpeg_dec_config_t cfg = DEFAULT_JPEG_DEC_CONFIG();
    cfg.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;

    jpeg_dec_handle_t dec = NULL;
    if (jpeg_dec_open(&cfg, &dec) != JPEG_ERR_OK || !dec) {
        return ESP_FAIL;
    }

    jpeg_dec_io_t io = {
        .inbuf = (uint8_t *)jpeg_data,
        .inbuf_len = (int)jpeg_size,
    };
    jpeg_dec_header_info_t info = {0};
    jpeg_error_t jerr = jpeg_dec_parse_header(dec, &io, &info);
    if (jerr != JPEG_ERR_OK || info.width == 0 || info.height == 0 ||
        info.width > 512 || info.height > 512) {
        ESP_LOGW(TAG, "jpeg header parse failed (err=%d w=%u h=%u)",
                 (int)jerr, (unsigned)info.width, (unsigned)info.height);
        jpeg_dec_close(dec);
        return ESP_ERR_INVALID_ARG;
    }

    int out_len = 0;
    if (jpeg_dec_get_outbuf_len(dec, &out_len) != JPEG_ERR_OK || out_len <= 0) {
        jpeg_dec_close(dec);
        return ESP_FAIL;
    }

    uint8_t *buf = heap_caps_aligned_alloc(
        16, (size_t)out_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        jpeg_dec_close(dec);
        return ESP_ERR_NO_MEM;
    }

    io.outbuf = buf;
    jerr = jpeg_dec_process(dec, &io);
    jpeg_dec_close(dec);
    if (jerr != JPEG_ERR_OK) {
        ESP_LOGW(TAG, "jpeg_dec_process failed (err=%d)", (int)jerr);
        heap_caps_free(buf);
        return ESP_FAIL;
    }

    out->pixels = (uint16_t *)buf;
    out->width = info.width;
    out->height = info.height;
    return ESP_OK;
}
#endif

bool music_bake_vinyl_disc(const music_rgb565_tex_t *cover, music_rgb565_tex_t *out_disc)
{
    if (!cover || !cover->pixels || cover->width == 0 || cover->height == 0 || !out_disc) {
        return false;
    }
    /* 156x156 has max corner radius 78*sqrt(2)=110.3px, staying 100% inside the 120px vinyl disc! */
    const uint16_t dim = 156u;
    uint16_t *dst = alloc_rgb565((size_t)dim * dim);
    if (!dst) {
        return false;
    }

    const float half = (float)dim * 0.5f;
    const float r_label = 73.0f;
    const float r_spindle = 9.0f;
    const uint16_t vinyl_col = pack_rgb565(16, 20, 28);
    const uint16_t hole_col = pack_rgb565(12, 16, 24);
    const uint16_t label_ring = pack_rgb565(255, 107, 74);

    for (uint16_t y = 0; y < dim; ++y) {
        const float dy = ((float)y + 0.5f) - half;
        for (uint16_t x = 0; x < dim; ++x) {
            const float dx = ((float)x + 0.5f) - half;
            const float dist = sqrtf(dx * dx + dy * dy);
            uint16_t px = vinyl_col;

            if (dist <= r_spindle) {
                px = hole_col;
            } else if (dist <= r_label) {
                float u = (dx / r_label) * 0.5f + 0.5f;
                float v = (dy / r_label) * 0.5f + 0.5f;
                int sx = (int)(u * (float)(cover->width - 1));
                int sy = (int)(v * (float)(cover->height - 1));
                if (sx < 0) sx = 0;
                if (sy < 0) sy = 0;
                if (sx >= (int)cover->width) sx = (int)cover->width - 1;
                if (sy >= (int)cover->height) sy = (int)cover->height - 1;
                px = cover->pixels[(size_t)sy * cover->width + (size_t)sx];
                if (dist > r_label - 2.2f) {
                    px = label_ring;
                }
            }
            dst[(size_t)y * dim + x] = px;
        }
    }

    out_disc->pixels = dst;
    out_disc->width = dim;
    out_disc->height = dim;
    return true;
}

bool music_bake_demo_cover(uint16_t size, uint32_t c1_rgb, uint32_t c2_rgb, music_rgb565_tex_t *out)
{
    if (!out || size == 0) {
        return false;
    }
    uint16_t *dst = alloc_rgb565((size_t)size * size);
    if (!dst) {
        return false;
    }
    int r1 = (int)((c1_rgb >> 16) & 0xFFu), g1 = (int)((c1_rgb >> 8) & 0xFFu), b1 = (int)(c1_rgb & 0xFFu);
    int r2 = (int)((c2_rgb >> 16) & 0xFFu), g2 = (int)((c2_rgb >> 8) & 0xFFu), b2 = (int)(c2_rgb & 0xFFu);
    for (uint16_t y = 0; y < size; ++y) {
        for (uint16_t x = 0; x < size; ++x) {
            float t = ((float)x * 0.45f + (float)y * 0.55f) / (float)size;
            if (t > 1.0f) t = 1.0f;
            int r = r1 + (int)((r2 - r1) * t);
            int g = g1 + (int)((g2 - g1) * t);
            int b = b1 + (int)((b2 - b1) * t);
            dst[(size_t)y * size + x] = pack_rgb565((uint8_t)r, (uint8_t)g, (uint8_t)b);
        }
    }
    out->pixels = dst;
    out->width = size;
    out->height = size;
    return true;
}

void music_rgb565_free(music_rgb565_tex_t *img)
{
    if (!img) {
        return;
    }
    if (img->pixels) {
#ifdef RAYLIB_LITE_GAME_NATIVE
        heap_caps_free(img->pixels);
#else
        free(img->pixels);
#endif
        img->pixels = NULL;
    }
    img->width = 0;
    img->height = 0;
}
