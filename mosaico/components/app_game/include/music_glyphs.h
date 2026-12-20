// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    MUSIC_GLYPH_MAX_DIM = 40,
    MUSIC_GLYPH_MAX_BYTES = ((MUSIC_GLYPH_MAX_DIM + 1) / 2) * MUSIC_GLYPH_MAX_DIM,
};

typedef struct {
    uint32_t codepoint;
    uint8_t adv_w;
    uint8_t box_w;
    uint8_t box_h;
    int8_t ofs_x;
    int8_t ofs_y;
    const uint8_t *bitmap_a4; /* Packed 4-bit alpha, high nibble first */
} music_glyph_view_t;

typedef struct music_glyph_cache music_glyph_cache_t;

music_glyph_cache_t *music_glyph_cache_create(void);
void music_glyph_cache_destroy(music_glyph_cache_t *cache);

/** Parse a binary MGPK glyph pack into the cache. Returns glyphs ingested or -1. */
int music_glyph_cache_ingest(music_glyph_cache_t *cache, const uint8_t *data, size_t size);

/** Lookup a non-ASCII glyph for px_size (18, 22, or 28). */
bool music_glyph_cache_lookup(const music_glyph_cache_t *cache,
                              uint8_t px_size,
                              uint32_t codepoint,
                              music_glyph_view_t *out);

/** Decode one UTF-8 scalar value from *p; advances *p by >= 1 byte. */
uint32_t music_utf8_next(const char **p);

#ifdef __cplusplus
}
#endif
