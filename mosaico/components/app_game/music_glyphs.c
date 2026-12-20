// SPDX-License-Identifier: Apache-2.0

#include "include/music_glyphs.h"

#include <stdlib.h>
#include <string.h>

#ifdef RAYLIB_LITE_GAME_NATIVE
#include "esp_heap_caps.h"
#endif

enum {
    BUCKET_COUNT = 3,          /* 18, 22, 28 px */
    SLOTS_PER_BUCKET = 512,
};

typedef struct {
    uint32_t codepoint;
    uint32_t last_use;
    uint8_t adv_w;
    uint8_t box_w;
    uint8_t box_h;
    int8_t ofs_x;
    int8_t ofs_y;
    uint8_t bitmap[MUSIC_GLYPH_MAX_BYTES];
} glyph_slot_t;

typedef struct {
    glyph_slot_t *slots;
    uint32_t use_clock;
} glyph_bucket_t;

struct music_glyph_cache {
    glyph_bucket_t buckets[BUCKET_COUNT];
};

static int bucket_for_size(uint8_t px_size)
{
    if (px_size <= 19u) {
        return 0;
    }
    if (px_size <= 24u) {
        return 1;
    }
    return 2;
}

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint16_t read_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

music_glyph_cache_t *music_glyph_cache_create(void)
{
    music_glyph_cache_t *c = calloc(1, sizeof(*c));
    if (!c) {
        return NULL;
    }
    for (int i = 0; i < BUCKET_COUNT; ++i) {
#ifdef RAYLIB_LITE_GAME_NATIVE
        c->buckets[i].slots = heap_caps_calloc(
            SLOTS_PER_BUCKET, sizeof(glyph_slot_t),
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
        c->buckets[i].slots = calloc(SLOTS_PER_BUCKET, sizeof(glyph_slot_t));
#endif
        if (!c->buckets[i].slots) {
            music_glyph_cache_destroy(c);
            return NULL;
        }
    }
    return c;
}

void music_glyph_cache_destroy(music_glyph_cache_t *cache)
{
    if (!cache) {
        return;
    }
    for (int i = 0; i < BUCKET_COUNT; ++i) {
        free(cache->buckets[i].slots);
        cache->buckets[i].slots = NULL;
    }
    free(cache);
}

static int alloc_slot(glyph_bucket_t *b, uint32_t cp)
{
    const uint32_t mask = SLOTS_PER_BUCKET - 1u;
    uint32_t idx = (cp * 2654435761u) & mask;
    int lru_pos = (int)idx;
    uint32_t lru_clock = UINT32_MAX;

    for (uint32_t probe = 0; probe < 32u; ++probe) {
        uint32_t pos = (idx + probe) & mask;
        if (b->slots[pos].codepoint == cp || b->slots[pos].codepoint == 0u) {
            return (int)pos;
        }
        if (b->slots[pos].last_use < lru_clock) {
            lru_clock = b->slots[pos].last_use;
            lru_pos = (int)pos;
        }
    }
    return lru_pos;
}

int music_glyph_cache_ingest(music_glyph_cache_t *cache, const uint8_t *data, size_t size)
{
    if (!cache || !data || size < 12u || memcmp(data, "MGPK", 4) != 0) {
        return -1;
    }
    if (read_le16(data + 4) != 1u) {
        return -1;
    }
    const uint16_t count = read_le16(data + 6);
    int ingested = 0;
    size_t pos = 12u;

    for (uint16_t i = 0; i < count; ++i) {
        if (pos + 12u > size) {
            break;
        }
        const uint32_t cp = read_le32(data + pos);
        const uint8_t px_size = data[pos + 4];
        const uint8_t adv_w = data[pos + 5];
        const uint8_t box_w = data[pos + 6];
        const uint8_t box_h = data[pos + 7];
        const int8_t ofs_x = (int8_t)data[pos + 8];
        const int8_t ofs_y = (int8_t)data[pos + 9];
        const uint8_t bpp = data[pos + 10];
        pos += 12u;

        const size_t stride_in = (size_t)(box_w + 1u) / 2u;
        const size_t bmp_bytes = stride_in * box_h;
        if (pos + bmp_bytes > size) {
            break;
        }

        if (bpp == 4u && cp > 0x7Eu && box_w <= MUSIC_GLYPH_MAX_DIM &&
            box_h <= MUSIC_GLYPH_MAX_DIM && bmp_bytes <= MUSIC_GLYPH_MAX_BYTES) {
            glyph_bucket_t *b = &cache->buckets[bucket_for_size(px_size)];
            int slot_idx = alloc_slot(b, cp);
            glyph_slot_t *slot = &b->slots[slot_idx];
            slot->codepoint = cp;
            slot->last_use = ++b->use_clock;
            slot->adv_w = adv_w;
            slot->box_w = box_w;
            slot->box_h = box_h;
            slot->ofs_x = ofs_x;
            slot->ofs_y = ofs_y;
            if (bmp_bytes > 0u) {
                memcpy(slot->bitmap, data + pos, bmp_bytes);
            }
            ++ingested;
        }
        pos += bmp_bytes;
    }
    return ingested;
}

bool music_glyph_cache_lookup(const music_glyph_cache_t *cache,
                              uint8_t px_size,
                              uint32_t codepoint,
                              music_glyph_view_t *out)
{
    if (!cache || !out || codepoint <= 0x7Eu) {
        return false;
    }
    const glyph_bucket_t *b = &cache->buckets[bucket_for_size(px_size)];
    if (!b->slots) {
        return false;
    }
    const uint32_t mask = SLOTS_PER_BUCKET - 1u;
    uint32_t idx = (codepoint * 2654435761u) & mask;
    for (uint32_t probe = 0; probe < 32u; ++probe) {
        uint32_t pos = (idx + probe) & mask;
        if (b->slots[pos].codepoint == codepoint) {
            const glyph_slot_t *s = &b->slots[pos];
            out->codepoint = s->codepoint;
            out->adv_w = s->adv_w;
            out->box_w = s->box_w;
            out->box_h = s->box_h;
            out->ofs_x = s->ofs_x;
            out->ofs_y = s->ofs_y;
            out->bitmap_a4 = s->bitmap;
            return true;
        }
        if (b->slots[pos].codepoint == 0u) {
            return false;
        }
    }
    return false;
}

uint32_t music_utf8_next(const char **p)
{
    const unsigned char *s = (const unsigned char *)(*p);
    if (!s || !*s) {
        return 0u;
    }
    uint32_t c = s[0];
    if (c < 0x80u) {
        *p += 1;
        return c;
    }
    if ((c & 0xE0u) == 0xC0u && (s[1] & 0xC0u) == 0x80u) {
        *p += 2;
        return ((c & 0x1Fu) << 6) | (s[1] & 0x3Fu);
    }
    if ((c & 0xF0u) == 0xE0u && (s[1] & 0xC0u) == 0x80u && (s[2] & 0xC0u) == 0x80u) {
        *p += 3;
        return ((c & 0x0Fu) << 12) | ((uint32_t)(s[1] & 0x3Fu) << 6) | (s[2] & 0x3Fu);
    }
    if ((c & 0xF8u) == 0xF0u && (s[1] & 0xC0u) == 0x80u &&
        (s[2] & 0xC0u) == 0x80u && (s[3] & 0xC0u) == 0x80u) {
        *p += 4;
        return ((c & 0x07u) << 18) | ((uint32_t)(s[1] & 0x3Fu) << 12) |
               ((uint32_t)(s[2] & 0x3Fu) << 6) | (s[3] & 0x3Fu);
    }
    *p += 1;
    return '?';
}
