#include "ha_ws_reasm.h"

#include <stdio.h>
#include <string.h>

#include "test_support.h"

#define CAP 32

static char g_buf[CAP + 1];

static ws_reasm_t fresh(void)
{
    ws_reasm_t st;
    ws_reasm_init(&st, g_buf, CAP);
    return st;
}

/* Feed text[off .. off+len) as one chunk of a frame whose payload is plen. */
static ws_reasm_result_t feed(ws_reasm_t *st, uint8_t op, bool fin, int plen,
                              const char *frame, int off, int len)
{
    return ws_reasm_feed(st, op, fin, plen, off, frame + off, len);
}

static void test_single_chunk(void)
{
    ws_reasm_t st = fresh();
    const char *msg = "{\"type\":\"pong\"}";
    const int n = (int)strlen(msg);

    CHECK(feed(&st, WS_REASM_OP_TEXT, true, n, msg, 0, n) == WS_REASM_COMPLETE);
    CHECK(st.len == (size_t)n);
    CHECK(strcmp(st.buf, msg) == 0);
}

/* esp_websocket_client copies FIN onto every chunk of a frame. */
static void test_three_chunks_fin_on_all(void)
{
    ws_reasm_t st = fresh();
    const char *msg = "{\"a\":1,\"b\":22,\"c\":333}"; /* 23 bytes */
    const int n = (int)strlen(msg);

    CHECK(feed(&st, WS_REASM_OP_TEXT, true, n, msg, 0, 8) == WS_REASM_PENDING);
    CHECK(feed(&st, WS_REASM_OP_TEXT, true, n, msg, 8, 8) == WS_REASM_PENDING);
    CHECK(feed(&st, WS_REASM_OP_TEXT, true, n, msg, 16, n - 16) ==
          WS_REASM_COMPLETE);
    CHECK(st.len == (size_t)n);
    CHECK(strcmp(st.buf, msg) == 0);
}

/* Text frame without FIN, a ping in between, then a continuation frame. */
static void test_fragmented_message(void)
{
    ws_reasm_t st = fresh();
    const char *part1 = "{\"x\":";
    const char *part2 = "42}";

    CHECK(feed(&st, WS_REASM_OP_TEXT, false, 5, part1, 0, 5) ==
          WS_REASM_PENDING);
    CHECK(ws_reasm_feed(&st, 0x09, true, 0, 0, NULL, 0) == WS_REASM_PENDING);
    CHECK(feed(&st, WS_REASM_OP_CONTINUATION, true, 3, part2, 0, 3) ==
          WS_REASM_COMPLETE);
    CHECK(strcmp(st.buf, "{\"x\":42}") == 0);
}

static void test_oversize_then_new_frame(void)
{
    ws_reasm_t st = fresh();
    char big[CAP + 9];
    memset(big, 'z', sizeof(big));
    const int n = (int)sizeof(big); /* 41 bytes, cap is 32 */

    /* Oversize frame read in three chunks, FIN on all: dropped once. */
    CHECK(feed(&st, WS_REASM_OP_TEXT, true, n, big, 0, 16) == WS_REASM_PENDING);
    CHECK(feed(&st, WS_REASM_OP_TEXT, true, n, big, 16, 16) ==
          WS_REASM_PENDING);
    CHECK(feed(&st, WS_REASM_OP_TEXT, true, n, big, 32, n - 32) ==
          WS_REASM_DROPPED);
    CHECK(st.total == (size_t)n);

    /* A stray tail after the drop is ignored. */
    CHECK(feed(&st, WS_REASM_OP_TEXT, true, n, big, 40, 1) == WS_REASM_PENDING);

    /* The next frame is assembled normally. */
    const char *msg = "{\"ok\":true}";
    const int m = (int)strlen(msg);
    CHECK(feed(&st, WS_REASM_OP_TEXT, true, m, msg, 0, 4) == WS_REASM_PENDING);
    CHECK(feed(&st, WS_REASM_OP_TEXT, true, m, msg, 4, m - 4) ==
          WS_REASM_COMPLETE);
    CHECK(strcmp(st.buf, msg) == 0);
}

/* A fragmented message that grows past cap across frames is dropped too. */
static void test_oversize_across_frames(void)
{
    ws_reasm_t st = fresh();
    char part[20];
    memset(part, 'q', sizeof(part));

    CHECK(feed(&st, WS_REASM_OP_TEXT, false, 20, part, 0, 20) ==
          WS_REASM_PENDING);
    CHECK(feed(&st, WS_REASM_OP_CONTINUATION, false, 20, part, 0, 20) ==
          WS_REASM_PENDING);
    CHECK(feed(&st, WS_REASM_OP_CONTINUATION, true, 20, part, 0, 20) ==
          WS_REASM_DROPPED);
    CHECK(st.total == 60);

    /* Exactly cap bytes still fits. */
    char exact[CAP];
    memset(exact, 'e', sizeof(exact));
    CHECK(feed(&st, WS_REASM_OP_TEXT, true, CAP, exact, 0, CAP) ==
          WS_REASM_COMPLETE);
    CHECK(st.len == CAP);
    CHECK(st.buf[CAP] == '\0');
}

static void test_ignored_input(void)
{
    ws_reasm_t st = fresh();
    const char *msg = "{}";

    /* Continuation or mid-frame chunk with no message started. */
    CHECK(feed(&st, WS_REASM_OP_CONTINUATION, true, 2, msg, 0, 2) ==
          WS_REASM_PENDING);
    CHECK(feed(&st, WS_REASM_OP_TEXT, true, 4, "{}{}", 2, 2) ==
          WS_REASM_PENDING);

    /* A binary frame aborts a partial text message. */
    CHECK(feed(&st, WS_REASM_OP_TEXT, false, 2, msg, 0, 2) == WS_REASM_PENDING);
    CHECK(ws_reasm_feed(&st, WS_REASM_OP_BINARY, true, 1, 0, "b", 1) ==
          WS_REASM_PENDING);
    CHECK(feed(&st, WS_REASM_OP_CONTINUATION, true, 2, msg, 0, 2) ==
          WS_REASM_PENDING);

    /* Malformed lengths reset the state. */
    CHECK(feed(&st, WS_REASM_OP_TEXT, false, 2, msg, 0, 2) == WS_REASM_PENDING);
    CHECK(ws_reasm_feed(&st, WS_REASM_OP_CONTINUATION, true, -1, 0, msg, 2) ==
          WS_REASM_PENDING);
    CHECK(!st.active);

    /* Reset drops a partial message. */
    CHECK(feed(&st, WS_REASM_OP_TEXT, true, 4, "{}{}", 0, 2) ==
          WS_REASM_PENDING);
    ws_reasm_reset(&st);
    CHECK(feed(&st, WS_REASM_OP_TEXT, true, 4, "{}{}", 2, 2) ==
          WS_REASM_PENDING);
}

int main(void)
{
    test_single_chunk();
    test_three_chunks_fin_on_all();
    test_fragmented_message();
    test_oversize_then_new_frame();
    test_oversize_across_frames();
    test_ignored_input();
    return test_report("ws_reasm");
}
