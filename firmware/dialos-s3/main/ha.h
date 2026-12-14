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
#define HA_MAX_ENT 40   /* panel + package entities, per house */
#define HA_MAX_EXTRA 24 /* entities used by app packages, per house */

typedef enum {
    HA_UNCONFIGURED,
    HA_WAIT_WIFI,
    HA_CONNECTING,
    HA_ONLINE,
    HA_AUTH_FAILED, /* token refused: waits for a new one */
    HA_OFFLINE,     /* lost the connection: retrying */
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
} ha_entity_t;

void ha_start(void);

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

/* Service call on one entity; data_json is "" or a JSON object body. */
esp_err_t ha_call(int house, const char *domain, const char *service, const char *entity_id,
                  const char *data_json);
/* Re-read the "dial" label list (no-op when a list is saved). */
void ha_refresh(int house);
/* Last error answered by HA for a call ("" if none); cleared when read. */
bool ha_take_error(int house, char *msg, size_t len);

/* Web UI: url/entities may be NULL to keep; token NULL or "" keeps the saved one. */
esp_err_t ha_config_set(int house, const char *url, const char *token, const char *entities);
void ha_config_get(int house, char *url, size_t url_len, char *entities, size_t ent_len, bool *has_token);
esp_err_t ha_config_clear(int house);
