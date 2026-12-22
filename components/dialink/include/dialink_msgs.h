/*
 * DialLink message catalogue (protocol version 1).
 *
 * type = (service << 8) | message. Payloads are packed little-endian structs;
 * every struct starts small and only grows at the end, so an older peer can
 * read the prefix it knows (forward compatibility). Never reorder fields.
 *
 * Full specification: docs/03-protocolo-dialink.md
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DL_TYPE(svc, msg) ((uint16_t)(((svc) << 8) | (msg)))
#define DL_SVC(type) ((uint8_t)((type) >> 8))

/* ------------------------------------------------------------- services */
enum {
    DL_SVC_SYS = 0x00,    /* discovery, health, control — mandatory everywhere   */
    DL_SVC_LOG = 0x01,    /* remote log lines                                    */
    DL_SVC_TEST = 0x02,   /* echo, counters, throughput generators (diagnostics) */
    DL_SVC_OTA = 0x03,    /* firmware update of the peer                         */
    DL_SVC_INPUT = 0x04,  /* second encoder etc. (DialCore)                      */
    DL_SVC_AUDIO = 0x05,  /* DAC / tones / A2DP (DialCore)                       */
    DL_SVC_ESPNOW = 0x06, /* ESP-NOW relay (DialCore)                             */
    DL_SVC_BLE = 0x07,    /* BLE scan / GATT (DialCore)                          */
    DL_SVC_BT = 0x08,     /* Bluetooth Classic (DialCore)                        */
    DL_SVC_WIFI = 0x09,   /* Wi-Fi scan/sniff on the coprocessor                 */
    DL_SVC_ZB = 0x10,     /* IEEE 802.15.4 / ZProbe radio (C6)                   */
    DL_SVC_UI = 0x20,     /* reserved                                            */
};

/* ------------------------------------------------------------- SYS */
enum {
    DL_SYS_HELLO = DL_TYPE(DL_SVC_SYS, 0x01),        /* both ways, payload dl_hello_t       */
    DL_SYS_GET_INFO = DL_TYPE(DL_SVC_SYS, 0x02),     /* -> dl_hello_t                       */
    DL_SYS_GET_CAPS = DL_TYPE(DL_SVC_SYS, 0x03),     /* -> array of dl_cap_t                */
    DL_SYS_GET_STATUS = DL_TYPE(DL_SVC_SYS, 0x04),   /* -> dl_status_t                      */
    DL_SYS_HEARTBEAT = DL_TYPE(DL_SVC_SYS, 0x05),    /* event, dl_status_t                  */
    DL_SYS_START_SERVICE = DL_TYPE(DL_SVC_SYS, 0x06),/* u8 service, -> dl_result_t           */
    DL_SYS_STOP_SERVICE = DL_TYPE(DL_SVC_SYS, 0x07), /* u8 service, -> dl_result_t           */
    DL_SYS_CANCEL = DL_TYPE(DL_SVC_SYS, 0x08),       /* u16 seq of the request to cancel     */
    DL_SYS_REBOOT = DL_TYPE(DL_SVC_SYS, 0x09),       /* u8 mode (0 normal, 1 previous slot)  */
    DL_SYS_GET_STATS = DL_TYPE(DL_SVC_SYS, 0x0A),    /* -> dl_link_stats_wire_t              */
    DL_SYS_TIME_SYNC = DL_TYPE(DL_SVC_SYS, 0x0B),    /* u64 unix_us (S3 -> peer)             */
    DL_SYS_POWER = DL_TYPE(DL_SVC_SYS, 0x0C),        /* u8 mode (0 normal, 1 low) -> result  */
    DL_SYS_RESULT = DL_TYPE(DL_SVC_SYS, 0x7F),       /* generic dl_result_t                  */
};

/* ------------------------------------------------------------- TEST */
enum {
    DL_TEST_PING = DL_TYPE(DL_SVC_TEST, 0x01),      /* u32 t0 -> same payload back          */
    DL_TEST_ECHO = DL_TYPE(DL_SVC_TEST, 0x02),      /* bytes -> same bytes back             */
    DL_TEST_STREAM_START = DL_TYPE(DL_SVC_TEST, 0x03), /* dl_stream_cfg_t                   */
    DL_TEST_STREAM_STOP = DL_TYPE(DL_SVC_TEST, 0x04),
    DL_TEST_STREAM_DATA = DL_TYPE(DL_SVC_TEST, 0x05),  /* event: u32 counter + pattern      */
    DL_TEST_GET_COUNTERS = DL_TYPE(DL_SVC_TEST, 0x06), /* -> dl_test_counters_t              */
};

