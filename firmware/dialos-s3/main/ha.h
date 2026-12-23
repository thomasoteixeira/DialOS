/*
 * Home Assistant engine: one WebSocket connection per house, kept open.
 *
 *  Accounts (house 0 = Araruama, 1 = São Paulo) live in NVS namespace "ha":
 *  URL, token and an optional entity list. They are set from the web UI and
 *  are never part of a release, never on the SD card and never sent back
 *  out (the web UI only learns whether a token is set).
 *
 *  Which entities: the list saved in the web UI, or, when it is empty, every
 *  entity carrying the label "dial" in Home Assistant (so the panel can be
 *  edited from HA itself, on the iPad). Only those entities are subscribed
 *  (subscribe_entities with entity_ids), which keeps RAM and Wi-Fi low.
 *
 *  All calls are safe from any task; ha_call() never blocks (queued).
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#define HA_HOUSES 2
#define HA_MAX_BASE 64  /* the panel: labelled "dial" or listed in the web UI */
#define HA_MAX_EXTRA 24 /* entities used by app packages, per house */
#define HA_MAX_WATCH 48 /* lights of one room, subscribed only while it is open */
#define HA_MAX_ENT (HA_MAX_BASE + HA_MAX_EXTRA + HA_MAX_WATCH)
#define HA_MAX_ROOMS 32

/* climate hvac_modes, as a bit set */
enum {
    HA_MODE_OFF = 1 << 0,
    HA_MODE_HEAT = 1 << 1,
    HA_MODE_COOL = 1 << 2,
    HA_MODE_HEAT_COOL = 1 << 3,
    HA_MODE_AUTO = 1 << 4,
    HA_MODE_DRY = 1 << 5,
    HA_MODE_FAN = 1 << 6,
};

typedef enum {
    HA_UNCONFIGURED,
    HA_WAIT_WIFI,
    HA_CONNECTING,
    HA_ONLINE,
    HA_AUTH_FAILED, /* token refused: waits for a new one */
    HA_OFFLINE,     /* lost the connection: retrying */
    HA_IDLE,        /* not connected: nothing open uses this house (battery) */
} ha_conn_t;

typedef struct {
    char id[64];     /* light.sala */
    char name[48];   /* friendly_name */
    char state[24];  /* raw HA state */
    char unit[12];   /* unit_of_measurement */
    char dclass[16]; /* device_class */
    float n1, n2;    /* by domain: light brightness %, cover/fan %, climate current/target °C, volume % */
    bool has_n1, has_n2;
    bool needs_code;   /* code_format set: HA wants a code with the call */
    uint32_t features; /* supported_features */
    bool in_panel;     /* listed in the Casa app (config or label); false: only a package uses it */
    bool group;        /* a light (or other) group: has the entity_id attribute */
    bool dimmable;     /* a light with a brightness mode (supported_color_modes past "onoff") */
    int8_t watch_idx;  /* position in the watched list (ha_watch_lights), -1 = not watched */
    uint8_t modes;     /* climate: HA_MODE_* bits */
    char area_id[32];  /* "" when it has no area */
    char area[32];     /* area name */
    char floor[24];    /* floor name of the area, "" when none */
} ha_entity_t;

/* Lights per area (individual lights, groups left out), kept live by a template. */
typedef struct {
    char area_id[32];
    char name[32];
    char floor[24]; /* "" = area without a floor */
    uint8_t n, on;
    char ids[320];    /* its individual lights, "light.a,light.b" (commands target these, not the area) */
    char ids_on[320]; /* those on now */
    bool partial;     /* too many to list: ids empty, the area is the target */
} ha_room_t;

/* Cameras (Fluent duplicates and unavailable ones left out), in groups. */
#define HA_MAX_CAMS 24
typedef struct {
    char id[64];
    char name[32];
    char group[24];
    uint8_t gidx; /* group order: Interfones, Muro, Casa, Interno, then by area */
} ha_camera_t;

/* Energy, from the HA energy dashboard settings (no setup on the Dial). */
#define HA_MAX_LOADS 6
typedef struct {
    bool ok;                      /* HA has solar, grid or battery in its energy settings */
    bool has_pv, has_grid, has_bat, has_soc; /* every source of that kind known */
    int32_t pv, grid, bat;        /* W, sums of the sources; grid > 0 = importing, bat > 0 = discharging */
    bool home_ok;                 /* the house could be computed (all sources known, not negative) */
    int32_t home;                 /* W, only with home_ok */
    bool partial;                 /* a source unknown or the numbers do not add up: not shown as exact */
    uint8_t n_src[3];             /* sources configured: solar, grid, battery */
    int8_t soc;                   /* battery % */
    int n_ph;
    int32_t ph[3];                /* W per phase of the grid meter, INT32_MIN = unknown (keeps its letter) */
    int16_t ph_v[3];              /* V per phase (its _voltage sensor), 0 = unknown */
    int16_t ph_hz10[3];           /* Hz x 10 per phase (its _frequency sensor), 0 = unknown */
    bool has_today;               /* today, as the HA energy dashboard counts it (kWh, NAN = unknown) */
    bool today_partial;           /* some of today's statistics unknown */
    float t_pv, t_imp, t_exp, t_bd, t_bc, t_home;
    int64_t at_us;                /* last live update (esp_timer) */
    int n_loads;
    struct {
        char name[32];
        int32_t w; /* INT32_MIN = unknown */
    } loads[HA_MAX_LOADS];
} ha_energy_t;

void ha_start(void);
/* A screen that shows this house opens (true) or closes (false). The house is
 * connected only while something uses it, and dropped 15 s after the last one
 * closes: the Wi-Fi radio and HA stay quiet the rest of the time. */
