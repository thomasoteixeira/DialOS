/* Fake house for the renderer: the Casa app (app_casa.c) runs on these. */
#include <stdio.h>
#include <string.h>

#include "casa_cam.h"
#include "dial_ui.h"
#include "ha.h"
#include "idle.h"
#include "pin.h"

int64_t sim_now_us;
int64_t esp_timer_get_time(void) { return sim_now_us; }
void dial_ui_knob_stop(void) {}
void dial_ui_set_knob_mode(int m) { (void)m; }
void dial_ui_mark_event(int64_t t) { (void)t; }
void ui_toast(const char *t) { printf("toast: %s\n", t); }
bool idle_screen_dark(void) { return false; }
bool pin_is_set(void) { return true; }
int pin_length(void) { return 4; }
pin_result_t pin_check(const char *p) { (void)p; return PIN_OK; }
int pin_locked_seconds(void) { return 0; }
void cam_start(int h) { (void)h; }
void cam_set(const char *id, int w) { (void)id; (void)w; }
bool cam_take(cam_frame_t *f) { (void)f; return false; }
void cam_error(char *o, int n) { if (n) o[0] = 0; }
void cam_stop(void) {}

#define E(i, n, s, a, fl) {.id = i, .name = n, .state = s, .in_panel = true, .watch_idx = -1, .area = a, .area_id = a, .floor = fl}
static ha_entity_t s_e[] = {
    E("climate.suite_master", "Ar-condicionado Suíte Master", "cool", "Suíte Master", "Superior"),
    E("climate.sala", "Ar Sala de Estar", "off", "Sala de Estar", "Térreo"),
    E("climate.escritorio", "Ar Escritório", "cool", "Escritório", "Térreo"),
    E("alarm_control_panel.casa", "Alarme", "disarmed", "", ""),
    E("cover.portao_frente", "Portão Frente", "closed", "Externo", "Externo"),
    E("cover.portao_fundo", "Portão Fundo", "closed", "Externo", "Externo"),
    E("media_player.sala", "Sonos Sala de Estar", "playing", "Sala de Estar", "Térreo"),
    E("switch.bomba_piscina", "Bomba da Piscina", "on", "Externo", "Externo"),
    E("sensor.piscina_temp", "Temperatura da Piscina", "27.5", "Externo", "Externo"),
    E("switch.irrigacao", "Irrigação do Jardim", "off", "Externo", "Externo"),
};
#define N_E (int)(sizeof(s_e) / sizeof(s_e[0]))

static ha_room_t s_r[] = {
    {"sala", "Sala de Estar", "Térreo", 6, 3, "light.a,light.b,light.c,light.d,light.e,light.f", "light.a,light.b,light.c", 0},
    {"cozinha", "Cozinha", "Térreo", 4, 0, "light.g,light.h,light.i,light.j", "", 0},
    {"varanda", "Varanda Gourmet", "Térreo", 5, 5, "light.k,light.l,light.m,light.n,light.o", "light.k,light.l,light.m,light.n,light.o", 0},
    {"suite", "Suíte Master", "Superior", 4, 1, "light.p,light.q,light.r,light.s", "light.p", 0},
    {"quarto2", "Quarto das Crianças", "Superior", 3, 0, "light.t,light.u,light.v", "", 0},
    {"jardim", "Jardim", "Externo", 8, 2, "light.w,light.x", "light.w", 0},
};

