// SPDX-License-Identifier: Apache-2.0

#include <math.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "include/app_game_runtime.h"
#include "../app_game/include/app_game.h"
#include "../app_game/include/music_glyphs.h"
#include "../app_game/include/music_pixel_font.h"
#include "private/game_config.h"
#include "private/mosaico_connect_glyphs.h"
#include "private/mosaico_connect_qr.h"
#include "private/music_jpeg.h"
#include "raylib_lite_raylib.h"
#include "raylib_lite_renderer_draw.h"

#ifdef RAYLIB_LITE_GAME_NATIVE
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_board_manager_includes.h"
#include "esp_phy_init.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "hal/wdt_hal.h"
#include "soc/rtc.h"
#include "esp_lcd_co5300.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mbedtls/platform_util.h"
#include "mosaico_shared.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "private/music_net.h"
#include "raylib_lite_raylib_port.h"

static const char *TAG = "music_raylib";
static const char *NVS_NAMESPACE_LOCAL = "music_net";

#define REBOOT_DIAG_MAGIC 0x44494147u
#define REBOOT_DIAG_KEY "diag"

typedef struct {
    uint32_t magic;
    uint32_t stage;
    int32_t raw_reset;
    int32_t esp_reset;
    uint32_t wake_causes;
    int32_t sleep_err;
    uint32_t sleep_causes;
    uint32_t aux;
} reboot_diag_t;

static reboot_diag_t s_prev_diag;
static bool s_prev_diag_valid;
static reboot_diag_t s_cur_diag;
static bool s_diag_ready;
static int64_t s_last_diag_log_ms;

#define TOP_BUTTON_GPIO GPIO_NUM_7
#define TOP_BUTTON_DEBOUNCE_FRAMES 3U
#define BOTTOM_LEFT_BUTTON_GPIO GPIO_NUM_61
#define BOTTOM_LEFT_BUTTON_DEBOUNCE_FRAMES 2U
#define LIGHT_SLEEP_TO_DEEP_US (60ULL * 1000000ULL)
#define WAKE_GLYPH_MAX_BYTES 16000U
#define WAKE_COVER_MAX_BYTES 22000U
#define WAKE_SNAPSHOT_MAGIC 0x57414B45u
#define WAKE_SNAPSHOT_VERSION 5u

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint8_t page;
    uint8_t top_tab;
    uint8_t drawer_tab;
    uint8_t reserved[3];
    music_snapshot_t snap;
} wake_snapshot_record_t;
#endif

#define WALL_TILE_COUNT 9
#define WALL_FLIP_DURATION_S 0.56f
#define WALL_HERO_DURATION_S 0.34f

typedef struct {
    music_rgb565_tex_t cur_buf;
    raylib_lite_renderer_texture_t cur_tex;
    bool has_cur;
    int16_t cur_queue_idx;
    char cur_hash[MUSIC_STR_HASH_MAX];

    music_rgb565_tex_t next_buf;
    raylib_lite_renderer_texture_t next_tex;
    bool has_next;
    int16_t next_queue_idx;
    char next_hash[MUSIC_STR_HASH_MAX];

    bool flipping;
    bool swapped_mid;
    uint8_t flip_mode; /* 0 = horizontal 3D flip, 1 = vertical 3D flip */
    float flip_t;      /* 0.0 .. 1.0 */
} wall_tile_t;

typedef struct {
    music_rgb565_tex_t decoded;
    int16_t queue_idx;
    char hash[MUSIC_STR_HASH_MAX];
    bool ready;
} pending_wall_tile_t;

/* --- UI/UX Pro Max: Dark Mode (OLED) + Pixel Art Palette (Zero Rounded Corners) --- */
#define PX_BG           ((Color){9, 9, 16, 255})       /* True OLED dark indigo-black */
#define PX_SURFACE      ((Color){20, 20, 34, 242})     /* Deck card fill */
#define PX_SURFACE_ALT  ((Color){28, 28, 48, 245})     /* Interactive button fill */
#define PX_SURFACE_HI   ((Color){40, 20, 24, 248})     /* Active track highlight */
#define PX_BORDER       ((Color){54, 54, 88, 255})     /* Hard 2px pixel border */
#define PX_BEVEL        ((Color){78, 78, 122, 255})    /* 16-bit top-left specular edge */
#define PX_SHADOW       ((Color){0, 0, 0, 210})        /* Hard pixel drop shadow */
#define PX_ACCENT       ((Color){255, 107, 74, 255})   /* Primary coral audio accent */
#define PX_ACCENT_DARK  ((Color){166, 56, 36, 255})    /* Pressed / shadow accent */
#define PX_MINT         ((Color){34, 197, 94, 255})    /* Connected / active signal LED */
#define PX_AMBER        ((Color){251, 191, 36, 255})   /* Connecting / peak meter LED */
#define PX_WHITE        ((Color){248, 250, 252, 255})  /* Crisp high-contrast text */
#define PX_SEC          ((Color){174, 186, 210, 255})  /* Secondary metadata */
#define PX_MUTED        ((Color){106, 118, 146, 255})  /* Dimmed context / ticks */

typedef struct {
    app_game_handle_t game;
    music_glyph_cache_t *glyphs;

    /* Active RGB565 backing buffer + registered Raylib Lite texture */
    music_rgb565_tex_t cover_buf;
    raylib_lite_renderer_texture_t cover_tex;
    bool has_cover_tex;

    /* 3x3 Album Cover Wall textures & 3D flip + Hero zoom animation state */
    wall_tile_t wall_tiles[WALL_TILE_COUNT];
    uint32_t wall_flip_seq;
    bool wall_hero_active;
    uint8_t wall_hero_slot;
    float wall_hero_t;

    /* Pending handoff from background asset task (native ESP32) */
    music_rgb565_tex_t pending_cover;
    bool pending_cover_ready;
    uint8_t *pending_glyph_pack;
    size_t pending_glyph_size;
    bool pending_glyph_ready;

#ifdef RAYLIB_LITE_GAME_NATIVE
    pending_wall_tile_t pending_wall[WALL_TILE_COUNT];
    music_net_handle_t net;
    SemaphoreHandle_t lock;
    music_snapshot_t net_snap;
    atomic_bool state_dirty;
    uint16_t auto_lock_saved;
    uint8_t brightness_applied;
    uint8_t brightness_saved;
    int64_t last_brightness_apply_ms;
    bool top_button_latched;
    uint8_t top_button_ticks;
    bool bottom_left_held;
    uint8_t bottom_left_ticks;
    uint8_t *wake_glyph_pack;
    size_t wake_glyph_size;
    uint8_t *wake_cover_jpeg;
    size_t wake_cover_size;
    atomic_uint_least32_t wake_glyph_hash;
    atomic_uint_least32_t wake_cover_hash;
    atomic_int_least64_t hero_skip_preview_until_ms;
    uint32_t saved_snap_hash;
    uint32_t saved_glyph_hash;
    uint32_t saved_cover_hash;
    int64_t persist_due_ms;
#endif
} host_state_t;

static void format_mmss(uint32_t sec, char *buf, size_t cap)
{
    uint32_t m = sec / 60u;
    uint32_t s = sec % 60u;
    if (m > 99u) m = 99u;
    snprintf(buf, cap, "%02u:%02u", (unsigned)m, (unsigned)s);
}

/* --- Sharp 90-Degree Pixel Geometry Primitives (ZERO Rounded Corners!) --- */

static void draw_px_panel(int x, int y, int w, int h, Color bg, Color border, int shadow_px)
{
    if (shadow_px > 0) {
        DrawRectangle(x + shadow_px, y + shadow_px, w, h, PX_SHADOW);
    }
    DrawRectangle(x, y, w, h, bg);
    /* Crisp 2px pixel border */
    DrawRectangle(x, y, w, 2, border);
    DrawRectangle(x, y + h - 2, w, 2, border);
    DrawRectangle(x, y, 2, h, border);
    DrawRectangle(x + w - 2, y, 2, h, border);
    /* Subtle 2px top-left inner highlight for tactile hardware feel */
    DrawRectangle(x + 2, y + 2, w - 4, 2, (Color){255, 255, 255, 16});
}

static bool point_in_rect(int px, int py, int x, int y, int w, int h)
{
    return px >= x && px < (x + w) && py >= y && py < (y + h);
}

static void draw_px_button(int x, int y, int w, int h, Color bg, Color border, bool pressed)
{
    int ox = pressed ? 2 : 0;
    int oy = pressed ? 2 : 0;
    if (!pressed) {
        DrawRectangle(x + 4, y + 4, w, h, PX_SHADOW);
    }
    DrawRectangle(x + ox, y + oy, w, h, bg);
    DrawRectangle(x + ox, y + oy, w, 2, border);
    DrawRectangle(x + ox, y + oy + h - 2, w, 2, border);
    DrawRectangle(x + ox, y + oy, 2, h, border);
    DrawRectangle(x + ox + w - 2, y + oy, 2, h, border);
    if (!pressed) {
        DrawRectangle(x + 2, y + 2, w - 4, 2, (Color){255, 255, 255, 26});
    }
}

/* --- Exact Integer-Grid Pixel Art Icons (2px Pixel Scale!) --- */

static void draw_px_play(int cx, int cy, int s, Color c)
{
    /* Stepped pixel play triangle on exact s-pixel blocks (5 cols wide, 7 rows tall) */
    int x0 = cx - (s * 5) / 2;
    int y0 = cy - (s * 7) / 2;
    DrawRectangle(x0,         y0,         s, s * 7, c);
    DrawRectangle(x0 + s,     y0 + s,     s, s * 5, c);
    DrawRectangle(x0 + s * 2, y0 + s * 2, s, s * 3, c);
    DrawRectangle(x0 + s * 3, y0 + s * 2, s, s * 3, c);
    DrawRectangle(x0 + s * 4, y0 + s * 3, s, s,     c);
}

static void draw_px_pause(int cx, int cy, int s, Color c)
{
    int x0 = cx - (s * 5) / 2;
    int y0 = cy - (s * 7) / 2;
    DrawRectangle(x0,         y0, s * 2, s * 7, c);
    DrawRectangle(x0 + s * 3, y0, s * 2, s * 7, c);
}

static void draw_px_next(int cx, int cy, int s, Color c)
{
    int x0 = cx - (s * 6) / 2;
    int y0 = cy - (s * 5) / 2;
    DrawRectangle(x0,         y0,         s, s * 5, c);
    DrawRectangle(x0 + s,     y0 + s,     s, s * 3, c);
    DrawRectangle(x0 + s * 2, y0 + s * 2, s, s,     c);
    DrawRectangle(x0 + s * 4, y0,         s * 2, s * 5, c);
}

static void draw_px_prev(int cx, int cy, int s, Color c)
{
    int x0 = cx - (s * 6) / 2;
    int y0 = cy - (s * 5) / 2;
    DrawRectangle(x0,         y0,         s * 2, s * 5, c);
    DrawRectangle(x0 + s * 3, y0 + s * 2, s, s,     c);
    DrawRectangle(x0 + s * 4, y0 + s,     s, s * 3, c);
    DrawRectangle(x0 + s * 5, y0,         s, s * 5, c);
}

static void draw_px_speaker(int x, int y, int s, Color c)
{
    /* Crisp pixel speaker + sound wave ticks */
    DrawRectangle(x,         y + s * 2, s * 2, s * 3, c);
    DrawRectangle(x + s * 2, y + s,     s,     s * 5, c);
    DrawRectangle(x + s * 3, y,         s,     s * 7, c);
    DrawRectangle(x + s * 5, y + s * 2, s,     s * 3, c);
    DrawRectangle(x + s * 7, y + s,     s,     s * 5, c);
}

static void draw_px_sun(int cx, int cy, int s, Color c)
{
    /* Crisp 7x7 pixel sun icon for OLED brightness meter */
    DrawRectangle(cx - s,     cy - s,     s * 3, s * 3, c);
    DrawRectangle(cx,         cy - s * 3, s,     s,     c);
    DrawRectangle(cx,         cy + s * 3, s,     s,     c);
    DrawRectangle(cx - s * 3, cy,         s,     s,     c);
    DrawRectangle(cx + s * 3, cy,         s,     s,     c);
    DrawRectangle(cx - s * 2, cy - s * 2, s,     s,     c);
    DrawRectangle(cx + s * 2, cy - s * 2, s,     s,     c);
    DrawRectangle(cx - s * 2, cy + s * 2, s,     s,     c);
    DrawRectangle(cx + s * 2, cy + s * 2, s,     s,     c);
}

static void draw_px_lock(int cx, int cy, int s, Color c, Color bg, bool unlocked)
{
    /* 7x8 crisp pixel padlock (closed or raised-shackle open) */
    int x0 = cx - (s * 7) / 2;
    int y0 = cy - (s * 8) / 2;
    /* Shackle */
    int sy = unlocked ? (y0 - s) : y0;
    DrawRectangle(x0 + s * 2, sy,         s * 3, s,     c);
    DrawRectangle(x0 + s,     sy + s,     s,     s * 2, c);
    if (!unlocked) {
        DrawRectangle(x0 + s * 5, sy + s, s,     s * 2, c);
    } else {
        DrawRectangle(x0 + s * 5, sy + s, s,     s,     c);
    }
    /* Solid lock body */
    DrawRectangle(x0,         y0 + s * 3, s * 7, s * 5, c);
    /* Keyhole cutout */
    DrawRectangle(x0 + s * 3, y0 + s * 5, s,     s * 2, bg);
}

static Color color_mul_alpha(Color c, float factor)
{
    int a = (int)((float)c.a * factor);
    if (a < 0) a = 0;
    if (a > 255) a = 255;
    return (Color){c.r, c.g, c.b, (uint8_t)a};
}

/* --- Crisp Silkscreen Pixel Font (ASCII) + CoreText MGPK (CJK) Renderer --- */

static int silk_scale_for_px(int font_px)
{
    if (font_px >= 26) return 4; /* 20px crisp cap height */
    if (font_px >= 20) return 3; /* 15px crisp cap height */
    return 2;                    /* 10px crisp cap height */
}

static int measure_silk_char(uint8_t ch, int scale)
{
    if (ch < 0x20u || ch > 0x7Eu) ch = '?';
    return (int)k_font_silkscreen[ch - 0x20u].adv * scale;
}

static void draw_silk_char(uint8_t ch, int x, int y, int scale, Color color)
{
    if (ch < 0x20u || ch > 0x7Eu) ch = '?';
    if (ch == ' ') return;
    const music_px_glyph9_t *g = &k_font_silkscreen[ch - 0x20u];
    for (int row = 2; row < 8; ++row) {
        uint8_t bits = g->rows[row];
        if (bits == 0u) continue;
        int py = y + (row - 2) * scale;
        /* Coalesce horizontal pixel runs into wider DrawRectangle calls for max speed! */
        int col = 0;
        while (col < 8) {
            if (bits & (uint8_t)(1u << (7 - col))) {
                int run = 1;
                while (col + run < 8 && (bits & (uint8_t)(1u << (7 - (col + run))))) {
                    ++run;
                }
                DrawRectangle(x + col * scale, py, run * scale, scale, color);
                col += run;
            } else {
                ++col;
            }
        }
    }
}

static int measure_silk_str(const char *s, int scale)
{
    int w = 0;
    while (s && *s && *s != '\n') {
        w += measure_silk_char((uint8_t)*s, scale);
        ++s;
    }
    return w;
}

static void draw_silk_str(const char *s, int x, int y, int scale, Color color, bool shadow)
{
    if (!s || !*s) return;
    int px = x;
    while (*s && *s != '\n') {
        uint8_t ch = (uint8_t)*s++;
        if (shadow) {
            draw_silk_char(ch, px + 2, y + 2, scale, (Color){0, 0, 0, color.a});
        }
        draw_silk_char(ch, px, y, scale, color);
        px += measure_silk_char(ch, scale);
    }
}

