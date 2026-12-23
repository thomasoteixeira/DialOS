/* Central de controle and Central de avisos (sheets.c). UI task only. */
#pragma once
#include <stdbool.h>

enum { SHEET_CONTROL = 1, SHEET_NOTICES };

void sheets_init(void);       /* after the touch input exists */
void sheets_open(int kind);
void sheets_close(void);
bool sheets_visible(void);
bool sheets_on_knob(int steps); /* true: taken */
void sheets_refresh(void);      /* a notice came or went */
