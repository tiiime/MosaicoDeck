// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "music_state.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct music_net_t *music_net_handle_t;

typedef enum {
    MUSIC_ASSET_GLYPHS = 0,
    MUSIC_ASSET_COVER_PREVIEW,
    MUSIC_ASSET_COVER_HD,
} music_asset_kind_t;

enum {
    MUSIC_WALL_TILE_COUNT = 9,
    MUSIC_WALL_MANIFEST_MAX = 36,
};

/**
 * Callback invoked from the background asset task when a 160x160 wall cover tile
 * JPEG has been fetched for a 3x3 Cover Wall slot (0..8).
 */
typedef void (*music_net_wall_tile_cb_t)(uint8_t slot,
                                         int16_t queue_index,
                                         const char *hash,
                                         const void *jpeg_data,
                                         size_t jpeg_size,
                                         void *user_ctx);

/**
 * Callback invoked from the background asset task whenever a new glyph pack or
 * JPEG cover asset is fetched (or cleared when data == NULL, size == 0).
 */
typedef void (*music_net_asset_cb_t)(music_asset_kind_t kind,
                                     const void *data,
                                     size_t size,
                                     void *user_ctx);

/**
 * Lightweight notification invoked when connection state or track snapshot changes.
 */
typedef void (*music_net_state_cb_t)(void *user_ctx);

/**
 * Optional callback invoked right before remote board_power_off() cuts power
 * so the runtime can flush the latest UI snapshot to NVS.
 */
typedef void (*music_net_power_off_cb_t)(void *user_ctx);

typedef struct {
    const char *wifi_ssid;
    const char *wifi_password;
    const char *static_host;
    uint16_t port;
    bool enable_mdns;
    music_net_asset_cb_t asset_cb;
    void *asset_ctx;
    music_net_state_cb_t state_cb;
    void *state_ctx;
    music_net_power_off_cb_t power_off_cb;
    void *power_off_ctx;
    music_net_wall_tile_cb_t wall_tile_cb;
    void *wall_tile_ctx;
} music_net_config_t;

esp_err_t music_net_create(const music_net_config_t *config,
                           music_net_handle_t *ret_handle);

esp_err_t music_net_start(music_net_handle_t handle);

void music_net_stop(music_net_handle_t handle);

/** Suspend Wi-Fi/WebSocket while keeping the last snapshot for instant wake display. */
void music_net_suspend(music_net_handle_t handle);

/** Resume Wi-Fi/WebSocket after wake and request an immediate host state refresh. */
void music_net_resume(music_net_handle_t handle);

/** Restore a persisted snapshot before start (deep-sleep wake display). */
void music_net_restore_snapshot(music_net_handle_t handle, const music_snapshot_t *snap);

void music_net_delete(music_net_handle_t handle);

void music_net_get_snapshot(music_net_handle_t handle, music_snapshot_t *out);

esp_err_t music_net_send_command(music_net_handle_t handle, music_command_msg_t msg);

/** Enable or pause on-demand background fetching for the 3x3 Cover Wall tab. */
void music_net_set_wall_active(music_net_handle_t handle, bool active);

#ifdef __cplusplus
}
#endif
