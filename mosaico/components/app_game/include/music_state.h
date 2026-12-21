// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    MUSIC_STR_TITLE_MAX = 128,
    MUSIC_STR_ARTIST_MAX = 128,
    MUSIC_STR_SOURCE_MAX = 32,
    MUSIC_STR_STATUS_MAX = 48,
    MUSIC_STR_HASH_MAX = 24,
    MUSIC_STR_LYRIC_MAX = 192,
    MUSIC_STR_QUEUE_TITLE_MAX = 96,
    MUSIC_STR_QUEUE_ARTIST_MAX = 64,
    MUSIC_LYRICS_MAX_LINES = 9,
    MUSIC_QUEUE_PAGE_SIZE = 10,
    MUSIC_MAX_ASSET_BYTES = 256 * 1024,
};

typedef enum {
    MUSIC_CONN_DISCONNECTED = 0,
    MUSIC_CONN_WIFI_CONNECTING,
    MUSIC_CONN_DISCOVERING,
    MUSIC_CONN_CONNECTED,
} music_conn_state_t;

typedef enum {
    MUSIC_CMD_PLAY_PAUSE = 0,
    MUSIC_CMD_PREVIOUS,
    MUSIC_CMD_NEXT,
    MUSIC_CMD_VOLUME_UP,
    MUSIC_CMD_VOLUME_DOWN,
    MUSIC_CMD_SET_VOLUME,
    MUSIC_CMD_SWITCH_SOURCE,
    MUSIC_CMD_RECONNECT,
    MUSIC_CMD_QUEUE_PAGE_PREV,
    MUSIC_CMD_QUEUE_PAGE_NEXT,
    MUSIC_CMD_QUEUE_SYNC,
    MUSIC_CMD_QUEUE_PLAY,
    MUSIC_CMD_WALL_PLAY,
    MUSIC_CMD_REFRESH,
} music_command_t;

typedef struct {
    music_command_t cmd;
    int32_t value; /* Used by SET_VOLUME (0..100) and QUEUE_PLAY (absolute index) */
    char arg[MUSIC_STR_HASH_MAX]; /* Used by WALL_PLAY (12-char cover asset hash) */
} music_command_msg_t;

typedef struct {
    uint32_t time_ms;
    char text[MUSIC_STR_LYRIC_MAX];
} music_lyric_line_t;

typedef struct {
    uint16_t index;
    uint16_t duration_s;
    char title[MUSIC_STR_QUEUE_TITLE_MAX];
    char artist[MUSIC_STR_QUEUE_ARTIST_MAX];
} music_queue_item_t;

typedef struct {
    music_conn_state_t conn_state;
    uint32_t seq;
    bool playing;
    bool has_track;
    uint32_t elapsed_ms;
    uint32_t duration_ms;
    int32_t volume_percent; /* 0..100, or -1 if unknown */
    uint64_t snapshot_ms;   /* Monotonic timestamp (ms) when elapsed_ms was captured */
    uint64_t timestamp_ms;  /* Host wall-clock timestamp (ms) accompanying elapsed_ms */
    uint16_t queue_total;
    int16_t queue_index;
    uint16_t queue_offset;
    uint8_t queue_count;
    bool hide_queue; /* true when active source cannot jump directly in queue */
    uint8_t lyrics_count;
    int8_t lyrics_active;
    char source_name[MUSIC_STR_SOURCE_MAX];
    char source_label[MUSIC_STR_SOURCE_MAX];
    char source_mode[MUSIC_STR_SOURCE_MAX];
    char title[MUSIC_STR_TITLE_MAX];
    char artist[MUSIC_STR_ARTIST_MAX];
    char title_utf8[MUSIC_STR_TITLE_MAX];
    char artist_utf8[MUSIC_STR_ARTIST_MAX];
    char lyric_line[MUSIC_STR_LYRIC_MAX];
    char host_label[MUSIC_STR_SOURCE_MAX];
    char status_text[MUSIC_STR_STATUS_MAX];
    char artwork_low_hash[MUSIC_STR_HASH_MAX];
    char artwork_hash[MUSIC_STR_HASH_MAX];
    char wall_hash[MUSIC_STR_HASH_MAX];
    char glyph_hash[MUSIC_STR_HASH_MAX];
    music_lyric_line_t lyrics[MUSIC_LYRICS_MAX_LINES];
    music_queue_item_t queue[MUSIC_QUEUE_PAGE_SIZE];
} music_snapshot_t;

static inline uint32_t music_snapshot_elapsed_ms(const music_snapshot_t *snap,
                                                 uint64_t now_ms)
{
    if (!snap || !snap->has_track) {
        return 0;
    }
    uint64_t elapsed = snap->elapsed_ms;
    if (snap->conn_state == MUSIC_CONN_CONNECTED && snap->playing &&
        now_ms > snap->snapshot_ms) {
        elapsed += (now_ms - snap->snapshot_ms);
    }
    if (snap->duration_ms > 0 && elapsed > snap->duration_ms) {
        elapsed = snap->duration_ms;
    }
    return (uint32_t)elapsed;
}

#ifdef __cplusplus
}
#endif