static int measure_utf8_range_width(const music_glyph_cache_t *gc,
                                    const char *begin,
                                    const char *end,
                                    int font_px)
{
    if (!begin || !end || begin >= end) return 0;
    const int scale = silk_scale_for_px(font_px);
    int total = 0;
    const char *p = begin;
    while (p < end && *p && *p != '\n') {
        if ((unsigned char)*p <= 0x7Eu) {
            total += measure_silk_char((uint8_t)*p, scale);
            ++p;
        } else {
            uint32_t cp = music_utf8_next(&p);
            if (p > end) break;
            music_glyph_view_t gv;
            if (gc && music_glyph_cache_lookup(gc, (uint8_t)font_px, cp, &gv)) {
                total += (int)gv.adv_w;
            } else {
                total += font_px;
            }
        }
    }
    return total;
}

static void draw_utf8_range(const music_glyph_cache_t *gc,
                            const char *begin,
                            const char *end,
                            int x,
                            int y,
                            int font_px,
                            int max_w,
                            Color color,
                            bool center,
                            bool shadow)
{
    if (!begin || !end || begin >= end || color.a == 0) return;

    const int scale = silk_scale_for_px(font_px);
    int total_w = measure_utf8_range_width(gc, begin, end, font_px);
    int pen_x = x;
    if (center && total_w < max_w) {
        pen_x = x + (max_w - total_w) / 2;
    }
    const int limit_x = x + max_w;
    const int baseline_y = y + (font_px * 4) / 5;
    /* Align Silkscreen 5*scale cap height cleanly onto the exact same baseline as CJK glyphs! */
    const int silk_y = baseline_y - 5 * scale;

    const char *p = begin;
    while (p < end && *p && *p != '\n' && pen_x < limit_x) {
        if ((unsigned char)*p <= 0x7Eu) {
            uint8_t ch = (uint8_t)*p++;
            int cw = measure_silk_char(ch, scale);
            if (pen_x + cw > limit_x) break;
            if (shadow) {
                draw_silk_char(ch, pen_x + 2, silk_y + 2, scale, (Color){0, 0, 0, color.a});
            }
            draw_silk_char(ch, pen_x, silk_y, scale, color);
            pen_x += cw;
        } else {
            uint32_t cp = music_utf8_next(&p);
            if (p > end) break;
            music_glyph_view_t gv;
            if (gc && music_glyph_cache_lookup(gc, (uint8_t)font_px, cp, &gv)) {
                if (pen_x + (int)gv.adv_w > limit_x) break;
                const int gx0 = pen_x + (int)gv.ofs_x;
                const int gy0 = baseline_y - (int)gv.ofs_y - (int)gv.box_h;
                const int stride = (gv.box_w + 1) / 2;
                for (int gy = 0; gy < (int)gv.box_h; ++gy) {
                    const uint8_t *row = gv.bitmap_a4 + gy * stride;
                    int py = gy0 + gy;
                    if (py < 0 || py >= GAME_HEIGHT) continue;
                    for (int gx = 0; gx < (int)gv.box_w; ++gx) {
                        uint8_t byte = row[gx >> 1];
                        uint8_t nib = (gx & 1) ? (byte & 0x0Fu) : (byte >> 4);
                        if (nib < 3u) continue;
                        int px = gx0 + gx;
                        if (px < 0 || px >= GAME_WIDTH) continue;
                        uint8_t a = (uint8_t)(((unsigned)nib * 17u * (unsigned)color.a) / 255u);
                        if (shadow && px + 2 < GAME_WIDTH && py + 2 < GAME_HEIGHT && nib >= 7u) {
                            DrawPixel(px + 2, py + 2, (Color){0, 0, 0, (uint8_t)(a * 3u / 4u)});
                        }
                        DrawPixel(px, py, (Color){color.r, color.g, color.b, a});
                    }
                }
                pen_x += (int)gv.adv_w;
            } else {
                pen_x += font_px / 2;
            }
        }
    }
}

static void draw_utf8_line(const music_glyph_cache_t *gc,
                           const char *utf8,
                           int x,
                           int y,
                           int font_px,
                           int max_w,
                           Color color,
                           bool center,
                           bool shadow)
{
    if (!utf8 || !*utf8) return;
    draw_utf8_range(gc, utf8, utf8 + strlen(utf8), x, y, font_px, max_w,
                    color, center, shadow);
}

enum {
    LYRIC_ACTIVE_FONT_PX = 22,
    LYRIC_INACTIVE_FONT_PX = 18,
    LYRIC_MAX_TEXT_W = 412,
    LYRIC_ROW_HEIGHT = 30,
    LYRIC_BLOCK_GAP = 14,
    LYRIC_MAX_WRAPPED_ROWS = 16,
};

typedef struct {
    const char *start;
    const char *end;
} lyric_text_span_t;

static int measure_utf8_cp_advance(const music_glyph_cache_t *gc,
                                   const char *p,
                                   const char **next,
                                   int font_px)
{
    if ((unsigned char)*p <= 0x7Eu) {
        *next = p + 1;
        return measure_silk_char((uint8_t)*p, silk_scale_for_px(font_px));
    }
    const char *q = p;
    uint32_t cp = music_utf8_next(&q);
    *next = q;
    music_glyph_view_t gv;
    if (gc && music_glyph_cache_lookup(gc, (uint8_t)font_px, cp, &gv)) {
        return (int)gv.adv_w;
    }
    return font_px;
}

/* Split UTF-8 lyric text into visual rows for the requested font and width. */
static int wrap_lyric_text(const music_glyph_cache_t *gc,
                           const char *text,
                           int font_px,
                           lyric_text_span_t *rows,
                           int max_rows)
{
    if (!text || !*text || !rows || max_rows <= 0) return 0;
    int count = 0;
    const char *p = text;
    while (*p && count < max_rows) {
        while (*p == '\n' || *p == '\r') ++p;
        if (!*p) break;

        const char *row_start = p;
        const char *row_end = p;
        const char *last_space_end = NULL;
        int width = 0;
        while (*p && *p != '\n' && *p != '\r') {
            const char *next = p;
            int adv = measure_utf8_cp_advance(gc, p, &next, font_px);
            if (row_end > row_start && width + adv > LYRIC_MAX_TEXT_W) {
                break;
            }
            width += adv;
            if (*p == ' ') {
                last_space_end = next;
            }
            p = next;
            row_end = p;
        }
        if (*p && *p != '\n' && *p != '\r' && last_space_end && last_space_end < row_end) {
            row_end = last_space_end;
            p = last_space_end;
        }
        while (row_end > row_start &&
               (row_end[-1] == ' ' || row_end[-1] == '\t')) {
            --row_end;
        }
        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '\r' && p[1] == '\n') {
            p += 2;
        } else if (*p == '\n' || *p == '\r') {
            ++p;
        }
        if (row_end > row_start) {
            rows[count].start = row_start;
            rows[count].end = row_end;
            ++count;
        } else if (!*p) {
            break;
        } else {
            const char *next = p;
            if ((unsigned char)*p <= 0x7Eu) ++next; else music_utf8_next(&next);
            p = next;
        }
    }
    return count;
}

/* --- Native ESP32 Network Bridge --- */

#ifdef RAYLIB_LITE_GAME_NATIVE
static uint64_t monotonic_ms(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000LL);
}

static uint32_t fnv1a_bytes(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; ++i) {
        h ^= (uint32_t)p[i];
        h *= 16777619u;
    }
    return h ? h : 1u;
}

static uint32_t compute_snap_hash(const music_snapshot_t *snap,
                                  app_page_t page,
                                  app_top_tab_t top_tab,
                                  app_drawer_tab_t drawer_tab)
{
    uint32_t h = 2166136261u;
    const uint8_t meta[5] = {
        (uint8_t)page,
        (uint8_t)top_tab,
        (uint8_t)drawer_tab,
        snap && snap->has_track ? 1u : 0u,
        snap && snap->hide_queue ? 1u : 0u,
    };
    for (size_t i = 0; i < sizeof(meta); ++i) {
        h ^= meta[i];
        h *= 16777619u;
    }
    if (snap) {
        const char *fields[4] = {snap->title_utf8, snap->artist_utf8, snap->title, snap->artist};
        for (int f = 0; f < 4; ++f) {
            for (const unsigned char *p = (const unsigned char *)fields[f]; *p; ++p) {
                h ^= (uint32_t)*p;
                h *= 16777619u;
            }
            h ^= 0xFFu;
            h *= 16777619u;
        }
    }
    return h ? h : 1u;
}

static void on_net_state_cb(void *ctx)
{
    host_state_t *st = ctx;
    if (st) {
        atomic_store(&st->state_dirty, true);
    }
}

static void on_net_asset_cb(music_asset_kind_t kind, const void *data, size_t size, void *ctx)
{
    host_state_t *st = ctx;
    if (!st || !st->lock) return;

    if (kind == MUSIC_ASSET_GLYPHS) {
        if (!data || size == 0) return;
        uint8_t *copy = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!copy) return;
        memcpy(copy, data, size);
        uint8_t *wake_copy = NULL;
        if (size <= WAKE_GLYPH_MAX_BYTES) {
            wake_copy = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (wake_copy) memcpy(wake_copy, data, size);
        }
        if (xSemaphoreTake(st->lock, pdMS_TO_TICKS(50)) == pdTRUE) {
            free(st->pending_glyph_pack);
            st->pending_glyph_pack = copy;
            st->pending_glyph_size = size;
            st->pending_glyph_ready = true;
            if (wake_copy) {
                free(st->wake_glyph_pack);
                st->wake_glyph_pack = wake_copy;
                st->wake_glyph_size = size;
                atomic_store(&st->wake_glyph_hash, fnv1a_bytes(wake_copy, size));
                wake_copy = NULL;
            }
            xSemaphoreGive(st->lock);
        } else {
            free(copy);
        }
        free(wake_copy);
        return;
    }

    /* Never clear an already displayed cover on an empty/failed update;
     * keep the previous cover until a new decoded cover is ready. */
    if (!data || size == 0) {
        return;
    }
    /* After a Cover Wall Hero zoom, st->cover_tex already holds the crisp 160x160 tile;
     * skip lower-res 120x120 preview so it upgrades straight to 480x480 HD without dipping. */
    if (kind == MUSIC_ASSET_COVER_PREVIEW) {
        int64_t skip_until = atomic_load(&st->hero_skip_preview_until_ms);
        if (skip_until > 0 && (int64_t)monotonic_ms() < skip_until) {
            return;
        }
    } else if (kind == MUSIC_ASSET_COVER_HD) {
        atomic_store(&st->hero_skip_preview_until_ms, 0);
    }
    music_rgb565_tex_t decoded = {0};
    if (music_jpeg_decode_rgb565((const uint8_t *)data, size, &decoded) != ESP_OK) {
        return;
    }

    uint8_t *wake_copy = NULL;
    const size_t cover_cap = (kind == MUSIC_ASSET_COVER_HD) ? WAKE_COVER_MAX_BYTES : 12000U;
    if (size <= cover_cap) {
        wake_copy = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (wake_copy) memcpy(wake_copy, data, size);
    }

    if (xSemaphoreTake(st->lock, pdMS_TO_TICKS(50)) == pdTRUE) {
        if (st->pending_cover_ready) music_rgb565_free(&st->pending_cover);
        st->pending_cover = decoded;
        st->pending_cover_ready = true;
        if (wake_copy) {
            free(st->wake_cover_jpeg);
            st->wake_cover_jpeg = wake_copy;
            st->wake_cover_size = size;
            atomic_store(&st->wake_cover_hash, fnv1a_bytes(wake_copy, size));
            wake_copy = NULL;
        }
        xSemaphoreGive(st->lock);
    } else {
        music_rgb565_free(&decoded);
    }
    free(wake_copy);
}

static void on_net_wall_tile_cb(uint8_t slot,
                                int16_t queue_index,
                                const char *hash,
                                const void *jpeg_data,
                                size_t jpeg_size,
                                void *ctx)
{
    host_state_t *st = ctx;
    if (!st || !st->lock || slot >= WALL_TILE_COUNT || !jpeg_data || jpeg_size == 0) {
        return;
    }
    music_rgb565_tex_t decoded = {0};
    if (music_jpeg_decode_rgb565((const uint8_t *)jpeg_data, jpeg_size, &decoded) != ESP_OK) {
        return;
    }
    if (xSemaphoreTake(st->lock, pdMS_TO_TICKS(50)) == pdTRUE) {
        if (st->pending_wall[slot].ready) {
            music_rgb565_free(&st->pending_wall[slot].decoded);
        }
        st->pending_wall[slot].decoded = decoded;
        st->pending_wall[slot].queue_idx = queue_index;
        if (hash && hash[0]) {
            snprintf(st->pending_wall[slot].hash, MUSIC_STR_HASH_MAX, "%s", hash);
        } else {
            st->pending_wall[slot].hash[0] = '\0';
        }
        st->pending_wall[slot].ready = true;
        xSemaphoreGive(st->lock);
    } else {
        music_rgb565_free(&decoded);
    }
}

static void swap_cover_texture(host_state_t *st, music_rgb565_tex_t *next);
static void apply_display_brightness(host_state_t *st, uint8_t percent, bool flush_first);

static void diag_store_locked(reboot_diag_t *rec)
{
    nvs_handle_t nvs = 0;
    if (nvs_open(NVS_NAMESPACE_LOCAL, NVS_READWRITE, &nvs) != ESP_OK) return;
    (void)nvs_set_blob(nvs, REBOOT_DIAG_KEY, rec, sizeof(*rec));
    (void)nvs_commit(nvs);
    nvs_close(nvs);
}

static void diag_mark(uint32_t stage, int32_t sleep_err, uint32_t sleep_causes, uint32_t aux)
{
    if (!s_diag_ready) return;
    s_cur_diag.stage = stage;
    s_cur_diag.sleep_err = sleep_err;
    s_cur_diag.sleep_causes = sleep_causes;
    s_cur_diag.aux = aux;
    diag_store_locked(&s_cur_diag);
}

static void arm_rtc_wdt_for_slow_wake(void)
{
    /* esp_deep_sleep_start() arms the RTC WDT with a 1 s safety timeout unless it
     * already sees the WDT enabled. Keep it enabled with a longer timeout so the
     * bootloader has time to reconfigure it after an EXT1 deep-sleep wake. */
    wdt_hal_context_t ctx = RWDT_HAL_CONTEXT_DEFAULT();
    wdt_hal_init(&ctx, WDT_RWDT, 0, false);
    const uint32_t ticks = (uint32_t)(30ULL * (uint64_t)rtc_clk_slow_freq_get_hz());
    wdt_hal_write_protect_disable(&ctx);
    wdt_hal_config_stage(&ctx, WDT_STAGE0, ticks, WDT_STAGE_ACTION_RESET_RTC);
    wdt_hal_enable(&ctx);
    wdt_hal_write_protect_enable(&ctx);
}

static void diag_boot(void)
{
    s_prev_diag_valid = false;
    s_prev_diag = (reboot_diag_t){0};
    nvs_handle_t nvs = 0;
    if (nvs_open(NVS_NAMESPACE_LOCAL, NVS_READWRITE, &nvs) != ESP_OK) return;
    reboot_diag_t prev = {0};
    size_t len = sizeof(prev);
    if (nvs_get_blob(nvs, REBOOT_DIAG_KEY, &prev, &len) == ESP_OK &&
        len == sizeof(prev) && prev.magic == REBOOT_DIAG_MAGIC) {
        s_prev_diag = prev;
        s_prev_diag_valid = true;
    }
    s_cur_diag = (reboot_diag_t){
        .magic = REBOOT_DIAG_MAGIC,
        .stage = 100,
        .raw_reset = (int32_t)esp_rom_get_reset_reason(0),
        .esp_reset = (int32_t)esp_reset_reason(),
        .wake_causes = (uint32_t)esp_sleep_get_wakeup_causes(),
        .sleep_err = 0,
        .sleep_causes = 0,
        .aux = (uint32_t)(esp_timer_get_time() / 1000LL),
    };
    (void)nvs_set_blob(nvs, REBOOT_DIAG_KEY, &s_cur_diag, sizeof(s_cur_diag));
    (void)nvs_commit(nvs);
    nvs_close(nvs);
    s_diag_ready = true;
}