/* ------------------------------------------------------------- INPUT / AUDIO (DialCore) */
enum {
    DL_INPUT_KNOB2 = DL_TYPE(DL_SVC_INPUT, 0x01), /* event: i8 steps (+cw / -ccw), u32 t_us */
    DL_AUDIO_TONE = DL_TYPE(DL_SVC_AUDIO, 0x01),  /* dl_tone_t                               */
    DL_AUDIO_MUTE = DL_TYPE(DL_SVC_AUDIO, 0x02),  /* u8 muted                                */
    DL_AUDIO_CUE = DL_TYPE(DL_SVC_AUDIO, 0x03),   /* u16 cue id (sound stored on DialCore)   */
};

/* ------------------------------------------------------------- ESPNOW (DialCore radio relay)
 * DialCore is a "dumb" radio: it joins no AP, sends what the S3 asks and
 * forwards every ESP-NOW packet that starts with the magic. The protocol on
 * top (ZProbe ZF2) runs on the S3. The Wi-Fi monitor sniffs the same
 * channel and reports once per second. */
enum {
    DL_ESPNOW_START = DL_TYPE(DL_SVC_ESPNOW, 0x01),       /* dl_espnow_start_t -> result          */
    DL_ESPNOW_STOP = DL_TYPE(DL_SVC_ESPNOW, 0x02),        /* -> result (radio off)                */
    DL_ESPNOW_SET_CHANNEL = DL_TYPE(DL_SVC_ESPNOW, 0x03), /* u8 1..13 -> result                   */
    DL_ESPNOW_TX = DL_TYPE(DL_SVC_ESPNOW, 0x04),          /* u8 mac[6] + bytes (fire and forget)  */
    DL_ESPNOW_RX = DL_TYPE(DL_SVC_ESPNOW, 0x05),          /* event: dl_espnow_rx_t + bytes        */
    DL_WIFI_MON_START = DL_TYPE(DL_SVC_ESPNOW, 0x06),     /* dl_wifi_mon_start_t -> result        */
    DL_WIFI_MON_STOP = DL_TYPE(DL_SVC_ESPNOW, 0x07),      /* -> result                            */
    DL_WIFI_MON_SUMMARY = DL_TYPE(DL_SVC_ESPNOW, 0x08),   /* event, 1 s while ESP-NOW is on      */
};

/* ------------------------------------------------------------- BLE (DialCore) */
enum {
    DL_BLE_SCAN = DL_TYPE(DL_SVC_BLE, 0x01),    /* dl_ble_scan_t -> result; DL_BLE_SUMMARY when done */
    DL_BLE_SUMMARY = DL_TYPE(DL_SVC_BLE, 0x02), /* event, dl_ble_sum_t                              */
    /* Desk companion: the Dial as a BLE mouse wheel / keyboard / media keys (HID over GATT). */
    DL_BLE_HID_ENABLE = DL_TYPE(DL_SVC_BLE, 0x03),   /* u8 on [, u8 flags: 1 = ANCS] -> result   */
    DL_BLE_HID_STATE = DL_TYPE(DL_SVC_BLE, 0x04),    /* event, dl_hid_state_t (on every change)  */
    DL_BLE_HID_MOUSE = DL_TYPE(DL_SVC_BLE, 0x05),    /* dl_hid_mouse_t (no answer)               */
    DL_BLE_HID_KEY = DL_TYPE(DL_SVC_BLE, 0x06),      /* dl_hid_key_t (no answer)                 */
    DL_BLE_HID_CONSUMER = DL_TYPE(DL_SVC_BLE, 0x07), /* u16 usage, pressed and released          */
    DL_BLE_HID_FORGET = DL_TYPE(DL_SVC_BLE, 0x08),   /* forget every paired device -> result     */
    /* Apple services on the paired iPad/iPhone (GATT client over the HID link) */
    DL_BLE_MEDIA = DL_TYPE(DL_SVC_BLE, 0x09),        /* event, dl_media_t: AMS now playing        */
    DL_BLE_NOTIF = DL_TYPE(DL_SVC_BLE, 0x0A),        /* event, dl_notif_t: ANCS add/change/remove */
    DL_BLE_NOTIF_ACT = DL_TYPE(DL_SVC_BLE, 0x0B),    /* dl_notif_act_t (no answer)                */
};