void ha_use(int house, bool on);

const char *ha_house_name(int house);
bool ha_configured(int house);
ha_conn_t ha_status(int house, char *msg, size_t msg_len);

/* Copies the entity cache (ordered as configured); returns the count. */
int ha_entities(int house, ha_entity_t *out, int max);
/* One entity from the cache by id; returns its index or -1. */
int ha_entity_get(int house, const char *id, ha_entity_t *out);
/* Entities the installed packages need, subscribed besides the panel's own. */
void ha_set_extra(int house, const char *const *ids, int n);
/* When the last entity change of this house arrived (esp_timer µs): event -> pixel. */
int64_t ha_event_us(int house);
/* Bumped whenever the cache or the status changes: cheap polling for the UI. */
uint32_t ha_generation(int house);
/* Bytes of the engine task's stack never used (diagnostics), -1 = not running. */
int ha_stack_free(int house);

/* The cache holds this session's HA state (connected and the first full
 * update arrived). Before that it is the last known state: show it as such. */
bool ha_synced(int house);
/* Bumped at every authenticated session: an action prepared in an older one is stale. */
uint32_t ha_epoch(int house);

/* Service call on one entity; data_json is "" or a JSON object body.
 * Sent when synced; otherwise a light waits up to 3 s and a critical domain
 * (alarm, lock, cover, siren, valve) is refused. HA's error, or no answer in
 * 6 s, comes back through ha_take_error. */
esp_err_t ha_call(int house, const char *domain, const char *service, const char *entity_id,
                  const char *data_json);
/* Same, with any target: key "entity_id" or "area_id", ids[0..n-1] ("all" allowed for entity_id). */
esp_err_t ha_call_target(int house, const char *domain, const char *service, const char *key,
                         const char *const *ids, int n, const char *data_json);
/* Rooms with lights, in the order of the HA floors and areas; returns the count. */
int ha_rooms(int house, ha_room_t *out, int max);
/* The room's own thermometer (not the air conditioner's): °C x 10 (INT16_MIN none) and % (-1 none). */
#define HA_MAX_TH 24
bool ha_area_th(int house, const char *area_id, int *t10, int *hum);
/* The irrigation board (ESPHome "controle_irrigacao"): its zones, relays,
 * commands and readings, kept live by a template. Empty: no such board. */
#define HA_MAX_IRR 32
typedef struct {
    char id[96];
    char name[48];  /* without the board's name */
    char state[24];
    char unit[8];
} ha_irr_t;
int ha_irrigation(int house, ha_irr_t *out, int max);
/* Subscribe the individual lights of these areas (n == 0: every light that is on now),
 * replacing the previous watch; ha_unwatch() drops them. Watched entities carry
 * watch_idx >= 0. ha_watch_ready() is true once the list arrived. */
void ha_watch_lights(int house, const char *const *area_ids, int n);
void ha_unwatch(int house);
bool ha_watch_ready(int house);
/* Telemetry of one house since boot (GET /api/metrics). */
typedef struct {
    int conn;                  /* ha_conn_t */
    bool synced;
    uint32_t connects, drops;  /* auth_ok, then connections lost */
    uint32_t msgs;             /* messages from HA */
    uint32_t calls, call_err;  /* commands sent; HA answered an error */
    uint32_t call_lost;        /* no answer, connection lost, not sent or held too long */
    uint32_t reply_ms_avg, reply_ms_max;
    uint32_t online_s;         /* since the last auth_ok, 0 = offline */
    uint32_t stack_free;       /* engine task, bytes never used */
} ha_stats_t;
void ha_stats(int house, ha_stats_t *out);

/* Copy of the energy numbers; false when HA has no energy dashboard. */
bool ha_energy(int house, ha_energy_t *out);
/* The camera list (read at connect and on ha_refresh); returns the count. */
int ha_cameras(int house, ha_camera_t *out, int max);
/* Snapshot of a camera through HA (camera_proxy, resized by HA to about `width` px):
 * a JPEG in a PSRAM buffer the caller frees. Blocking (an HTTP request): never from the UI task.
 * ESP_ERR_NOT_FINISHED: no Wi-Fi yet or the house is not in use; ESP_ERR_INVALID_STATE: HA said 401/403. */
esp_err_t ha_camera_jpeg(int house, const char *id, int width, uint8_t **jpeg, size_t *len);
/* Live MJPEG of a light stream (UniFi low, Reolink fluent): on_jpeg gets each
 * JPEG (the buffer is reused: copy or decode it now) and, about every 0.5 s
 * while nothing arrives, NULL; it returns false to stop (then ESP_OK).
 * ESP_ERR_NOT_SUPPORTED: HA has no stream for it. Blocking: the cam task. */
esp_err_t ha_camera_stream(int house, const char *id, bool (*on_jpeg)(uint8_t *jpg, size_t len, void *ctx),
                           void *ctx);
/* Drop the camera's kept connection (cam task, when it stops). */
void ha_camera_close(void);
/* Re-read the "dial" label list (no-op when a list is saved). */
void ha_refresh(int house);
/* Last error answered by HA for a call ("" if none); cleared when read. */
bool ha_take_error(int house, char *msg, size_t len);

/* Web UI: url/entities may be NULL to keep; token NULL or "" keeps the saved one. */
esp_err_t ha_config_set(int house, const char *url, const char *token, const char *entities);
void ha_config_get(int house, char *url, size_t url_len, char *entities, size_t ent_len, bool *has_token);
esp_err_t ha_config_clear(int house);