static void persist_wake_state(host_state_t *st, bool force_snap)
{
    if (!st || !st->net || !st->game) return;
    music_snapshot_t snap;
    music_net_get_snapshot(st->net, &snap);
    /* Never overwrite a good cached cover/track with a disconnected or empty state. */
    if (snap.conn_state != MUSIC_CONN_CONNECTED || !snap.has_track) {
        return;
    }
    const uint64_t now = monotonic_ms();
    snap.elapsed_ms = music_snapshot_elapsed_ms(&snap, now);
    snap.snapshot_ms = now;

    const app_game_snapshot_t ui = app_game_read(st->game);
    const uint32_t snap_h = compute_snap_hash(&snap, ui.target_page, ui.top_tab, ui.drawer_tab);
    const uint32_t glyph_h = atomic_load(&st->wake_glyph_hash);
    const uint32_t cover_h = atomic_load(&st->wake_cover_hash);

    const bool write_snap = force_snap || (snap_h != st->saved_snap_hash);
    const bool write_glyph = (glyph_h != 0u && glyph_h != st->saved_glyph_hash);
    const bool write_cover = (cover_h != 0u && cover_h != st->saved_cover_hash);
    if (!write_snap && !write_glyph && !write_cover) {
        return;
    }

    nvs_handle_t nvs = 0;
    if (nvs_open(NVS_NAMESPACE_LOCAL, NVS_READWRITE, &nvs) != ESP_OK) {
        ESP_LOGW(TAG, "NVS open failed; skipping wake snapshot persistence");
        return;
    }

    size_t snap_size = 0;
    size_t glyph_size = 0;
    size_t cover_size = 0;

    if (write_snap) {
        wake_snapshot_record_t rec = {
            .magic = WAKE_SNAPSHOT_MAGIC,
            .version = WAKE_SNAPSHOT_VERSION,
            .page = (uint8_t)ui.target_page,
            .top_tab = (uint8_t)ui.top_tab,
            .drawer_tab = (uint8_t)ui.drawer_tab,
            .reserved = {0, 0, 0},
            .snap = snap,
        };
        (void)nvs_erase_key(nvs, "wk_snap");
        esp_err_t err = nvs_set_blob(nvs, "wk_snap", &rec, sizeof(rec));
        if (err == ESP_OK) {
            snap_size = sizeof(rec);
            st->saved_snap_hash = snap_h;
        } else {
            ESP_LOGW(TAG, "Persist wake snapshot failed: %s", esp_err_to_name(err));
        }
    }

    if ((write_glyph || write_cover) &&
        st->lock && xSemaphoreTake(st->lock, pdMS_TO_TICKS(200)) == pdTRUE) {
        if (write_glyph && st->wake_glyph_pack && st->wake_glyph_size > 0 &&
            st->wake_glyph_size <= WAKE_GLYPH_MAX_BYTES) {
            (void)nvs_erase_key(nvs, "wk_glyph");
            esp_err_t err = nvs_set_blob(nvs, "wk_glyph", st->wake_glyph_pack, st->wake_glyph_size);
            if (err == ESP_OK) {
                glyph_size = st->wake_glyph_size;
                st->saved_glyph_hash = atomic_load(&st->wake_glyph_hash);
            } else {
                (void)nvs_erase_key(nvs, "wk_glyph");
                ESP_LOGW(TAG, "Persist wake glyphs failed: %s", esp_err_to_name(err));
            }
        }
        if (write_cover && st->wake_cover_jpeg && st->wake_cover_size > 0 &&
            st->wake_cover_size <= WAKE_COVER_MAX_BYTES) {
            (void)nvs_erase_key(nvs, "wk_cover");
            esp_err_t err = nvs_set_blob(nvs, "wk_cover", st->wake_cover_jpeg, st->wake_cover_size);
            if (err == ESP_OK) {
                cover_size = st->wake_cover_size;
                st->saved_cover_hash = atomic_load(&st->wake_cover_hash);
            } else {
                (void)nvs_erase_key(nvs, "wk_cover");
                ESP_LOGW(TAG, "Persist wake cover failed: %s", esp_err_to_name(err));
            }
        }
        xSemaphoreGive(st->lock);
    }

    (void)nvs_commit(nvs);
    nvs_close(nvs);
    ESP_LOGI(TAG, "Persisted boot/wake state: snap=%u glyph=%u cover=%u bytes",
             (unsigned)snap_size, (unsigned)glyph_size, (unsigned)cover_size);
}

static void on_net_power_off_cb(void *ctx)
{
    host_state_t *st = ctx;
    if (st) {
        persist_wake_state(st, true);
    }
}

static bool restore_wake_state(host_state_t *st, music_snapshot_t *out_snap,
                               app_page_t *out_page, app_top_tab_t *out_top_tab,
                               app_drawer_tab_t *out_drawer_tab)
{
    nvs_handle_t nvs = 0;
    if (nvs_open(NVS_NAMESPACE_LOCAL, NVS_READONLY, &nvs) != ESP_OK) {
        return false;
    }
    wake_snapshot_record_t rec;
    size_t rec_len = sizeof(rec);
    if (nvs_get_blob(nvs, "wk_snap", &rec, &rec_len) != ESP_OK ||
        rec_len != sizeof(rec) || rec.magic != WAKE_SNAPSHOT_MAGIC ||
        rec.version != WAKE_SNAPSHOT_VERSION) {
        nvs_close(nvs);
        return false;
    }

    size_t len = 0;
    if (nvs_get_blob(nvs, "wk_glyph", NULL, &len) == ESP_OK &&
        len > 0 && len <= WAKE_GLYPH_MAX_BYTES) {
        uint8_t *buf = heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (buf) {
            size_t got = len;
            if (nvs_get_blob(nvs, "wk_glyph", buf, &got) == ESP_OK) {
                (void)music_glyph_cache_ingest(st->glyphs, buf, got);
                uint32_t gh = fnv1a_bytes(buf, got);
                st->saved_glyph_hash = gh;
                atomic_store(&st->wake_glyph_hash, gh);
            }
            free(buf);
        }
    }
    len = 0;
    if (nvs_get_blob(nvs, "wk_cover", NULL, &len) == ESP_OK &&
        len > 0 && len <= WAKE_COVER_MAX_BYTES) {
        uint8_t *buf = heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (buf) {
            size_t got = len;
            if (nvs_get_blob(nvs, "wk_cover", buf, &got) == ESP_OK) {
                music_rgb565_tex_t tex = {0};
                if (music_jpeg_decode_rgb565(buf, got, &tex) == ESP_OK) {
                    swap_cover_texture(st, &tex);
                }
                uint32_t ch = fnv1a_bytes(buf, got);
                st->saved_cover_hash = ch;
                atomic_store(&st->wake_cover_hash, ch);
            }
            free(buf);
        }
    }
    nvs_close(nvs);

    /* Keep wk_snap / wk_glyph / wk_cover in NVS across power cycles so cold boots
     * restore the last cover & page immediately, just like waking from sleep. */
    *out_snap = rec.snap;
    out_snap->conn_state = MUSIC_CONN_CONNECTED;
    out_snap->playing = false;
    out_snap->snapshot_ms = monotonic_ms();
    out_snap->timestamp_ms = 0;
    if (out_page) *out_page = (app_page_t)rec.page;
    if (out_top_tab) *out_top_tab = (app_top_tab_t)rec.top_tab;
    if (out_drawer_tab) *out_drawer_tab = (app_drawer_tab_t)rec.drawer_tab;
    st->saved_snap_hash = compute_snap_hash(&rec.snap, (app_page_t)rec.page,
                                            (app_top_tab_t)rec.top_tab,
                                            (app_drawer_tab_t)rec.drawer_tab);
    ESP_LOGI(TAG, "Restored boot/wake state: track=%s page=%u top=%u drawer=%u",
             out_snap->has_track ? "yes" : "no", (unsigned)rec.page,
             (unsigned)rec.top_tab, (unsigned)rec.drawer_tab);
    return true;
}

static void start_native_network(host_state_t *st)
{
    esp_log_level_set("wifi", ESP_LOG_WARN);
    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES || nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        (void)nvs_flash_erase();
        nvs_err = nvs_flash_init();
    }
    if (nvs_err != ESP_OK) {
        ESP_LOGW(TAG, "nvs_flash_init failed: %s", esp_err_to_name(nvs_err));
    }
    diag_boot();
    uint16_t auto_lock_s = 0;
    uint8_t bright_pct = 100;
    nvs_handle_t app_nvs = 0;
    if (nvs_open(NVS_NAMESPACE_LOCAL, NVS_READONLY, &app_nvs) == ESP_OK) {
        (void)nvs_get_u16(app_nvs, "auto_lock_s", &auto_lock_s);
        (void)nvs_get_u8(app_nvs, "bright_pct", &bright_pct);
        nvs_close(app_nvs);
    }
    app_game_set_auto_lock_seconds(st->game, auto_lock_s);
    st->auto_lock_saved = app_game_get_auto_lock_seconds(st->game);
    app_game_set_brightness_percent(st->game, bright_pct);
    st->brightness_saved = app_game_get_brightness_percent(st->game);
    st->brightness_applied = 100u;
    if (st->brightness_saved != 100u) {
        apply_display_brightness(st, st->brightness_saved, false);
    }

    music_snapshot_t restored_snap;
    app_page_t restored_page = APP_PAGE_COVER;
    app_top_tab_t restored_top_tab = APP_TOP_WALL;
    app_drawer_tab_t restored_drawer_tab = APP_DRAWER_LYRICS;
    const int64_t restore_start_us = esp_timer_get_time();
    const bool restored = restore_wake_state(st, &restored_snap, &restored_page,
                                             &restored_top_tab, &restored_drawer_tab);
    if (restored) {
        app_game_set_music(st->game, &restored_snap, monotonic_ms());
        app_game_restore_page(st->game, restored_page, restored_top_tab, restored_drawer_tab);
    }
    diag_mark(101, 0, 0, (uint32_t)((esp_timer_get_time() - restore_start_us) / 1000LL));

    char shared_ssid[33] = {0};
    char shared_pass[65] = {0};
    if (mosaico_shared_get("wifi_ssid", shared_ssid, sizeof(shared_ssid)) == ESP_OK &&
        shared_ssid[0]) {
        (void)mosaico_shared_get("wifi_password", shared_pass, sizeof(shared_pass));
        ESP_LOGI(TAG, "Reusing saved Vibe Mode Wi-Fi credentials");
    }

    const music_net_config_t net_cfg = {
        .wifi_ssid = shared_ssid,
        .wifi_password = shared_pass,
        .static_host = "",
        .port = 19780,
        .enable_mdns = true,
        .asset_cb = on_net_asset_cb,
        .asset_ctx = st,
        .state_cb = on_net_state_cb,
        .state_ctx = st,
        .power_off_cb = on_net_power_off_cb,
        .power_off_ctx = st,
        .wall_tile_cb = on_net_wall_tile_cb,
        .wall_tile_ctx = st,
    };
    if (music_net_create(&net_cfg, &st->net) == ESP_OK) {
        if (restored) {
            music_net_restore_snapshot(st->net, &restored_snap);
        }
        (void)music_net_start(st->net);
    }
    mbedtls_platform_zeroize(shared_ssid, sizeof(shared_ssid));
    mbedtls_platform_zeroize(shared_pass, sizeof(shared_pass));
}
#endif

static void swap_cover_texture(host_state_t *st, music_rgb565_tex_t *next)
{
    if (st->has_cover_tex) {
        raylib_lite_renderer_unload_texture(st->cover_tex);
        st->has_cover_tex = false;
    }
    music_rgb565_free(&st->cover_buf);
    st->cover_buf = *next;
    memset(next, 0, sizeof(*next));
    if (st->cover_buf.pixels && st->cover_buf.width > 0 && st->cover_buf.height > 0) {
        st->cover_tex = raylib_lite_renderer_register_rgb565(
            st->cover_buf.pixels, st->cover_buf.width, st->cover_buf.height);
        st->has_cover_tex = (st->cover_tex.id != 0u);
    }
}

static bool clone_rgb565_tex(const music_rgb565_tex_t *src, music_rgb565_tex_t *dst)
{
    if (!src || !dst || !src->pixels || src->width == 0 || src->height == 0) {
        return false;
    }
    size_t bytes = (size_t)src->width * (size_t)src->height * sizeof(uint16_t);
#ifdef RAYLIB_LITE_GAME_NATIVE
    uint16_t *copy = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    uint16_t *copy = malloc(bytes);
#endif
    if (!copy) {
        return false;
    }
    memcpy(copy, src->pixels, bytes);
    dst->pixels = copy;
    dst->width = src->width;
    dst->height = src->height;
    return true;
}

static void wall_start_hero(host_state_t *st, uint8_t slot)
{
    if (!st || slot >= WALL_TILE_COUNT) {
        return;
    }
    wall_tile_t *tile = &st->wall_tiles[slot];
    /* If the user tapped a tile mid-flip, freeze it on its visible cur_buf/cur_hash
     * and discard any queued next_buf so visual and wall_play stay 100% locked together. */
    if (tile->flipping) {
        tile->flipping = false;
        tile->flip_t = 0.0f;
        tile->swapped_mid = false;
        if (tile->has_next) {
            raylib_lite_renderer_unload_texture(tile->next_tex);
            tile->next_tex = (raylib_lite_renderer_texture_t){0};
            tile->has_next = false;
        }
        music_rgb565_free(&tile->next_buf);
        tile->next_hash[0] = '\0';
    }
    if (!tile->has_cur || !tile->cur_buf.pixels) {
        app_game_enter_cover_from_hero(st->game);
        return;
    }

    const music_snapshot_t *cur_m = app_game_music(st->game);
    const bool same_cover =
        (cur_m && cur_m->wall_hash[0] && tile->cur_hash[0] &&
         strcmp(tile->cur_hash, cur_m->wall_hash) == 0 && st->has_cover_tex);

    if (!same_cover) {
        music_rgb565_tex_t cloned = {0};
        if (clone_rgb565_tex(&tile->cur_buf, &cloned)) {
#ifdef RAYLIB_LITE_GAME_NATIVE
            if (st->lock && xSemaphoreTake(st->lock, pdMS_TO_TICKS(30)) == pdTRUE) {
                if (st->pending_cover_ready) {
                    music_rgb565_free(&st->pending_cover);
                    st->pending_cover_ready = false;
                }
                xSemaphoreGive(st->lock);
            }
            atomic_store(&st->hero_skip_preview_until_ms, (int64_t)monotonic_ms() + 3500LL);
#endif
            swap_cover_texture(st, &cloned);
        }
    }

    if (!st->has_cover_tex) {
        app_game_enter_cover_from_hero(st->game);
        return;
    }

    st->wall_hero_active = true;
    st->wall_hero_slot = slot;
    st->wall_hero_t = 0.0f;
}

