#pragma once

/* WebSocket text-message reassembly for the HA client.
 *
 * esp_websocket_client delivers a frame in chunks of at most its buffer size
 * and copies the frame header's FIN flag onto every chunk, so FIN alone does
 * not mark the end of a message. A message is complete only when FIN is set
 * and the chunk reaches the end of the frame payload
 * (payload_offset + len >= payload_len). Messages split into several frames
 * (text frame + continuation frames) are joined as well.
 *
 * Pure C, no ESP-IDF dependencies, so it is covered by the host tests. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WS_REASM_OP_CONTINUATION 0x00
#define WS_REASM_OP_TEXT 0x01
#define WS_REASM_OP_BINARY 0x02

typedef enum {
    WS_REASM_PENDING = 0, /* nothing to deliver for this chunk */
    WS_REASM_COMPLETE,    /* buf holds one NUL-terminated message of len bytes */
    WS_REASM_DROPPED,     /* a message larger than cap ended; it was discarded */
} ws_reasm_result_t;

typedef struct {
    char *buf;     /* cap + 1 bytes, owned by the caller */
    size_t cap;    /* largest message kept, in bytes */
    size_t len;    /* bytes stored for the current message */
    size_t total;  /* bytes seen for the current message, kept or not */
    bool active;   /* a text message is being assembled */
    bool overflow; /* the current message exceeded cap */
} ws_reasm_t;

/* buf must hold cap + 1 bytes. */
void ws_reasm_init(ws_reasm_t *st, char *buf, size_t cap);

/* Forget any partial message (on connect/disconnect). */
void ws_reasm_reset(ws_reasm_t *st);

/* Feed one WEBSOCKET_EVENT_DATA chunk. Control frames (ping/pong/close) are
 * ignored and do not disturb a message in progress. On WS_REASM_COMPLETE the
 * message is st->buf[0..st->len) and stays valid until the next feed. On
 * WS_REASM_DROPPED st->total is the size of the discarded message. */
ws_reasm_result_t ws_reasm_feed(ws_reasm_t *st, uint8_t op, bool fin,
                                int payload_len, int payload_offset,
                                const char *data, int len);
