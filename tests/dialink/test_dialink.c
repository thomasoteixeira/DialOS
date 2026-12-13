/* Host unit tests for DialLink. Run: cmake -S tests -B build/tests && cmake --build build/tests && ctest --test-dir build/tests */
#include "dialink.h"
#include "dialink_msgs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c)                                                                 \
    do {                                                                         \
        if (!(c)) {                                                              \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); \
            failures++;                                                          \
        }                                                                        \
    } while (0)

static uint32_t rng_state = 12345;
static uint32_t rnd(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

static void test_crc(void)
{
    CHECK(dl_crc32(0, "123456789", 9) == 0xCBF43926u);
    /* chaining equals one-shot */
    uint32_t c = dl_crc32(0, "1234", 4);
    c = dl_crc32(c, "56789", 5);
    CHECK(c == 0xCBF43926u);
}

static void test_cobs(void)
{
    static uint8_t in[2000], enc[2100], dec[2100];
    for (int iter = 0; iter < 2000; iter++) {
        size_t len = rnd() % 1100;
        int zero_bias = iter % 3;
        for (size_t i = 0; i < len; i++) {
            in[i] = (zero_bias == 0) ? (uint8_t)rnd() : (zero_bias == 1 ? 0 : (uint8_t)(1 + rnd() % 255));
        }
        size_t n = dl_cobs_encode(in, len, enc, sizeof(enc));
        CHECK(n > 0 || len == 0);
        for (size_t i = 0; i < n; i++) {
            CHECK(enc[i] != 0);
        }
        size_t m = dl_cobs_decode(enc, n, dec, sizeof(dec));
        CHECK(m == len);
        CHECK(memcmp(in, dec, len) == 0);
    }
    /* exact block boundaries */
    for (size_t len = 250; len < 520; len++) {
        memset(in, 0x55, len);
        size_t n = dl_cobs_encode(in, len, enc, sizeof(enc));
        size_t m = dl_cobs_decode(enc, n, dec, sizeof(dec));
        CHECK(m == len && memcmp(in, dec, len) == 0);
    }
    /* malformed input is rejected, not over-read */
    uint8_t bad[] = {0x05, 0x11, 0x22};
    CHECK(dl_cobs_decode(bad, sizeof(bad), dec, sizeof(dec)) == SIZE_MAX);
    /* too small output buffer */
    CHECK(dl_cobs_encode(in, 100, enc, 50) == 0);
}

typedef struct {
    int count;
    dl_frame_t last;
    uint8_t payload[DL_MAX_PAYLOAD];
} sink_t;

static void sink_cb(const dl_frame_t *f, void *ctx)
{
    sink_t *s = ctx;
    s->count++;
    s->last = *f;
    memcpy(s->payload, f->payload, f->len);
    s->last.payload = s->payload;
}

static void test_frame_roundtrip_and_noise(void)
{
    static uint8_t wire[DL_MAX_ENCODED * 4];
    static dl_decoder_t dec;
    dl_decoder_init(&dec);
    sink_t sink = {0};

    uint8_t payload[DL_MAX_PAYLOAD];
    for (size_t i = 0; i < sizeof(payload); i++) {
        payload[i] = (uint8_t)i;
    }
    dl_header_t h = {.prio = DL_PRIO_HIGH, .flags = DL_F_EVENT, .seq = 7, .ref = 3,
                     .type = DL_TEST_STREAM_DATA};
    size_t n = dl_encode(&h, payload, sizeof(payload), wire, sizeof(wire));
    CHECK(n > 0 && n <= DL_MAX_ENCODED);
    CHECK(wire[n - 1] == 0);

    /* garbage before, a frame split in odd chunks */
    uint8_t garbage[] = {0x13, 0x37, 0x00, 0xFF, 0xFF, 0x00};
    dl_decoder_feed(&dec, garbage, sizeof(garbage), sink_cb, &sink);
    for (size_t off = 0; off < n;) {
        size_t chunk = 1 + rnd() % 17;
        if (off + chunk > n) {
            chunk = n - off;
        }
        dl_decoder_feed(&dec, wire + off, chunk, sink_cb, &sink);
        off += chunk;
    }
    CHECK(sink.count == 1);
    CHECK(sink.last.hdr.seq == 7 && sink.last.hdr.ref == 3);
    CHECK(sink.last.hdr.type == DL_TEST_STREAM_DATA);
    CHECK(sink.last.hdr.prio == DL_PRIO_HIGH);
    CHECK(sink.last.hdr.flags == DL_F_EVENT);
    CHECK(sink.last.len == sizeof(payload));
    CHECK(memcmp(sink.payload, payload, sizeof(payload)) == 0);

    /* every single-bit flip anywhere in a small frame must be rejected */
    uint8_t small[] = {1, 2, 3, 0, 5};
    n = dl_encode(&h, small, sizeof(small), wire, sizeof(wire));
    int accepted = 0;
    for (size_t byte = 0; byte + 1 < n; byte++) {
        for (int bit = 0; bit < 8; bit++) {
            uint8_t copy[64];
            memcpy(copy, wire, n);
            copy[byte] ^= (uint8_t)(1u << bit);
            sink_t s2 = {0};
            dl_decoder_t d2;
            dl_decoder_init(&d2);
            uint8_t lead = 0;
            dl_decoder_feed(&d2, &lead, 1, sink_cb, &s2);
            dl_decoder_feed(&d2, copy, n, sink_cb, &s2);
            /* a flip that creates a 0x00 splits the frame: both halves must still fail */
            accepted += s2.count;
        }
    }
    CHECK(accepted == 0);

    /* oversized garbage run triggers overflow, then the decoder recovers */
    static uint8_t junk[DL_MAX_ENCODED + 100];
    memset(junk, 0x42, sizeof(junk));
    dl_decoder_feed(&dec, junk, sizeof(junk), sink_cb, &sink);
    uint8_t z = 0;
    dl_decoder_feed(&dec, &z, 1, sink_cb, &sink);
    CHECK(dec.stats.err_overflow == 1);
    n = dl_encode(&h, small, sizeof(small), wire, sizeof(wire));
    int before = sink.count;
    dl_decoder_feed(&dec, wire, n, sink_cb, &sink);
    CHECK(sink.count == before + 1);

    /* payload too large is refused by the encoder */
    static uint8_t big[DL_MAX_PAYLOAD + 1];
    CHECK(dl_encode(&h, big, sizeof(big), wire, sizeof(wire)) == 0);
}

/* ---------------------------------------------------------------- lossy link simulation */

#define PIPE_CAP (1u << 20)
typedef struct {
    uint8_t data[PIPE_CAP];
    size_t len;
    unsigned drop_pct;
    unsigned corrupt_pct;
} pipe_t;

typedef struct {
    dl_link_t link;
    pipe_t *out;
    int delivered[4096];
    int deliveries;
    int give_ups;
} node_t;

static bool pipe_write(const uint8_t *data, size_t len, void *ctx)
{
    node_t *n = ctx;
    pipe_t *p = n->out;
    if (rnd() % 100 < p->drop_pct) {
        return true; /* silently lost on the wire */
    }
    if (p->len + len > PIPE_CAP) {
        return false;
    }
    memcpy(p->data + p->len, data, len);
    if (rnd() % 100 < p->corrupt_pct && len > 2) {
        p->data[p->len + rnd() % (len - 1)] ^= 0x10;
    }
    p->len += len;
    return true;
}

static void node_deliver(const dl_frame_t *f, void *ctx)
{
    node_t *n = ctx;
    if (f->hdr.type == DL_TEST_ECHO && f->len == 4) {
        uint32_t id;
        memcpy(&id, f->payload, 4);
        if (id < 4096) {
            n->delivered[id]++;
        }
        n->deliveries++;
    }
}

static void node_give_up(uint16_t seq, uint16_t type, void *ctx)
{
    (void)seq;
    (void)type;
    ((node_t *)ctx)->give_ups++;
}

static void pump(node_t *dst, pipe_t *p)
{
    if (p->len) {
        static uint8_t tmp[PIPE_CAP];
        size_t n = p->len;
        memcpy(tmp, p->data, n);
        p->len = 0;
        dl_link_rx(&dst->link, tmp, n);
    }
}

static void test_link_reliability(unsigned drop, unsigned corrupt, int messages)
{
    static pipe_t ab, ba;
    static node_t a, b;
    memset(&ab, 0, sizeof(ab));
    memset(&ba, 0, sizeof(ba));
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    ab.drop_pct = ba.drop_pct = drop;
    ab.corrupt_pct = ba.corrupt_pct = corrupt;
    a.out = &ab;
    b.out = &ba;
    dl_link_cfg_t ca = {.write = pipe_write, .deliver = node_deliver, .on_give_up = node_give_up,
                        .ctx = &a, .retry_timeout_ms = 20, .max_retries = 30};
    dl_link_cfg_t cb = ca;
    cb.ctx = &b;
    dl_link_init(&a.link, &ca);
    dl_link_init(&b.link, &cb);

    uint32_t now = 0;
    int sent = 0;
    while (sent < messages || dl_link_pending(&a.link)) {
        if (sent < messages) {
            uint32_t id = (uint32_t)sent;
            if (dl_link_send(&a.link, DL_TEST_ECHO, 0, DL_PRIO_NORMAL, &id, 4, true, NULL) ==
                DL_OK) {
                sent++;
            }
        }
        pump(&b, &ab);
        pump(&a, &ba);
        now += 5;
        dl_link_tick(&a.link, now);
        dl_link_tick(&b.link, now);
        if (now > 10u * 60u * 1000u) {
            break;
        }
    }
    pump(&b, &ab);
    int exactly_once = 0;
    for (int i = 0; i < messages; i++) {
        exactly_once += (b.delivered[i] == 1);
        if (b.delivered[i] != 1) printf("    id %d delivered %d times\n", i, b.delivered[i]);
    }
    printf("  link drop=%u%% corrupt=%u%%: %d/%d delivered exactly once, retransmits=%u, "
           "dups=%u, give_ups=%d, crc_err=%u\n",
           drop, corrupt, exactly_once, messages, a.link.stats.tx_retransmits,
           b.link.stats.rx_duplicates, a.give_ups, b.link.dec.stats.err_crc);
    CHECK(a.give_ups == 0);
    CHECK(exactly_once == messages);
    CHECK(b.deliveries == messages);
}

static void test_respond_sets_ref(void)
{
    static pipe_t p;
    static node_t n;
    memset(&p, 0, sizeof(p));
    memset(&n, 0, sizeof(n));
    n.out = &p;
    dl_link_cfg_t c = {.write = pipe_write, .ctx = &n};
    dl_link_init(&n.link, &c);
    dl_frame_t req = {.hdr = {.seq = 0x1234, .type = DL_SYS_GET_INFO}};
    CHECK(dl_link_respond(&n.link, &req, DL_SYS_GET_INFO, false, "x", 1) == DL_OK);
    dl_decoder_t d;
    dl_decoder_init(&d);
    sink_t s = {0};
    dl_decoder_feed(&d, p.data, p.len, sink_cb, &s);
    CHECK(s.count == 1);
    CHECK(s.last.hdr.ref == 0x1234);
    CHECK(s.last.hdr.flags & DL_F_RESPONSE);
    CHECK(s.last.hdr.flags & DL_F_ACK_REQ);
}

static void test_window_full(void)
{
    static pipe_t p;
    static node_t n;
    memset(&p, 0, sizeof(p));
    memset(&n, 0, sizeof(n));
    n.out = &p;
    dl_link_cfg_t c = {.write = pipe_write, .ctx = &n};
    dl_link_init(&n.link, &c);
    for (unsigned i = 0; i < DL_TX_WINDOW; i++) {
        CHECK(dl_link_send(&n.link, DL_TEST_ECHO, 0, DL_PRIO_NORMAL, "a", 1, true, NULL) == DL_OK);
    }
    CHECK(dl_link_send(&n.link, DL_TEST_ECHO, 0, DL_PRIO_NORMAL, "a", 1, true, NULL) ==
          DL_ERR_WINDOW_FULL);
    /* unreliable frames are never blocked by the window */
    CHECK(dl_link_send(&n.link, DL_TEST_ECHO, 0, DL_PRIO_NORMAL, "a", 1, false, NULL) == DL_OK);
    dl_link_reset(&n.link);
    CHECK(dl_link_pending(&n.link) == 0);
}

static void test_struct_sizes(void)
{
    /* Wire structs are part of the protocol: their sizes must never change silently. */
    CHECK(sizeof(dl_hello_t) == 56);
    CHECK(sizeof(dl_cap_t) == 4);
    CHECK(sizeof(dl_status_t) == 16);
    CHECK(sizeof(dl_zb_frame_hdr_t) == 9);
    CHECK(sizeof(dl_zb_summary_t) == 15);
}

int main(void)
{
    test_crc();
    test_cobs();
    test_frame_roundtrip_and_noise();
    test_respond_sets_ref();
    test_window_full();
    test_struct_sizes();
    test_link_reliability(0, 0, 2000);
    test_link_reliability(10, 0, 2000);
    test_link_reliability(30, 5, 1000);
    test_link_reliability(40, 10, 1000);
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("dialink: all tests passed\n");
    return 0;
}