static void wall_accept_tile(host_state_t *st,
                             uint8_t slot,
                             music_rgb565_tex_t *incoming,
                             const char *hash,
                             int16_t queue_idx)
{
    if (!st || !incoming || slot >= WALL_TILE_COUNT) {
        if (incoming) music_rgb565_free(incoming);
        return;
    }
    if (!incoming->pixels || incoming->width == 0 || incoming->height == 0) {
        music_rgb565_free(incoming);
        return;
    }
    wall_tile_t *tile = &st->wall_tiles[slot];
    raylib_lite_renderer_texture_t reg = raylib_lite_renderer_register_rgb565(
        incoming->pixels, incoming->width, incoming->height);
    if (reg.id == 0u) {
        music_rgb565_free(incoming);
        return;
    }

    if (!tile->has_cur) {
        tile->cur_buf = *incoming;
        memset(incoming, 0, sizeof(*incoming));
        tile->cur_tex = reg;
        tile->has_cur = true;
        tile->cur_queue_idx = queue_idx;
        snprintf(tile->cur_hash, sizeof(tile->cur_hash), "%s", hash ? hash : "");
        tile->flipping = true;
        tile->swapped_mid = true;
        tile->flip_mode = (uint8_t)(slot & 1u);
        tile->flip_t = 0.50f; /* Flip-in from edge-on */
        app_game_set_wall_slot(st->game, slot, tile->cur_hash, queue_idx);
        return;
    }

    if (tile->has_next) {
        raylib_lite_renderer_unload_texture(tile->next_tex);
        tile->has_next = false;
    }
    music_rgb565_free(&tile->next_buf);
    tile->next_buf = *incoming;
    memset(incoming, 0, sizeof(*incoming));
    tile->next_tex = reg;
    tile->has_next = true;
    tile->next_queue_idx = queue_idx;
    snprintf(tile->next_hash, sizeof(tile->next_hash), "%s", hash ? hash : "");
    tile->flipping = true;
    tile->swapped_mid = false;
    tile->flip_mode = (uint8_t)((st->wall_flip_seq++ + slot) & 1u);
    tile->flip_t = 0.0f;
}

static void wall_tick_animations(host_state_t *st, float dt)
{
    for (uint8_t s = 0; s < WALL_TILE_COUNT; ++s) {
        wall_tile_t *tile = &st->wall_tiles[s];
        if (!tile->flipping) continue;
        tile->flip_t += dt / WALL_FLIP_DURATION_S;
        if (!tile->swapped_mid && tile->flip_t >= 0.5f) {
            tile->swapped_mid = true;
            if (tile->has_next) {
                if (tile->has_cur) {
                    raylib_lite_renderer_unload_texture(tile->cur_tex);
                    tile->has_cur = false;
                }
                music_rgb565_free(&tile->cur_buf);
                tile->cur_buf = tile->next_buf;
                memset(&tile->next_buf, 0, sizeof(tile->next_buf));
                tile->cur_tex = tile->next_tex;
                tile->next_tex = (raylib_lite_renderer_texture_t){0};
                tile->has_cur = true;
                tile->has_next = false;
                tile->cur_queue_idx = tile->next_queue_idx;
                memcpy(tile->cur_hash, tile->next_hash, sizeof(tile->cur_hash));
                tile->next_hash[0] = '\0';
                app_game_set_wall_slot(st->game, s, tile->cur_hash, tile->cur_queue_idx);
            }
        }
        if (tile->flip_t >= 1.0f) {
            tile->flip_t = 0.0f;
            tile->flipping = false;
        }
    }
}

static void wall_free_all(host_state_t *st)
{
    for (int s = 0; s < WALL_TILE_COUNT; ++s) {
        wall_tile_t *tile = &st->wall_tiles[s];
        if (tile->has_cur) {
            raylib_lite_renderer_unload_texture(tile->cur_tex);
            tile->has_cur = false;
        }
        music_rgb565_free(&tile->cur_buf);
        if (tile->has_next) {
            raylib_lite_renderer_unload_texture(tile->next_tex);
            tile->has_next = false;
        }
        music_rgb565_free(&tile->next_buf);
#ifdef RAYLIB_LITE_GAME_NATIVE
        if (st->pending_wall[s].ready) {
            music_rgb565_free(&st->pending_wall[s].decoded);
            st->pending_wall[s].ready = false;
        }
#endif
    }
}

static void draw_rtex(raylib_lite_renderer_texture_t tex,
                      float dx,
                      float dy,
                      float dw,
                      float dh,
                      Color tint)
{
    raylib_lite_renderer_draw_texture_pro(
        tex,
        (raylib_lite_renderer_rect_t){0.0f, 0.0f, (float)tex.width, (float)tex.height},
        (raylib_lite_renderer_rect_t){dx, dy, dw, dh},
        (raylib_lite_renderer_vec2_t){0.0f, 0.0f},
        0.0f,
        (raylib_lite_renderer_color_t){tint.r, tint.g, tint.b, tint.a});
}

/* --- Page 0: Pixel Control Deck (Settings, ZERO Rounded Corners) --- */

static void render_settings_page(const app_game_snapshot_t *snap,
                                 const music_snapshot_t *m,
                                 int oy)
{
    if (oy <= -GAME_HEIGHT || oy >= GAME_HEIGHT) return;

    const bool pdown = snap->pointer_down && snap->target_page == APP_PAGE_SETTINGS;
    const int px = snap->pointer_x;
    const int py = snap->pointer_y;

    /* Header strip inside R60 safe top */
    draw_px_panel(76, oy + 18, 328, 38, PX_SURFACE, PX_BORDER, 4);
    DrawRectangle(90, oy + 32, 10, 10, snap->connected ? PX_MINT : PX_AMBER);
    char host_buf[32];
    if (snap->connected) {
        snprintf(host_buf, sizeof(host_buf), "%.14s", m->host_label[0] ? m->host_label : "MAC CORE");
    } else {
        snprintf(host_buf, sizeof(host_buf), "CONNECTING");
    }
    draw_silk_str(host_buf, 110, oy + 31, 2, PX_WHITE, false);

    char fps_buf[16];
    snprintf(fps_buf, sizeof(fps_buf), "%dFPS", GetFPS());
    int fw = measure_silk_str(fps_buf, 2);
    DrawRectangle(394 - fw - 10, oy + 26, fw + 8, 22, PX_BG);
    DrawRectangleLines(394 - fw - 10, oy + 26, fw + 8, 22, PX_BORDER);
    draw_silk_str(fps_buf, 394 - fw - 6, oy + 32, 2, PX_MINT, false);

    /* Card 1: TRANSPORT Deck */
    draw_px_panel(34, oy + 64, 412, 88, PX_SURFACE, PX_BORDER, 4);
    draw_silk_str("TRANSPORT", 50, oy + 70, 2, PX_MUTED, false);

    bool p_prev = pdown && point_in_rect(px, py, 50, 84, 98, 54);
    bool p_pp   = pdown && point_in_rect(px, py, 166, 84, 148, 54);
    bool p_next = pdown && point_in_rect(px, py, 332, 84, 98, 54);

    draw_px_button(50, oy + 84, 98, 54, PX_SURFACE_ALT, PX_BORDER, p_prev);
    draw_px_prev(99 + (p_prev ? 2 : 0), oy + 111 + (p_prev ? 2 : 0), 4, PX_WHITE);

    draw_px_button(166, oy + 84, 148, 54, PX_ACCENT, PX_WHITE, p_pp);
    if (snap->playing) {
        draw_px_pause(240 + (p_pp ? 2 : 0), oy + 111 + (p_pp ? 2 : 0), 4, PX_WHITE);
    } else {
        draw_px_play(242 + (p_pp ? 2 : 0), oy + 111 + (p_pp ? 2 : 0), 4, PX_WHITE);
    }

    draw_px_button(332, oy + 84, 98, 54, PX_SURFACE_ALT, PX_BORDER, p_next);
    draw_px_next(381 + (p_next ? 2 : 0), oy + 111 + (p_next ? 2 : 0), 4, PX_WHITE);

    /* Card 2: Segmented Pixel LED Volume Meter */
    draw_px_panel(34, oy + 160, 412, 86, PX_SURFACE, PX_BORDER, 4);
    draw_px_speaker(50, oy + 172, 2, PX_SEC);
    draw_silk_str("VOLUME", 76, oy + 174, 2, PX_MUTED, false);

    int vol = (snap->volume_percent >= 0) ? (int)snap->volume_percent : 0;
    char vbuf[16];
    snprintf(vbuf, sizeof(vbuf), snap->volume_percent >= 0 ? "%02d%%" : "--%%", vol);
    int vw = measure_silk_str(vbuf, 3);
    draw_silk_str(vbuf, 430 - vw, oy + 168, 3, PX_WHITE, false);

    DrawRectangle(50, oy + 194, 380, 36, PX_BG);
    DrawRectangleLines(50, oy + 194, 380, 36, snap->vol_dragging ? PX_ACCENT : PX_BORDER);

    const int segs = 20;
    const int lit = (vol * segs + 49) / 100;
    for (int i = 0; i < segs; ++i) {
        int sx = 58 + i * 18;
        Color sc = (Color){32, 32, 52, 255};
        if (i < lit) {
            if (i >= 16) sc = PX_AMBER;
            else if (i >= 11) sc = PX_ACCENT;
            else sc = PX_MINT;
        }
        DrawRectangle(sx, oy + 201, 14, 22, sc);
    }
    if (snap->vol_dragging) {
        int cx = 56 + (368 * vol) / 100;
        DrawRectangle(cx - 2, oy + 190, 4, 44, PX_WHITE);
    }

    /* Card 3: Source selector (Auto / NetEase / Bodian Music) */
    draw_px_panel(34, oy + 254, 412, 64, PX_SURFACE, PX_BORDER, 4);
    draw_silk_str("SOURCE", 50, oy + 261, 2, PX_MUTED, false);

    int src_sel = 0;
    if (m->source_mode[0] && strcmp(m->source_mode, "netease") == 0) src_sel = 1;
    else if (m->source_mode[0] && strcmp(m->source_mode, "bodian") == 0) src_sel = 2;

    const int sx[3] = {50, 179, 308};
    const int sw[3] = {122, 122, 122};
    const char *slabels[3] = {"AUTO", "NETEASE", "BODIAN"};
    for (int i = 0; i < 3; ++i) {
        bool pressed = pdown && point_in_rect(px, py, sx[i], 274, sw[i], 36);
        bool active = (src_sel == i);
        draw_px_button(sx[i], oy + 274, sw[i], 36,
                       active ? PX_ACCENT : PX_SURFACE_ALT,
                       active ? PX_WHITE : PX_BORDER, pressed);
        int tw = measure_silk_str(slabels[i], 2);
        draw_silk_str(slabels[i], sx[i] + (sw[i] - tw) / 2 + (pressed ? 2 : 0),
                      oy + 286 + (pressed ? 2 : 0), 2,
                      active ? PX_WHITE : PX_MUTED, false);
    }

    /* Card 4: Auto-lock timeout + reconnect */
    draw_px_panel(34, oy + 326, 412, 90, PX_SURFACE, PX_BORDER, 4);
    bool p_lock = pdown && point_in_rect(px, py, 50, 332, 380, 36);
    bool p_sync = pdown && point_in_rect(px, py, 50, 374, 380, 36);

    draw_px_button(50, oy + 332, 380, 36, PX_SURFACE_ALT, PX_BORDER, p_lock);
    char lbuf[32];
    const uint16_t auto_s = snap->auto_lock_seconds;
    if (auto_s == 10u) snprintf(lbuf, sizeof(lbuf), "AUTO LOCK: 10S");
    else if (auto_s == 30u) snprintf(lbuf, sizeof(lbuf), "AUTO LOCK: 30S");
    else if (auto_s == 60u) snprintf(lbuf, sizeof(lbuf), "AUTO LOCK: 1MIN");
    else snprintf(lbuf, sizeof(lbuf), "AUTO LOCK: OFF");
    int lw = measure_silk_str(lbuf, 2);
    draw_silk_str(lbuf, 50 + (380 - lw) / 2 + (p_lock ? 2 : 0),
                  oy + 343 + (p_lock ? 2 : 0), 2,
                  auto_s > 0u ? PX_AMBER : PX_WHITE, false);

    draw_px_button(50, oy + 374, 380, 36, PX_SURFACE_ALT, PX_BORDER, p_sync);
    int ryw = measure_silk_str("RECONNECT", 2);
    draw_silk_str("RECONNECT", 50 + (380 - ryw) / 2 + (p_sync ? 2 : 0),
                  oy + 385 + (p_sync ? 2 : 0), 2, PX_MINT, false);

    const char *cue = "SWIPE UP : COVER";
    int cw = measure_silk_str(cue, 2);
    draw_silk_str(cue, 240 - cw / 2, oy + 430, 2, PX_MUTED, false);
}

/* --- Page 1: Immersive Full-Bleed Cover + Pixel HUD Overlay --- */

static void render_disconnected_page(const host_state_t *st, int oy)
{
    if (oy <= -GAME_HEIGHT || oy >= GAME_HEIGHT) return;

    DrawRectangle(0, oy, GAME_WIDTH, GAME_HEIGHT, PX_BG);
    DrawRectangleGradientV(0, oy, GAME_WIDTH, GAME_HEIGHT,
                           (Color){13, 12, 26, 255},
                           (Color){9, 9, 16, 255});

    /* Brand header */
    const char *brand = "MOSAICO DECK";
    int bw = measure_silk_str(brand, 3);
    draw_silk_str(brand, 240 - bw / 2, oy + 24, 3, PX_WHITE, true);
    DrawRectangle(198, oy + 56, 84, 3, PX_ACCENT);

    /* QR panel: 31x31 modules + 4-module quiet zone, 7px modules. */
    const int module = 7;
    const int quiet = 4 * module;
    const int qr_px = MOSAICO_CONNECT_QR_DIM * module;
    const int panel = qr_px + quiet * 2;
    const int panel_x = (GAME_WIDTH - panel) / 2;
    const int panel_y = 72;
    draw_px_panel(panel_x, oy + panel_y, panel, panel,
                  (Color){248, 250, 252, 255}, (Color){248, 250, 252, 255}, 4);

    const int qr_x = panel_x + quiet;
    const int qr_y = oy + panel_y + quiet;
    for (int row = 0; row < MOSAICO_CONNECT_QR_DIM; ++row) {
        const char *bits = k_mosaico_connect_qr[row];
        int run_start = -1;
        for (int col = 0; col <= MOSAICO_CONNECT_QR_DIM; ++col) {
            bool dark = (col < MOSAICO_CONNECT_QR_DIM && bits[col] == '1');
            if (dark && run_start < 0) {
                run_start = col;
            } else if (!dark && run_start >= 0) {
                DrawRectangle(qr_x + run_start * module,
                              qr_y + row * module,
                              (col - run_start) * module, module,
                              (Color){9, 9, 16, 255});
                run_start = -1;
            }
        }
    }

    /* Chinese prompt (embedded MGPK fallback glyph pack; no host required). */
    draw_utf8_line(st->glyphs, "未连接，请启动桌面端",
                   40, oy + 362, 28, 400, PX_WHITE, true, true);

    /* Repository URL hint for manual access. */
    const char *repo = "github.com/tiiime/MosaicoDeck";
    int rw = measure_silk_str(repo, 2);
    draw_silk_str(repo, 240 - rw / 2, oy + 420, 2, PX_MUTED, false);
}

