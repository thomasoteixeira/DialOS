#include "settings.h"

#include "nvs.h"

uint8_t settings_get_u8(const char *key, uint8_t def)
{
    nvs_handle_t h;
    uint8_t v = def;
    if (nvs_open("dialos", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, key, &v);
        nvs_close(h);
    }
    return v;
}

void settings_set_u8(const char *key, uint8_t v)
{
    nvs_handle_t h;
    if (nvs_open("dialos", NVS_READWRITE, &h) == ESP_OK) {
        uint8_t old;
        if (nvs_get_u8(h, key, &old) != ESP_OK || old != v) {
            nvs_set_u8(h, key, v);
            nvs_commit(h);
        }
        nvs_close(h);
    }
}