int ha_entities(int house, ha_entity_t *out, int max)
{
    (void)house;
    static bool init;
    if (!init) {
        init = true;
        s_e[0].n1 = 24.5f, s_e[0].n2 = 22.0f, s_e[0].has_n1 = s_e[0].has_n2 = true, s_e[0].modes = 0x7F;
        s_e[1].n1 = 27.0f, s_e[1].has_n1 = true, s_e[1].modes = 0x7F;
        s_e[2].n1 = 25.0f, s_e[2].n2 = 23.0f, s_e[2].has_n1 = s_e[2].has_n2 = true, s_e[2].modes = 0x7F;
        s_e[6].n1 = 35, s_e[6].has_n1 = true;
        strcpy(s_e[8].unit, "°C");
        strcpy(s_e[8].dclass, "temperature");
        for (int i = 0; i < N_E; i++) {
            char *d = strchr(s_e[i].id, '.');
            if (!strncmp(s_e[i].id, "cover", 5)) strcpy(s_e[i].dclass, "gate");
            (void)d;
        }
    }
    int n = N_E < max ? N_E : max;
    memcpy(out, s_e, n * sizeof(ha_entity_t));
    return n;
}
int ha_entity_get(int house, const char *id, ha_entity_t *out)
{
    (void)house;
    for (int i = 0; i < N_E; i++)
        if (!strcmp(s_e[i].id, id)) {
            if (out) *out = s_e[i];
            return i;
        }
    return -1;
}
const char *ha_house_name(int h) { return h ? "São Paulo" : "Araruama"; }
ha_conn_t ha_status(int h, char *m, size_t n) { (void)h; if (n) snprintf(m, n, "conectado"); return HA_ONLINE; }
uint32_t ha_generation(int h) { (void)h; return 1; }
int64_t ha_event_us(int h) { (void)h; return 0; }
bool ha_synced(int h) { (void)h; return true; }
uint32_t ha_epoch(int h) { (void)h; return 1; }
void ha_use(int h, bool on) { (void)h; (void)on; }
void ha_refresh(int h) { (void)h; }
bool ha_take_error(int h, char *m, size_t n) { (void)h; (void)m; (void)n; return false; }
esp_err_t ha_call(int h, const char *d, const char *s, const char *e, const char *j) { (void)h, (void)d, (void)s, (void)e, (void)j; return 0; }
esp_err_t ha_call_target(int h, const char *d, const char *s, const char *k, const char *const *ids, int n, const char *j)
{
    (void)h, (void)d, (void)s, (void)k, (void)ids, (void)n, (void)j;
    return 0;
}
int ha_rooms(int h, ha_room_t *out, int max)
{
    (void)h;
    int n = (int)(sizeof(s_r) / sizeof(s_r[0]));
    if (n > max) n = max;
    memcpy(out, s_r, n * sizeof(*out));
    return n;
}
void ha_watch_lights(int h, const char *const *a, int n) { (void)h, (void)a, (void)n; }
void ha_unwatch(int h) { (void)h; }
bool ha_watch_ready(int h) { (void)h; return true; }
bool ha_energy(int h, ha_energy_t *o)
{
    (void)h;
    memset(o, 0, sizeof(*o));
    o->ok = o->has_pv = o->has_grid = o->home_ok = true;
    o->pv = 4210, o->grid = -1830, o->home = 2380;
    o->n_src[0] = o->n_src[1] = 1;
    o->has_today = true;
    o->t_pv = 21.4f, o->t_imp = 3.2f, o->t_exp = 9.8f, o->t_home = 14.8f;
    return true;
}
int ha_cameras(int h, ha_camera_t *o, int max)
{
    (void)h;
    static const ha_camera_t c[] = {{"camera.porta_frente", "Interfone Frente", "Interfones", 0},
                                    {"camera.porta_fundos", "Interfone Fundos", "Interfones", 0},
                                    {"camera.muro_rua", "Muro da Rua", "Muro", 1},
                                    {"camera.piscina", "Piscina", "Casa", 2}};
    int n = 4 < max ? 4 : max;
    memcpy(o, c, n * sizeof(*o));
    return n;
}

/* the centres (sheets.c) */
#include "notif.h"

