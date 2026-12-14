/*
 * Declarative runtime v0: draws a package's screens (layout "list") and runs
 * its actions against the Home Assistant engine. See docs/04 and apps.h.
 */
#pragma once
#include <stdbool.h>

#include "apps.h"

#define RT_MAX_ITEMS 24 /* per screen */

bool rt_widget_known(const char *type);
const char *rt_icon_big(const char *name); /* launcher icon (dial_icons_64) by name */
void rt_bind_app(dpk_t *p);                /* fills p->app callbacks */
/* Entities the package reads or acts on; returns how many were written. */
int rt_collect_entities(const dpk_t *p, char (*out)[64], int max);
