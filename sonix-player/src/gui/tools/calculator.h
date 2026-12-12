#ifndef CALCULATOR_H
#define CALCULATOR_H

#include "src/gui/shell/gui.h"

#include "lvgl/lvgl.h"

extern lv_obj_t *calculator_screen;

void calculator_init(gui_config_t *cfg);

#endif // CALCULATOR_H
