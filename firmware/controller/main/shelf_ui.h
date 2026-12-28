#pragma once
#include "lvgl.h"
void shelf_ui_start(void);            // under the LVGL lock
// The line at the top right, and the pairing code ("" when paired).
typedef struct { char ip[16], code[12]; bool cloud; } shelf_net_t;
void shelf_net(shelf_net_t *out);     // shelf_main.c
