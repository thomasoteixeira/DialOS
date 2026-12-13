/*
 * DialLink — framing and reliable messaging shared by every DialOS link.
 *
 * Transports that use it:
 *   - ESP32-S3 (DialOS)  <-> ESP32 classic (DialCore)   internal UART
 *   - ESP32-S3 (DialOS)  <-> ESP32-C6 (ZProbe Radio)    USB CDC
 *   - Cardputer          <-> ESP32-C6 (ZProbe Radio)    UART
 *   - Universal Dial clients (ESP-NOW / WebSocket)      datagram adapters
 *
 * Wire format of one frame (see docs/03-protocolo-dialink.md):
 *
 *   COBS( header[8] | payload[0..DL_MAX_PAYLOAD] | crc32_le[4] ) | 0x00
 *
 *   header[0]  version (high nibble) | priority (bits 3..2) | reserved
 *   header[1]  flags   (DL_F_*)
 *   header[2]  seq     u16 LE   sender sequence number
 *   header[4]  ref     u16 LE   seq being acknowledged / answered
 *   header[6]  type    u16 LE   message type; high byte = service id
 *
 * The library is portable C99: no heap, no OS calls, time is injected.
 * It is used unchanged on the ESP32-S3, the ESP32, the ESP32-C6 and on the
 * host (unit tests, bench tools).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DL_PROTO_VERSION 1u

#ifndef DL_MAX_PAYLOAD
#define DL_MAX_PAYLOAD 1024u
#endif

#define DL_HEADER_SIZE 8u
#define DL_CRC_SIZE 4u
#define DL_MAX_RAW (DL_HEADER_SIZE + DL_MAX_PAYLOAD + DL_CRC_SIZE)
/* COBS adds at most one byte per 254, plus one, plus the 0x00 delimiter. */
#define DL_MAX_ENCODED (DL_MAX_RAW + (DL_MAX_RAW / 254u) + 2u)

/* Header flags */
#define DL_F_ACK_REQ 0x01u  /* sender wants a link-level ACK for this frame   */
#define DL_F_ACK 0x02u      /* pure acknowledgement of frame `ref`            */
#define DL_F_NAK 0x04u      /* frame `ref` arrived but was refused            */
#define DL_F_RESPONSE 0x08u /* answer to request `ref`                        */
#define DL_F_ERROR 0x10u    /* response carries an error status               */
#define DL_F_MORE 0x20u     /* fragment: more frames of this message follow   */
#define DL_F_EVENT 0x40u    /* unsolicited event                              */

/* Priorities (header[0] bits 3..2). Used by schedulers, not by the codec. */
typedef enum {
    DL_PRIO_BULK = 0,
    DL_PRIO_NORMAL = 1,
    DL_PRIO_HIGH = 2,
    DL_PRIO_CONTROL = 3,
} dl_prio_t;

typedef struct {
    uint8_t version;
    dl_prio_t prio;
    uint8_t flags;
    uint16_t seq;
    uint16_t ref;
    uint16_t type;
} dl_header_t;

typedef struct {
    dl_header_t hdr;
    const uint8_t *payload; /* points into the decoder's buffer; valid until the next feed */
    size_t len;
} dl_frame_t;

/* ---------------------------------------------------------------- CRC / COBS */

uint32_t dl_crc32(uint32_t crc, const void *data, size_t len);

/* Returns encoded length (without delimiter) or 0 if `out_cap` is too small. */
size_t dl_cobs_encode(const uint8_t *in, size_t len, uint8_t *out, size_t out_cap);
/* Returns decoded length, or SIZE_MAX on malformed input. In-place safe (out == in). */
size_t dl_cobs_decode(const uint8_t *in, size_t len, uint8_t *out, size_t out_cap);

/* ---------------------------------------------------------------- encoder */

/*
 * Builds a complete wire frame (COBS + trailing 0x00) into `out`.
 * Returns the number of bytes to transmit, or 0 if the payload is too large
 * or `out_cap` < DL_MAX_ENCODED-equivalent for this payload.
 */
size_t dl_encode(const dl_header_t *hdr, const void *payload, size_t len, uint8_t *out,
                 size_t out_cap);

/* ---------------------------------------------------------------- decoder */

typedef struct {
    uint32_t frames_ok;
    uint32_t bytes_in;
    uint32_t err_crc;
    uint32_t err_cobs;
    uint32_t err_short;
    uint32_t err_overflow;
    uint32_t err_version;
} dl_rx_stats_t;

typedef struct {
    uint8_t buf[DL_MAX_ENCODED];
    size_t pos;
    bool overflow;
    dl_rx_stats_t stats;
} dl_decoder_t;

void dl_decoder_init(dl_decoder_t *d);