static void render_cover_page(const host_state_t *st,
                              const app_game_snapshot_t *snap,
                              const music_snapshot_t *m,
                              int oy)
{
    if (oy <= -GAME_HEIGHT || oy >= GAME_HEIGHT) return;

    if (!snap->connected) {
        render_disconnected_page(st, oy);
        return;
    }

    const int dx = (int)snap->cover_drag_x;
    const float hud_a = st->has_cover_tex ? snap->cover_hud_alpha : 1.0f;

    if (st->has_cover_tex) {
        draw_rtex(st->cover_tex, (float)dx, (float)oy, 480.0f, 480.0f, PX_WHITE);
        if (hud_a > 0.02f) {
            /* Deep smooth bottom scrim fades out cleanly with HUD */
            DrawRectangleGradientV(0, oy + 236, 480, 244,
                                   (Color){9, 9, 16, 0},
                                   (Color){9, 9, 16, (uint8_t)(245.0f * hud_a)});
        }
    } else {
        /* Crisp pixel standby frame */
        draw_px_panel(168 + dx, oy + 128, 144, 144, PX_SURFACE, PX_BORDER, 6);
        draw_px_play(242 + dx, oy + 200, 6, PX_ACCENT);
    }

    if (hud_a > 0.02f) {
        /* Minimal 3-block pixel swipe indicator at top center (R60 safe) */
        DrawRectangle(216, oy + 12, 48, 4, (Color){248, 250, 252, (uint8_t)(120.0f * hud_a)});

        /* Title & Artist with crisp 2px hard black pixel shadow */
        const char *title_str = "WAITING FOR MUSIC";
        const char *artist_str = m->status_text[0] ? m->status_text : "CONNECT MAC CORE";
        if (snap->connected) {
            if (snap->has_track) {
                title_str = m->title_utf8[0] ? m->title_utf8 : (m->title[0] ? m->title : "NOW PLAYING");
                artist_str = m->artist_utf8[0] ? m->artist_utf8 : (m->artist[0] ? m->artist : m->source_name);
            } else {
                title_str = "NO TRACK PLAYING";
                artist_str = "START MUSIC ON MAC";
            }
        }

        draw_utf8_line(st->glyphs, title_str, 40 + dx / 3, oy + 334, 28, 400,
                       color_mul_alpha(PX_WHITE, hud_a), false, true);
        draw_utf8_line(st->glyphs, artist_str, 40 + dx / 3, oy + 370, 18, 400,
                       color_mul_alpha(PX_SEC, hud_a), false, true);

        /* Retro Segmented Pixel LED Progress Bar (30 crisp blocks, ZERO rounded corners!) */
        const int bar_x = 58;
        const int bar_y = oy + 406;
        const int bar_w = 364;
        const int bar_h = 12;
        DrawRectangle(bar_x + 2, bar_y + 2, bar_w, bar_h, color_mul_alpha(PX_SHADOW, hud_a));
        DrawRectangle(bar_x, bar_y, bar_w, bar_h, (Color){12, 12, 22, (uint8_t)(220.0f * hud_a)});
        DrawRectangleLines(bar_x, bar_y, bar_w, bar_h,
                           (Color){82, 88, 118, (uint8_t)(220.0f * hud_a)});

        const int total_blocks = 30;
        int filled_blocks = 0;
        if (snap->has_track && snap->duration_ms > 0u) {
            filled_blocks = (int)(((uint64_t)snap->elapsed_ms * (uint64_t)total_blocks) /
                                  snap->duration_ms);
            if (filled_blocks > total_blocks) filled_blocks = total_blocks;
        }
        for (int i = 0; i < total_blocks; ++i) {
            int bx = bar_x + 4 + i * 12;
            Color bc = (i < filled_blocks)
                           ? ((i == filled_blocks - 1 && snap->playing) ? PX_WHITE : PX_ACCENT)
                           : (Color){44, 46, 68, 175};
            DrawRectangle(bx, bar_y + 3, 9, 6, color_mul_alpha(bc, hud_a));
        }

        /* Pixel timers + live 3-bar mini EQ next to elapsed time */
        char tl[12], tr[12];
        format_mmss(snap->elapsed_ms / 1000u, tl, sizeof(tl));
        format_mmss(snap->duration_ms / 1000u, tr, sizeof(tr));
        draw_silk_str(tl, 60, oy + 428, 2, color_mul_alpha(PX_WHITE, hud_a), true);

        if (snap->playing) {
            int eq_x = 60 + measure_silk_str(tl, 2) + 12;
            Color eqc = color_mul_alpha(PX_MINT, hud_a);
            for (int b = 0; b < 3; ++b) {
                int bh = 2 + (int)(snap->eq_bars[b * 5 + 3] * 10.0f);
                if (bh > 12) bh = 12;
                bh = (bh / 2) * 2;
                DrawRectangle(eq_x + b * 6, oy + 438 - bh, 4, bh, eqc);
            }
        }

        int trw = measure_silk_str(tr, 2);
        draw_silk_str(tr, 420 - trw, oy + 428, 2, color_mul_alpha(PX_SEC, hud_a), true);

        /* Bottom pixel swipe indicator */
        DrawRectangle(216, oy + 462, 48, 4, (Color){248, 250, 252, (uint8_t)(120.0f * hud_a)});
    }

    /* Hold-to-Lock / Hold-to-Unlock Pixel Charge Indicator */
    if (snap->lock_hold_progress > 0.01f) {
        const Color accent = snap->cover_locked ? PX_MINT : PX_AMBER;
        const int bx = 148, by = oy + 204, bw = 184, bh = 64;
        draw_px_panel(bx, by, bw, bh, (Color){14, 14, 26, 238}, accent, 4);
        const char *lbl = snap->cover_locked ? "UNLOCKING" : "LOCKING";
        int lw = measure_silk_str(lbl, 2);
        draw_silk_str(lbl, 240 - lw / 2, by + 12, 2, accent, false);

        DrawRectangle(bx + 16, by + 34, 152, 16, PX_BG);
        DrawRectangleLines(bx + 16, by + 34, 152, 16, PX_BORDER);
        int lit = (int)(snap->lock_hold_progress * 12.0f + 0.5f);
        if (lit > 12) lit = 12;
        for (int i = 0; i < 12; ++i) {
            DrawRectangle(bx + 20 + i * 12, by + 38, 9, 8,
                          (i < lit) ? accent : (Color){34, 34, 54, 255});
        }
    }

    /* Sharp Expanding Square Pixel Ripple on Tap */
    if (snap->ripple_alpha > 0.04f) {
        int r = ((int)snap->ripple_radius / 2) * 2;
        Color rc = {255, 107, 74, (uint8_t)(snap->ripple_alpha * 220.0f)};
        int rx = snap->ripple_x - r;
        int ry = oy + snap->ripple_y - r;
        int rw = r * 2;
        DrawRectangle(rx, ry, rw, 2, rc);
        DrawRectangle(rx, ry + rw - 2, rw, 2, rc);
        DrawRectangle(rx, ry, 2, rw, rc);
        DrawRectangle(rx + rw - 2, ry, 2, rw, rc);
    }

}

static void render_toast_overlay(const app_game_snapshot_t *snap)
{
    /* Crisp Rectangular Pixel Toast (ZERO Circles/Roundness!) */
    if (snap->toast_kind != APP_TOAST_NONE && snap->toast_alpha > 0.04f) {
        uint8_t ba = (uint8_t)(snap->toast_alpha * 235.0f);
        uint8_t fa = (uint8_t)(snap->toast_alpha * 255.0f);
        bool is_lock_toast = (snap->toast_kind == APP_TOAST_LOCK ||
                              snap->toast_kind == APP_TOAST_UNLOCK);
        int tw = is_lock_toast ? 176 : 88;
        int th = is_lock_toast ? 114 : 88;
        int tx = 240 - tw / 2;
        int ty = 220 - th / 2;
        Color border = (snap->toast_kind == APP_TOAST_LOCK)
                           ? (Color){251, 191, 36, fa}
                           : ((snap->toast_kind == APP_TOAST_UNLOCK)
                                  ? (Color){34, 197, 94, fa}
                                  : (Color){255, 107, 74, fa});
        Color bg = {14, 14, 26, ba};

        DrawRectangle(tx + 4, ty + 4, tw, th, (Color){0, 0, 0, (uint8_t)(ba * 3u / 4u)});
        DrawRectangle(tx, ty, tw, th, bg);
        DrawRectangle(tx, ty, tw, 2, border);
        DrawRectangle(tx, ty + th - 2, tw, 2, border);
        DrawRectangle(tx, ty, 2, th, border);
        DrawRectangle(tx + tw - 2, ty, 2, th, border);

        Color ic = {248, 250, 252, fa};
        switch (snap->toast_kind) {
        case APP_TOAST_PLAY:
            draw_px_play(242, 220, 5, ic);
            break;
        case APP_TOAST_PAUSE:
            draw_px_pause(240, 220, 5, ic);
            break;
        case APP_TOAST_NEXT:
            draw_px_next(240, 220, 5, ic);
            break;
        case APP_TOAST_PREV:
            draw_px_prev(240, 220, 5, ic);
            break;
        case APP_TOAST_LOCK: {
            draw_px_lock(240, ty + 36, 4, border, bg, false);
            int lw = measure_silk_str("LOCKED", 2);
            draw_silk_str("LOCKED", 240 - lw / 2, ty + 68, 2, border, false);
            int hw = measure_silk_str("HOLD TO UNLOCK", 2);
            draw_silk_str("HOLD TO UNLOCK", 240 - hw / 2, ty + 88, 2,
                          (Color){148, 163, 184, fa}, false);
            break;
        }
        case APP_TOAST_UNLOCK: {
            draw_px_lock(240, ty + 40, 4, border, bg, true);
            int lw = measure_silk_str("UNLOCKED", 2);
            draw_silk_str("UNLOCKED", 240 - lw / 2, ty + 76, 2, border, false);
            break;
        }
        default:
            break;
        }
    }
}

static void draw_quick_meter_card(int x,
                                  int y,
                                  int w,
                                  int h,
                                  const char *label,
                                  int value_pct,
                                  bool available,
                                  bool active,
                                  bool is_brightness,
                                  Color accent,
                                  float alpha)
{
    const Color bg = color_mul_alpha(PX_SURFACE, alpha);
    const Color border = color_mul_alpha(active ? accent : PX_BORDER, alpha);
    const Color shadow = color_mul_alpha(PX_SHADOW, alpha);
    DrawRectangle(x + 4, y + 4, w, h, shadow);
    DrawRectangle(x, y, w, h, bg);
    DrawRectangle(x, y, w, 2, border);
    DrawRectangle(x, y + h - 2, w, 2, border);
    DrawRectangle(x, y, 2, h, border);
    DrawRectangle(x + w - 2, y, 2, h, border);
    DrawRectangle(x + 2, y + 2, w - 4, 2,
                  (Color){255, 255, 255, (uint8_t)(22.0f * alpha)});

    const Color head_c = color_mul_alpha(
        !available ? PX_MUTED : (active ? accent : PX_WHITE), alpha);
    if (is_brightness) {
        draw_px_sun(x + w / 2, y + 22, 2, head_c);
    } else {
        draw_px_speaker(x + w / 2 - 8, y + 15, 2, head_c);
    }
    int lw = measure_silk_str(label, 2);
    draw_silk_str(label, x + (w - lw) / 2, y + 38, 2, head_c, false);

    /* 20 crisp vertical segmented LED blocks (bottom-to-top fill) */
    const int segs = 20;
    const int bar_x = x + 16;
    const int bar_y = y + 60;
    const int bar_w = w - 32;
    const int bar_h = 212;
    DrawRectangle(bar_x, bar_y, bar_w, bar_h,
                  (Color){10, 10, 20, (uint8_t)(235.0f * alpha)});
    DrawRectangleLines(bar_x, bar_y, bar_w, bar_h,
                       color_mul_alpha(active ? accent : PX_BORDER, alpha));

    int clamped = value_pct < 0 ? 0 : (value_pct > 100 ? 100 : value_pct);
    int lit = available ? ((clamped * segs + 50) / 100) : 0;
    if (available && clamped > 0 && lit == 0) lit = 1;
    if (lit > segs) lit = segs;

    for (int i = 0; i < segs; ++i) {
        /* i=0 is bottom segment, i=segs-1 is top segment */
        int sy = bar_y + bar_h - 12 - i * 10;
        Color sc;
        if (i < lit) {
            sc = (i == lit - 1 && active) ? PX_WHITE : accent;
        } else {
            sc = (Color){36, 38, 56, 200};
        }
        DrawRectangle(bar_x + 5, sy, bar_w - 10, 6, color_mul_alpha(sc, alpha));
    }

    char vbuf[12];
    if (available) {
        snprintf(vbuf, sizeof(vbuf), "%d%%", clamped);
    } else {
        snprintf(vbuf, sizeof(vbuf), "--%%");
    }
    int vw = measure_silk_str(vbuf, 2);
    draw_silk_str(vbuf, x + (w - vw) / 2, y + h - 34, 2,
                  color_mul_alpha(available ? PX_WHITE : PX_MUTED, alpha), false);
}

static void render_quick_adjust_overlay(const app_game_snapshot_t *snap)
{
    const float a = snap->quick_hud_alpha;
    if (a <= 0.02f) return;

    /* Subtle OLED scrim so vertical meters stand out on bright album covers */
    DrawRectangle(0, 0, GAME_WIDTH, GAME_HEIGHT,
                  (Color){6, 6, 12, (uint8_t)(124.0f * a)});

    const bool vol_avail = snap->connected && snap->volume_percent >= 0;
    const bool vol_active = (snap->quick_axis == APP_QUICK_VOLUME);
    const bool bri_active = (snap->quick_axis == APP_QUICK_BRIGHTNESS);

    draw_quick_meter_card(44, 72, 100, 326, "VOL",
                          snap->volume_percent, vol_avail, vol_active,
                          false, PX_ACCENT, a);
    draw_quick_meter_card(336, 72, 100, 326, "BRI",
                          (int)snap->brightness_percent, true, bri_active,
                          true, PX_AMBER, a);

    /* Bottom-center sharp pixel status/hint pill */
    const int px = 114, py = 414, pw = 252, ph = 34;
    const Color pill_border = color_mul_alpha(
        vol_active ? PX_ACCENT : (bri_active ? PX_AMBER : PX_BORDER), a);
    DrawRectangle(px + 3, py + 3, pw, ph, color_mul_alpha(PX_SHADOW, a));
    DrawRectangle(px, py, pw, ph, color_mul_alpha(PX_SURFACE, a));
    DrawRectangle(px, py, pw, 2, pill_border);
    DrawRectangle(px, py + ph - 2, pw, 2, pill_border);
    DrawRectangle(px, py, 2, ph, pill_border);
    DrawRectangle(px + pw - 2, py, 2, ph, pill_border);

    char hint[32];
    if (vol_active && vol_avail) {
        snprintf(hint, sizeof(hint), "VOLUME  %d%%", (int)snap->volume_percent);
    } else if (bri_active) {
        snprintf(hint, sizeof(hint), "BRIGHT  %u%%", (unsigned)snap->brightness_percent);
    } else {
        snprintf(hint, sizeof(hint), "L:VOL   R:BRI");
    }
    int hw = measure_silk_str(hint, 2);
    Color hc = vol_active ? PX_ACCENT : (bri_active ? PX_AMBER : PX_WHITE);
    draw_silk_str(hint, 240 - hw / 2, py + 10, 2, color_mul_alpha(hc, a), false);
}

/* --- Page 2: Sharp Pixel 3-Tab Cover Wall | Lyrics | Playlist Drawer --- */

