// SPDX-License-Identifier: Apache-2.0

#include "include/app_game.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum {
    DRAG_NONE = 0,
    DRAG_PAGE_V,
    DRAG_COVER_H,
    DRAG_DRAWER_H,
    DRAG_VOL_SLIDER,
    DRAG_QUEUE_LIST,
} drag_kind_t;

struct app_game {
    app_game_config_t config;
    uint32_t tick;
    int32_t pointer_x;
    int32_t pointer_y;
    bool pointer_down;
    bool paused;

    /* Pointer gesture tracking */
    bool was_down;
    int32_t down_x;
    int32_t down_y;
    int32_t prev_y;
    float vel_y;
    drag_kind_t drag;
    bool pointer_suppressed;
    float hold_timer;
    bool hold_consumed;

    /* Cover HUD auto-hide & lock */
    bool cover_locked;
    bool cover_hud_visible;
    float cover_hud_timer;
    float cover_hud_alpha;
    float lock_hold_progress;
    uint16_t auto_lock_seconds;
    float auto_lock_countdown;
    bool drawer_hud_visible;
    float drawer_hud_timer;
    float drawer_hud_alpha;
    float drawer_drag_x;
    char last_track_title[MUSIC_STR_TITLE_MAX];
    char last_track_artist[MUSIC_STR_ARTIST_MAX];

    /* Spatial camera */
    app_page_t target_page;
    float cam_y;
    float cam_vy;
    float cover_drag_x;

    /* Vinyl & equalizer physics */
    bool vinyl_mode;
    float vinyl_morph;
    float vinyl_angle;
    float vinyl_speed;
    float tonearm_angle;
    float eq_bars[APP_EQ_BAR_COUNT];

    /* Visual feedback */
    app_toast_kind_t toast_kind;
    float toast_timer;
    float toast_alpha;
    float ripple_radius;
    float ripple_alpha;
    int32_t ripple_x;
    int32_t ripple_y;

    /* Drawer state */
    app_drawer_tab_t drawer_tab;
    float lyrics_scroll_y;
    float queue_scroll_y;
    float queue_scroll_vy;
    int16_t wall_slot_queue_idx[9];
    char wall_slot_hash[9][MUSIC_STR_HASH_MAX];
    bool pending_wall_hero;
    uint8_t pending_wall_hero_slot;

    /* Settings volume drag */
    bool vol_dragging;
    int32_t vol_preview;

    /* Bottom-left physical modifier (quick volume / brightness swipe) */
    bool quick_mod_held;
    bool quick_was_held;
    app_quick_axis_t quick_axis;
    bool quick_touch_active;
    int32_t quick_start_y;
    int32_t quick_start_val;
    float quick_hud_alpha;
    float quick_hud_linger;
    float quick_vol_cooldown;
    int32_t quick_last_sent_vol;
    uint8_t brightness_percent;

    /* Playback state */
    music_snapshot_t music;
    uint64_t last_now_ms;
    bool demo_mode;
    int demo_track_idx;