/* ------------------------------------------------------------- OTA (peer update) */
enum {
    DL_OTA_BEGIN = DL_TYPE(DL_SVC_OTA, 0x01), /* dl_ota_begin_t -> dl_result_t              */
    DL_OTA_DATA = DL_TYPE(DL_SVC_OTA, 0x02),  /* u32 offset + bytes -> dl_result_t          */
    DL_OTA_END = DL_TYPE(DL_SVC_OTA, 0x03),   /* -> dl_result_t (image verified, slot set)  */
    DL_OTA_ABORT = DL_TYPE(DL_SVC_OTA, 0x04),
    DL_OTA_CONFIRM = DL_TYPE(DL_SVC_OTA, 0x05), /* S3 confirms new image is healthy           */
};

/* ------------------------------------------------------------- ZB (ZProbe radio, C6) */
enum {
    DL_ZB_SET_CHANNEL = DL_TYPE(DL_SVC_ZB, 0x01), /* u8 channel 11..26                       */
    DL_ZB_ED_SCAN = DL_TYPE(DL_SVC_ZB, 0x02),     /* dl_zb_ed_req_t -> dl_zb_ed_result_t     */
    DL_ZB_SNIFF_START = DL_TYPE(DL_SVC_ZB, 0x03), /* u8 channel                              */
    DL_ZB_SNIFF_STOP = DL_TYPE(DL_SVC_ZB, 0x04),
    DL_ZB_FRAME = DL_TYPE(DL_SVC_ZB, 0x05),       /* event: dl_zb_frame_hdr_t + PSDU         */
    DL_ZB_SUMMARY = DL_TYPE(DL_SVC_ZB, 0x06),     /* event: dl_zb_summary_t (aggregated)     */
};

/* ------------------------------------------------------------- payloads */

#if defined(__GNUC__)
#define DL_PACKED __attribute__((packed))
#else
#define DL_PACKED
#endif

/* Chip ids follow esp_chip_model_t numbering where possible. */
enum {
    DL_CHIP_HOST = 0,
    DL_CHIP_ESP32 = 1,
    DL_CHIP_ESP32S3 = 9,
    DL_CHIP_ESP32C6 = 13,
};

/* Role of the node in the DialOS system. */
enum {
    DL_ROLE_DIALOS = 1,
    DL_ROLE_DIALCORE = 2,
    DL_ROLE_ZPROBE_RADIO = 3,
    DL_ROLE_CARDPUTER = 4,
    DL_ROLE_UNIVERSAL_CLIENT = 5,
    DL_ROLE_BENCH_TOOL = 6,
};

typedef struct DL_PACKED {
    uint8_t proto_version; /* DL_PROTO_VERSION                       */
    uint8_t role;          /* DL_ROLE_*                              */
    uint8_t chip;          /* DL_CHIP_*                              */
    uint8_t chip_rev;      /* major*100+minor, truncated              */
    uint32_t boot_id;      /* random per boot: detects peer reboots   */
    uint32_t uptime_ms;
    uint8_t mac[6];
    uint16_t max_payload;  /* receiver limit; sender must respect it  */
    char fw_name[16];      /* NUL padded                              */
    char fw_version[16];   /* semver, NUL padded                      */
    uint32_t caps_bitmap;  /* bit n = service n available (0..31)     */
} dl_hello_t;

/* GET_CAPS answer is an array of these. */
typedef struct DL_PACKED {
    uint8_t service;   /* DL_SVC_*                                       */
    uint8_t version;   /* service API version                            */
    uint8_t state;     /* 0 stopped, 1 running, 2 failed, 3 unsupported  */
    uint8_t flags;     /* service specific                               */
} dl_cap_t;