static void render_wall_grid(const host_state_t *st,
                             const app_game_snapshot_t *snap,
                             const music_snapshot_t *m,
                             int oy)
{
    DrawRectangle(0, oy, GAME_WIDTH, GAME_HEIGHT, PX_BG);

    for (int s = 0; s < WALL_TILE_COUNT; ++s) {
        const int row = s / 3;
        const int col = s % 3;
        const int cx = col * 160 + 1;
        const int cy = oy + row * 160 + 1;
        const int cw = 158;
        const int ch = 158;
        const wall_tile_t *tile = &st->wall_tiles[s];

        DrawRectangle(cx, cy, cw, ch, (Color){14, 14, 24, 255});

        /* While a tile is lifted in Hero zoom, leave its grid cell recessed dark */
        if (st->wall_hero_active && s == (int)st->wall_hero_slot) {
            DrawRectangle(cx, cy, cw, ch, PX_BG);
            continue;
        }

        if (tile->has_cur) {
            float scale = 1.0f;
            bool is_flipping = tile->flipping;
            if (is_flipping) {
                float t = tile->flip_t;
                if (t < 0.0f) t = 0.0f;
                if (t > 1.0f) t = 1.0f;
                /* Smooth cubic ease-in-out for classic 3D card-flip feel */
                float u = (t < 0.5f)
                              ? (4.0f * t * t * t)
                              : (1.0f - powf(-2.0f * t + 2.0f, 3.0f) * 0.5f);
                scale = fabsf(cosf(u * 3.14159265f));
            }
            uint8_t shade = is_flipping ? (uint8_t)(120 + (int)(135.0f * scale)) : 255u;
            Color tint = {shade, shade, shade, 255};

            if (!is_flipping) {
                draw_rtex(tile->cur_tex, (float)cx, (float)cy, (float)cw, (float)ch, tint);
            } else if (tile->flip_mode == 0u) {
                /* Horizontal 3D card flip */
                float dw = (float)cw * scale;
                if (dw < 2.0f) dw = 2.0f;
                float dx = (float)cx + ((float)cw - dw) * 0.5f;
                draw_rtex(tile->cur_tex, dx, (float)cy, dw, (float)ch, tint);
                uint8_t glint_a = (uint8_t)((1.0f - scale) * 110.0f);
                DrawRectangle((int)dx, cy, 2, ch, (Color){255, 255, 255, glint_a});
            } else {
                /* Vertical 3D card flip */
                float dh = (float)ch * scale;
                if (dh < 2.0f) dh = 2.0f;
                float dy = (float)cy + ((float)ch - dh) * 0.5f;
                draw_rtex(tile->cur_tex, (float)cx, dy, (float)cw, dh, tint);
                uint8_t glint_a = (uint8_t)((1.0f - scale) * 110.0f);
                DrawRectangle(cx, (int)dy, cw, 2, (Color){255, 255, 255, glint_a});
            }

            /* Highlight currently active track's tile by exact cover asset hash */
            if (!is_flipping && snap->has_track &&
                m->wall_hash[0] && tile->cur_hash[0] &&
                strcmp(tile->cur_hash, m->wall_hash) == 0) {
                const Color frame_c = snap->playing ? PX_ACCENT : PX_AMBER;
                const int bw = snap->playing ? 4 : 3;
                /* Outer sharp pixel accent frame */
                DrawRectangle(cx, cy, cw, bw, frame_c);
                DrawRectangle(cx, cy + ch - bw, cw, bw, frame_c);
                DrawRectangle(cx, cy, bw, ch, frame_c);
                DrawRectangle(cx + cw - bw, cy, bw, ch, frame_c);
                /* Inner dark contrast hairline so frame pops on red/bright covers */
                DrawRectangle(cx + bw, cy + bw, cw - bw * 2, 2, PX_BG);
                DrawRectangle(cx + bw, cy + ch - bw - 2, cw - bw * 2, 2, PX_BG);
                DrawRectangle(cx + bw, cy + bw, 2, ch - bw * 2, PX_BG);
                DrawRectangle(cx + cw - bw - 2, cy + bw, 2, ch - bw * 2, PX_BG);

                if (snap->playing) {
                    /* Bottom-right sharp pixel EQ badge (40x24) */
                    const int bx = cx + cw - 46;
                    const int by = cy + ch - 30;
                    DrawRectangle(bx + 2, by + 2, 40, 24, PX_SHADOW);
                    DrawRectangle(bx, by, 40, 24, (Color){9, 9, 16, 238});
                    DrawRectangle(bx, by, 40, 2, PX_ACCENT);
                    DrawRectangle(bx, by + 22, 40, 2, PX_ACCENT);
                    DrawRectangle(bx, by, 2, 24, PX_ACCENT);
                    DrawRectangle(bx + 38, by, 2, 24, PX_ACCENT);
                    for (int b = 0; b < 4; ++b) {
                        int bh = 4 + (int)(snap->eq_bars[b * 4 + 2] * 12.0f);
                        if (bh > 14) bh = 14;
                        bh = (bh / 2) * 2;
                        DrawRectangle(bx + 6 + b * 8, by + 19 - bh, 5, bh, PX_MINT);
                    }
                    /* Top-left crisp pixel NOW indicator plate */
                    const int tx = cx + 6;
                    const int ty = cy + 6;
                    const int nw = measure_silk_str("NOW", 1);
                    const int tw = nw + 12;
                    DrawRectangle(tx, ty, tw, 16, (Color){9, 9, 16, 228});
                    DrawRectangle(tx, ty, 3, 16, PX_ACCENT);
                    draw_silk_str("NOW", tx + 7, ty + 4, 1, PX_WHITE, false);
                } else {
                    /* Bottom-right sharp pixel PAUSED badge (32x22) */
                    const int bx = cx + cw - 38;
                    const int by = cy + ch - 28;
                    DrawRectangle(bx + 2, by + 2, 32, 22, PX_SHADOW);
                    DrawRectangle(bx, by, 32, 22, (Color){9, 9, 16, 238});
                    DrawRectangle(bx, by, 32, 2, PX_AMBER);
                    DrawRectangle(bx, by + 20, 32, 2, PX_AMBER);
                    DrawRectangle(bx, by, 2, 22, PX_AMBER);
                    DrawRectangle(bx + 30, by, 2, 22, PX_AMBER);
                    DrawRectangle(bx + 9, by + 5, 4, 12, PX_AMBER);
                    DrawRectangle(bx + 19, by + 5, 4, 12, PX_AMBER);
                }
            }
        } else {
            /* Subtle animated pixel loading placeholder */
            float pulse = 0.5f + 0.5f * sinf((float)snap->tick * 0.08f + (float)s * 0.7f);
            uint8_t ba = (uint8_t)(40 + (int)(45.0f * pulse));
            DrawRectangle(cx + 2, cy + 2, cw - 4, ch - 4, PX_SURFACE);
            DrawRectangleLines(cx + 28, cy + 28, cw - 56, ch - 56, (Color){82, 88, 126, ba});
        }
    }

    if (snap->ripple_alpha > 0.04f) {
        int r = ((int)snap->ripple_radius / 2) * 2;
        Color rc = {255, 107, 74, (uint8_t)(snap->ripple_alpha * 220.0f)};
        int rx = snap->ripple_x - r;
        int ry = oy + snap->ripple_y - r;
        int rw = r * 2;
        DrawRectangle(rx, ry, rw, 2, rc);
        DrawRectangle(rx, ry + rw - 2, rw, 2, rc);
        DrawRectangle(rx, ry, 2, rw, rc);
        DrawRectangle(rx + rw - 2, ry, 2, rw, rc);
    }
}

static void render_wall_hero_overlay(const host_state_t *st,
                                     const app_game_snapshot_t *snap,
                                     const music_snapshot_t *m)
{
    /* 1. Remaining 8 wall tiles underneath (lifted slot stays recessed) */
    render_wall_grid(st, snap, m, 0);

    float t = st->wall_hero_t;
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    /* Smooth cubic ease-out: snappy lift-off, soft lock into fullscreen */
    const float inv = 1.0f - t;
    const float e = 1.0f - inv * inv * inv;

    /* 2. Progressive obsidian dim scrim pushing surrounding tiles into depth */
    uint8_t scrim_a = (uint8_t)(e * 215.0f);
    if (scrim_a > 0u) {
        DrawRectangle(0, 0, GAME_WIDTH, GAME_HEIGHT, (Color){9, 9, 16, scrim_a});
    }

    /* 3. Expanding Hero album cover from tapped 158x158 tile -> 480x480 fullscreen */
    const int row = (int)(st->wall_hero_slot / 3u);
    const int col = (int)(st->wall_hero_slot % 3u);
    const float sx = (float)(col * 160 + 1);
    const float sy = (float)(row * 160 + 1);
    const float sw = 158.0f;
    const float sh = 158.0f;

    const float hx = sx * (1.0f - e);
    const float hy = sy * (1.0f - e);
    const float hw = sw + ((float)GAME_WIDTH - sw) * e;
    const float hh = sh + ((float)GAME_HEIGHT - sh) * e;

    /* Hard pixel drop shadow that melts away as the cover locks fullscreen */
    const int shadow_px = (int)roundf(10.0f * (1.0f - e));
    if (shadow_px > 0) {
        uint8_t sa = (uint8_t)((1.0f - e) * 210.0f);
        DrawRectangle((int)roundf(hx) + shadow_px, (int)roundf(hy) + shadow_px,
                      (int)roundf(hw), (int)roundf(hh), (Color){0, 0, 0, sa});
    }

    draw_rtex(st->cover_tex, hx, hy, hw, hh, PX_WHITE);

    /* Crisp coral pixel border that dissolves as the card reaches 480x480 edges */
    uint8_t ba = (uint8_t)(inv * inv * 255.0f);
    if (ba > 6u) {
        const int bx = (int)roundf(hx);
        const int by = (int)roundf(hy);
        const int bw = (int)roundf(hw);
        const int bh = (int)roundf(hh);
        const Color bc = {PX_ACCENT.r, PX_ACCENT.g, PX_ACCENT.b, ba};
        DrawRectangle(bx, by, bw, 2, bc);
        DrawRectangle(bx, by + bh - 2, bw, 2, bc);
        DrawRectangle(bx, by, 2, bh, bc);
        DrawRectangle(bx + bw - 2, by, 2, bh, bc);
    }
}

static void render_top_page(const host_state_t *st,
                            const app_game_snapshot_t *snap,
                            const music_snapshot_t *m,
                            int oy)
{
    if (oy <= -GAME_HEIGHT || oy >= GAME_HEIGHT) return;
    if (!m->hide_queue && snap->top_tab == APP_TOP_WALL) {
        render_wall_grid(st, snap, m, oy);
    } else {
        render_settings_page(snap, m, oy);
    }
}