    /* Outgoing command ring */
    music_command_msg_t cmd_ring[APP_PENDING_CMD_CAP];
    uint8_t cmd_head;
    uint8_t cmd_tail;
};

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static float clamp_f(float v, float lo, float hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static int32_t iabs32(int32_t v)
{
    return v < 0 ? -v : v;
}

static void push_cmd_arg(struct app_game *g, music_command_t cmd, int32_t value, const char *arg)
{
    uint8_t next = (uint8_t)((g->cmd_tail + 1u) % APP_PENDING_CMD_CAP);
    if (next == g->cmd_head) {
        return;
    }
    music_command_msg_t msg = {.cmd = cmd, .value = value};
    if (arg && arg[0]) {
        snprintf(msg.arg, sizeof(msg.arg), "%s", arg);
    }
    g->cmd_ring[g->cmd_tail] = msg;
    g->cmd_tail = next;
}

static void push_cmd(struct app_game *g, music_command_t cmd, int32_t value)
{
    push_cmd_arg(g, cmd, value, NULL);
}

static const float COVER_HUD_TIMEOUT_S = 4.5f;
static const float COVER_HOLD_DELAY_S = 0.18f;
static const float COVER_HOLD_LOCK_S = 0.68f;
static const float DRAWER_HUD_TIMEOUT_S = 1.15f;
static const int32_t BRIGHTNESS_MIN_PCT = 5;
static const int32_t BRIGHTNESS_MAX_PCT = 100;
static const float QUICK_DRAG_PX_PER_PCT = 2.6f;
static const float QUICK_VOL_THROTTLE_S = 0.12f;
static const float QUICK_HUD_LINGER_S = 0.35f;

static void wake_cover_hud(struct app_game *g)
{
    if (g->cover_locked) {
        return;
    }
    g->cover_hud_visible = true;
    g->cover_hud_timer = COVER_HUD_TIMEOUT_S;
}

static void wake_drawer_hud(struct app_game *g)
{
    if (g->cover_locked) {
        return;
    }
    if (g->drawer_tab == APP_DRAWER_WALL && !g->music.hide_queue) {
        g->drawer_hud_visible = false;
        g->drawer_hud_timer = 0.0f;
        return;
    }
    g->drawer_hud_visible = true;
    g->drawer_hud_timer = DRAWER_HUD_TIMEOUT_S;
}

static uint16_t next_auto_lock_seconds(uint16_t current)
{
    if (current == 0u) return 10u;
    if (current == 10u) return 30u;
    if (current == 30u) return 60u;
    return 0u;
}

static uint64_t current_elapsed_ms(const struct app_game *g, uint64_t now_ms)
{
    if (g->demo_mode) {
        return g->music.elapsed_ms;
    }
    return music_snapshot_elapsed_ms(&g->music, now_ms);
}

static void update_local_lyrics_active(struct app_game *g, uint64_t now_ms)
{
    if (!g || g->music.lyrics_count == 0u) {
        if (g) g->music.lyrics_active = -1;
        return;
    }
    const uint64_t elapsed = current_elapsed_ms(g, now_ms);
    int active = 0;
    for (int i = 0; i < (int)g->music.lyrics_count; ++i) {
        if ((uint64_t)g->music.lyrics[i].time_ms <= elapsed) {
            active = i;
        } else {
            break;
        }
    }
    g->music.lyrics_active = (int8_t)active;
}

static void trigger_toast_dur(struct app_game *g, app_toast_kind_t kind, float dur_s)
{
    g->toast_kind = kind;
    g->toast_timer = dur_s;
    g->toast_alpha = 1.0f;
}

static void trigger_toast(struct app_game *g, app_toast_kind_t kind)
{
    trigger_toast_dur(g, kind, 0.55f);
}

static void trigger_ripple(struct app_game *g, int32_t x, int32_t y)
{
    g->ripple_x = x;
    g->ripple_y = y;
    g->ripple_radius = 12.0f;
    g->ripple_alpha = 0.85f;
}

static float max_queue_scroll(const struct app_game *g)
{
    const float row_step = 70.0f;
    const float view_h = 310.0f;
    float content_h = (float)g->music.queue_count * row_step + 12.0f;
    return content_h > view_h ? (content_h - view_h) : 0.0f;
}

static void handle_settings_tap(struct app_game *g, int32_t x, int32_t y)
{
    /* Playback buttons: y=84..138 */
    if (y >= 78 && y <= 144) {
        if (x >= 44 && x <= 152) {
            push_cmd(g, MUSIC_CMD_PREVIOUS, 0);
        } else if (x >= 164 && x <= 316) {
            g->music.playing = !g->music.playing;
            push_cmd(g, MUSIC_CMD_PLAY_PAUSE, 0);
        } else if (x >= 328 && x <= 436) {
            push_cmd(g, MUSIC_CMD_NEXT, 0);
        }
        return;
    }
    /* Source selector: AUTO / NETEASE / BODIAN (y=274..310) */
    if (y >= 266 && y <= 316) {
        if (x >= 44 && x <= 175) {
            push_cmd(g, MUSIC_CMD_SWITCH_SOURCE, 0);
        } else if (x >= 176 && x <= 303) {
            push_cmd(g, MUSIC_CMD_SWITCH_SOURCE, 1);
        } else if (x >= 304 && x <= 436) {
            push_cmd(g, MUSIC_CMD_SWITCH_SOURCE, 2);
        }
        return;
    }
    /* Auto-lock timeout selector: y=330..366 */
    if (y >= 322 && y <= 368 && x >= 44 && x <= 436) {
        g->auto_lock_seconds = next_auto_lock_seconds(g->auto_lock_seconds);
        g->auto_lock_countdown = (float)g->auto_lock_seconds;
        return;
    }
    /* Reconnect button: y=372..408 */
    if (y >= 370 && y <= 414 && x >= 44 && x <= 436) {
        push_cmd(g, MUSIC_CMD_RECONNECT, 0);
    }
}

static void handle_cover_tap(struct app_game *g, int32_t x, int32_t y)
{
    if (g->cover_locked) {
        trigger_toast_dur(g, APP_TOAST_LOCK, 0.85f);
        return;
    }
    /* When HUD is hidden, first tap wakes controls without toggling playback! */
    if (!g->cover_hud_visible || g->cover_hud_alpha < 0.55f) {
        wake_cover_hud(g);
        trigger_ripple(g, x, y);
        return;
    }
    /* HUD is visible -> toggle Play/Pause + ripple + toast + keep HUD awake */
    wake_cover_hud(g);
    g->music.playing = !g->music.playing;
    trigger_ripple(g, x, y);
    trigger_toast(g, g->music.playing ? APP_TOAST_PLAY : APP_TOAST_PAUSE);
    push_cmd(g, MUSIC_CMD_PLAY_PAUSE, 0);
}

static void handle_drawer_tap(struct app_game *g, int32_t x, int32_t y)
{
    /* Top segmented tabs: y=18..64, x=36..444 */
    if (y >= 14 && y <= 68 && x >= 36 && x <= 444) {
        if (g->music.hide_queue) {
            g->drawer_tab = APP_DRAWER_LYRICS;
            return;
        }
        if (x < 176) {
            g->drawer_tab = APP_DRAWER_WALL;
            wake_drawer_hud(g);
        } else if (x < 304) {
            g->drawer_tab = APP_DRAWER_LYRICS;
            wake_drawer_hud(g);
        } else if (g->drawer_tab != APP_DRAWER_QUEUE) {
            g->drawer_tab = APP_DRAWER_QUEUE;
            wake_drawer_hud(g);
            g->queue_scroll_y = 0.0f;
            g->queue_scroll_vy = 0.0f;
            push_cmd(g, MUSIC_CMD_QUEUE_SYNC, 0);
        }
        return;
    }

    if (g->drawer_tab == APP_DRAWER_WALL) {
        int32_t col = clamp_i32(x / 160, 0, 2);
        int32_t row = clamp_i32(y / 160, 0, 2);
        int32_t slot = row * 3 + col;
        if (g->wall_slot_hash[slot][0]) {
            if (g->music.wall_hash[0] &&
                strcmp(g->wall_slot_hash[slot], g->music.wall_hash) == 0) {
                if (!g->music.playing) {
                    g->music.playing = true;
                    push_cmd(g, MUSIC_CMD_PLAY_PAUSE, 0);
                }
            } else {
                g->music.playing = true;
                push_cmd_arg(g, MUSIC_CMD_WALL_PLAY, (int32_t)g->wall_slot_queue_idx[slot],
                             g->wall_slot_hash[slot]);
            }
            g->pending_wall_hero = true;
            g->pending_wall_hero_slot = (uint8_t)slot;
        } else if (g->wall_slot_queue_idx[slot] >= 0) {
            g->music.playing = true;
            push_cmd(g, MUSIC_CMD_QUEUE_PLAY, (int32_t)g->wall_slot_queue_idx[slot]);
            g->pending_wall_hero = true;
            g->pending_wall_hero_slot = (uint8_t)slot;
        } else {
            wake_drawer_hud(g);
            trigger_ripple(g, x, y);
        }
        return;
    }

    if (g->drawer_tab == APP_DRAWER_LYRICS) {
        /* Lyrics footer play/pause button: y=414..456, x=82..200 */
        if (y >= 408 && y <= 468 && x >= 72 && x <= 214) {
            g->music.playing = !g->music.playing;
            push_cmd(g, MUSIC_CMD_PLAY_PAUSE, 0);
        }
        return;
    }

    /* Enlarged Playlist footer Prev / Next buttons: rendered y=396..454, x=42..194 & 286..438 */
    if (y >= 390 && y <= 468) {
        if (x >= 32 && x <= 204) {
            g->queue_scroll_y = 0.0f;
            g->queue_scroll_vy = 0.0f;
            push_cmd(g, MUSIC_CMD_QUEUE_PAGE_PREV, 0);
        } else if (x >= 276 && x <= 448) {
            g->queue_scroll_y = 0.0f;
            g->queue_scroll_vy = 0.0f;
            push_cmd(g, MUSIC_CMD_QUEUE_PAGE_NEXT, 0);
        }
        return;
    }

    /* Playlist row hit-test: matches dynamic drawer HUD layout */
    if (g->music.queue_count > 0u) {
        const float hud_a = g->drawer_hud_alpha;
        const int top = (int)lroundf(16.0f + 60.0f * hud_a);
        const int bottom = (int)lroundf(464.0f - 80.0f * hud_a);
        const int row_start = top + 4;
        if (y >= row_start && y <= bottom) {
            float rel_y = (float)(y - row_start) + g->queue_scroll_y;
            int slot = (int)(rel_y / 70.0f);
            if (slot >= 0 && slot < (int)g->music.queue_count) {
                push_cmd(g, MUSIC_CMD_QUEUE_PLAY, (int32_t)g->music.queue[slot].index);
            }
        }
    }
}

app_game_err_t app_game_create(const app_game_config_t *config, app_game_handle_t *out_handle)
{
    if (!config || !out_handle || config->width == 0 || config->height == 0) {
        if (out_handle) *out_handle = NULL;
        return APP_GAME_INVALID_ARGUMENT;
    }
    struct app_game *g = calloc(1, sizeof(*g));
    if (!g) {
        *out_handle = NULL;
        return APP_GAME_NO_MEMORY;
    }
    g->config = *config;
    g->target_page = APP_PAGE_COVER;
    g->cam_y = 480.0f;
    g->vinyl_mode = false;
    g->vinyl_morph = 0.0f;
    g->tonearm_angle = -18.0f;
    g->cover_locked = false;
    g->cover_hud_visible = true;
    g->cover_hud_timer = COVER_HUD_TIMEOUT_S;
    g->cover_hud_alpha = 1.0f;
    g->auto_lock_seconds = 0u;
    g->auto_lock_countdown = 0.0f;
    g->drawer_hud_visible = true;
    g->drawer_hud_timer = DRAWER_HUD_TIMEOUT_S;
    g->drawer_hud_alpha = 1.0f;
    g->drawer_drag_x = 0.0f;
    g->drawer_tab = APP_DRAWER_LYRICS;
    for (int i = 0; i < 9; ++i) g->wall_slot_queue_idx[i] = -1;
    g->brightness_percent = (uint8_t)BRIGHTNESS_MAX_PCT;
    g->quick_last_sent_vol = -1;
    g->music.volume_percent = -1;
    g->music.queue_index = -1;
    g->music.lyrics_active = -1;
    snprintf(g->music.status_text, sizeof(g->music.status_text), "Connecting Mac Core...");
    *out_handle = g;
    return APP_GAME_OK;
}

void app_game_destroy(app_game_handle_t *handle)
{
    if (!handle || !*handle) {
        return;
    }
    free(*handle);
    *handle = NULL;
}

void app_game_reset(app_game_handle_t handle)
{
    if (!handle) return;
    handle->tick = 0;
    handle->paused = false;
    handle->target_page = APP_PAGE_COVER;
    handle->cam_y = 480.0f;
    handle->cam_vy = 0.0f;
    handle->cover_drag_x = 0.0f;
    handle->drawer_tab = APP_DRAWER_LYRICS;
    handle->pending_wall_hero = false;
    handle->pending_wall_hero_slot = 0u;
    for (int i = 0; i < 9; ++i) {
        handle->wall_slot_queue_idx[i] = -1;
        handle->wall_slot_hash[i][0] = '\0';
    }
    handle->queue_scroll_y = 0.0f;
    handle->queue_scroll_vy = 0.0f;
    handle->was_down = false;
    handle->pointer_down = false;
    handle->drag = DRAG_NONE;
    handle->hold_timer = 0.0f;
    handle->hold_consumed = false;
    handle->cover_locked = false;
    handle->cover_hud_visible = true;
    handle->cover_hud_timer = COVER_HUD_TIMEOUT_S;
    handle->cover_hud_alpha = 1.0f;
    handle->lock_hold_progress = 0.0f;
    handle->auto_lock_countdown = (float)handle->auto_lock_seconds;
    handle->drawer_hud_visible = true;
    handle->drawer_hud_timer = DRAWER_HUD_TIMEOUT_S;
    handle->drawer_hud_alpha = 1.0f;
    handle->drawer_drag_x = 0.0f;
    handle->quick_mod_held = false;
    handle->quick_was_held = false;
    handle->quick_axis = APP_QUICK_NONE;
    handle->quick_touch_active = false;
    handle->quick_hud_alpha = 0.0f;
    handle->quick_hud_linger = 0.0f;
    handle->quick_vol_cooldown = 0.0f;
}

void app_game_set_paused(app_game_handle_t handle, bool paused)
{
    if (handle) {
        handle->paused = paused;
    }
}

void app_game_set_pointer(app_game_handle_t handle, int32_t x, int32_t y, bool pressed)
{
    if (!handle) return;
    handle->pointer_x = clamp_i32(x, 0, (int32_t)handle->config.width - 1);
    handle->pointer_y = clamp_i32(y, 0, (int32_t)handle->config.height - 1);
    handle->pointer_down = pressed;
}

static void commit_quick_volume(struct app_game *g, bool force)
{
    if (!g || !g->vol_dragging) return;
    if (!force && (g->quick_vol_cooldown > 0.0f || g->vol_preview == g->quick_last_sent_vol)) {
        return;
    }
    if (force && g->vol_preview == g->quick_last_sent_vol) {
        g->music.volume_percent = g->vol_preview;
        return;
    }
    g->music.volume_percent = g->vol_preview;
    g->quick_last_sent_vol = g->vol_preview;
    g->quick_vol_cooldown = QUICK_VOL_THROTTLE_S;
    push_cmd(g, MUSIC_CMD_SET_VOLUME, g->vol_preview);
}

static bool process_quick_adjust(struct app_game *g, float dt, bool connected)
{
    if (g->quick_vol_cooldown > 0.0f) {
        g->quick_vol_cooldown -= dt;
        if (g->quick_vol_cooldown < 0.0f) g->quick_vol_cooldown = 0.0f;
    }

    if (g->quick_mod_held && !g->quick_was_held) {
        /* Entering quick-adjust mode cancels any normal gesture in flight. */
        g->drag = DRAG_NONE;
        g->hold_timer = 0.0f;
        g->hold_consumed = false;
        g->lock_hold_progress = 0.0f;
        g->vol_dragging = false;
        g->cam_vy = 0.0f;
        g->queue_scroll_vy = 0.0f;
        g->quick_axis = APP_QUICK_NONE;
        g->quick_touch_active = false;
        g->quick_hud_linger = 0.0f;
    }

    if (g->quick_mod_held) {
        g->quick_was_held = true;
        if (g->auto_lock_seconds > 0u) {
            g->auto_lock_countdown = (float)g->auto_lock_seconds;
        }
        if (g->pointer_down && !g->quick_touch_active) {
            const int32_t mid_x = (int32_t)(g->config.width / 2u);
            if (g->pointer_x < mid_x) {
                if (connected) {
                    g->quick_axis = APP_QUICK_VOLUME;
                    g->quick_start_y = g->pointer_y;
                    g->quick_start_val = (g->music.volume_percent >= 0) ? g->music.volume_percent : 50;
                    g->vol_dragging = true;
                    g->vol_preview = clamp_i32(g->quick_start_val, 0, 100);
                    g->quick_last_sent_vol = g->vol_preview;
                    g->quick_vol_cooldown = 0.0f;
                } else {
                    g->quick_axis = APP_QUICK_NONE;
                }
            } else {
                g->quick_axis = APP_QUICK_BRIGHTNESS;
                g->quick_start_y = g->pointer_y;
                g->quick_start_val = (int32_t)g->brightness_percent;
            }
            g->quick_touch_active = true;
        } else if (g->pointer_down && g->quick_touch_active) {
            int32_t delta_pct = (int32_t)lroundf(
                (float)(g->quick_start_y - g->pointer_y) / QUICK_DRAG_PX_PER_PCT);
            if (g->quick_axis == APP_QUICK_VOLUME) {
                g->vol_preview = clamp_i32(g->quick_start_val + delta_pct, 0, 100);
                commit_quick_volume(g, false);
            } else if (g->quick_axis == APP_QUICK_BRIGHTNESS) {
                g->brightness_percent = (uint8_t)clamp_i32(
                    g->quick_start_val + delta_pct, BRIGHTNESS_MIN_PCT, BRIGHTNESS_MAX_PCT);
            }
        } else if (!g->pointer_down && g->quick_touch_active) {
            if (g->quick_axis == APP_QUICK_VOLUME && g->vol_dragging) {
                commit_quick_volume(g, true);
                g->vol_dragging = false;
            }
            g->quick_touch_active = false;
            g->quick_axis = APP_QUICK_NONE;
        }
        g->was_down = g->pointer_down;
        return true;
    }

    if (g->quick_was_held) {
        g->quick_was_held = false;
        if (g->quick_axis == APP_QUICK_VOLUME && g->vol_dragging) {
            commit_quick_volume(g, true);
            g->vol_dragging = false;
        }
        g->quick_touch_active = false;
        g->quick_axis = APP_QUICK_NONE;
        g->quick_hud_linger = QUICK_HUD_LINGER_S;
        if (g->pointer_down) {
            /* Prevent releasing the finger after releasing Boot from triggering a tap. */
            g->pointer_suppressed = true;
            g->was_down = true;
        }
        return true;
    }

    return false;
}

static void process_pointer(struct app_game *g, float dt)
{
    const int32_t x = g->pointer_x;
    const int32_t y = g->pointer_y;

    /* A touch that began while disconnected must not trigger gestures after connect. */
    if (g->pointer_suppressed) {
        if (!g->pointer_down) {
            g->pointer_suppressed = false;
            g->was_down = false;
            g->drag = DRAG_NONE;
        }
        return;
    }

    if (g->pointer_down && !g->was_down) {
        g->was_down = true;
        g->down_x = x;
        g->down_y = y;
        g->prev_y = y;
        g->vel_y = 0.0f;
        g->drag = DRAG_NONE;
        g->hold_timer = 0.0f;
        g->hold_consumed = false;
        g->lock_hold_progress = 0.0f;
        g->cam_vy = 0.0f;
        g->queue_scroll_vy = 0.0f;
        if (g->auto_lock_seconds > 0u) {
            g->auto_lock_countdown = (float)g->auto_lock_seconds;
        }

        /* Check direct volume slider grab on Settings page (track y=244..282) */
        if (!g->cover_locked && g->target_page == APP_PAGE_SETTINGS &&
            y >= 182 && y <= 244 && x >= 44 && x <= 436) {
            g->drag = DRAG_VOL_SLIDER;
            g->vol_dragging = true;
            int32_t v = (int32_t)(((x - 56) * 100) / 368);
            g->vol_preview = clamp_i32(v, 0, 100);
        }
        return;
    }

    if (g->pointer_down && g->was_down) {
        if (g->hold_consumed) {
            return;
        }
        const int32_t dx = x - g->down_x;
        const int32_t dy = y - g->down_y;
        const int32_t step_y = y - g->prev_y;
        g->vel_y = g->vel_y * 0.5f + (float)step_y * 0.5f;
        g->prev_y = y;

        if (g->drag == DRAG_VOL_SLIDER) {
            int32_t v = (int32_t)(((x - 56) * 100) / 368);
            g->vol_preview = clamp_i32(v, 0, 100);
            return;
        }

        /* Long-press anywhere toggles Lock / Unlock */
        if (g->drag == DRAG_NONE && iabs32(dx) <= 18 && iabs32(dy) <= 18) {
            g->hold_timer += dt;
            if (g->hold_timer >= COVER_HOLD_DELAY_S) {
                g->lock_hold_progress = clamp_f(
                    (g->hold_timer - COVER_HOLD_DELAY_S) /
                        (COVER_HOLD_LOCK_S - COVER_HOLD_DELAY_S),
                    0.0f, 1.0f);
            }
            if (g->hold_timer >= COVER_HOLD_LOCK_S) {
                g->cover_locked = !g->cover_locked;
                g->hold_consumed = true;
                g->lock_hold_progress = 0.0f;
                trigger_ripple(g, g->down_x, g->down_y);
                if (g->cover_locked) {
                    g->cover_hud_visible = false;
                    g->cover_hud_timer = 0.0f;
                    g->auto_lock_countdown = 0.0f;
                    trigger_toast_dur(g, APP_TOAST_LOCK, 0.90f);
                } else {
                    g->cover_hud_visible = true;
                    g->cover_hud_timer = COVER_HUD_TIMEOUT_S;
                    g->auto_lock_countdown = (float)g->auto_lock_seconds;
                    if (g->target_page == APP_PAGE_DRAWER) {
                        wake_drawer_hud(g);
                    }
                    trigger_toast_dur(g, APP_TOAST_UNLOCK, 0.85f);
                }
                return;
            }
        }

        if (g->drag == DRAG_NONE && (iabs32(dx) > 14 || iabs32(dy) > 14)) {
            g->lock_hold_progress = 0.0f;
            if (g->cover_locked) {
                return;
            }
            if (g->target_page == APP_PAGE_COVER && iabs32(dx) > iabs32(dy) * 1.2f) {
                g->drag = DRAG_COVER_H;
            } else if (g->target_page == APP_PAGE_DRAWER && iabs32(dx) > iabs32(dy) * 1.2f) {
                g->drag = DRAG_DRAWER_H;
            } else if (g->target_page == APP_PAGE_DRAWER && g->drawer_tab == APP_DRAWER_QUEUE &&
                       g->down_y >= 74 && g->down_y <= 388 &&
                       !(g->queue_scroll_y <= 1.0f && dy > 24)) {
                g->drag = DRAG_QUEUE_LIST;
            } else {
                g->drag = DRAG_PAGE_V;
            }
        }

        if (g->drag == DRAG_PAGE_V) {
            float base_y = (float)g->target_page * 480.0f;
            g->cam_y = clamp_f(base_y - (float)dy, -32.0f, 992.0f);
        } else if (g->drag == DRAG_COVER_H) {
            g->cover_drag_x = clamp_f((float)dx * 0.55f, -120.0f, 120.0f);
        } else if (g->drag == DRAG_DRAWER_H) {
            g->drawer_drag_x = clamp_f((float)dx * 0.35f, -80.0f, 80.0f);
        } else if (g->drag == DRAG_QUEUE_LIST) {
            float max_s = max_queue_scroll(g);
            g->queue_scroll_y = clamp_f(g->queue_scroll_y - (float)step_y, -40.0f, max_s + 40.0f);
        }
        return;
    }

    if (!g->pointer_down && g->was_down) {
        g->was_down = false;
        g->lock_hold_progress = 0.0f;
        const int32_t dx = x - g->down_x;
        const int32_t dy = y - g->down_y;
        const drag_kind_t finished = g->drag;
        g->drag = DRAG_NONE;

        if (g->hold_consumed) {
            g->hold_consumed = false;
            return;
        }

        if (g->cover_locked) {
            trigger_toast_dur(g, APP_TOAST_LOCK, 0.85f);
            return;
        }

        if (finished == DRAG_VOL_SLIDER) {
            g->vol_dragging = false;
            g->music.volume_percent = g->vol_preview;
            push_cmd(g, MUSIC_CMD_SET_VOLUME, g->vol_preview);
            return;
        }

        if (finished == DRAG_COVER_H) {
            wake_cover_hud(g);
            if (dx <= -56) {
                trigger_toast(g, APP_TOAST_NEXT);
                push_cmd(g, MUSIC_CMD_NEXT, 0);
            } else if (dx >= 56) {
                trigger_toast(g, APP_TOAST_PREV);
                push_cmd(g, MUSIC_CMD_PREVIOUS, 0);
            }
            return;
        }

        if (finished == DRAG_DRAWER_H) {
            if (g->music.hide_queue) {
                g->drawer_tab = APP_DRAWER_LYRICS;
                wake_drawer_hud(g);
                return;
            }
            if (dx <= -56) {
                if (g->drawer_tab == APP_DRAWER_WALL) {
                    g->drawer_tab = APP_DRAWER_LYRICS;
                } else if (g->drawer_tab == APP_DRAWER_LYRICS) {
                    g->drawer_tab = APP_DRAWER_QUEUE;
                    g->queue_scroll_y = 0.0f;
                    g->queue_scroll_vy = 0.0f;
                    push_cmd(g, MUSIC_CMD_QUEUE_SYNC, 0);
                }
            } else if (dx >= 56) {
                if (g->drawer_tab == APP_DRAWER_QUEUE) {
                    g->drawer_tab = APP_DRAWER_LYRICS;
                } else if (g->drawer_tab == APP_DRAWER_LYRICS) {
                    g->drawer_tab = APP_DRAWER_WALL;
                }
            }
            wake_drawer_hud(g);
            return;
        }

        if (finished == DRAG_QUEUE_LIST) {
            g->queue_scroll_vy = -g->vel_y * 1.15f;
            return;
        }

        if (finished == DRAG_PAGE_V) {
            int p = (int)g->target_page;
            if (dy <= -78 || g->vel_y <= -10.0f) {
                if (p < APP_PAGE_DRAWER) p++;
            } else if (dy >= 78 || g->vel_y >= 10.0f) {
                if (p > APP_PAGE_SETTINGS) p--;
            }
            g->target_page = (app_page_t)p;
            if (g->target_page == APP_PAGE_COVER) {
                wake_cover_hud(g);
            } else if (g->target_page == APP_PAGE_DRAWER) {
                wake_drawer_hud(g);
            }
            return;
        }

        /* Clean tap! */
        if (iabs32(dx) <= 18 && iabs32(dy) <= 18) {
            if (g->target_page == APP_PAGE_SETTINGS) {
                handle_settings_tap(g, x, y);
            } else if (g->target_page == APP_PAGE_COVER) {
                handle_cover_tap(g, x, y);
            } else {
                if (g->drawer_tab == APP_DRAWER_WALL && !g->music.hide_queue) {
                    /* Cover Wall has no top tab bar: every tap directly triggers
                     * Hero play/zoom on the tapped 3x3 album tile. */
                    int32_t col = clamp_i32(x / 160, 0, 2);
                    int32_t row = clamp_i32(y / 160, 0, 2);
                    int32_t slot = row * 3 + col;
                    if (g->wall_slot_hash[slot][0]) {
                        if (g->music.wall_hash[0] &&
                            strcmp(g->wall_slot_hash[slot], g->music.wall_hash) == 0) {
                            if (!g->music.playing) {
                                g->music.playing = true;
                                push_cmd(g, MUSIC_CMD_PLAY_PAUSE, 0);
                            }
                        } else {
                            g->music.playing = true;
                            push_cmd_arg(g, MUSIC_CMD_WALL_PLAY,
                                         (int32_t)g->wall_slot_queue_idx[slot],
                                         g->wall_slot_hash[slot]);
                        }
                        g->pending_wall_hero = true;
                        g->pending_wall_hero_slot = (uint8_t)slot;
                    } else if (g->wall_slot_queue_idx[slot] >= 0) {
                        g->music.playing = true;
                        push_cmd(g, MUSIC_CMD_QUEUE_PLAY, (int32_t)g->wall_slot_queue_idx[slot]);
                        g->pending_wall_hero = true;
                        g->pending_wall_hero_slot = (uint8_t)slot;
                    } else {
                        trigger_ripple(g, x, y);
                    }
                    return;
                }
                if (!g->drawer_hud_visible || g->drawer_hud_alpha < 0.55f) {
                    wake_drawer_hud(g);
                    trigger_ripple(g, x, y);
                    return;
                }
                wake_drawer_hud(g);
                handle_drawer_tap(g, x, y);
            }
        }
    }
}

void app_game_update(app_game_handle_t handle)
{
    if (!handle || handle->paused) {
        return;
    }
    struct app_game *g = handle;
    const float dt = 1.0f / 60.0f;
    g->tick++;

    const bool connected = (g->music.conn_state == MUSIC_CONN_CONNECTED);
    const bool quick_handled = process_quick_adjust(g, dt, connected);
    if (!connected) {
        /* QR screen owns the whole device until the desktop client connects,
         * except bottom-left modifier quick brightness adjustment. */
        if (!quick_handled) {
            if (g->pointer_down) {
                g->pointer_suppressed = true;
                g->was_down = true;
            } else {
                g->pointer_suppressed = false;
                g->was_down = false;
            }
        }
        g->target_page = APP_PAGE_COVER;
        g->cam_y = 480.0f;
        g->cam_vy = 0.0f;
        g->drag = DRAG_NONE;
        g->hold_timer = 0.0f;
        g->hold_consumed = false;
        g->lock_hold_progress = 0.0f;
        g->cover_drag_x = 0.0f;
        g->drawer_drag_x = 0.0f;
        g->drawer_tab = APP_DRAWER_LYRICS;
        g->queue_scroll_vy = 0.0f;
        g->vol_dragging = false;
        g->cover_locked = false;
        g->cover_hud_visible = true;
        g->cover_hud_timer = COVER_HUD_TIMEOUT_S;
        g->cover_hud_alpha = 1.0f;
        g->drawer_hud_visible = false;
        g->drawer_hud_timer = 0.0f;
        g->drawer_hud_alpha = 0.0f;
        g->auto_lock_countdown = (float)g->auto_lock_seconds;
        g->toast_kind = APP_TOAST_NONE;
        g->toast_alpha = 0.0f;
        g->ripple_alpha = 0.0f;
    } else if (!quick_handled) {
        process_pointer(g, dt);
    }

    /* Smooth quick-adjust HUD alpha (active while holding Boot or lingering briefly) */
    if (!g->quick_mod_held && g->quick_hud_linger > 0.0f) {
        g->quick_hud_linger -= dt;
        if (g->quick_hud_linger < 0.0f) g->quick_hud_linger = 0.0f;
    }
    const float quick_target = (g->quick_mod_held || g->quick_hud_linger > 0.0f) ? 1.0f : 0.0f;
    const float quick_rate = quick_target > g->quick_hud_alpha ? 0.34f : 0.16f;
    g->quick_hud_alpha += (quick_target - g->quick_hud_alpha) * quick_rate;
    if (fabsf(quick_target - g->quick_hud_alpha) < 0.01f) {
        g->quick_hud_alpha = quick_target;
    }

    if (g->demo_mode && g->music.playing && g->music.has_track) {
        g->music.elapsed_ms += 17u;
        if (g->music.duration_ms > 0u && g->music.elapsed_ms >= g->music.duration_ms) {
            g->music.elapsed_ms = 0u;
        }
    }
    update_local_lyrics_active(g, g->last_now_ms);

    /* Idle auto-lock: locks controls after the configured timeout. */
    if (g->auto_lock_seconds == 0u) {
        g->auto_lock_countdown = 0.0f;
    } else if (g->cover_locked) {
        g->auto_lock_countdown = (float)g->auto_lock_seconds;
    } else if (!connected) {
        g->auto_lock_countdown = (float)g->auto_lock_seconds;
    } else if (!g->pointer_down) {
        g->auto_lock_countdown -= dt;
        if (g->auto_lock_countdown <= 0.0f) {
            g->cover_locked = true;
            g->cover_hud_visible = false;
            g->cover_hud_timer = 0.0f;
            g->auto_lock_countdown = 0.0f;
            trigger_toast_dur(g, APP_TOAST_LOCK, 0.90f);
        }
    }

    /* 1. Spring camera snap between Settings (0) <-> Cover (480) <-> Drawer (960) */
    if (g->drag != DRAG_PAGE_V) {
        float target_y = (float)g->target_page * 480.0f;
        float err = target_y - g->cam_y;
        g->cam_vy = (g->cam_vy + err * 240.0f * dt) * 0.74f;
        g->cam_y += g->cam_vy * dt;
        if (fabsf(err) < 0.6f && fabsf(g->cam_vy) < 4.0f) {
            g->cam_y = target_y;
            g->cam_vy = 0.0f;
        }
    }

    /* 2. Elastic return for horizontal cover/drawer swipe */
    if (g->drag != DRAG_COVER_H) {
        g->cover_drag_x *= 0.76f;
        if (fabsf(g->cover_drag_x) < 0.5f) {
            g->cover_drag_x = 0.0f;
        }
    }
    if (g->drag != DRAG_DRAWER_H) {
        g->drawer_drag_x *= 0.76f;
        if (fabsf(g->drawer_drag_x) < 0.5f) {
            g->drawer_drag_x = 0.0f;
        }
    }

    /* 3. Vinyl mode morph + rotational inertia + tonearm swing */
    float morph_target = g->vinyl_mode ? 1.0f : 0.0f;
    g->vinyl_morph += (morph_target - g->vinyl_morph) * 0.18f;

    const bool active_play = g->music.playing && g->music.has_track;
    float target_speed = active_play ? 54.0f : 0.0f; /* deg/sec (~9 RPM aesthetic) */
    g->vinyl_speed += (target_speed - g->vinyl_speed) * 0.07f;
    g->vinyl_angle += g->vinyl_speed * dt;
    if (g->vinyl_angle >= 360.0f) {
        g->vinyl_angle -= 360.0f;
    }

    float arm_target = active_play ? 14.0f : -18.0f;
    g->tonearm_angle += (arm_target - g->tonearm_angle) * 0.12f;

    /* 4. Live 60 FPS 20-bar audio visualizer waves */
    float t = (float)g->tick * dt;
    for (int i = 0; i < APP_EQ_BAR_COUNT; ++i) {
        float target_bar = 0.08f;
        if (active_play) {
            float fi = (float)i;
            float env = sinf((fi + 0.5f) * 3.14159f / (float)APP_EQ_BAR_COUNT);
            float w1 = sinf(t * 5.2f + fi * 0.62f) * 0.5f + 0.5f;
            float w2 = sinf(t * 8.7f - fi * 0.91f) * 0.5f + 0.5f;
            target_bar = 0.14f + (0.28f + 0.58f * env) * (0.55f * w1 + 0.45f * w2);
        }
        g->eq_bars[i] += (target_bar - g->eq_bars[i]) * 0.24f;
    }

    /* 5. Cover HUD auto-hide & smooth 60 FPS fade */
    const bool can_autohide = (g->target_page == APP_PAGE_COVER) &&
                              (g->music.conn_state == MUSIC_CONN_CONNECTED) &&
                              g->music.has_track;
    if (g->cover_locked) {
        g->cover_hud_visible = false;
        g->cover_hud_timer = 0.0f;
    } else if (!can_autohide) {
        g->cover_hud_visible = true;
        g->cover_hud_timer = COVER_HUD_TIMEOUT_S;
    } else if (g->cover_hud_visible && !g->pointer_down) {
        g->cover_hud_timer -= dt;
        if (g->cover_hud_timer <= 0.0f) {
            g->cover_hud_timer = 0.0f;
            g->cover_hud_visible = false;
        }
    }
    const float hud_target = g->cover_hud_visible ? 1.0f : 0.0f;
    const float hud_rate = g->cover_hud_visible ? 0.26f : 0.10f;
    g->cover_hud_alpha += (hud_target - g->cover_hud_alpha) * hud_rate;
    if (fabsf(hud_target - g->cover_hud_alpha) < 0.01f) {
        g->cover_hud_alpha = hud_target;
    }

    /* Drawer HUD auto-hide (full-screen lyrics/queue when idle) */
    if (g->target_page == APP_PAGE_DRAWER && !g->cover_locked) {
        if (g->drawer_hud_visible && !g->pointer_down) {
            g->drawer_hud_timer -= dt;
            if (g->drawer_hud_timer <= 0.0f) {
                g->drawer_hud_timer = 0.0f;
                g->drawer_hud_visible = false;
            }
        }
    }
    const float drawer_target = (g->drawer_hud_visible && !g->cover_locked) ? 1.0f : 0.0f;
    const float drawer_rate = drawer_target > g->drawer_hud_alpha ? 0.34f : 0.38f;
    g->drawer_hud_alpha += (drawer_target - g->drawer_hud_alpha) * drawer_rate;
    if (fabsf(drawer_target - g->drawer_hud_alpha) < 0.01f) {
        g->drawer_hud_alpha = drawer_target;
    }

    /* 6. Toast & ripple fade */
    if (g->toast_timer > 0.0f) {
        g->toast_timer -= dt;
        if (g->toast_timer <= 0.22f) {
            g->toast_alpha = clamp_f(g->toast_timer / 0.22f, 0.0f, 1.0f);
        } else {
            g->toast_alpha = 1.0f;
        }
        if (g->toast_timer <= 0.0f) {
            g->toast_kind = APP_TOAST_NONE;
            g->toast_alpha = 0.0f;
        }
    }
    if (g->ripple_alpha > 0.01f) {
        g->ripple_radius += 260.0f * dt;
        g->ripple_alpha *= 0.86f;
    } else {
        g->ripple_alpha = 0.0f;
    }

    /* 6. Smooth lyrics auto-center scroll */
    float lyric_target = (g->music.lyrics_active >= 0)
                             ? (float)g->music.lyrics_active * 54.0f
                             : 0.0f;
    g->lyrics_scroll_y += (lyric_target - g->lyrics_scroll_y) * 0.22f;

    /* 7. Playlist momentum scroll & elastic bounds */
    if (g->drag != DRAG_QUEUE_LIST) {
        float max_s = max_queue_scroll(g);
        g->queue_scroll_y += g->queue_scroll_vy;
        g->queue_scroll_vy *= 0.90f;
        if (fabsf(g->queue_scroll_vy) < 0.15f) {
            g->queue_scroll_vy = 0.0f;
        }
        if (g->queue_scroll_y < 0.0f) {
            g->queue_scroll_y *= 0.75f;
            g->queue_scroll_vy *= 0.5f;
        } else if (g->queue_scroll_y > max_s) {
            g->queue_scroll_y = max_s + (g->queue_scroll_y - max_s) * 0.75f;
            g->queue_scroll_vy *= 0.5f;
        }
    }
}

void app_game_set_now_ms(app_game_handle_t handle, uint64_t now_ms)
{
    if (!handle) return;
    handle->last_now_ms = now_ms;
    update_local_lyrics_active(handle, now_ms);
}

void app_game_set_auto_lock_seconds(app_game_handle_t handle, uint16_t seconds)
{
    if (!handle) return;
    if (seconds != 10u && seconds != 30u && seconds != 60u) {
        seconds = 0u;
    }
    handle->auto_lock_seconds = seconds;
    handle->auto_lock_countdown = (float)seconds;
}

uint16_t app_game_get_auto_lock_seconds(const app_game_handle_t handle)
{
    return handle ? handle->auto_lock_seconds : 0u;
}

void app_game_set_quick_modifier(app_game_handle_t handle, bool held)
{
    if (handle) {
        handle->quick_mod_held = held;
    }
}

void app_game_set_brightness_percent(app_game_handle_t handle, uint8_t percent)
{
    if (!handle) return;
    handle->brightness_percent = (uint8_t)clamp_i32(
        (int32_t)percent, BRIGHTNESS_MIN_PCT, BRIGHTNESS_MAX_PCT);
}

uint8_t app_game_get_brightness_percent(const app_game_handle_t handle)
{
    return handle ? handle->brightness_percent : (uint8_t)BRIGHTNESS_MAX_PCT;
}

void app_game_set_music(app_game_handle_t handle,
                        const music_snapshot_t *snap,
                        uint64_t now_ms)
{
    if (!handle || !snap) {
        return;
    }
    bool track_changed = snap->has_track &&
                         (strcmp(handle->last_track_title, snap->title_utf8) != 0 ||
                          strcmp(handle->last_track_artist, snap->artist_utf8) != 0);
    handle->music = *snap;
    if (handle->music.hide_queue) {
        handle->drawer_tab = APP_DRAWER_LYRICS;
    }
    handle->last_now_ms = now_ms;
    handle->demo_mode = false;
    update_local_lyrics_active(handle, now_ms);
    if (track_changed) {
        snprintf(handle->last_track_title, sizeof(handle->last_track_title), "%s", snap->title_utf8);
        snprintf(handle->last_track_artist, sizeof(handle->last_track_artist), "%s", snap->artist_utf8);
        if (!handle->cover_locked && handle->target_page == APP_PAGE_COVER) {
            wake_cover_hud(handle);
        }
    }
}

const music_snapshot_t *app_game_music(const app_game_handle_t handle)
{
    return handle ? &handle->music : NULL;
}

bool app_game_pop_command(app_game_handle_t handle, music_command_msg_t *out_msg)
{
    if (!handle || !out_msg || handle->cmd_head == handle->cmd_tail) {
        return false;
    }
    *out_msg = handle->cmd_ring[handle->cmd_head];
    handle->cmd_head = (uint8_t)((handle->cmd_head + 1u) % APP_PENDING_CMD_CAP);
    return true;
}

static void populate_demo_track(struct app_game *g, int idx)
{
    static const char *k_titles[5] = {
        "Midnight City", "Too Cute To Be Lonely", "Plastic Love", "BABY BLUE", "Get Lucky"
    };
    static const char *k_artists[5] = {
        "M83", "Holly Humberstone", "Mariya Takeuchi", "Fishmans", "Daft Punk"
    };
    static const uint16_t k_durs[5] = {243, 196, 291, 369, 248};

    idx = ((idx % 5) + 5) % 5;
    g->demo_track_idx = idx;
    g->music.conn_state = MUSIC_CONN_CONNECTED;
    g->music.has_track = true;
    g->music.playing = true;
    g->music.elapsed_ms = 64000u;
    g->music.duration_ms = (uint32_t)k_durs[idx] * 1000u;
    if (g->music.volume_percent < 0) {
        g->music.volume_percent = 76;
    }
    snprintf(g->music.host_label, sizeof(g->music.host_label), "Mac-Sim");
    snprintf(g->music.source_name, sizeof(g->music.source_name), "NetEase");
    snprintf(g->music.source_mode, sizeof(g->music.source_mode), "auto");
    snprintf(g->music.title, sizeof(g->music.title), "%s", k_titles[idx]);
    snprintf(g->music.title_utf8, sizeof(g->music.title_utf8), "%s", k_titles[idx]);
    snprintf(g->music.artist, sizeof(g->music.artist), "%s", k_artists[idx]);
    snprintf(g->music.artist_utf8, sizeof(g->music.artist_utf8), "%s", k_artists[idx]);

    g->music.lyrics_count = 5;
    g->music.lyrics_active = 2;
    g->music.lyrics[0].time_ms = 0u;
    g->music.lyrics[1].time_ms = 30000u;
    g->music.lyrics[2].time_ms = 50000u;
    g->music.lyrics[3].time_ms = 80000u;
    g->music.lyrics[4].time_ms = 100000u;
    snprintf(g->music.lyrics[0].text, sizeof(g->music.lyrics[0].text), "Waiting in a car");
    snprintf(g->music.lyrics[1].text, sizeof(g->music.lyrics[1].text), "Waiting for a ride in the dark");
    snprintf(g->music.lyrics[2].text, sizeof(g->music.lyrics[2].text), "Waiting for a ride in the dark while the neon city lights keep glowing");
    snprintf(g->music.lyrics[3].text, sizeof(g->music.lyrics[3].text), "Look at the horizon glow");
    snprintf(g->music.lyrics[4].text, sizeof(g->music.lyrics[4].text), "The city is my church");

    g->music.queue_total = 5;
    g->music.queue_count = 5;
    g->music.queue_offset = 0;
    g->music.queue_index = (int16_t)idx;
    for (int i = 0; i < 5; ++i) {
        g->music.queue[i].index = (uint16_t)i;
        g->music.queue[i].duration_s = k_durs[i];
        snprintf(g->music.queue[i].title, sizeof(g->music.queue[i].title), "%s", k_titles[i]);
        snprintf(g->music.queue[i].artist, sizeof(g->music.queue[i].artist), "%s", k_artists[i]);
    }
}

void app_game_restore_page(app_game_handle_t handle, app_page_t page, app_drawer_tab_t drawer_tab)
{
    if (!handle) return;
    if (page != APP_PAGE_SETTINGS && page != APP_PAGE_COVER && page != APP_PAGE_DRAWER) {
        page = APP_PAGE_COVER;
    }
    if (drawer_tab != APP_DRAWER_WALL && drawer_tab != APP_DRAWER_LYRICS &&
        drawer_tab != APP_DRAWER_QUEUE) {
        drawer_tab = APP_DRAWER_LYRICS;
    }
    if (handle->music.hide_queue) {
        drawer_tab = APP_DRAWER_LYRICS;
    }
    handle->target_page = page;
    handle->cam_y = (float)page * 480.0f;
    handle->cam_vy = 0.0f;
    handle->drawer_tab = (page == APP_PAGE_DRAWER) ? drawer_tab : APP_DRAWER_LYRICS;
    handle->cover_hud_visible = true;
    handle->cover_hud_timer = COVER_HUD_TIMEOUT_S;
    handle->drawer_hud_visible = true;
    handle->drawer_hud_timer = DRAWER_HUD_TIMEOUT_S;
    if (page == APP_PAGE_DRAWER) {
        wake_drawer_hud(handle);
    } else if (page == APP_PAGE_COVER) {
        wake_cover_hud(handle);
    }
}

void app_game_set_wall_slot(app_game_handle_t handle,
                            uint8_t slot,
                            const char *hash,
                            int16_t queue_index)
{
    if (!handle || slot >= 9u) return;
    handle->wall_slot_queue_idx[slot] = queue_index;
    if (hash && hash[0]) {
        snprintf(handle->wall_slot_hash[slot], sizeof(handle->wall_slot_hash[slot]), "%s", hash);
    } else {
        handle->wall_slot_hash[slot][0] = '\0';
    }
}

bool app_game_pop_wall_hero(app_game_handle_t handle, uint8_t *out_slot)
{
    if (!handle || !handle->pending_wall_hero) {
        return false;
    }
    handle->pending_wall_hero = false;
    if (out_slot) {
        *out_slot = handle->pending_wall_hero_slot;
    }
    return true;
}

void app_game_enter_cover_from_hero(app_game_handle_t handle)
{
    if (!handle) return;
    handle->target_page = APP_PAGE_COVER;
    handle->cam_y = 480.0f;
    handle->cam_vy = 0.0f;
    handle->cover_drag_x = 0.0f;
    handle->drawer_drag_x = 0.0f;
    handle->cover_locked = false;
    handle->cover_hud_visible = true;
    handle->cover_hud_timer = COVER_HUD_TIMEOUT_S;
    handle->cover_hud_alpha = 0.0f; /* Smoothly fades in over the landed fullscreen cover */
    handle->toast_timer = 0.0f;
    handle->toast_alpha = 0.0f;
    handle->ripple_alpha = 0.0f;
    handle->auto_lock_countdown = (float)handle->auto_lock_seconds;
}

void app_game_load_demo_state(app_game_handle_t handle)
{
    if (!handle) return;
    handle->demo_mode = true;
    populate_demo_track(handle, 0);
}

void app_game_apply_demo_command(app_game_handle_t handle, music_command_msg_t msg)
{
    if (!handle || !handle->demo_mode) return;
    switch (msg.cmd) {
    case MUSIC_CMD_NEXT:
        populate_demo_track(handle, handle->demo_track_idx + 1);
        break;
    case MUSIC_CMD_PREVIOUS:
        populate_demo_track(handle, handle->demo_track_idx - 1);
        break;
    case MUSIC_CMD_QUEUE_PLAY:
        populate_demo_track(handle, (int)msg.value);
        break;
    case MUSIC_CMD_SET_VOLUME:
        handle->music.volume_percent = clamp_i32(msg.value, 0, 100);
        break;
    default:
        break;
    }
}

app_game_snapshot_t app_game_read(app_game_handle_t handle)
{
    app_game_snapshot_t snap;
    memset(&snap, 0, sizeof(snap));
    if (!handle) return snap;

    snap.tick = handle->tick;
    snap.pointer_x = handle->pointer_x;
    snap.pointer_y = handle->pointer_y;
    snap.pointer_down = handle->pointer_down;
    snap.paused = handle->paused;
    snap.target_page = handle->target_page;
    snap.cam_y = handle->cam_y;
    snap.cover_drag_x = handle->cover_drag_x;
    snap.vinyl_mode = handle->vinyl_mode;
    snap.vinyl_morph = handle->vinyl_morph;
    snap.vinyl_angle = handle->vinyl_angle;
    snap.tonearm_angle = handle->tonearm_angle;
    memcpy(snap.eq_bars, handle->eq_bars, sizeof(snap.eq_bars));
    snap.cover_locked = handle->cover_locked;
    snap.cover_hud_visible = handle->cover_hud_visible;
    snap.cover_hud_alpha = handle->cover_hud_alpha;
    snap.lock_hold_progress = handle->lock_hold_progress;
    snap.lock_hold_x = handle->down_x;
    snap.lock_hold_y = handle->down_y;
    snap.toast_kind = handle->toast_kind;
    snap.toast_alpha = handle->toast_alpha;
    snap.ripple_radius = handle->ripple_radius;
    snap.ripple_alpha = handle->ripple_alpha;
    snap.ripple_x = handle->ripple_x;
    snap.ripple_y = handle->ripple_y;
    snap.drawer_tab = handle->drawer_tab;
    snap.on_queue_tab = (handle->drawer_tab == APP_DRAWER_QUEUE);
    snap.drawer_hud_visible = handle->drawer_hud_visible;
    snap.drawer_hud_alpha = handle->drawer_hud_alpha;
    snap.lyrics_scroll_y = handle->lyrics_scroll_y;
    snap.queue_scroll_y = handle->queue_scroll_y;
    snap.vol_dragging = handle->vol_dragging;
    snap.vol_preview = handle->vol_preview;
    snap.quick_mod_held = handle->quick_mod_held;
    snap.quick_axis = handle->quick_axis;
    snap.quick_hud_alpha = handle->quick_hud_alpha;
    snap.brightness_percent = handle->brightness_percent;
    snap.connected = (handle->music.conn_state == MUSIC_CONN_CONNECTED);
    snap.playing = snap.connected && handle->music.has_track && handle->music.playing;
    snap.has_track = handle->music.has_track;
    snap.elapsed_ms = handle->demo_mode
                          ? handle->music.elapsed_ms
                          : music_snapshot_elapsed_ms(&handle->music, handle->last_now_ms);
    snap.duration_ms = handle->music.duration_ms;
    snap.volume_percent = handle->vol_dragging ? handle->vol_preview : handle->music.volume_percent;
    snap.auto_lock_seconds = handle->auto_lock_seconds;
    return snap;
}
