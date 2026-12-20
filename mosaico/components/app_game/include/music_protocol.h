// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "music_state.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Parse a JSON "state" message from Mac Core into a music_snapshot_t.
 * Preserves conn_state and status_text on @p out unless overwritten by caller.
 * Returns true if the message had "type": "state".
 */
bool music_protocol_parse_state(const char *json,
                                size_t len,
                                music_snapshot_t *out,
                                uint64_t now_ms);

/**
 * Serialize a control command into a JSON text frame payload for Mac Core WS /ws.
 * Returns the written length (excluding NUL), or 0 on error / unsupported command.
 */
size_t music_protocol_format_command(music_command_msg_t msg,
                                     char *out,
                                     size_t out_len);

#ifdef __cplusplus
}
#endif
