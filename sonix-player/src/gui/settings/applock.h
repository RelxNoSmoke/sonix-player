#ifndef APPLOCK_H
#define APPLOCK_H

#include <stdbool.h>

#include "lvgl/lvgl.h"
#include "src/gui/shell/gui.h"

typedef enum {
	APPLOCK_BOOKS = 0,
	APPLOCK_GAMES,
	APPLOCK_GALLERY,
	APPLOCK_FILES,
	APPLOCK_STREAMING,
	APPLOCK_DICTIONARY,
	APPLOCK_CALCULATOR,
	APPLOCK_AUDIOBOOKS,
	APPLOCK_METRONOME,
	APPLOCK_COUNT,
} applock_app_t;

extern lv_obj_t *applock_pin_screen;
extern lv_obj_t *applock_settings_screen;

// Initializes the PIN entry screen and App Lock settings screen.
void applock_init(gui_config_t *cfg);

// True when App Lock is enabled, a PIN is configured, and `app` is locked.
bool applock_is_locked(applock_app_t app);

// Opens `target_screen` or calls `action()`, prompting for the PIN first if
// `app` is currently locked. `label_key` is a translation tag shown on the
// PIN screen subtitle (e.g. "books", "gearboy", "flappy_bird").
void applock_open_screen(applock_app_t app, const char *label_key, lv_obj_t *target_screen);
void applock_open_action(applock_app_t app, const char *label_key, void (*action)(void));

// Opens the App Lock settings page (prompts for current PIN when enabled).
void applock_open_settings(void);

// Binds the Settings row value label so it stays synced ("已开启" / "已关闭").
void applock_bind_settings_row(lv_obj_t *value_label);

#endif /* APPLOCK_H */
