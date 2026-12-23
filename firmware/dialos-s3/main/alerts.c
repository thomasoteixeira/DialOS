/* The Dial's own alerts (see alerts.h). */
#include "alerts.h"

#include <stdio.h>
#include <string.h>

#include "settings.h"

static alert_t s_a[ALERTS_MAX];
static int s_n, s_unseen;
static uint32_t s_next = 1;
static int s_dnd = -1;

void alerts_post(const char *icon, uint32_t color, const char *title, const char *msg)
{
    if (s_n == ALERTS_MAX) s_n--; /* the oldest goes */
    memmove(&s_a[1], &s_a[0], s_n * sizeof(alert_t));
    alert_t *a = &s_a[0];
    a->id = s_next++;
    a->icon = icon;
    a->color = color;
    snprintf(a->title, sizeof(a->title), "%s", title ? title : "");
    snprintf(a->msg, sizeof(a->msg), "%s", msg ? msg : "");
    a->at = time(NULL);
    s_n++;
    s_unseen++;
}

int alerts_list(alert_t *out, int max)
{
    int n = s_n < max ? s_n : max;
    memcpy(out, s_a, n * sizeof(alert_t));
    return n;
}

void alerts_clear(uint32_t id)
{
    for (int i = 0; i < s_n; i++) {
        if (s_a[i].id != id) continue;
        memmove(&s_a[i], &s_a[i + 1], (s_n - i - 1) * sizeof(alert_t));
        s_n--;
        return;
    }
}

void alerts_clear_all(void)
{
    s_n = 0;
    s_unseen = 0;
}


int alerts_unseen(void)
{
    return s_unseen;
}

void alerts_bump(void)
{
    s_unseen++;
}

void alerts_seen(void)
{
    s_unseen = 0;
}

bool alerts_dnd(void)
{
    if (s_dnd < 0) s_dnd = settings_get_u8("dnd", 0) ? 1 : 0;
    return s_dnd;
}

void alerts_set_dnd(bool on)
{
    s_dnd = on;
    settings_set_u8("dnd", on);
}