static void render_drawer_page(const host_state_t *st,
                               const app_game_snapshot_t *snap,
                               const music_snapshot_t *m,
                               int oy)
{
    if (oy <= -GAME_HEIGHT || oy >= GAME_HEIGHT) return;

    const bool pdown = snap->pointer_down && snap->target_page == APP_PAGE_DRAWER;
    const int px = snap->pointer_x;
    const int py = snap->pointer_y;
    const float hud_a = snap->drawer_hud_alpha;
    const app_drawer_tab_t tab = m->hide_queue ? APP_DRAWER_LYRICS : snap->drawer_tab;
    const bool show_queue = (tab == APP_DRAWER_QUEUE);

    if (st->has_cover_tex) {
        /* Keep the album cover clearly visible behind lyrics & playlist. */
        draw_rtex(st->cover_tex, 0.0f, (float)oy, 480.0f, 480.0f, PX_WHITE);
        DrawRectangle(0, oy, 480, 480, (Color){9, 9, 16, 140});
    } else {
        DrawRectangle(0, oy, 480, 480, (Color){9, 9, 16, 240});
    }

    /* Sharp 2px-Bordered 2-Tab Segmented Bar: LYRICS | LIST (auto-fades with HUD) */
    if (hud_a > 0.02f) {
        draw_px_panel(76, oy + 18, 328, 42,
                      color_mul_alpha(PX_SURFACE, hud_a),
                      color_mul_alpha(PX_BORDER, hud_a), 4);
        if (m->hide_queue) {
            DrawRectangle(80, oy + 22, 320, 34, color_mul_alpha(PX_ACCENT, hud_a));
            DrawRectangle(80, oy + 22, 320, 2, (Color){255, 255, 255, (uint8_t)(70 * hud_a)});
            int lw = measure_silk_str("LYRICS", 2);
            draw_silk_str("LYRICS", 240 - lw / 2, oy + 34, 2,
                          color_mul_alpha(PX_WHITE, hud_a), false);
        } else {
            const int active_x = show_queue ? 242 : 80;
            DrawRectangle(active_x, oy + 22, 158, 34, color_mul_alpha(PX_ACCENT, hud_a));
            DrawRectangle(active_x, oy + 22, 158, 2, (Color){255, 255, 255, (uint8_t)(70 * hud_a)});
            DrawRectangle(239, oy + 20, 2, 38, color_mul_alpha(PX_BORDER, hud_a));

            int lw = measure_silk_str("LYRICS", 2);
            draw_silk_str("LYRICS", 159 - lw / 2, oy + 34, 2,
                          color_mul_alpha(!show_queue ? PX_WHITE : PX_MUTED, hud_a), false);

            char qtab[20];
            if (snap->connected && m->queue_total > 0u) {
                snprintf(qtab, sizeof(qtab), "LIST %u", (unsigned)m->queue_total);
            } else {
                snprintf(qtab, sizeof(qtab), "QUEUE");
            }
            int qw = measure_silk_str(qtab, 2);
            draw_silk_str(qtab, 321 - qw / 2, oy + 34, 2,
                          color_mul_alpha(show_queue ? PX_WHITE : PX_MUTED, hud_a), false);
        }
    }

    /* Dynamic content area: expands to full screen as the HUD fades out. */
    const int top_rel = (int)lroundf(16.0f + 60.0f * hud_a);
    const int lyrics_bottom_rel = (int)lroundf(464.0f - 64.0f * hud_a);
    const int queue_bottom_rel = (int)lroundf(464.0f - 80.0f * hud_a);
    const int bottom_rel = show_queue ? queue_bottom_rel : lyrics_bottom_rel;
    int clip_y = oy + top_rel;
    int clip_h = bottom_rel - top_rel;
    if (clip_y < 0) {
        clip_h += clip_y;
        clip_y = 0;
    }
    if (clip_y + clip_h > GAME_HEIGHT) {
        clip_h = GAME_HEIGHT - clip_y;
    }
    if (clip_h > 0) {
        BeginScissorMode(16, clip_y, 448, clip_h);
        if (!show_queue) {
            if (!snap->connected || m->lyrics_count == 0u) {
                const char *empty = snap->connected ? "NO SYNCED LYRICS" : "CONNECT MAC CORE";
                int ew = measure_silk_str(empty, 2);
                int ey = oy + (top_rel + bottom_rel) / 2;
                draw_silk_str(empty, 240 - ew / 2, ey, 2, PX_MUTED, false);
            } else {
                const int total_lines = (int)m->lyrics_count;
                int rows_per_line[MUSIC_LYRICS_MAX_LINES];
                int top_per_line[MUSIC_LYRICS_MAX_LINES];
                int cursor = 0;
                for (int i = 0; i < total_lines; ++i) {
                    const bool active = (i == (int)m->lyrics_active);
                    const int font_px = active ? LYRIC_ACTIVE_FONT_PX : LYRIC_INACTIVE_FONT_PX;
                    lyric_text_span_t spans[LYRIC_MAX_WRAPPED_ROWS];
                    int rc = wrap_lyric_text(st->glyphs, m->lyrics[i].text, font_px,
                                             spans, LYRIC_MAX_WRAPPED_ROWS);
                    if (rc < 1) rc = 1;
                    rows_per_line[i] = rc;
                    top_per_line[i] = cursor;
                    cursor += rc * LYRIC_ROW_HEIGHT + LYRIC_BLOCK_GAP;
                }

                float scroll_units = snap->lyrics_scroll_y / 54.0f;
                if (scroll_units < 0.0f) scroll_units = 0.0f;
                if (total_lines > 0) {
                    const float max_units = (float)(total_lines - 1);
                    if (scroll_units > max_units) scroll_units = max_units;
                }
                const int scroll_i = (int)floorf(scroll_units);
                const float scroll_frac = scroll_units - (float)scroll_i;
                int anchor = top_per_line[scroll_i];
                if (scroll_i + 1 < total_lines) {
                    anchor += (int)lroundf(
                        (float)(top_per_line[scroll_i + 1] - anchor) * scroll_frac);
                }

                const int center_y = oy + (int)lroundf(224.0f + 16.0f * (1.0f - hud_a));
                for (int i = 0; i < total_lines; ++i) {
                    const int block_h = rows_per_line[i] * LYRIC_ROW_HEIGHT;
                    const int block_y = center_y + top_per_line[i] - anchor;
                    if (block_y > oy + bottom_rel + 24 || block_y + block_h < oy + top_rel - 20) continue;
                    const bool active = (i == (int)m->lyrics_active);
                    if (active) {
                        const int bar_top = block_y - 8;
                        const int bar_h = block_h + 14;
                        DrawRectangle(24, bar_top, 432, bar_h, (Color){15, 15, 27, 205});
                        DrawRectangle(24, bar_top, 4, bar_h, PX_ACCENT);
                        DrawRectangle(452, bar_top, 4, bar_h, PX_ACCENT);
                    }
                    const int font_px = active ? LYRIC_ACTIVE_FONT_PX : LYRIC_INACTIVE_FONT_PX;
                    lyric_text_span_t spans[LYRIC_MAX_WRAPPED_ROWS];
                    const int rc = wrap_lyric_text(st->glyphs, m->lyrics[i].text,
                                                   font_px, spans, LYRIC_MAX_WRAPPED_ROWS);
                    for (int r = 0; r < rc; ++r) {
                        const int ly = block_y + r * LYRIC_ROW_HEIGHT;
                        draw_utf8_range(st->glyphs, spans[r].start, spans[r].end,
                                        34, ly, font_px, LYRIC_MAX_TEXT_W,
                                        active ? PX_WHITE : PX_SEC, true, true);
                    }
                }
            }
        } else {
            if (!snap->connected || m->queue_count == 0u) {
                const char *empty = snap->connected ? "QUEUE EMPTY" : "CONNECT MAC CORE";
                int ew = measure_silk_str(empty, 2);
                int ey = oy + (top_rel + bottom_rel) / 2;
                draw_silk_str(empty, 240 - ew / 2, ey, 2, PX_MUTED, false);
            } else {
                const int row_start = top_rel + 4;
                for (int i = 0; i < (int)m->queue_count; ++i) {
                    int ry = oy + row_start + (int)((float)i * 70.0f - snap->queue_scroll_y);
                    if (ry + 62 < oy + top_rel || ry > oy + bottom_rel + 12) continue;
                    const music_queue_item_t *it = &m->queue[i];
                    bool active = ((int32_t)it->index == (int32_t)m->queue_index);

                    draw_px_panel(24, ry, 432, 62,
                                  active ? PX_SURFACE_HI : color_mul_alpha(PX_SURFACE, 0.88f + 0.12f * hud_a),
                                  active ? PX_ACCENT : PX_BORDER, 2);
                    if (active) {
                        DrawRectangle(24, ry, 6, 62, PX_ACCENT);
                        draw_px_play(48, ry + 31, 2, PX_ACCENT);
                    } else {
                        char nbuf[12];
                        snprintf(nbuf, sizeof(nbuf), "%02u", (unsigned)(it->index + 1u));
                        int nw = measure_silk_str(nbuf, 2);
                        draw_silk_str(nbuf, 48 - nw / 2, ry + 26, 2, PX_MUTED, false);
                    }
                    draw_utf8_line(st->glyphs, it->title[0] ? it->title : "UNTITLED",
                                   70, ry + 7, 22, 306, PX_WHITE, false, false);
                    draw_utf8_line(st->glyphs, it->artist,
                                   70, ry + 36, 18, 306, PX_MUTED, false, false);
                    if (it->duration_s > 0u) {
                        char dbuf[12];
                        format_mmss(it->duration_s, dbuf, sizeof(dbuf));
                        int dw = measure_silk_str(dbuf, 2);
                        draw_silk_str(dbuf, 444 - dw, ry + 26, 2,
                                      active ? PX_WHITE : PX_MUTED, false);
                    }
                }
            }
        }
        EndScissorMode();
    }

    /* Sharp Pixel Footer (auto-fades with HUD) */
    if (hud_a > 0.02f) {
        if (!show_queue) {
            bool p_pp = pdown && point_in_rect(px, py, 82, 414, 118, 42);
            draw_px_button(82, oy + 414, 118, 42,
                           color_mul_alpha(PX_ACCENT, hud_a),
                           color_mul_alpha(PX_WHITE, hud_a), p_pp);
            Color fg = color_mul_alpha(PX_WHITE, hud_a);
            if (snap->playing) {
                draw_px_pause(141 + (p_pp ? 2 : 0), oy + 435 + (p_pp ? 2 : 0), 3, fg);
            } else {
                draw_px_play(143 + (p_pp ? 2 : 0), oy + 435 + (p_pp ? 2 : 0), 3, fg);
            }
            char tl[12], tr[12], tb[28];
            format_mmss(snap->elapsed_ms / 1000u, tl, sizeof(tl));
            format_mmss(snap->duration_ms / 1000u, tr, sizeof(tr));
            snprintf(tb, sizeof(tb), "%s/%s", tl, tr);
            draw_silk_str(tb, 220, oy + 427, 3, fg, true);
        } else {
            bool p_prev = pdown && point_in_rect(px, py, 32, 390, 172, 78);
            bool p_next = pdown && point_in_rect(px, py, 276, 390, 172, 78);
            Color fg = color_mul_alpha(PX_WHITE, hud_a);

            draw_px_button(42, oy + 396, 152, 58,
                           color_mul_alpha(PX_SURFACE_ALT, hud_a),
                           color_mul_alpha(PX_BORDER, hud_a), p_prev);
            int pw = measure_silk_str("< PREV", 3);
            draw_silk_str("< PREV", 42 + (152 - pw) / 2 + (p_prev ? 2 : 0),
                          oy + 418 + (p_prev ? 2 : 0), 3, fg, false);

            char top_buf[16], bot_buf[16];
            if (snap->connected && m->queue_total > 0u && m->queue_count > 0u) {
                snprintf(top_buf, sizeof(top_buf), "%u-%u",
                         (unsigned)(m->queue_offset + 1u),
                         (unsigned)(m->queue_offset + m->queue_count));
                snprintf(bot_buf, sizeof(bot_buf), "/%u", (unsigned)m->queue_total);
            } else {
                snprintf(top_buf, sizeof(top_buf), "0-0");
                snprintf(bot_buf, sizeof(bot_buf), "/0");
            }
            int tbw = measure_silk_str(top_buf, 2);
            int bbw = measure_silk_str(bot_buf, 2);
            draw_silk_str(top_buf, 240 - tbw / 2, oy + 409, 2, fg, true);
            draw_silk_str(bot_buf, 240 - bbw / 2, oy + 429, 2,
                          color_mul_alpha(PX_MUTED, hud_a), true);

            draw_px_button(286, oy + 396, 152, 58,
                           color_mul_alpha(PX_SURFACE_ALT, hud_a),
                           color_mul_alpha(PX_BORDER, hud_a), p_next);
            int nw = measure_silk_str("NEXT >", 3);
            draw_silk_str("NEXT >", 286 + (152 - nw) / 2 + (p_next ? 2 : 0),
                          oy + 418 + (p_next ? 2 : 0), 3, fg, false);
        }
    }
}

/* --- Raylib Lite Game Module Lifecycle --- */

#ifdef RAYLIB_LITE_GAME_NATIVE
static void top_button_init(host_state_t *st);
static void bottom_left_button_init(host_state_t *st);
#endif

static int initialize(void *value, const char *asset_root)
{
    (void)asset_root;
    host_state_t *st = value;
    memset(st, 0, sizeof(*st));

    const app_game_config_t cfg = {GAME_WIDTH, GAME_HEIGHT};
    if (app_game_create(&cfg, &st->game) != APP_GAME_OK) {
        return -1;
    }
    st->glyphs = music_glyph_cache_create();
    if (!st->glyphs) {
        app_game_destroy(&st->game);
        return -1;
    }
    /* Built-in fallback glyphs so the disconnected QR prompt works without a Mac host. */
    (void)music_glyph_cache_ingest(st->glyphs, k_mosaico_connect_glyph_pack,
                                   sizeof(k_mosaico_connect_glyph_pack));

    InitWindow(GAME_WIDTH, GAME_HEIGHT, GAME_NAME);
    SetTargetFPS(GAME_TICK_HZ);

#ifdef RAYLIB_LITE_GAME_NATIVE
    st->lock = xSemaphoreCreateMutex();
    atomic_init(&st->state_dirty, false);
    atomic_init(&st->wake_glyph_hash, 0u);
    atomic_init(&st->wake_cover_hash, 0u);
    atomic_init(&st->hero_skip_preview_until_ms, 0);
    top_button_init(st);
    bottom_left_button_init(st);
    start_native_network(st);
#else
    app_game_load_demo_state(st->game);
    music_rgb565_tex_t demo_cover = {0};
    if (music_bake_demo_cover(240, 0x1A103Cu, 0xD9534Fu, &demo_cover)) {
        swap_cover_texture(st, &demo_cover);
    }
#endif
    return 0;
}

static void shutdown(void *value)
{
    host_state_t *st = value;
#ifdef RAYLIB_LITE_GAME_NATIVE
    if (st->net) {
        music_net_stop(st->net);
        music_net_delete(st->net);
        st->net = NULL;
    }
    if (st->lock) {
        vSemaphoreDelete(st->lock);
        st->lock = NULL;
    }
#endif
    if (st->has_cover_tex) {
        raylib_lite_renderer_unload_texture(st->cover_tex);
        st->has_cover_tex = false;
    }
    music_rgb565_free(&st->cover_buf);
    music_rgb565_free(&st->pending_cover);
    wall_free_all(st);
    free(st->pending_glyph_pack);
    st->pending_glyph_pack = NULL;
#ifdef RAYLIB_LITE_GAME_NATIVE
    free(st->wake_glyph_pack);
    st->wake_glyph_pack = NULL;
    free(st->wake_cover_jpeg);
    st->wake_cover_jpeg = NULL;
#endif
    music_glyph_cache_destroy(st->glyphs);
    st->glyphs = NULL;
    app_game_destroy(&st->game);
}

static void input(void *value, const raylib_lite_game_input_v1_t *event)
{
    host_state_t *st = value;
    if (!event || !st->game) return;
    if (event->type == RAYLIB_LITE_GAME_INPUT_POINTER && event->track_id == 0) {
        if (st->wall_hero_active) {
            return;
        }
        app_game_set_pointer(st->game, event->x, event->y, event->pressed);
    } else if (event->type == RAYLIB_LITE_GAME_INPUT_CONTROL) {
        switch (event->code) {
        case RAYLIB_LITE_GAME_CONTROL_PAUSE: app_game_set_paused(st->game, true); break;
        case RAYLIB_LITE_GAME_CONTROL_RESUME: app_game_set_paused(st->game, false); break;
        case RAYLIB_LITE_GAME_CONTROL_RESET: app_game_reset(st->game); break;
        default: break;
        }
    }
}

#ifdef RAYLIB_LITE_GAME_NATIVE
static void top_button_init(host_state_t *st)
{
    (void)rtc_gpio_deinit(TOP_BUTTON_GPIO);
    const gpio_config_t cfg = {
        .pin_bit_mask = BIT64(TOP_BUTTON_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&cfg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Top button GPIO%d init failed: %s", (int)TOP_BUTTON_GPIO,
                 esp_err_to_name(err));
    }
    st->top_button_latched = (gpio_get_level(TOP_BUTTON_GPIO) == 0);
    st->top_button_ticks = 0;
}

static void bottom_left_button_init(host_state_t *st)
{
    const gpio_config_t cfg = {
        .pin_bit_mask = BIT64(BOTTOM_LEFT_BUTTON_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&cfg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Bottom-left button GPIO%d init failed: %s",
                 (int)BOTTOM_LEFT_BUTTON_GPIO, esp_err_to_name(err));
    }
    st->bottom_left_held = (gpio_get_level(BOTTOM_LEFT_BUTTON_GPIO) == 0);
    st->bottom_left_ticks = 0;
    app_game_set_quick_modifier(st->game, st->bottom_left_held);
}

static esp_lcd_panel_handle_t top_button_display_panel(void)
{
    dev_display_lcd_handles_t *lcd = NULL;
    if (esp_board_manager_get_device_handle("display_lcd", (void **)&lcd) != ESP_OK ||
        !lcd) {
        return NULL;
    }
    return lcd->panel_handle;
}

static void apply_display_brightness(host_state_t *st, uint8_t percent, bool flush_first)
{
    if (percent < 5u) percent = 5u;
    if (percent > 100u) percent = 100u;
    esp_lcd_panel_handle_t panel = top_button_display_panel();
    if (!panel) return;
    if (flush_first) {
        /* Drain the in-flight QSPI strip transfer before issuing CO5300 cmd 0x51. */
        (void)raylib_lite_raylib_port_flush(120);
    }
    esp_err_t err = esp_lcd_panel_co5300_set_brightness(panel, percent);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Set CO5300 brightness %u%% failed: %s",
                 (unsigned)percent, esp_err_to_name(err));
        return;
    }
    st->brightness_applied = percent;
    st->last_brightness_apply_ms = (int64_t)monotonic_ms();
}

static void display_sleep(bool sleep)
{
    esp_lcd_panel_handle_t panel = top_button_display_panel();
    if (!panel) {
        return;
    }
    if (sleep) {
        (void)esp_lcd_panel_disp_on_off(panel, false);
        esp_err_t err = esp_lcd_panel_disp_sleep(panel, true);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Display sleep failed: %s", esp_err_to_name(err));
        }
    } else {
        esp_err_t err = esp_lcd_panel_disp_sleep(panel, false);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Display wake failed: %s", esp_err_to_name(err));
        }
        (void)esp_lcd_panel_disp_on_off(panel, true);
    }
}

