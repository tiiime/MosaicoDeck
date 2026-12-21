// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "music_state.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct app_game *app_game_handle_t;

typedef enum {
    APP_GAME_OK = 0,
    APP_GAME_INVALID_ARGUMENT,
    APP_GAME_NO_MEMORY,
} app_game_err_t;

typedef enum {
    APP_PAGE_SETTINGS = 0,
    APP_PAGE_COVER = 1,
    APP_PAGE_DRAWER = 2,
} app_page_t;

typedef enum {
    APP_TOP_WALL = 0,
    APP_TOP_SETTINGS = 1,
} app_top_tab_t;

typedef enum {
    APP_DRAWER_LYRICS = 0,
    APP_DRAWER_QUEUE = 1,
} app_drawer_tab_t;

typedef enum {
    APP_TOAST_NONE = 0,
    APP_TOAST_PLAY,
    APP_TOAST_PAUSE,
    APP_TOAST_NEXT,
    APP_TOAST_PREV,
    APP_TOAST_LOCK,
    APP_TOAST_UNLOCK,
} app_toast_kind_t;

typedef enum {
    APP_QUICK_NONE = 0,
    APP_QUICK_VOLUME = 1,
    APP_QUICK_BRIGHTNESS = 2,
} app_quick_axis_t;

enum {
    APP_EQ_BAR_COUNT = 20,
    APP_PENDING_CMD_CAP = 8,
};

typedef struct {
    uint16_t width;
    uint16_t height;
} app_game_config_t;

typedef struct {
    uint32_t tick;
    int32_t pointer_x;
    int32_t pointer_y;
    bool pointer_down;
    bool paused;

    /* Spatial camera & gesture state */
    app_page_t target_page;
    float cam_y;          /* 0.0 (Settings) .. 480.0 (Cover) .. 960.0 (Drawer) */
    float cover_drag_x;   /* Elastic horizontal swipe feedback on cover */
    bool vinyl_mode;      /* false = Full Cover, true = Spinning Vinyl Turntable */
    float vinyl_morph;    /* 0.0 .. 1.0 smooth transition */
    float vinyl_angle;    /* Degrees */
    float tonearm_angle;  /* Degrees (-20 parked .. +14 playing) */
    float eq_bars[APP_EQ_BAR_COUNT];

    /* Cover HUD auto-hide & long-press lock state */
    bool cover_locked;
    bool cover_hud_visible;
    float cover_hud_alpha;     /* 0.0 (pure artwork) .. 1.0 (HUD visible) */
    float lock_hold_progress;  /* 0.0 .. 1.0 while holding to lock/unlock */
    int32_t lock_hold_x;
    int32_t lock_hold_y;

    /* Toast & ripple feedback */
    app_toast_kind_t toast_kind;
    float toast_alpha;
    float ripple_radius;
    float ripple_alpha;
    int32_t ripple_x;
    int32_t ripple_y;

    /* Top row (Wall | Settings) & Drawer (Lyrics | Queue) state */
    app_top_tab_t top_tab;
    app_drawer_tab_t drawer_tab;
    bool on_queue_tab;
    bool drawer_hud_visible;
    float drawer_hud_alpha;
    float lyrics_scroll_y;
    float queue_scroll_y;

    /* Volume drag override */
    bool vol_dragging;
    int32_t vol_preview;

    /* Bottom-left physical modifier (GPIO61) quick adjust HUD */
    bool quick_mod_held;
    app_quick_axis_t quick_axis;
    float quick_hud_alpha;
    uint8_t brightness_percent; /* 5..100 */

    /* Playback state */
    bool connected;
    bool playing;
    bool has_track;
    uint32_t elapsed_ms;
    uint32_t duration_ms;
    int32_t volume_percent;
    uint16_t auto_lock_seconds; /* 0=off, 10, 30, 60 */
} app_game_snapshot_t;

app_game_err_t app_game_create(const app_game_config_t *config, app_game_handle_t *out_handle);
void app_game_destroy(app_game_handle_t *handle);
void app_game_reset(app_game_handle_t handle);
void app_game_set_paused(app_game_handle_t handle, bool paused);
void app_game_set_pointer(app_game_handle_t handle, int32_t x, int32_t y, bool pressed);
void app_game_update(app_game_handle_t handle);

/** Refresh device monotonic clock (ms since boot) used for elapsed/lyric timing. */
void app_game_set_now_ms(app_game_handle_t handle, uint64_t now_ms);

/** Configure auto-lock idle timeout (0=off, 10, 30, or 60 seconds). */
void app_game_set_auto_lock_seconds(app_game_handle_t handle, uint16_t seconds);
uint16_t app_game_get_auto_lock_seconds(const app_game_handle_t handle);

/** Update hardware bottom-left modifier button state (held = quick volume/brightness mode). */
void app_game_set_quick_modifier(app_game_handle_t handle, bool held);

/** Configure / query OLED brightness percentage (clamped to 5..100). */
void app_game_set_brightness_percent(app_game_handle_t handle, uint8_t percent);
uint8_t app_game_get_brightness_percent(const app_game_handle_t handle);

/** Push latest playback state snapshot from Mac Core (or demo mode). */
void app_game_set_music(app_game_handle_t handle,
                        const music_snapshot_t *snap,
                        uint64_t now_ms);

/** Read-only pointer to current music snapshot owned by app_game (valid on game thread). */
const music_snapshot_t *app_game_music(const app_game_handle_t handle);

/** Pop one UI-triggered command to send to Mac Core. Returns true if a command was popped. */
bool app_game_pop_command(app_game_handle_t handle, music_command_msg_t *out_msg);

/** Restore the last visible page/tabs after a deep-sleep or cold reboot. */
void app_game_restore_page(app_game_handle_t handle,
                           app_page_t page,
                           app_top_tab_t top_tab,
                           app_drawer_tab_t drawer_tab);

/** Bind a cover asset hash and playlist index to a 3x3 cover wall slot (0..8). */
void app_game_set_wall_slot(app_game_handle_t handle,
                            uint8_t slot,
                            const char *hash,
                            int16_t queue_index);

/** Pop a pending Cover Wall Hero-zoom trigger (returns true once with slot 0..8). */
bool app_game_pop_wall_hero(app_game_handle_t handle, uint8_t *out_slot);

/** Seamlessly snap to Cover page after a Cover Wall Hero-zoom finishes (fades HUD in). */
void app_game_enter_cover_from_hero(app_game_handle_t handle);

/** Populate a built-in deterministic demo state (used on Host simulator). */
void app_game_load_demo_state(app_game_handle_t handle);

/** Apply a local demo command on Host simulator when no Mac Core is attached. */
void app_game_apply_demo_command(app_game_handle_t handle, music_command_msg_t msg);

app_game_snapshot_t app_game_read(app_game_handle_t handle);

#ifdef __cplusplus
}
#endif
