/*
 * Declarative app packages (docs/04), v0.
 *
 * A package is one JSON file (schema "dialos.app/0": manifest + screens).
 * Installed packages live in the `sysfs` LittleFS partition, mounted at /sys:
 *   /sys/apps/gh/<id>.json   from the GitHub release (apps-index.json)
 *   /sys/apps/up/<id>.json   uploaded from the web UI (wins over gh with the same id)
 * They are parsed once (PSRAM) and appear in the launcher after Casa.
 *
 * v0 limits: no signature yet (GitHub over HTTPS or the local web UI are the
 * only sources), layout "list" only, HA engine only.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "esp_err.h"
#include "ui.h"

#define APPS_MAX 8

typedef struct {
    char id[32];
    char name[32];
    char subtitle[40];
    char version[16];
    int house;   /* HA house index */
    bool uploaded;
    cJSON *root; /* the whole package, PSRAM */
    dial_app_t app;
} dpk_t;

void apps_init(void);          /* mount /sys and load what is installed (call before the UI) */
int apps_count(void);
const dpk_t *apps_get(int i);
uint32_t apps_generation(void); /* bumped on every install/remove: launcher rebuild */

/* Validate and install one package (JSON text). err gets a PT-BR reason. */
esp_err_t apps_install(const char *json, size_t len, bool uploaded, char *err, size_t err_len);
esp_err_t apps_remove(const char *id);

/* Download apps-index.json from the latest release and install what changed. */
esp_err_t apps_sync_start(void);
const char *apps_sync_status(void);

/* Permission check: "ha.call" on an entity, against the package's list. */
bool apps_allowed(const dpk_t *p, const char *what, const char *entity_id);
