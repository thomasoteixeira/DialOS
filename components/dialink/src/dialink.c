/*
 * DialLink codec and link layer. Portable C99, no heap.
 */
#include "dialink.h"

#include <string.h>

/* ------------------------------------------------------------------ CRC-32 */
/* IEEE 802.3 (reflected, poly 0xEDB88320), init/xorout 0xFFFFFFFF.
 * dl_crc32(0, "123456789", 9) == 0xCBF43926. Chain calls by passing the
 * previous result. */

static uint32_t crc_table[256];
static bool crc_ready;

static void crc_init(void)
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) {
            c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
        crc_table[i] = c;
    }
    crc_ready = true;
}

uint32_t dl_crc32(uint32_t crc, const void *data, size_t len)
{
    if (!crc_ready) {
        crc_init();
    }
    const uint8_t *p = (const uint8_t *)data;
    crc = ~crc;
    while (len--) {
        crc = crc_table[(crc ^ *p++) & 0xFFu] ^ (crc >> 8);
    }
    return ~crc;
}

/* -------------------------------------------------------------------- COBS */

size_t dl_cobs_encode(const uint8_t *in, size_t len, uint8_t *out, size_t out_cap)
{
    if (out_cap < len + (len / 254u) + 1u) {
        return 0;
    }
    size_t code_pos = 0;
    size_t o = 1;
    uint8_t code = 1;
    for (size_t i = 0; i < len; i++) {
        if (in[i] == 0) {
            out[code_pos] = code;
            code_pos = o++;
            code = 1;
        } else {
            out[o++] = in[i];
            code++;
            if (code == 0xFF) {
                out[code_pos] = code;
                code_pos = o++;
                code = 1;
            }
        }
    }
    out[code_pos] = code;
    return o;
}

size_t dl_cobs_decode(const uint8_t *in, size_t len, uint8_t *out, size_t out_cap)
{
    size_t i = 0;
    size_t o = 0;
    while (i < len) {
        uint8_t code = in[i];
        if (code == 0) {
            return SIZE_MAX;
        }
        i++;
        for (uint8_t k = 1; k < code; k++) {
            if (i >= len || in[i] == 0 || o >= out_cap) {
                return SIZE_MAX;
            }
            out[o++] = in[i++];
        }
        if (code != 0xFF && i < len) {
            if (o >= out_cap) {
                return SIZE_MAX;
            }
            out[o++] = 0;
        }
    }
    return o;
}

/* ----------------------------------------------------------------- encoder */

static void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static uint16_t get_u16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

size_t dl_encode(const dl_header_t *hdr, const void *payload, size_t len, uint8_t *out,
                 size_t out_cap)
{
    if (len > DL_MAX_PAYLOAD) {
        return 0;
    }
    uint8_t raw[DL_MAX_RAW];
    raw[0] = (uint8_t)(((hdr->version ? hdr->version : DL_PROTO_VERSION) << 4) |
                       (((uint8_t)hdr->prio & 0x3u) << 2));
    raw[1] = hdr->flags;
    put_u16(&raw[2], hdr->seq);
    put_u16(&raw[4], hdr->ref);
    put_u16(&raw[6], hdr->type);
    if (len) {
        memcpy(&raw[DL_HEADER_SIZE], payload, len);
    }
    size_t body = DL_HEADER_SIZE + len;
    put_u32(&raw[body], dl_crc32(0, raw, body));
    body += DL_CRC_SIZE;

    if (out_cap < 1) {
        return 0;
    }
    size_t n = dl_cobs_encode(raw, body, out, out_cap - 1);
    if (n == 0) {
        return 0;
    }
    out[n++] = 0x00;
    return n;
}

/* ----------------------------------------------------------------- decoder */

void dl_decoder_init(dl_decoder_t *d)
{
    memset(d, 0, sizeof(*d));
}