typedef struct DL_PACKED {
    uint32_t uptime_ms;
    uint32_t free_heap;
    uint32_t min_free_heap;
    uint8_t cpu_load_pct; /* 255 = unknown */
    uint8_t reset_reason;
    uint16_t services_running; /* bitmap of the first 16 services */
} dl_status_t;

typedef struct DL_PACKED {
    int16_t code;   /* 0 ok, <0 errno-like */
    char msg[32];   /* optional, NUL padded */
} dl_result_t;

typedef struct DL_PACKED {
    uint16_t rate_hz;     /* frames per second, 0 = as fast as possible */
    uint16_t payload_len; /* bytes per frame (>= 4)                     */
    uint32_t count;       /* 0 = until STOP                             */
    uint8_t reliable;     /* use link-level ACKs                        */
} dl_stream_cfg_t;

typedef struct DL_PACKED {
    uint32_t stream_sent;
    uint32_t echo_count;
    uint32_t ping_count;
    uint32_t rx_frames;
    uint32_t rx_crc_errors;
    uint32_t rx_cobs_errors;
    uint32_t rx_overflows;
    uint32_t tx_retransmits;
    uint32_t tx_give_ups;
} dl_test_counters_t;

typedef struct DL_PACKED {
    uint16_t freq_hz;
    uint16_t duration_ms;
    uint8_t volume_pct;
} dl_tone_t;

typedef struct DL_PACKED {
    uint32_t image_size;
    uint8_t sha256[32];
    char version[16];
} dl_ota_begin_t;

typedef struct DL_PACKED {
    uint32_t channel_mask; /* bit n = channel n (11..26)            */
    uint16_t dwell_ms;     /* per channel                           */
    uint8_t passes;
} dl_zb_ed_req_t;

typedef struct DL_PACKED {
    uint8_t channel;
    int8_t ed_dbm_max;
    int8_t ed_dbm_avg;
    uint8_t samples;
} dl_zb_ed_result_t;

typedef struct DL_PACKED {
    uint32_t t_us;     /* capture timestamp, C6 clock (see TIME_SYNC) */
    uint8_t channel;
    int8_t rssi_dbm;
    uint8_t lqi;
    uint8_t flags;     /* bit0 fcs_ok */
    uint8_t psdu_len;
    /* followed by psdu_len bytes */
} dl_zb_frame_hdr_t;

typedef struct DL_PACKED {
    uint32_t window_ms;
    uint8_t channel;
    uint16_t frames;
    uint16_t frames_fcs_bad;
    int8_t rssi_min;
    int8_t rssi_max;
    int8_t rssi_avg;
    uint8_t lqi_avg;
    uint16_t drops; /* frames the radio saw but could not forward */
} dl_zb_summary_t;

typedef struct DL_PACKED {
    uint8_t channel;   /* Wi-Fi 1..13                                  */
    uint8_t magic_len; /* 0 = forward everything                       */
    uint8_t magic[4];  /* e.g. "ZF2"                                    */
} dl_espnow_start_t;

typedef struct DL_PACKED {
    uint8_t mac[6];
    int8_t rssi;
    uint8_t channel;
    /* followed by the packet bytes */
} dl_espnow_rx_t;

typedef struct DL_PACKED {
    uint8_t ignore_mac[6]; /* packets from this sender are counted apart (all 0 = none) */
} dl_wifi_mon_start_t;

typedef struct DL_PACKED {
    uint8_t channel;
    uint8_t mon;       /* 1 = monitor on (pps/bps/rssi_max valid)        */
    uint16_t pps;      /* packets in the last second (without ignore_mac) */
    uint32_t bps;      /* bytes in the last second                       */
    int8_t rssi_max;   /* strongest packet, -127 = none                  */
    uint16_t own;      /* packets from ignore_mac                        */
    uint32_t enow_rx;  /* ESP-NOW packets forwarded since START          */
    uint32_t enow_drop;/* ESP-NOW packets dropped (queue full)           */
} dl_wifi_mon_t;

/* Passive BLE scan: listens only (the Dial transmits nothing), counts the
 * devices advertising around. Advertising channels 37/38/39 sit on 2402,
 * 2426 and 2480 MHz: next to Zigbee 11, on 15 and on 26. */