static void enter_low_power_sleep(host_state_t *st)
{
    ESP_LOGI(TAG, "Top button: locking screen and entering light sleep");

    diag_mark(1, 0, 0, (uint32_t)(esp_timer_get_time() / 1000LL));
    /* Let the last presented frame finish, then power down the panel. */
    (void)raylib_lite_raylib_port_flush(400);
    display_sleep(true);

    /* Keep RAM/snapshot untouched so wake can paint stale data immediately. */
    if (st->net) {
        music_net_suspend(st->net);
    }
    diag_mark(2, 0, 0, (uint32_t)(esp_timer_get_time() / 1000LL));

    const gpio_config_t cfg = {
        .pin_bit_mask = BIT64(TOP_BUTTON_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    (void)gpio_config(&cfg);

    /* The press that triggered sleep is still low; wait for release so the
     * low-level wake source does not immediately wake the chip again. */
    while (gpio_get_level(TOP_BUTTON_GPIO) == 0) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    diag_mark(3, 0, 0, (uint32_t)(esp_timer_get_time() / 1000LL));

    const uint64_t sleep_start_us = (uint64_t)esp_timer_get_time();
    uint32_t causes = 0;
    for (;;) {
        uint64_t elapsed_us = (uint64_t)esp_timer_get_time() - sleep_start_us;
        if (elapsed_us >= LIGHT_SLEEP_TO_DEEP_US) {
            ESP_LOGI(TAG, "Sleep exceeded 60s: escalating to deep sleep");
            diag_mark(6, 0, causes, (uint32_t)(elapsed_us / 1000ULL));
            persist_wake_state(st, true);
            diag_mark(7, 0, causes, 0);
            (void)rtc_gpio_init(TOP_BUTTON_GPIO);
            (void)rtc_gpio_set_direction(TOP_BUTTON_GPIO, RTC_GPIO_MODE_INPUT_ONLY);
            (void)rtc_gpio_pullup_en(TOP_BUTTON_GPIO);
            (void)rtc_gpio_pulldown_dis(TOP_BUTTON_GPIO);
            esp_err_t deep_err = esp_sleep_enable_ext1_wakeup_io(
                BIT64(TOP_BUTTON_GPIO), ESP_EXT1_WAKEUP_ANY_LOW);
            if (deep_err != ESP_OK) {
                ESP_LOGW(TAG, "Deep-sleep wake setup failed: %s", esp_err_to_name(deep_err));
            }
            arm_rtc_wdt_for_slow_wake();
            /* esp_wifi_stop() disables the PHY and its common clock. Re-enable PHY
             * state before deep sleep so IDF's phy_close_rf()/phy_xpd_tsens()
             * hooks run normally instead of spinning with the PHY clock off. */
            esp_phy_enable(PHY_MODEM_WIFI);
            diag_mark(8, (int32_t)deep_err, causes, 0);
            esp_deep_sleep_start();
        }
        uint64_t remaining_us = LIGHT_SLEEP_TO_DEEP_US - elapsed_us;

        esp_err_t err = gpio_wakeup_enable(TOP_BUTTON_GPIO, GPIO_INTR_LOW_LEVEL);
        if (err == ESP_OK) {
            err = esp_sleep_enable_gpio_wakeup();
        }
        if (err == ESP_OK) {
            err = esp_sleep_enable_timer_wakeup(remaining_us);
        }
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Wake source setup failed: %s", esp_err_to_name(err));
            vTaskDelay(pdMS_TO_TICKS(50));
        }

        diag_mark(4, 0, causes, (uint32_t)(remaining_us / 1000ULL));
        esp_err_t sleep_err = esp_light_sleep_start();
        causes = (uint32_t)esp_sleep_get_wakeup_causes();
        diag_mark(5, (int32_t)sleep_err, causes,
                  (uint32_t)(((uint64_t)esp_timer_get_time() - sleep_start_us) / 1000ULL));
        (void)gpio_wakeup_disable(TOP_BUTTON_GPIO);
        (void)esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_GPIO);
        (void)esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);

        bool button_woke = ((causes & BIT(ESP_SLEEP_WAKEUP_GPIO)) != 0);
        if (sleep_err == ESP_OK && button_woke) {
            break;
        }
        if (gpio_get_level(TOP_BUTTON_GPIO) == 0) {
            break; /* button level is low even if cause bit was reported oddly */
        }
        if (sleep_err == ESP_OK && (causes & BIT(ESP_SLEEP_WAKEUP_TIMER))) {
            /* Full 60s timer elapsed. */
            continue;
        }
        /* Spurious/non-button wake (or rejected sleep): keep the panel off and
         * re-enter light sleep until the top button is actually pressed. */
        ESP_LOGD(TAG, "Ignoring non-button wake (err=%s causes=0x%08lx); sleeping again",
                 esp_err_to_name(sleep_err), (unsigned long)causes);
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    ESP_LOGI(TAG, "Woke from light sleep (causes=0x%08lx)", (unsigned long)causes);
    diag_mark(9, 0, causes, 0);

    display_sleep(false);
    if (st->brightness_applied < 100u) {
        apply_display_brightness(st, st->brightness_applied, false);
    }
    if (st->net) {
        music_net_resume(st->net);
    }
    diag_mark(10, 0, causes, 0);
    atomic_store(&st->state_dirty, true);
}

static void poll_top_button(host_state_t *st)
{
    const int level = gpio_get_level(TOP_BUTTON_GPIO);
    if (st->top_button_latched) {
        if (level != 0) {
            st->top_button_latched = false;
        }
        st->top_button_ticks = 0;
        return;
    }
    if (level == 0) {
        if (st->top_button_ticks < TOP_BUTTON_DEBOUNCE_FRAMES) {
            st->top_button_ticks++;
        }
        if (st->top_button_ticks >= TOP_BUTTON_DEBOUNCE_FRAMES) {
            st->top_button_ticks = 0;
            st->top_button_latched = true;
            enter_low_power_sleep(st);
        }
    } else {
        st->top_button_ticks = 0;
    }
}

static void poll_bottom_left_button(host_state_t *st)
{
    const bool raw_pressed = (gpio_get_level(BOTTOM_LEFT_BUTTON_GPIO) == 0);
    if (raw_pressed != st->bottom_left_held) {
        if (st->bottom_left_ticks < BOTTOM_LEFT_BUTTON_DEBOUNCE_FRAMES) {
            st->bottom_left_ticks++;
        }
        if (st->bottom_left_ticks >= BOTTOM_LEFT_BUTTON_DEBOUNCE_FRAMES) {
            st->bottom_left_held = raw_pressed;
            st->bottom_left_ticks = 0;
            app_game_set_quick_modifier(st->game, st->bottom_left_held);
            ESP_LOGI(TAG, "Bottom-left button (GPIO%d) %s",
                     (int)BOTTOM_LEFT_BUTTON_GPIO,
                     st->bottom_left_held ? "held (quick vol/bri)" : "released");
        }
    } else {
        st->bottom_left_ticks = 0;
    }
}
#endif

static void update(void *value)
{
    host_state_t *st = value;
    if (!st->game) return;

#ifdef RAYLIB_LITE_GAME_NATIVE
    app_game_set_now_ms(st->game, monotonic_ms());
    poll_top_button(st);
    poll_bottom_left_button(st);
#endif

#ifdef RAYLIB_LITE_GAME_NATIVE
    const int64_t diag_now_ms = esp_timer_get_time() / 1000LL;
    if (s_diag_ready && (s_last_diag_log_ms == 0 ||
                         diag_now_ms - s_last_diag_log_ms >= 10000)) {
        s_last_diag_log_ms = diag_now_ms;
        ESP_LOGW(TAG,
                 "RSTDIAG cur[raw=0x%lx esp=%ld wake=0x%lx stage=%lu] prev[v=%d stage=%lu raw=0x%lx esp=%ld wake=0x%lx err=%ld causes=0x%lx aux=%lu]",
                 (unsigned long)s_cur_diag.raw_reset,
                 (long)s_cur_diag.esp_reset,
                 (unsigned long)s_cur_diag.wake_causes,
                 (unsigned long)s_cur_diag.stage,
                 s_prev_diag_valid ? 1 : 0,
                 (unsigned long)s_prev_diag.stage,
                 (unsigned long)s_prev_diag.raw_reset,
                 (long)s_prev_diag.esp_reset,
                 (unsigned long)s_prev_diag.wake_causes,
                 (long)s_prev_diag.sleep_err,
                 (unsigned long)s_prev_diag.sleep_causes,
                 (unsigned long)s_prev_diag.aux);
    }
    if (st->lock && xSemaphoreTake(st->lock, 0) == pdTRUE) {
        if (st->pending_glyph_ready) {
            (void)music_glyph_cache_ingest(st->glyphs, st->pending_glyph_pack,
                                           st->pending_glyph_size);
            free(st->pending_glyph_pack);
            st->pending_glyph_pack = NULL;
            st->pending_glyph_size = 0;
            st->pending_glyph_ready = false;
        }
        if (st->pending_cover_ready) {
            music_rgb565_tex_t c = st->pending_cover;
            memset(&st->pending_cover, 0, sizeof(st->pending_cover));
            st->pending_cover_ready = false;
            xSemaphoreGive(st->lock);
            if (c.pixels && c.width > 0 && c.height > 0) {
                swap_cover_texture(st, &c);
            } else {
                music_rgb565_free(&c);
            }
            goto after_assets;
        }
        xSemaphoreGive(st->lock);
    }
after_assets:
    if (st->lock && xSemaphoreTake(st->lock, 0) == pdTRUE) {
        pending_wall_tile_t ready_tiles[WALL_TILE_COUNT];
        memset(ready_tiles, 0, sizeof(ready_tiles));
        bool any_wall = false;
        for (int s = 0; s < WALL_TILE_COUNT; ++s) {
            if (st->pending_wall[s].ready) {
                ready_tiles[s] = st->pending_wall[s];
                memset(&st->pending_wall[s], 0, sizeof(st->pending_wall[s]));
                any_wall = true;
            }
        }
        xSemaphoreGive(st->lock);
        if (any_wall) {
            for (uint8_t s = 0; s < WALL_TILE_COUNT; ++s) {
                if (ready_tiles[s].ready) {
                    wall_accept_tile(st, s, &ready_tiles[s].decoded,
                                     ready_tiles[s].hash, ready_tiles[s].queue_idx);
                }
            }
        }
    }
    if (st->net && (atomic_exchange(&st->state_dirty, false) ||
                    (app_game_read(st->game).tick % 15u) == 0u)) {
        music_net_get_snapshot(st->net, &st->net_snap);
        app_game_set_music(st->game, &st->net_snap, monotonic_ms());
    }
#endif

    app_game_update(st->game);

    uint8_t hero_slot = 0u;
    if (app_game_pop_wall_hero(st->game, &hero_slot)) {
        wall_start_hero(st, hero_slot);
    }
    if (st->wall_hero_active) {
        st->wall_hero_t += (1.0f / 60.0f) / WALL_HERO_DURATION_S;
        if (st->wall_hero_t >= 1.0f) {
            st->wall_hero_active = false;
            st->wall_hero_t = 0.0f;
            app_game_enter_cover_from_hero(st->game);
        }
    } else {
        wall_tick_animations(st, 1.0f / 60.0f);
    }

#ifdef RAYLIB_LITE_GAME_NATIVE
    {
        const app_game_snapshot_t cur_ui = app_game_read(st->game);
        const music_snapshot_t *cur_m = app_game_music(st->game);
        const bool wall_on = !st->wall_hero_active &&
                             cur_ui.connected && cur_m && !cur_m->hide_queue &&
                             (cur_ui.target_page == APP_PAGE_SETTINGS || cur_ui.cam_y < 420.0f) &&
                             cur_ui.top_tab == APP_TOP_WALL;
        if (st->net) {
            music_net_set_wall_active(st->net, wall_on);
        }
    }
    uint16_t auto_s = app_game_get_auto_lock_seconds(st->game);
    if (auto_s != st->auto_lock_saved) {
        nvs_handle_t nvs = 0;
        if (nvs_open(NVS_NAMESPACE_LOCAL, NVS_READWRITE, &nvs) == ESP_OK) {
            if (nvs_set_u16(nvs, "auto_lock_s", auto_s) == ESP_OK) {
                (void)nvs_commit(nvs);
            }
            nvs_close(nvs);
        }
        st->auto_lock_saved = auto_s;
    }
    uint8_t cur_bright = app_game_get_brightness_percent(st->game);
    if (cur_bright != st->brightness_applied) {
        const int64_t now_ms = (int64_t)monotonic_ms();
        if (!st->bottom_left_held || (now_ms - st->last_brightness_apply_ms >= 50)) {
            apply_display_brightness(st, cur_bright, true);
        }
    }
    if (!st->bottom_left_held && cur_bright != st->brightness_saved) {
        nvs_handle_t nvs = 0;
        if (nvs_open(NVS_NAMESPACE_LOCAL, NVS_READWRITE, &nvs) == ESP_OK) {
            if (nvs_set_u8(nvs, "bright_pct", cur_bright) == ESP_OK) {
                (void)nvs_commit(nvs);
            }
            nvs_close(nvs);
        }
        st->brightness_saved = cur_bright;
    }

    /* Debounced persistence of last connected track/cover/page for instant cold-boot restore */
    {
        const app_game_snapshot_t ui = app_game_read(st->game);
        const music_snapshot_t *m = app_game_music(st->game);
        if (ui.connected && ui.has_track && m) {
            const uint32_t snap_h = compute_snap_hash(m, ui.target_page, ui.top_tab, ui.drawer_tab);
            const uint32_t glyph_h = atomic_load(&st->wake_glyph_hash);
            const uint32_t cover_h = atomic_load(&st->wake_cover_hash);
            const bool dirty = (snap_h != st->saved_snap_hash) ||
                               (glyph_h != 0u && glyph_h != st->saved_glyph_hash) ||
                               (cover_h != 0u && cover_h != st->saved_cover_hash);
            if (dirty) {
                const int64_t now_ms = (int64_t)monotonic_ms();
                if (st->persist_due_ms == 0) {
                    st->persist_due_ms = now_ms + 1800;
                } else if (now_ms >= st->persist_due_ms &&
                           !ui.pointer_down && !st->bottom_left_held) {
                    st->persist_due_ms = 0;
                    persist_wake_state(st, false);
                }
            } else {
                st->persist_due_ms = 0;
            }
        }
    }
#endif

    music_command_msg_t cmd;
    while (app_game_pop_command(st->game, &cmd)) {
#ifdef RAYLIB_LITE_GAME_NATIVE
        if (st->net) {
            (void)music_net_send_command(st->net, cmd);
        }
#else
        app_game_apply_demo_command(st->game, cmd);
#endif
    }
}

static int render(void *value)
{
    host_state_t *st = value;
    if (!st->game) return -1;

    BeginDrawing();
    if (!raylib_lite_raylib_frame_available()) {
        EndDrawing();
        return -1;
    }

    ClearBackground(PX_BG);

    const app_game_snapshot_t snap = app_game_read(st->game);
    const music_snapshot_t *m = app_game_music(st->game);
    const int cam = (int)roundf(snap.cam_y);

    if (!snap.connected) {
        /* Disconnected QR gate precedes the whole UI; quick brightness still works. */
        render_disconnected_page(st, 0);
        render_quick_adjust_overlay(&snap);
        EndDrawing();
#ifdef RAYLIB_LITE_GAME_NATIVE
        static bool s_logged_first_frame = false;
        if (!s_logged_first_frame) {
            s_logged_first_frame = true;
            ESP_LOGI(TAG, "BOOT_TIMING first_frame_ms=%lld (connected=0)",
                     (long long)(esp_timer_get_time() / 1000LL));
        }
#endif
        return 0;
    }

    if (st->wall_hero_active && st->has_cover_tex) {
        render_wall_hero_overlay(st, &snap, m);
        render_quick_adjust_overlay(&snap);
    } else {
        render_top_page(st, &snap, m, 0 - cam);
        render_cover_page(st, &snap, m, 480 - cam);
        render_drawer_page(st, &snap, m, 960 - cam);
        render_toast_overlay(&snap);
        render_quick_adjust_overlay(&snap);
    }

    EndDrawing();
#ifdef RAYLIB_LITE_GAME_NATIVE
    static bool s_logged_first_connected_frame = false;
    if (!s_logged_first_connected_frame) {
        s_logged_first_connected_frame = true;
        ESP_LOGI(TAG, "BOOT_TIMING first_connected_frame_ms=%lld",
                 (long long)(esp_timer_get_time() / 1000LL));
    }
#endif
    return 0;
}

static uint32_t state_hash(const void *value)
{
    const app_game_snapshot_t s = app_game_read(((const host_state_t *)value)->game);
    uint32_t h = s.tick;
    h = h * 31u + (uint32_t)s.target_page;
    h = h * 31u + (uint32_t)s.on_queue_tab;
    h = h * 31u + (uint32_t)s.playing;
    return h;
}

static int state_json(const void *value, char *output, size_t capacity)
{
    if (!output || !capacity) return -1;
    const app_game_snapshot_t s = app_game_read(((const host_state_t *)value)->game);
    int n = snprintf(output, capacity,
                     "{\"tick\":%lu,\"page\":%d,\"playing\":%s,"
                     "\"queue_tab\":%s,\"cam_y\":%.1f,"
                     "\"state_hash\":\"%08lx\"}",
                     (unsigned long)s.tick, (int)s.target_page,
                     s.playing ? "true" : "false",
                     s.on_queue_tab ? "true" : "false",
                     (double)s.cam_y,
                     (unsigned long)state_hash(value));
    return (n < 0 || (size_t)n >= capacity) ? -1 : n;
}

static const raylib_lite_game_module_v1_t s_module = {
    .descriptor = {
        RAYLIB_LITE_GAME_MODULE_ABI_V1, GAME_NAME, GAME_NAME,
        GAME_WIDTH, GAME_HEIGHT, GAME_TICK_HZ, 1
    },
    .state_size = sizeof(host_state_t),
    .initialize = initialize,
    .shutdown = shutdown,
    .input = input,
    .update = update,
    .render = render,
    .state_hash = state_hash,
    .state_json = state_json,
};

const raylib_lite_game_module_v1_t *app_game_runtime_module(void)
{
    return &s_module;
}
