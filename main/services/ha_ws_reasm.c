#include "ha_ws_reasm.h"

#include <string.h>

void ws_reasm_init(ws_reasm_t *st, char *buf, size_t cap)
{
    if (st == NULL) {
        return;
    }
    st->buf = buf;
    st->cap = buf != NULL ? cap : 0;
    ws_reasm_reset(st);
}

void ws_reasm_reset(ws_reasm_t *st)
{
    if (st == NULL) {
        return;
    }
    st->len = 0;
    st->total = 0;
    st->active = false;
    st->overflow = false;
    if (st->buf != NULL) {
        st->buf[0] = '\0';
    }
}

static void start_message(ws_reasm_t *st)
{
    st->len = 0;
    st->total = 0;
    st->overflow = false;
    st->active = true;
}

ws_reasm_result_t ws_reasm_feed(ws_reasm_t *st, uint8_t op, bool fin,
                                int payload_len, int payload_offset,
                                const char *data, int len)
{
    if (st == NULL || st->buf == NULL) {
        return WS_REASM_PENDING;
    }
    if (len < 0 || payload_len < 0 || payload_offset < 0 ||
        (len > 0 && data == NULL)) {
        /* Malformed event: abandon whatever was being assembled. */
        ws_reasm_reset(st);
        return WS_REASM_PENDING;
    }

    /* payload_offset restarts at 0 for every frame, continuation frames
     * included; only a text frame at offset 0 starts a new message. */
    const bool frame_start = payload_offset == 0;
    if (op == WS_REASM_OP_TEXT) {
        if (frame_start) {
            start_message(st);
        } else if (!st->active) {
            return WS_REASM_PENDING; /* tail of a frame we never saw start */
        }
    } else if (op == WS_REASM_OP_CONTINUATION) {
        if (!st->active) {
            return WS_REASM_PENDING;
        }
    } else {
        if (op == WS_REASM_OP_BINARY && frame_start) {
            /* A binary message cannot interleave with a text one, so any
             * partial text message is gone; its continuation frames are
             * skipped because no text message is active. */
            ws_reasm_reset(st);
        }
        /* Control frames (ping/pong/close) may interleave with a fragmented
         * text message and must not disturb it. */
        return WS_REASM_PENDING;
    }

    if (frame_start && !st->overflow &&
        (size_t)payload_len > st->cap - st->len) {
        st->overflow = true; /* the frame alone cannot fit: skip it early */
    }

    st->total += (size_t)len;
    if (!st->overflow && len > 0) {
        if ((size_t)len > st->cap - st->len) {
            st->overflow = true;
        } else {
            memcpy(st->buf + st->len, data, (size_t)len);
            st->len += (size_t)len;
        }
    }

    const bool frame_done =
        (size_t)payload_offset + (size_t)len >= (size_t)payload_len;
    if (!fin || !frame_done) {
        return WS_REASM_PENDING;
    }

    st->active = false;
    if (st->overflow) {
        st->overflow = false;
        st->len = 0;
        st->buf[0] = '\0';
        return WS_REASM_DROPPED; /* st->total keeps the dropped size */
    }
    st->buf[st->len] = '\0';
    return WS_REASM_COMPLETE;
}
