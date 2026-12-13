/* BATT_ADC (GPIO1) = "5V" rail / 2. On battery the rail is VBAT; on USB it is
 * ~4.7 V and the battery is not observable (bench: 4674 mV on USB). */
#include "dial_bsp.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"

static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;

esp_err_t dial_power_init(void)
{
    adc_oneshot_unit_init_cfg_t u = {.unit_id = ADC_UNIT_1};
    esp_err_t e = adc_oneshot_new_unit(&u, &s_adc);
    if (e != ESP_OK) return e;
    adc_oneshot_chan_cfg_t c = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    adc_oneshot_config_channel(s_adc, ADC_CHANNEL_0, &c);
    adc_cali_curve_fitting_config_t cc = {.unit_id = ADC_UNIT_1, .chan = ADC_CHANNEL_0,
                                          .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    if (adc_cali_create_scheme_curve_fitting(&cc, &s_cali) != ESP_OK) s_cali = NULL;
    return ESP_OK;
}

int dial_power_rail_mv(void)
{
    if (!s_adc) return -1;
    int sum = 0, n = 0;
    for (int i = 0; i < 8; i++) {
        int raw, mv;
        if (adc_oneshot_read(s_adc, ADC_CHANNEL_0, &raw) != ESP_OK) continue;
        if (s_cali && adc_cali_raw_to_voltage(s_cali, raw, &mv) == ESP_OK) {
            sum += mv;
        } else {
            sum += raw * 3100 / 4095;
        }
        n++;
    }
    return n ? (sum / n) * 2 : -1;
}

bool dial_power_on_usb(void)
{
    return dial_power_rail_mv() > 4500;
}

int dial_power_battery_pct(void)
{
    int mv = dial_power_rail_mv();
    if (mv < 0 || mv > 4500) return -1;
    /* Piecewise Li-ion curve under light load. */
    static const int pts[][2] = {{3300, 0}, {3600, 10}, {3700, 25}, {3800, 50},
                                 {3950, 75}, {4100, 92}, {4200, 100}};
    if (mv <= pts[0][0]) return 0;
    for (int i = 1; i < 7; i++) {
        if (mv <= pts[i][0]) {
            return pts[i - 1][1] + (mv - pts[i - 1][0]) * (pts[i][1] - pts[i - 1][1]) /
                                       (pts[i][0] - pts[i - 1][0]);
        }
    }
    return 100;
}