typedef struct __attribute__((packed)) {
    uint16_t ms;    /* scan length, 500..10000 */
} dl_ble_scan_t;

typedef struct __attribute__((packed)) {
    uint16_t ms;      /* how long it listened */
    uint16_t devices; /* distinct addresses */
    uint16_t near;    /* of those, best RSSI >= -70 dBm */
    uint16_t adv;     /* advertising packets heard */
    int8_t best;      /* strongest, dBm (-127 = none) */
    int8_t median;    /* median of the per-device best, dBm */
    int16_t err;      /* 0, or why it did not scan */
} dl_ble_sum_t;

enum { DL_HID_OFF, DL_HID_WAITING, DL_HID_CONNECTED, DL_HID_READY };
typedef struct __attribute__((packed)) {
    uint8_t state; /* DL_HID_*: waiting = advertising; ready = paired, encrypted */
    uint8_t bonds; /* paired devices remembered */
} dl_hid_state_t;

typedef struct __attribute__((packed)) {
    uint8_t buttons;                /* bit0 left, bit1 right, bit2 middle */
    int8_t x, y, wheel, pan;
} dl_hid_mouse_t;

#define DL_HID_KEY_HOLD_MODS 0x01   /* keep the modifiers down after the key (⌘ held across ⌘Tab) */
typedef struct __attribute__((packed)) {
    uint8_t mods;  /* HID modifier bits: 0x01 ctrl, 0x02 shift, 0x04 alt, 0x08 gui (⌘) */
    uint8_t key;   /* HID usage (0x2B tab, 0x4F right, 0x50 left, 0x1D z); 0 = only mods */
    uint8_t flags; /* DL_HID_KEY_*; mods 0 + key 0 releases everything */
} dl_hid_key_t;

/* AMS (Apple Media Service): what the iPad/iPhone plays. Sent on every change. */
enum { DL_MEDIA_PAUSED, DL_MEDIA_PLAYING, DL_MEDIA_REWINDING, DL_MEDIA_FORWARDING };
typedef struct __attribute__((packed)) {
    uint8_t ok;        /* AMS found and subscribed on the peer */
    uint8_t state;     /* DL_MEDIA_* */
    uint8_t volume;    /* 0..100 */
    uint16_t elapsed;  /* s, when the update came */
    uint16_t duration; /* s, 0 = unknown */
    char player[24];   /* UTF-8, cut */
    char artist[48];
    char title[64];
} dl_media_t;

/* ANCS (Apple Notification Center Service): one notification. */
enum { DL_NOTIF_ADDED, DL_NOTIF_MODIFIED, DL_NOTIF_REMOVED };
enum { DL_NCAT_OTHER, DL_NCAT_CALL, DL_NCAT_MISSED_CALL, DL_NCAT_VOICEMAIL, DL_NCAT_SOCIAL, DL_NCAT_SCHEDULE,
       DL_NCAT_EMAIL, DL_NCAT_NEWS, DL_NCAT_HEALTH, DL_NCAT_BUSINESS, DL_NCAT_LOCATION, DL_NCAT_ENTERTAINMENT };
#define DL_NOTIF_F_SILENT 0x01   /* ANCS EventFlags */
#define DL_NOTIF_F_IMPORTANT 0x02
#define DL_NOTIF_F_PREEXISTING 0x04 /* already there when the link came up */
#define DL_NOTIF_F_POSITIVE 0x08 /* has a positive action (accept) */
#define DL_NOTIF_F_NEGATIVE 0x10 /* has a negative action (decline / clear) */
typedef struct __attribute__((packed)) {
    uint32_t uid;
    uint8_t event;    /* DL_NOTIF_*; REMOVED carries only uid */
    uint8_t category; /* DL_NCAT_* */
    uint8_t flags;    /* DL_NOTIF_F_* */
    char app[40];     /* bundle id, e.g. com.apple.MobileSMS */
    char title[48];
    char msg[120];
} dl_notif_t;

typedef struct __attribute__((packed)) {
    uint32_t uid;
    uint8_t positive; /* 1 accept / open, 0 decline / clear */
} dl_notif_act_t;

#ifdef __cplusplus
}
#endif
