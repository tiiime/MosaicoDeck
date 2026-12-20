// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t *pixels;
    uint16_t width;
    uint16_t height;
} music_rgb565_tex_t;

#ifdef RAYLIB_LITE_GAME_NATIVE
#include "esp_err.h"

esp_err_t music_jpeg_decode_rgb565(const uint8_t *jpeg_data,
                                   size_t jpeg_size,
                                   music_rgb565_tex_t *out);
#endif

/**
 * Bake a 220x220 circular vinyl disc texture (grooves + album center label + spindle hole)
 * from any square RGB565 cover texture. Works on both Host simulator and ESP32!
 */
bool music_bake_vinyl_disc(const music_rgb565_tex_t *cover, music_rgb565_tex_t *out_disc);

/** Generate a rich procedural gradient RGB565 cover for Host simulator / idle state. */
bool music_bake_demo_cover(uint16_t size, uint32_t c1_rgb, uint32_t c2_rgb, music_rgb565_tex_t *out);

void music_rgb565_free(music_rgb565_tex_t *img);

#ifdef __cplusplus
}
#endif