uint8_t settings_get_u8(const char *k, uint8_t d) { return k[0] == 'b' ? 70 : d; }
void settings_set_u8(const char *k, uint8_t v) { (void)k; (void)v; }
void dial_ui_set_brightness(uint8_t p) { (void)p; }
bool comp_enabled(void) { return true; }
void comp_set(bool on) { (void)on; }
void idle_cover(void) {}
bool ui_shell_busy(void) { return false; }
#include "ui.h"
const dial_app_t app_lanterna, app_timer;
void ui_shell_switch(const dial_app_t *a) { (void)a; }
int notif_list(dl_notif_t *o, int max)
{
    static const dl_notif_t n[] = {
        {1, 0, DL_NCAT_SOCIAL, 0, "net.whatsapp.WhatsApp", "Ana", "Chego em 10 minutos, pode abrir o portão?"},
        {2, 0, DL_NCAT_EMAIL, 0, "com.apple.mobilemail", "Fatura de dezembro", "Sua fatura fecha amanhã."},
        {3, 0, DL_NCAT_MISSED_CALL, 0, "com.apple.mobilephone", "Ligação perdida", "Mãe"},
    };
    int k = max < 3 ? max : 3;
    memcpy(o, n, k * sizeof(*o));
    return k;
}
bool notif_act(uint32_t u, bool p) { (void)u; (void)p; return true; }
const char *notif_app_name(const char *b) { return strstr(b, "whats") ? "WhatsApp" : strstr(b, "mail") ? "Mail" : "Telefone"; }
uint32_t notif_color(uint8_t c) { return c == DL_NCAT_SOCIAL ? 0x22C55E : c == DL_NCAT_EMAIL ? 0x3B82F6 : 0xEF4444; }
bool ha_area_th(int h, const char *a, int *t, int *u)
{
    (void)h, (void)a;
    *t = 245, *u = 62;
    return true;
}
int ha_irrigation(int h, ha_irr_t *o, int max)
{
    (void)h;
    static const ha_irr_t x[] = {
        {"switch.lagoa_controle_irrigacao_zona_1", "Zona 1", "on", ""},
        {"switch.lagoa_controle_irrigacao_zona_2", "Zona 2", "off", ""},
        {"switch.lagoa_controle_irrigacao_zona_3", "Zona 3", "off", ""},
        {"switch.lagoa_controle_irrigacao_zona_4", "Zona 4", "off", ""},
        {"switch.lagoa_controle_irrigacao_rega_ciclo_completo", "Rega \xE2\x80\x94 ciclo completo", "off", ""},
        {"button.lagoa_controle_irrigacao_rega_parar_tudo", "Rega \xE2\x80\x94 parar tudo", "unknown", ""},
        {"switch.lagoa_controle_irrigacao_agenda_pular_proxima_rega", "Agenda \xE2\x80\x94 pular pr\xC3\xB3xima rega", "off", ""},
        {"switch.lagoa_controle_irrigacao_agenda_ativa", "Agenda \xE2\x80\x94 ativa", "on", ""},
        {"switch.lagoa_controle_irrigacao_rele_1_zona_1_valvula", "Rel\xC3\xA9 1 \xE2\x80\x94 Zona 1 (v\xC3\xA1lvula)", "on", ""},
        {"switch.lagoa_controle_irrigacao_rele_8_bomba_contator", "Rel\xC3\xA9 8 \xE2\x80\x94 Bomba (contator)", "on", ""},
        {"number.lagoa_controle_irrigacao_zona_1_duracao", "Zona 1 \xE2\x80\x94 dura\xC3\xA7\xC3\xA3o", "10.0", "min"},
        {"sensor.lagoa_controle_irrigacao_cisterna_nivel_painel", "Cisterna \xE2\x80\x94 n\xC3\xADvel (painel)", "Intermedi\xC3\xA1ria", ""},
        {"sensor.lagoa_controle_irrigacao_caixa_reserva_nivel_painel", "Caixa reserva \xE2\x80\x94 n\xC3\xADvel (painel)", "Cheia", ""},
        {"binary_sensor.lagoa_controle_irrigacao_bomba_ligada", "Bomba ligada", "on", ""},
        {"sensor.lagoa_controle_irrigacao_rega_zona_ativa", "Rega \xE2\x80\x94 zona ativa", "Zona 1", ""},
        {"sensor.lagoa_controle_irrigacao_rega_tempo_restante_da_zona", "Rega \xE2\x80\x94 tempo restante", "7.5", "min"},
        {"time.lagoa_controle_irrigacao_agenda_horario_1", "Agenda \xE2\x80\x94 hor\xC3\xA1rio 1", "06:00:00", ""},
    };
    int n = (int)(sizeof(x) / sizeof(x[0]));
    if (n > max) n = max;
    memcpy(o, x, n * sizeof(*o));
    return n;
}