static void decode_one(dl_decoder_t *d, dl_frame_cb on_frame, void *ctx)
{
    size_t n = dl_cobs_decode(d->buf, d->pos, d->buf, sizeof(d->buf));
    if (n == SIZE_MAX) {
        d->stats.err_cobs++;
        return;
    }
    if (n < DL_HEADER_SIZE + DL_CRC_SIZE) {
        d->stats.err_short++;
        return;
    }
    size_t body = n - DL_CRC_SIZE;
    if (dl_crc32(0, d->buf, body) != get_u32(&d->buf[body])) {
        d->stats.err_crc++;
        return;
    }
    uint8_t version = d->buf[0] >> 4;
    if (version != DL_PROTO_VERSION) {
        d->stats.err_version++;
        return;
    }
    dl_frame_t f;
    f.hdr.version = version;
    f.hdr.prio = (dl_prio_t)((d->buf[0] >> 2) & 0x3u);
    f.hdr.flags = d->buf[1];
    f.hdr.seq = get_u16(&d->buf[2]);
    f.hdr.ref = get_u16(&d->buf[4]);
    f.hdr.type = get_u16(&d->buf[6]);
    f.payload = &d->buf[DL_HEADER_SIZE];
    f.len = body - DL_HEADER_SIZE;
    d->stats.frames_ok++;
    if (on_frame) {
        on_frame(&f, ctx);
    }
}

void dl_decoder_feed(dl_decoder_t *d, const uint8_t *data, size_t len, dl_frame_cb on_frame,
                     void *ctx)
{
    d->stats.bytes_in += (uint32_t)len;
    for (size_t i = 0; i < len; i++) {
        uint8_t b = data[i];
        if (b == 0x00) {
            if (d->overflow) {
                d->stats.err_overflow++;
            } else if (d->pos > 0) {
                decode_one(d, on_frame, ctx);
            }
            d->pos = 0;
            d->overflow = false;
            continue;
        }
        if (d->overflow) {
            continue;
        }
        if (d->pos >= sizeof(d->buf)) {
            d->overflow = true;
            continue;
        }
        d->buf[d->pos++] = b;
    }
}

/* -------------------------------------------------------------------- link */

void dl_link_init(dl_link_t *l, const dl_link_cfg_t *cfg)
{
    memset(l, 0, sizeof(*l));
    l->cfg = *cfg;
    if (!l->cfg.retry_timeout_ms) {
        l->cfg.retry_timeout_ms = 50;
    }
    if (!l->cfg.max_retries) {
        l->cfg.max_retries = 5;
    }
    dl_decoder_init(&l->dec);
    l->next_seq = 1;
}

void dl_link_reset(dl_link_t *l)
{
    for (size_t i = 0; i < DL_TX_WINDOW; i++) {
        l->slots[i].used = false;
    }
    memset(l->rx_hist_valid, 0, sizeof(l->rx_hist_valid));
    l->rx_hist_pos = 0;
    dl_decoder_init(&l->dec);
}

size_t dl_link_pending(const dl_link_t *l)
{
    size_t n = 0;
    for (size_t i = 0; i < DL_TX_WINDOW; i++) {
        n += l->slots[i].used ? 1u : 0u;
    }
    return n;
}

static bool link_write(dl_link_t *l, const uint8_t *data, size_t len)
{
    if (!l->cfg.write(data, len, l->cfg.ctx)) {
        l->stats.tx_write_fail++;
        return false;
    }
    l->stats.tx_frames++;
    l->stats.tx_bytes += (uint32_t)len;
    return true;
}

static dl_err_t send_internal(dl_link_t *l, uint16_t type, uint8_t flags, dl_prio_t prio,
                              uint16_t ref, const void *payload, size_t len, bool reliable,
                              uint16_t *out_seq)
{
    if (len > DL_MAX_PAYLOAD) {
        return DL_ERR_TOO_LARGE;
    }
    dl_tx_slot_t *slot = NULL;
    if (reliable) {
        for (size_t i = 0; i < DL_TX_WINDOW; i++) {
            if (!l->slots[i].used) {
                slot = &l->slots[i];
                break;
            }
        }
        /* Keep every outstanding frame inside the receiver's duplicate history. */
        for (size_t i = 0; slot && i < DL_TX_WINDOW; i++) {
            if (l->slots[i].used &&
                (uint32_t)(l->reliable_sent - l->slots[i].ordinal) >= DL_RX_HISTORY / 2u) {
                slot = NULL;
            }
        }
        if (!slot) {
            l->stats.tx_window_full++;
            return DL_ERR_WINDOW_FULL;
        }
        flags |= DL_F_ACK_REQ;
    }
    uint16_t seq = l->next_seq++;
    if (l->next_seq == 0) {
        l->next_seq = 1; /* 0 is reserved for "no sequence" */
    }
    dl_header_t h = {
        .version = DL_PROTO_VERSION, .prio = prio, .flags = flags, .seq = seq, .ref = ref,
        .type = type};
    uint8_t *dst = slot ? slot->wire : l->scratch;
    size_t n = dl_encode(&h, payload, len, dst, DL_MAX_ENCODED);
    if (n == 0) {
        return DL_ERR_TOO_LARGE;
    }
    if (out_seq) {
        *out_seq = seq;
    }
    if (slot) {
        slot->used = true;
        slot->retries = 0;
        slot->seq = seq;
        slot->type = type;
        slot->ordinal = l->reliable_sent++;
        slot->sent_at_ms = l->now_ms;
        slot->wire_len = n;
    }
    if (!link_write(l, dst, n)) {
        /* A reliable frame stays queued and is retried on the next tick. */
        return slot ? DL_OK : DL_ERR_WRITE;
    }
    return DL_OK;
}

