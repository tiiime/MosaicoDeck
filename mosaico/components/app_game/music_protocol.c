// SPDX-License-Identifier: Apache-2.0

#include "include/music_protocol.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void skip_ws(const char *s, size_t len, size_t *pos)
{
    while (*pos < len &&
           (s[*pos] == ' ' || s[*pos] == '\t' || s[*pos] == '\r' || s[*pos] == '\n')) {
        (*pos)++;
    }
}

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + (c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + (c - 'A');
    }
    return -1;
}

static void append_utf8(char *dst, size_t dst_cap, size_t *out_i, uint32_t cp)
{
    if (!dst || dst_cap == 0) {
        return;
    }
    if (cp <= 0x7Fu) {
        if (*out_i + 1 < dst_cap) {
            dst[(*out_i)++] = (char)cp;
        }
    } else if (cp <= 0x7FFu) {
        if (*out_i + 2 < dst_cap) {
            dst[(*out_i)++] = (char)(0xC0u | (cp >> 6));
            dst[(*out_i)++] = (char)(0x80u | (cp & 0x3Fu));
        }
    } else if (cp <= 0xFFFFu) {
        if (*out_i + 3 < dst_cap) {
            dst[(*out_i)++] = (char)(0xE0u | (cp >> 12));
            dst[(*out_i)++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            dst[(*out_i)++] = (char)(0x80u | (cp & 0x3Fu));
        }
    } else if (cp <= 0x10FFFFu) {
        if (*out_i + 4 < dst_cap) {
            dst[(*out_i)++] = (char)(0xF0u | (cp >> 18));
            dst[(*out_i)++] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
            dst[(*out_i)++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            dst[(*out_i)++] = (char)(0x80u | (cp & 0x3Fu));
        }
    }
}

static bool parse_json_string(const char *s, size_t len, size_t *pos,
                              char *dst, size_t dst_cap)
{
    skip_ws(s, len, pos);
    if (*pos >= len || s[*pos] != '"') {
        return false;
    }
    (*pos)++; /* opening quote */
    size_t out_i = 0;

    while (*pos < len) {
        char c = s[(*pos)++];
        if (c == '"') {
            if (dst && dst_cap > 0) {
                dst[out_i] = '\0';
            }
            return true;
        }
        if (c == '\\') {
            if (*pos >= len) {
                return false;
            }
            char esc = s[(*pos)++];
            switch (esc) {
            case '"':
            case '\\':
            case '/':
                c = esc;
                break;
            case 'b':
                c = '\b';
                break;
            case 'f':
                c = '\f';
                break;
            case 'n':
                c = '\n';
                break;
            case 'r':
                c = '\r';
                break;
            case 't':
                c = '\t';
                break;
            case 'u': {
                if (*pos + 4 > len) {
                    return false;
                }
                int h0 = hex_val(s[*pos]);
                int h1 = hex_val(s[*pos + 1]);
                int h2 = hex_val(s[*pos + 2]);
                int h3 = hex_val(s[*pos + 3]);
                if (h0 < 0 || h1 < 0 || h2 < 0 || h3 < 0) {
                    return false;
                }
                *pos += 4;
                uint32_t cp = (uint32_t)((h0 << 12) | (h1 << 8) | (h2 << 4) | h3);
                /* Decode UTF-16 surrogate pair if present */
                if (cp >= 0xD800u && cp <= 0xDBFFu && *pos + 6 <= len &&
                    s[*pos] == '\\' && s[*pos + 1] == 'u') {
                    int l0 = hex_val(s[*pos + 2]);
                    int l1 = hex_val(s[*pos + 3]);
                    int l2 = hex_val(s[*pos + 4]);
                    int l3 = hex_val(s[*pos + 5]);
                    if (l0 >= 0 && l1 >= 0 && l2 >= 0 && l3 >= 0) {
                        uint32_t low = (uint32_t)((l0 << 12) | (l1 << 8) | (l2 << 4) | l3);
                        if (low >= 0xDC00u && low <= 0xDFFFu) {
                            *pos += 6;
                            cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                        }
                    }
                }
                append_utf8(dst, dst_cap, &out_i, cp);
                continue;
            }
            default:
                c = esc;
                break;
            }
        }
        if (dst && dst_cap > 0 && out_i + 1 < dst_cap) {
            dst[out_i++] = c;
        }
    }
    return false;
}

static bool skip_json_value(const char *s, size_t len, size_t *pos);

static bool skip_json_container(const char *s, size_t len, size_t *pos,
                                char open_ch, char close_ch)
{
    if (*pos >= len || s[*pos] != open_ch) {
        return false;
    }
    int depth = 0;
    while (*pos < len) {
        char c = s[*pos];
        if (c == '"') {
            if (!parse_json_string(s, len, pos, NULL, 0)) {
                return false;
            }
            continue;
        }
        (*pos)++;
        if (c == open_ch) {
            depth++;
        } else if (c == close_ch) {
            depth--;
            if (depth == 0) {
                return true;
            }
        }
    }
    return false;
}

static bool skip_json_value(const char *s, size_t len, size_t *pos)
{
    skip_ws(s, len, pos);
    if (*pos >= len) {
        return false;
    }
    char c = s[*pos];
    if (c == '"') {
        return parse_json_string(s, len, pos, NULL, 0);
    }
    if (c == '[') {
        return skip_json_container(s, len, pos, '[', ']');
    }
    if (c == '{') {
        return skip_json_container(s, len, pos, '{', '}');
    }
    while (*pos < len && s[*pos] != ',' && s[*pos] != '}' && s[*pos] != ']' &&
           !isspace((unsigned char)s[*pos])) {
        (*pos)++;
    }
    return true;
}

static bool parse_json_bool(const char *s, size_t len, size_t *pos, bool *val)
{
    skip_ws(s, len, pos);
    if (*pos + 4 <= len && memcmp(s + *pos, "true", 4) == 0) {
        *pos += 4;
        *val = true;
        return true;
    }
    if (*pos + 5 <= len && memcmp(s + *pos, "false", 5) == 0) {
        *pos += 5;
        *val = false;
        return true;
    }
    return skip_json_value(s, len, pos);
}

static bool parse_json_int64(const char *s, size_t len, size_t *pos, int64_t *val)
{
    skip_ws(s, len, pos);
    if (*pos >= len) {
        return false;
    }
    size_t start = *pos;
    if (s[*pos] == '-') {
        (*pos)++;
    }
    bool saw_digit = false;
    while (*pos < len && isdigit((unsigned char)s[*pos])) {
        saw_digit = true;
        (*pos)++;
    }
    if (!saw_digit) {
        *pos = start;
        return skip_json_value(s, len, pos);
    }
    if (*pos < len && s[*pos] == '.') {
        (*pos)++;
        while (*pos < len && isdigit((unsigned char)s[*pos])) {
            (*pos)++;
        }
    }
    char num_buf[32];
    size_t n = *pos - start;
    if (n >= sizeof(num_buf)) {
        n = sizeof(num_buf) - 1;
    }
    memcpy(num_buf, s + start, n);
    num_buf[n] = '\0';
    *val = strtoll(num_buf, NULL, 10);
    return true;
}

static bool parse_lyrics_array(const char *s, size_t len, size_t *pos, music_snapshot_t *out)
{
    skip_ws(s, len, pos);
    if (*pos >= len || s[*pos] != '[') {
        return skip_json_value(s, len, pos);
    }
    (*pos)++;
    out->lyrics_count = 0;

    while (*pos < len) {
        skip_ws(s, len, pos);
        if (*pos < len && s[*pos] == ']') {
            (*pos)++;
            return true;
        }
        if (*pos >= len || s[*pos] != '{') {
            return false;
        }
        (*pos)++;
        music_lyric_line_t line;
        memset(&line, 0, sizeof(line));
        char k[16];
        while (*pos < len) {
            skip_ws(s, len, pos);
            if (*pos < len && s[*pos] == '}') {
                (*pos)++;
                break;
            }
            if (!parse_json_string(s, len, pos, k, sizeof(k))) {
                return false;
            }
            skip_ws(s, len, pos);
            if (*pos >= len || s[*pos] != ':') {
                return false;
            }
            (*pos)++;
            if (strcmp(k, "t") == 0) {
                int64_t v = 0;
                if (!parse_json_int64(s, len, pos, &v)) {
                    return false;
                }
                line.time_ms = (v > 0) ? (uint32_t)v : 0u;
            } else if (strcmp(k, "s") == 0) {
                if (!parse_json_string(s, len, pos, line.text, sizeof(line.text))) {
                    return false;
                }
            } else if (!skip_json_value(s, len, pos)) {
                return false;
            }
            skip_ws(s, len, pos);
            if (*pos < len && s[*pos] == ',') {
                (*pos)++;
            }
        }
        if (out->lyrics_count < MUSIC_LYRICS_MAX_LINES) {
            out->lyrics[out->lyrics_count++] = line;
        }
        skip_ws(s, len, pos);
        if (*pos < len && s[*pos] == ',') {
            (*pos)++;
        }
    }
    return false;
}

static bool parse_queue_array(const char *s, size_t len, size_t *pos, music_snapshot_t *out)
{
    skip_ws(s, len, pos);
    if (*pos >= len || s[*pos] != '[') {
        return skip_json_value(s, len, pos);
    }
    (*pos)++;
    uint8_t count = 0;

    while (*pos < len) {
        skip_ws(s, len, pos);
        if (*pos < len && s[*pos] == ']') {
            (*pos)++;
            out->queue_count = count;
            return true;
        }
        if (*pos >= len || s[*pos] != '{') {
            return false;
        }
        (*pos)++;
        music_queue_item_t item;
        memset(&item, 0, sizeof(item));
        char k[16];
        while (*pos < len) {
            skip_ws(s, len, pos);
            if (*pos < len && s[*pos] == '}') {
                (*pos)++;
                break;
            }
            if (!parse_json_string(s, len, pos, k, sizeof(k))) {
                return false;
            }
            skip_ws(s, len, pos);
            if (*pos >= len || s[*pos] != ':') {
                return false;
            }
            (*pos)++;
            if (strcmp(k, "i") == 0) {
                int64_t v = 0;
                if (!parse_json_int64(s, len, pos, &v)) {
                    return false;
                }
                item.index = (v >= 0 && v <= 65535) ? (uint16_t)v : 0u;
            } else if (strcmp(k, "d") == 0) {
                int64_t v = 0;
                if (!parse_json_int64(s, len, pos, &v)) {
                    return false;
                }
                item.duration_s = (v >= 0 && v <= 65535) ? (uint16_t)v : 0u;
            } else if (strcmp(k, "t") == 0) {
                if (!parse_json_string(s, len, pos, item.title, sizeof(item.title))) {
                    return false;
                }
            } else if (strcmp(k, "a") == 0) {
                if (!parse_json_string(s, len, pos, item.artist, sizeof(item.artist))) {
                    return false;
                }
            } else if (!skip_json_value(s, len, pos)) {
                return false;
            }
            skip_ws(s, len, pos);
            if (*pos < len && s[*pos] == ',') {
                (*pos)++;
            }
        }
        if (count < MUSIC_QUEUE_PAGE_SIZE) {
            out->queue[count++] = item;
        }
        skip_ws(s, len, pos);
        if (*pos < len && s[*pos] == ',') {
            (*pos)++;
        }
    }
    return false;
}

bool music_protocol_parse_state(const char *json,
                                size_t len,
                                music_snapshot_t *out,
                                uint64_t now_ms)
{
    if (!json || len == 0 || !out) {
        return false;
    }
    size_t pos = 0;
    skip_ws(json, len, &pos);
    if (pos >= len || json[pos] != '{') {
        return false;
    }
    pos++;

    bool is_state = false;
    char key[32];
    char type_buf[24] = {0};

    while (pos < len) {
        skip_ws(json, len, &pos);
        if (pos < len && json[pos] == '}') {
            break;
        }
        if (!parse_json_string(json, len, &pos, key, sizeof(key))) {
            return false;
        }
        skip_ws(json, len, &pos);
        if (pos >= len || json[pos] != ':') {
            return false;
        }
        pos++;
        skip_ws(json, len, &pos);

        if (strcmp(key, "type") == 0) {
            if (!parse_json_string(json, len, &pos, type_buf, sizeof(type_buf))) {
                return false;
            }
            is_state = (strcmp(type_buf, "state") == 0);
        } else if (strcmp(key, "seq") == 0) {
            int64_t v = 0;
            if (!parse_json_int64(json, len, &pos, &v)) {
                return false;
            }
            out->seq = (v > 0) ? (uint32_t)v : 0u;
        } else if (strcmp(key, "playing") == 0) {
            if (!parse_json_bool(json, len, &pos, &out->playing)) {
                return false;
            }
        } else if (strcmp(key, "has_track") == 0) {
            if (!parse_json_bool(json, len, &pos, &out->has_track)) {
                return false;
            }
        } else if (strcmp(key, "elapsed_ms") == 0) {
            int64_t v = 0;
            if (!parse_json_int64(json, len, &pos, &v)) {
                return false;
            }
            out->elapsed_ms = (v > 0) ? (uint32_t)v : 0u;
        } else if (strcmp(key, "timestamp_ms") == 0) {
            int64_t v = 0;
            if (!parse_json_int64(json, len, &pos, &v)) {
                return false;
            }
            out->timestamp_ms = (v > 0) ? (uint64_t)v : 0u;
        } else if (strcmp(key, "duration_ms") == 0) {
            int64_t v = 0;
            if (!parse_json_int64(json, len, &pos, &v)) {
                return false;
            }
            out->duration_ms = (v > 0) ? (uint32_t)v : 0u;
        } else if (strcmp(key, "volume") == 0) {
            int64_t v = -1;
            if (!parse_json_int64(json, len, &pos, &v)) {
                return false;
            }
            out->volume_percent = (v >= 0 && v <= 100) ? (int32_t)v : -1;
        } else if (strcmp(key, "source_name") == 0) {
            if (!parse_json_string(json, len, &pos, out->source_name, sizeof(out->source_name))) {
                return false;
            }
        } else if (strcmp(key, "source_label") == 0) {
            if (!parse_json_string(json, len, &pos, out->source_label, sizeof(out->source_label))) {
                return false;
            }
        } else if (strcmp(key, "source_mode") == 0) {
            if (!parse_json_string(json, len, &pos, out->source_mode, sizeof(out->source_mode))) {
                return false;
            }
        } else if (strcmp(key, "title") == 0) {
            if (!parse_json_string(json, len, &pos, out->title, sizeof(out->title))) {
                return false;
            }
        } else if (strcmp(key, "artist") == 0) {
            if (!parse_json_string(json, len, &pos, out->artist, sizeof(out->artist))) {
                return false;
            }
        } else if (strcmp(key, "title_utf8") == 0) {
            if (!parse_json_string(json, len, &pos, out->title_utf8, sizeof(out->title_utf8))) {
                return false;
            }
        } else if (strcmp(key, "artist_utf8") == 0) {
            if (!parse_json_string(json, len, &pos, out->artist_utf8, sizeof(out->artist_utf8))) {
                return false;
            }
        } else if (strcmp(key, "lyric_line") == 0) {
            if (!parse_json_string(json, len, &pos, out->lyric_line, sizeof(out->lyric_line))) {
                return false;
            }
        } else if (strcmp(key, "host_label") == 0) {
            if (!parse_json_string(json, len, &pos, out->host_label, sizeof(out->host_label))) {
                return false;
            }
        } else if (strcmp(key, "artwork_low_hash") == 0) {
            if (!parse_json_string(json, len, &pos, out->artwork_low_hash,
                                   sizeof(out->artwork_low_hash))) {
                return false;
            }
        } else if (strcmp(key, "artwork_hash") == 0) {
            if (!parse_json_string(json, len, &pos, out->artwork_hash, sizeof(out->artwork_hash))) {
                return false;
            }
        } else if (strcmp(key, "wall_hash") == 0) {
            if (!parse_json_string(json, len, &pos, out->wall_hash, sizeof(out->wall_hash))) {
                return false;
            }
        } else if (strcmp(key, "glyph_hash") == 0) {
            if (!parse_json_string(json, len, &pos, out->glyph_hash, sizeof(out->glyph_hash))) {
                return false;
            }
        } else if (strcmp(key, "lyrics_lines") == 0) {
            if (!parse_lyrics_array(json, len, &pos, out)) {
                return false;
            }
        } else if (strcmp(key, "lyrics_active") == 0) {
            int64_t v = -1;
            if (!parse_json_int64(json, len, &pos, &v)) {
                return false;
            }
            out->lyrics_active = (v >= -1 && v < MUSIC_LYRICS_MAX_LINES) ? (int8_t)v : -1;
        } else if (strcmp(key, "queue_items") == 0) {
            if (!parse_queue_array(json, len, &pos, out)) {
                return false;
            }
        } else if (strcmp(key, "queue_total") == 0) {
            int64_t v = 0;
            if (!parse_json_int64(json, len, &pos, &v)) {
                return false;
            }
            out->queue_total = (v > 0 && v <= 65535) ? (uint16_t)v : 0u;
        } else if (strcmp(key, "queue_index") == 0) {
            int64_t v = -1;
            if (!parse_json_int64(json, len, &pos, &v)) {
                return false;
            }
            out->queue_index = (v >= -1 && v <= 32767) ? (int16_t)v : -1;
        } else if (strcmp(key, "queue_offset") == 0) {
            int64_t v = 0;
            if (!parse_json_int64(json, len, &pos, &v)) {
                return false;
            }
            out->queue_offset = (v > 0 && v <= 65535) ? (uint16_t)v : 0u;
        } else if (strcmp(key, "queue_count") == 0) {
            int64_t v = 0;
            if (!parse_json_int64(json, len, &pos, &v)) {
                return false;
            }
            if (out->queue_count == 0) {
                out->queue_count = (v > 0 && v <= MUSIC_QUEUE_PAGE_SIZE) ? (uint8_t)v : 0u;
            }
        } else if (strcmp(key, "hide_queue") == 0) {
            if (!parse_json_bool(json, len, &pos, &out->hide_queue)) {
                return false;
            }
        } else {
            if (!skip_json_value(json, len, &pos)) {
                return false;
            }
        }

        skip_ws(json, len, &pos);
        if (pos < len && json[pos] == ',') {
            pos++;
        } else if (pos < len && json[pos] == '}') {
            break;
        }
    }

    if (is_state) {
        out->snapshot_ms = now_ms;
    }
    return is_state;
}

size_t music_protocol_format_command(music_command_msg_t msg,
                                     char *out,
                                     size_t out_len)
{
    if (!out || out_len < 32) {
        return 0;
    }
    int written = 0;
    switch (msg.cmd) {
    case MUSIC_CMD_PLAY_PAUSE:
        written = snprintf(out, out_len, "{\"type\":\"cmd\",\"cmd\":\"play_pause\"}");
        break;
    case MUSIC_CMD_PREVIOUS:
        written = snprintf(out, out_len, "{\"type\":\"cmd\",\"cmd\":\"previous\"}");
        break;
    case MUSIC_CMD_NEXT:
        written = snprintf(out, out_len, "{\"type\":\"cmd\",\"cmd\":\"next\"}");
        break;
    case MUSIC_CMD_VOLUME_UP:
        written = snprintf(out, out_len, "{\"type\":\"cmd\",\"cmd\":\"volume_up\"}");
        break;
    case MUSIC_CMD_VOLUME_DOWN:
        written = snprintf(out, out_len, "{\"type\":\"cmd\",\"cmd\":\"volume_down\"}");
        break;
    case MUSIC_CMD_SET_VOLUME: {
        int32_t v = msg.value < 0 ? 0 : (msg.value > 100 ? 100 : msg.value);
        written = snprintf(out, out_len,
                           "{\"type\":\"cmd\",\"cmd\":\"set_volume\",\"value\":%ld}",
                           (long)v);
        break;
    }
    case MUSIC_CMD_SWITCH_SOURCE: {
        const char *src = msg.value == 1 ? "netease" : (msg.value == 2 ? "bodian" : "auto");
        written = snprintf(out, out_len,
                           "{\"type\":\"cmd\",\"cmd\":\"set_source\",\"source\":\"%s\"}",
                           src);
        break;
    }
    case MUSIC_CMD_QUEUE_PAGE_PREV:
        written = snprintf(out, out_len, "{\"type\":\"cmd\",\"cmd\":\"queue_page_prev\"}");
        break;
    case MUSIC_CMD_QUEUE_PAGE_NEXT:
        written = snprintf(out, out_len, "{\"type\":\"cmd\",\"cmd\":\"queue_page_next\"}");
        break;
    case MUSIC_CMD_QUEUE_SYNC:
        written = snprintf(out, out_len, "{\"type\":\"cmd\",\"cmd\":\"queue_sync\"}");
        break;
    case MUSIC_CMD_QUEUE_PLAY:
        if (msg.value < 0) {
            return 0;
        }
        written = snprintf(out, out_len,
                           "{\"type\":\"cmd\",\"cmd\":\"queue_play\",\"index\":%ld}",
                           (long)msg.value);
        break;
    case MUSIC_CMD_WALL_PLAY:
        if (!msg.arg[0]) {
            return 0;
        }
        written = snprintf(out, out_len,
                           "{\"type\":\"cmd\",\"cmd\":\"wall_play\",\"hash\":\"%.23s\"}",
                           msg.arg);
        break;
    case MUSIC_CMD_REFRESH:
        written = snprintf(out, out_len, "{\"type\":\"cmd\",\"cmd\":\"refresh\"}");
        break;
    case MUSIC_CMD_RECONNECT:
        return 0;
    }
    if (written <= 0 || (size_t)written >= out_len) {
        return 0;
    }
    return (size_t)written;
}