/*
 * Feeds bytes from the transport. Calls `on_frame` for every valid frame.
 * Corrupt frames are counted and dropped; the decoder resynchronises on the
 * next 0x00 delimiter, so line noise never wedges it.
 */
typedef void (*dl_frame_cb)(const dl_frame_t *frame, void *ctx);
void dl_decoder_feed(dl_decoder_t *d, const uint8_t *data, size_t len, dl_frame_cb on_frame,
                     void *ctx);

/* ---------------------------------------------------------------- link */

/*
 * dl_link_t adds sequence numbers, link-level ACKs, retransmission with
 * timeout, duplicate suppression and per-link statistics on top of the codec.
 * Frames sent without DL_F_ACK_REQ are fire-and-forget (telemetry, logs).
 */

#ifndef DL_TX_WINDOW
#define DL_TX_WINDOW 8u
#endif
#ifndef DL_RX_HISTORY
#define DL_RX_HISTORY 64u
#endif
/*
 * Duplicate suppression is exact as long as a retransmitted frame is still in
 * the receiver's history. The sender guarantees it: the span between the
 * oldest outstanding reliable frame and the newest one sent stays below
 * DL_RX_HISTORY/2. Frames older and newer than a retransmitted one can both
 * enter the history after it, hence the factor of two.
 */
#if DL_TX_WINDOW > DL_RX_HISTORY / 2
#error "DL_TX_WINDOW must be at most DL_RX_HISTORY/2"
#endif

typedef struct {
    /* Writes bytes to the transport. Returns false if it could not (link down). */
    bool (*write)(const uint8_t *data, size_t len, void *ctx);
    /* Delivers a frame to the application (duplicates already removed, ACKs consumed). */
    void (*deliver)(const dl_frame_t *frame, void *ctx);
    /* Called when a reliable frame exhausted its retries. Optional. */
    void (*on_give_up)(uint16_t seq, uint16_t type, void *ctx);
    void *ctx;
    uint32_t retry_timeout_ms; /* default 50 */
    uint8_t max_retries;       /* default 5 */
} dl_link_cfg_t;

typedef struct {
    uint32_t tx_frames;
    uint32_t tx_bytes;
    uint32_t tx_retransmits;
    uint32_t tx_give_ups;
    uint32_t tx_window_full;
    uint32_t tx_write_fail;
    uint32_t rx_frames;
    uint32_t rx_duplicates;
    uint32_t rx_acks;
    uint32_t rx_unknown_acks;
} dl_link_stats_t;

typedef struct {
    bool used;
    uint8_t retries;
    uint16_t seq;
    uint16_t type;
    uint32_t ordinal; /* count of reliable frames sent before this one */
    uint32_t sent_at_ms;
    size_t wire_len;
    uint8_t wire[DL_MAX_ENCODED];
} dl_tx_slot_t;

typedef struct {
    dl_link_cfg_t cfg;
    dl_decoder_t dec;
    uint16_t next_seq;
    uint32_t reliable_sent;
    uint32_t now_ms;
    dl_tx_slot_t slots[DL_TX_WINDOW];
    uint16_t rx_hist[DL_RX_HISTORY];
    uint8_t rx_hist_valid[DL_RX_HISTORY];
    size_t rx_hist_pos;
    uint8_t scratch[DL_MAX_ENCODED];
    dl_link_stats_t stats;
} dl_link_t;

typedef enum {
    DL_OK = 0,
    DL_ERR_TOO_LARGE = -1,
    DL_ERR_WINDOW_FULL = -2,
    DL_ERR_WRITE = -3,
} dl_err_t;

void dl_link_init(dl_link_t *l, const dl_link_cfg_t *cfg);

/*
 * Sends a message. If `reliable`, it is kept in the retransmit window until
 * ACKed. `out_seq` (optional) receives the sequence number used, so the caller
 * can match the response (`ref`) to its request.
 */
dl_err_t dl_link_send(dl_link_t *l, uint16_t type, uint8_t flags, dl_prio_t prio,
                      const void *payload, size_t len, bool reliable, uint16_t *out_seq);

/* Response helper: sets DL_F_RESPONSE and `ref` = request seq. Always reliable. */
dl_err_t dl_link_respond(dl_link_t *l, const dl_frame_t *request, uint16_t type, bool error,
                         const void *payload, size_t len);

/* Feeds received bytes. */
void dl_link_rx(dl_link_t *l, const uint8_t *data, size_t len);

/* Advances time; retransmits/gives up as needed. Call every few ms. */
void dl_link_tick(dl_link_t *l, uint32_t now_ms);

/* Drops all pending frames (peer rebooted, link reset). */
void dl_link_reset(dl_link_t *l);

size_t dl_link_pending(const dl_link_t *l);

#ifdef __cplusplus
}
#endif