dl_err_t dl_link_send(dl_link_t *l, uint16_t type, uint8_t flags, dl_prio_t prio,
                      const void *payload, size_t len, bool reliable, uint16_t *out_seq)
{
    return send_internal(l, type, flags, prio, 0, payload, len, reliable, out_seq);
}

dl_err_t dl_link_respond(dl_link_t *l, const dl_frame_t *request, uint16_t type, bool error,
                         const void *payload, size_t len)
{
    uint8_t flags = DL_F_RESPONSE | (error ? DL_F_ERROR : 0);
    return send_internal(l, type, flags, DL_PRIO_HIGH, request->hdr.seq, payload, len, true,
                         NULL);
}

static void send_ack(dl_link_t *l, uint16_t seq)
{
    dl_header_t h = {.version = DL_PROTO_VERSION, .prio = DL_PRIO_CONTROL, .flags = DL_F_ACK,
                     .seq = 0, .ref = seq, .type = 0};
    size_t n = dl_encode(&h, NULL, 0, l->scratch, sizeof(l->scratch));
    if (n) {
        link_write(l, l->scratch, n);
    }
}

static bool seen_before(dl_link_t *l, uint16_t seq)
{
    for (size_t i = 0; i < DL_RX_HISTORY; i++) {
        if (l->rx_hist_valid[i] && l->rx_hist[i] == seq) {
            return true;
        }
    }
    l->rx_hist[l->rx_hist_pos] = seq;
    l->rx_hist_valid[l->rx_hist_pos] = 1;
    l->rx_hist_pos = (l->rx_hist_pos + 1) % DL_RX_HISTORY;
    return false;
}

static void on_rx_frame(const dl_frame_t *f, void *ctx)
{
    dl_link_t *l = (dl_link_t *)ctx;
    if (f->hdr.flags & (DL_F_ACK | DL_F_NAK)) {
        bool found = false;
        for (size_t i = 0; i < DL_TX_WINDOW; i++) {
            if (l->slots[i].used && l->slots[i].seq == f->hdr.ref) {
                l->slots[i].used = false;
                found = true;
                break;
            }
        }
        if (found) {
            l->stats.rx_acks++;
        } else {
            l->stats.rx_unknown_acks++;
        }
        return;
    }
    if (f->hdr.flags & DL_F_ACK_REQ) {
        /* ACK first, even for duplicates: the previous ACK may have been lost. */
        send_ack(l, f->hdr.seq);
        if (seen_before(l, f->hdr.seq)) {
            l->stats.rx_duplicates++;
            return;
        }
    }
    l->stats.rx_frames++;
    if (l->cfg.deliver) {
        l->cfg.deliver(f, l->cfg.ctx);
    }
}

void dl_link_rx(dl_link_t *l, const uint8_t *data, size_t len)
{
    dl_decoder_feed(&l->dec, data, len, on_rx_frame, l);
}

void dl_link_tick(dl_link_t *l, uint32_t now_ms)
{
    l->now_ms = now_ms;
    for (size_t i = 0; i < DL_TX_WINDOW; i++) {
        dl_tx_slot_t *s = &l->slots[i];
        if (!s->used || (uint32_t)(now_ms - s->sent_at_ms) < l->cfg.retry_timeout_ms) {
            continue;
        }
        if (s->retries >= l->cfg.max_retries) {
            s->used = false;
            l->stats.tx_give_ups++;
            if (l->cfg.on_give_up) {
                l->cfg.on_give_up(s->seq, s->type, l->cfg.ctx);
            }
            continue;
        }
        s->retries++;
        s->sent_at_ms = now_ms;
        l->stats.tx_retransmits++;
        link_write(l, s->wire, s->wire_len);
    }
}
