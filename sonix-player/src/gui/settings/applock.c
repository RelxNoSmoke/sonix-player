#include "applock.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/gui/fonts/fonts.h"
#include "src/gui/nowplaying/player.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/shell/theme.h"
#include "src/gui/shell/toast.h"
#include "src/system/core/config.h"
#include "src/system/core/lang.h"

#define APPLOCK_SECTION "applock"
#define PIN_MIN_LEN 4
#define PIN_MAX_LEN 6
#define PIN_HASH_ROUNDS 2048

lv_obj_t *applock_pin_screen;
lv_obj_t *applock_settings_screen;

typedef struct {
	const char *cfg_key;
	const char *label_key;
	int default_locked;
} applock_def_t;

static const applock_def_t APP_DEFS[APPLOCK_COUNT] = {
	{"lock_books", "books", 1},
	{"lock_games", "applock_games", 1},
	{"lock_gallery", "gallery", 1},
	{"lock_files", "file_explorer", 1},
	{"lock_streaming", "streaming", 0},
	{"lock_dictionary", "dictionary", 0},
	{"lock_calculator", "calculator", 0},
	{"lock_audiobooks", "audiobooks", 0},
	{"lock_metronome", "metronome", 0},
};

typedef enum {
	PIN_MODE_UNLOCK = 0,	  // Verify PIN to open a locked app/action
	PIN_MODE_VERIFY_OLD,	  // Verify current PIN before changing PIN
	PIN_MODE_SET_NEW,		  // Enter a new PIN (4..6 digits)
	PIN_MODE_CONFIRM_NEW,	  // Confirm the newly entered PIN
	PIN_MODE_ENABLE_SET_NEW,  // First-time enable: enter new PIN
	PIN_MODE_ENABLE_CONFIRM,  // First-time enable: confirm new PIN
	PIN_MODE_VERIFY_DISABLE,  // Verify current PIN to disable App Lock
} pin_mode_t;

// Settings page widgets
static lv_obj_t *settings_value_lbl; // On the parent Settings row
static lv_obj_t *enable_switch;
static lv_obj_t *pin_row_name;
static lv_obj_t *app_switches[APPLOCK_COUNT];
static lv_obj_t *app_section_lbl;
static lv_obj_t *app_rows[APPLOCK_COUNT];
static bool suppress_switch_cb;

// PIN screen widgets & state
static lv_obj_t *pin_title_lbl;
static lv_obj_t *pin_subtitle_lbl;
static lv_obj_t *pin_error_lbl;
static lv_obj_t *pin_dots_box;
static lv_obj_t *pin_dots[PIN_MAX_LEN];
static lv_obj_t *pin_keys[12];
static lv_obj_t *pin_key_lbls[12];
static lv_obj_t *pin_ok_btn;

static pin_mode_t pin_mode = PIN_MODE_UNLOCK;
static char pin_buf[PIN_MAX_LEN + 1];
static int pin_len;
static char new_pin_buf[PIN_MAX_LEN + 1];
static char subtitle_tag[64];

static lv_obj_t *pending_origin;
static lv_obj_t *pending_screen;
static void (*pending_action)(void);

// ---------------------------------------------------------------------------
// Salted PIN hashing (never stores plaintext PIN in device_config.ini)
// ---------------------------------------------------------------------------

static void hash_pin(const char *pin, char out[33]) {
	uint64_t h1 = 0xcbf29ce484222325ull ^ 0x534f4e49584c4f43ull;
	uint64_t h2 = 0x84222325cbf29ce4ull ^ 0x4849425952315049ull;
	size_t len = strlen(pin);

	for (int r = 0; r < PIN_HASH_ROUNDS; r++) {
		h1 ^= (uint64_t)(unsigned)(r & 0xFF);
		h1 *= 0x100000001b3ull;
		h2 ^= (uint64_t)(unsigned)((r >> 8) & 0xFF) ^ 0xA5u;
		h2 *= 0x100000001b3ull;
		for (size_t i = 0; i < len; i++) {
			uint64_t c = (unsigned char)pin[i];
			h1 ^= c;
			h1 *= 0x100000001b3ull;
			h2 ^= (c + i * 17u) & 0xFFu;
			h2 *= 0x100000001b3ull;
		}
		h1 ^= h2 >> 13;
		h2 ^= h1 << 7;
	}
	snprintf(out, 33, "%08x%08x%08x%08x", (unsigned)(h1 >> 32), (unsigned)(h1 & 0xFFFFFFFFu), (unsigned)(h2 >> 32),
			 (unsigned)(h2 & 0xFFFFFFFFu));
}

static bool has_pin(void) {
	const char *stored = config_get(APPLOCK_SECTION, "pin_hash", "");
	return stored && stored[0] != '\0';
}

static bool is_enabled(void) { return config_get_bool(APPLOCK_SECTION, "enabled", false) && has_pin(); }

static bool verify_pin(const char *pin) {
	const char *stored = config_get(APPLOCK_SECTION, "pin_hash", "");
	if (!stored || !stored[0] || !pin) {
		return false;
	}
	char digest[33];
	hash_pin(pin, digest);
	return strcmp(digest, stored) == 0;
}

static void save_pin(const char *pin) {
	char digest[33];
	hash_pin(pin, digest);
	config_set(APPLOCK_SECTION, "pin_hash", digest);
	config_save();
}

static bool is_app_flag_on(applock_app_t app) {
	if (app < 0 || app >= APPLOCK_COUNT) {
		return false;
	}
	return config_get_int(APPLOCK_SECTION, APP_DEFS[app].cfg_key, APP_DEFS[app].default_locked) != 0;
}

bool applock_is_locked(applock_app_t app) { return is_enabled() && is_app_flag_on(app); }

// ---------------------------------------------------------------------------
// Settings state refresh
// ---------------------------------------------------------------------------

static void refresh_settings_row_value(void) {
	if (settings_value_lbl) {
		lv_label_set_text(settings_value_lbl, tr(is_enabled() ? "applock_status_on" : "applock_status_off"));
	}
}

static void refresh_settings_page(void) {
	refresh_settings_row_value();
	if (!applock_settings_screen) {
		return;
	}
	bool on = is_enabled();
	bool pin_ok = has_pin();

	suppress_switch_cb = true;
	if (enable_switch) {
		if (on) {
			lv_obj_add_state(enable_switch, LV_STATE_CHECKED);
		} else {
			lv_obj_remove_state(enable_switch, LV_STATE_CHECKED);
		}
	}
	for (int i = 0; i < APPLOCK_COUNT; i++) {
		if (app_switches[i]) {
			if (is_app_flag_on((applock_app_t)i)) {
				lv_obj_add_state(app_switches[i], LV_STATE_CHECKED);
			} else {
				lv_obj_remove_state(app_switches[i], LV_STATE_CHECKED);
			}
		}
		if (app_rows[i]) {
			lv_obj_set_hidden(app_rows[i], !on);
		}
	}
	if (app_section_lbl) {
		lv_obj_set_hidden(app_section_lbl, !on);
	}
	if (pin_row_name) {
		lv_label_set_text(pin_row_name, tr(pin_ok ? "applock_change_pin" : "applock_set_pin"));
	}
	suppress_switch_cb = false;
}

void applock_bind_settings_row(lv_obj_t *value_label) {
	settings_value_lbl = value_label;
	refresh_settings_row_value();
}

// ---------------------------------------------------------------------------
// PIN screen rendering & input handling
// ---------------------------------------------------------------------------

static void clear_pin_buf(void) {
	memset(pin_buf, 0, sizeof(pin_buf));
	pin_len = 0;
}

static void clear_error(void) {
	if (pin_error_lbl) {
		lv_label_set_text(pin_error_lbl, "");
	}
}

static void show_error(const char *key) {
	if (pin_error_lbl) {
		lv_label_set_text(pin_error_lbl, tr(key));
	}
}

static void shake_dots_exec(void *var, int32_t v) { lv_obj_set_style_translate_x((lv_obj_t *)var, v, 0); }

static void shake_dots(void) {
	if (!pin_dots_box) {
		return;
	}
	lv_anim_t a;
	lv_anim_init(&a);
	lv_anim_set_var(&a, pin_dots_box);
	lv_anim_set_exec_cb(&a, shake_dots_exec);
	lv_anim_set_values(&a, -12, 12);
	lv_anim_set_time(&a, 60);
	lv_anim_set_playback_time(&a, 60);
	lv_anim_set_repeat_count(&a, 2);
	lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
	lv_anim_start(&a);
}

static void refresh_pin_dots(void) {
	const theme_palette_t *pal = theme();
	for (int i = 0; i < PIN_MAX_LEN; i++) {
		if (!pin_dots[i]) {
			continue;
		}
		if (i < pin_len) {
			lv_obj_set_style_bg_color(pin_dots[i], pal->accent, 0);
			lv_obj_set_style_bg_opa(pin_dots[i], LV_OPA_COVER, 0);
			lv_obj_set_style_border_width(pin_dots[i], 0, 0);
		} else {
			lv_obj_set_style_bg_color(pin_dots[i], pal->text_secondary, 0);
			lv_obj_set_style_bg_opa(pin_dots[i], LV_OPA_TRANSP, 0);
			lv_obj_set_style_border_width(pin_dots[i], 2, 0);
			lv_obj_set_style_border_color(pin_dots[i], pal->text_secondary, 0);
			lv_obj_set_style_border_opa(pin_dots[i], i < PIN_MIN_LEN ? LV_OPA_80 : LV_OPA_40, 0);
		}
	}
	if (pin_ok_btn) {
		bool ready = pin_len >= PIN_MIN_LEN;
		lv_obj_set_style_bg_opa(pin_ok_btn, ready ? LV_OPA_COVER : LV_OPA_40, 0);
	}
}

static void refresh_pin_labels(void) {
	if (!pin_title_lbl || !pin_subtitle_lbl) {
		return;
	}
	switch (pin_mode) {
	case PIN_MODE_UNLOCK:
		lv_label_set_text(pin_title_lbl, tr("applock_enter_pin"));
		lv_label_set_text(pin_subtitle_lbl, subtitle_tag[0] ? tr(subtitle_tag) : tr("applock_pin_hint"));
		break;
	case PIN_MODE_VERIFY_OLD:
	case PIN_MODE_VERIFY_DISABLE:
		lv_label_set_text(pin_title_lbl, tr("applock_verify_pin"));
		lv_label_set_text(pin_subtitle_lbl, tr("applock_pin_hint"));
		break;
	case PIN_MODE_SET_NEW:
	case PIN_MODE_ENABLE_SET_NEW:
		lv_label_set_text(pin_title_lbl, tr("applock_new_pin"));
		lv_label_set_text(pin_subtitle_lbl, tr("applock_pin_hint"));
		break;
	case PIN_MODE_CONFIRM_NEW:
	case PIN_MODE_ENABLE_CONFIRM:
		lv_label_set_text(pin_title_lbl, tr("applock_confirm_pin"));
		lv_label_set_text(pin_subtitle_lbl, tr("applock_pin_hint"));
		break;
	}
}

static void start_pin_flow(pin_mode_t mode, const char *sub_tag, lv_obj_t *target, void (*action)(void)) {
	pin_mode = mode;
	clear_pin_buf();
	memset(new_pin_buf, 0, sizeof(new_pin_buf));
	clear_error();
	snprintf(subtitle_tag, sizeof(subtitle_tag), "%s", sub_tag ? sub_tag : "");
	pending_origin = lv_screen_active();
	pending_screen = target;
	pending_action = action;

	refresh_pin_labels();
	refresh_pin_dots();
	switch_screen(applock_pin_screen);
}

static void finish_unlock_and_open(void) {
	lv_obj_t *origin = pending_origin;
	lv_obj_t *target = pending_screen;
	void (*action)(void) = pending_action;
	pending_origin = NULL;
	pending_screen = NULL;
	pending_action = NULL;
	clear_pin_buf();

	if (origin) {
		switch_screen_return_to(origin);
	}
	if (target) {
		switch_screen(target);
	} else if (action) {
		action();
	}
}

static void submit_pin(void) {
	if (pin_len < PIN_MIN_LEN) {
		show_error("applock_pin_short");
		shake_dots();
		return;
	}

	switch (pin_mode) {
	case PIN_MODE_UNLOCK:
		if (verify_pin(pin_buf)) {
			finish_unlock_and_open();
		} else {
			clear_pin_buf();
			refresh_pin_dots();
			show_error("applock_wrong_pin");
			shake_dots();
		}
		break;

	case PIN_MODE_VERIFY_OLD:
		if (verify_pin(pin_buf)) {
			pin_mode = PIN_MODE_SET_NEW;
			clear_pin_buf();
			clear_error();
			refresh_pin_labels();
			refresh_pin_dots();
		} else {
			clear_pin_buf();
			refresh_pin_dots();
			show_error("applock_wrong_pin");
			shake_dots();
		}
		break;

	case PIN_MODE_VERIFY_DISABLE:
		if (verify_pin(pin_buf)) {
			config_set_bool(APPLOCK_SECTION, "enabled", false);
			config_save();
			clear_pin_buf();
			refresh_settings_page();
			switch_screen_return_to(applock_settings_screen);
			toast_plain("applock_disabled_toast");
		} else {
			clear_pin_buf();
			refresh_pin_dots();
			show_error("applock_wrong_pin");
			shake_dots();
		}
		break;

	case PIN_MODE_SET_NEW:
		snprintf(new_pin_buf, sizeof(new_pin_buf), "%s", pin_buf);
		pin_mode = PIN_MODE_CONFIRM_NEW;
		clear_pin_buf();
		clear_error();
		refresh_pin_labels();
		refresh_pin_dots();
		break;

	case PIN_MODE_CONFIRM_NEW:
		if (strcmp(pin_buf, new_pin_buf) == 0) {
			save_pin(new_pin_buf);
			memset(new_pin_buf, 0, sizeof(new_pin_buf));
			clear_pin_buf();
			refresh_settings_page();
			switch_screen_return_to(applock_settings_screen);
			toast_success("applock_pin_saved");
		} else {
			memset(new_pin_buf, 0, sizeof(new_pin_buf));
			pin_mode = PIN_MODE_SET_NEW;
			clear_pin_buf();
			refresh_pin_labels();
			refresh_pin_dots();
			show_error("applock_pin_mismatch");
			shake_dots();
		}
		break;

	case PIN_MODE_ENABLE_SET_NEW:
		snprintf(new_pin_buf, sizeof(new_pin_buf), "%s", pin_buf);
		pin_mode = PIN_MODE_ENABLE_CONFIRM;
		clear_pin_buf();
		clear_error();
		refresh_pin_labels();
		refresh_pin_dots();
		break;

	case PIN_MODE_ENABLE_CONFIRM:
		if (strcmp(pin_buf, new_pin_buf) == 0) {
			save_pin(new_pin_buf);
			config_set_bool(APPLOCK_SECTION, "enabled", true);
			config_save();
			memset(new_pin_buf, 0, sizeof(new_pin_buf));
			clear_pin_buf();
			refresh_settings_page();
			switch_screen_return_to(applock_settings_screen);
			toast_success("applock_enabled_toast");
		} else {
			memset(new_pin_buf, 0, sizeof(new_pin_buf));
			pin_mode = PIN_MODE_ENABLE_SET_NEW;
			clear_pin_buf();
			refresh_pin_labels();
			refresh_pin_dots();
			show_error("applock_pin_mismatch");
			shake_dots();
		}
		break;
	}
}

static void key_clicked_cb(lv_event_t *e) {
	if (switcher_back_drag_active() || player_sheet_drag_active()) {
		return;
	}
	int key = (int)(intptr_t)lv_event_get_user_data(e);
	if (key >= 0 && key <= 9) {
		if (pin_len < PIN_MAX_LEN) {
			pin_buf[pin_len++] = (char)('0' + key);
			pin_buf[pin_len] = '\0';
			clear_error();
			refresh_pin_dots();
		}
	} else if (key == -1) { // Backspace
		if (pin_len > 0) {
			pin_buf[--pin_len] = '\0';
			clear_error();
			refresh_pin_dots();
		}
	} else if (key == -2) { // OK / Confirm
		submit_pin();
	}
}

static void pin_unloaded_cb(lv_event_t *e) {
	(void)e;
	clear_pin_buf();
	memset(new_pin_buf, 0, sizeof(new_pin_buf));
	clear_error();
}

static void pin_theme_refresh(void) {
	const theme_palette_t *pal = theme();
	refresh_pin_dots();
	for (int i = 0; i < 12; i++) {
		if (!pin_keys[i]) {
			continue;
		}
		if (i == 11) {
			lv_obj_set_style_bg_color(pin_keys[i], pal->accent, 0);
			if (pin_key_lbls[i]) {
				lv_obj_set_style_text_color(pin_key_lbls[i], lv_color_white(), 0);
			}
		} else if (i == 9) {
			lv_obj_set_style_bg_color(pin_keys[i], pal->surface_pressed, 0);
		}
	}
}

// ---------------------------------------------------------------------------
// Settings callbacks
// ---------------------------------------------------------------------------

static void enable_toggle_cb(lv_event_t *e) {
	(void)e;
	if (suppress_switch_cb) {
		return;
	}
	bool want_on = lv_obj_has_state(enable_switch, LV_STATE_CHECKED);
	if (want_on) {
		if (!has_pin()) {
			// Revert switch visually until the PIN is actually created.
			suppress_switch_cb = true;
			lv_obj_remove_state(enable_switch, LV_STATE_CHECKED);
			suppress_switch_cb = false;
			start_pin_flow(PIN_MODE_ENABLE_SET_NEW, NULL, NULL, NULL);
			toast_plain("applock_pin_set_first");
			return;
		}
		config_set_bool(APPLOCK_SECTION, "enabled", true);
		config_save();
		refresh_settings_page();
		toast_success("applock_enabled_toast");
	} else {
		if (has_pin()) {
			// Keep visually on until the current PIN is verified.
			suppress_switch_cb = true;
			lv_obj_add_state(enable_switch, LV_STATE_CHECKED);
			suppress_switch_cb = false;
			start_pin_flow(PIN_MODE_VERIFY_DISABLE, NULL, NULL, NULL);
			return;
		}
		config_set_bool(APPLOCK_SECTION, "enabled", false);
		config_save();
		refresh_settings_page();
	}
}

static void change_pin_cb(lv_event_t *e) {
	(void)e;
	if (switcher_back_drag_active() || player_sheet_drag_active()) {
		return;
	}
	if (has_pin()) {
		start_pin_flow(PIN_MODE_VERIFY_OLD, NULL, NULL, NULL);
	} else {
		start_pin_flow(PIN_MODE_SET_NEW, NULL, NULL, NULL);
	}
}

static void app_toggle_cb(lv_event_t *e) {
	if (suppress_switch_cb) {
		return;
	}
	lv_obj_t *target = lv_event_get_target(e);
	for (int i = 0; i < APPLOCK_COUNT; i++) {
		if (app_switches[i] == target) {
			bool on = lv_obj_has_state(target, LV_STATE_CHECKED);
			config_set_int(APPLOCK_SECTION, APP_DEFS[i].cfg_key, on ? 1 : 0);
			config_save();
			return;
		}
	}
}

static void settings_loaded_cb(lv_event_t *e) {
	(void)e;
	refresh_settings_page();
}

// ---------------------------------------------------------------------------
// Public entry helpers
// ---------------------------------------------------------------------------

void applock_open_screen(applock_app_t app, const char *label_key, lv_obj_t *target_screen) {
	if (!target_screen) {
		return;
	}
	if (applock_is_locked(app)) {
		start_pin_flow(PIN_MODE_UNLOCK, label_key, target_screen, NULL);
		return;
	}
	switch_screen(target_screen);
}

void applock_open_action(applock_app_t app, const char *label_key, void (*action)(void)) {
	if (!action) {
		return;
	}
	if (applock_is_locked(app)) {
		start_pin_flow(PIN_MODE_UNLOCK, label_key, NULL, action);
		return;
	}
	action();
}

void applock_open_settings(void) {
	if (is_enabled()) {
		start_pin_flow(PIN_MODE_UNLOCK, "applock", applock_settings_screen, NULL);
		return;
	}
	switch_screen(applock_settings_screen);
}

// ---------------------------------------------------------------------------
// Screen builders
// ---------------------------------------------------------------------------

static void build_pin_screen(gui_config_t *cfg) {
	applock_pin_screen = lv_obj_create(NULL);
	lv_obj_add_style(applock_pin_screen, &theme_style_screen, 0);
	lv_obj_set_scrollable(applock_pin_screen, false);
	settingsrow_title(applock_pin_screen, cfg, "applock");

	int pad = cfg->padding;
	int content_top = settingsrow_content_top(cfg);
	int content_w = (int)cfg->screen_width - 2 * pad;

	// Header section: title + subtitle + dot indicators + error line
	lv_obj_t *top_box = lv_obj_create(applock_pin_screen);
	lv_obj_remove_style_all(top_box);
	lv_obj_set_size(top_box, content_w, LV_SIZE_CONTENT);
	lv_obj_align(top_box, LV_ALIGN_TOP_MID, 0, content_top + 36);
	lv_obj_set_flex_flow(top_box, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(top_box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_row(top_box, 12, 0);
	lv_obj_set_scrollable(top_box, false);

	pin_title_lbl = lv_label_create(top_box);
	lv_label_set_text(pin_title_lbl, tr("applock_enter_pin"));
	lv_obj_add_style(pin_title_lbl, &theme_style_text, 0);
	lv_obj_set_style_text_font(pin_title_lbl, &font_ui_28, 0);
	lv_obj_set_style_text_align(pin_title_lbl, LV_TEXT_ALIGN_CENTER, 0);

	pin_subtitle_lbl = lv_label_create(top_box);
	lv_label_set_text(pin_subtitle_lbl, tr("applock_pin_hint"));
	lv_obj_add_style(pin_subtitle_lbl, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(pin_subtitle_lbl, &font_ui_20, 0);
	lv_obj_set_style_text_align(pin_subtitle_lbl, LV_TEXT_ALIGN_CENTER, 0);

	pin_dots_box = lv_obj_create(top_box);
	lv_obj_remove_style_all(pin_dots_box);
	lv_obj_set_size(pin_dots_box, LV_SIZE_CONTENT, 40);
	lv_obj_set_style_margin_top(pin_dots_box, 18, 0);
	lv_obj_set_flex_flow(pin_dots_box, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(pin_dots_box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(pin_dots_box, 20, 0);
	lv_obj_set_scrollable(pin_dots_box, false);

	for (int i = 0; i < PIN_MAX_LEN; i++) {
		lv_obj_t *dot = lv_obj_create(pin_dots_box);
		lv_obj_remove_style_all(dot);
		lv_obj_set_size(dot, 22, 22);
		lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
		lv_obj_set_scrollable(dot, false);
		pin_dots[i] = dot;
	}

	pin_error_lbl = lv_label_create(top_box);
	lv_label_set_text(pin_error_lbl, "");
	lv_obj_set_style_text_color(pin_error_lbl, lv_color_hex(0xE04040), 0);
	lv_obj_set_style_text_font(pin_error_lbl, &font_ui_20, 0);
	lv_obj_set_style_text_align(pin_error_lbl, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_style_margin_top(pin_error_lbl, 6, 0);

	// 3x4 touch numeric keypad docked near the bottom
	const int gap = 14;
	const int key_h = 84;
	const int kp_w = content_w - 16;
	const int key_w = (kp_w - 2 * gap) / 3;
	const int kp_h = 4 * key_h + 3 * gap;

	lv_obj_t *keypad = lv_obj_create(applock_pin_screen);
	lv_obj_remove_style_all(keypad);
	lv_obj_set_size(keypad, kp_w, kp_h);
	lv_obj_align(keypad, LV_ALIGN_BOTTOM_MID, 0, -pad - 24);
	lv_obj_set_flex_flow(keypad, LV_FLEX_FLOW_ROW_WRAP);
	lv_obj_set_flex_align(keypad, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(keypad, gap, 0);
	lv_obj_set_style_pad_row(keypad, gap, 0);
	lv_obj_set_scrollable(keypad, false);

	static const int KEY_CODES[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, -1, 0, -2};
	static const char *const KEY_TEXTS[12] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", NULL, "0", NULL};

	const theme_palette_t *pal = theme();
	for (int i = 0; i < 12; i++) {
		lv_obj_t *btn = lv_btn_create(keypad);
		lv_obj_set_size(btn, key_w, key_h);
		lv_obj_set_style_radius(btn, 18, 0);
		lv_obj_set_style_border_width(btn, 0, 0);
		lv_obj_set_style_shadow_width(btn, 0, 0);
		if (i == 11) {
			lv_obj_set_style_bg_color(btn, pal->accent, 0);
			lv_obj_set_style_bg_opa(btn, LV_OPA_40, 0);
			pin_ok_btn = btn;
		} else if (i == 9) {
			lv_obj_set_style_bg_color(btn, pal->surface_pressed, 0);
			lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
		} else {
			lv_obj_add_style(btn, &theme_style_card, 0);
		}
		lv_obj_add_style(btn, &theme_style_card_pressed, LV_STATE_PRESSED);
		lv_obj_add_event_cb(btn, key_clicked_cb, LV_EVENT_CLICKED, (void *)(intptr_t)KEY_CODES[i]);

		lv_obj_t *lbl = lv_label_create(btn);
		if (i == 9) {
			lv_label_set_text(lbl, tr("applock_del"));
			lv_obj_add_style(lbl, &theme_style_text, 0);
			lv_obj_set_style_text_font(lbl, &font_ui_22, 0);
		} else if (i == 11) {
			lv_label_set_text(lbl, tr("applock_ok"));
			lv_obj_set_style_text_color(lbl, lv_color_white(), 0);
			lv_obj_set_style_text_font(lbl, &font_ui_24_bold, 0);
		} else {
			lv_label_set_text(lbl, KEY_TEXTS[i]);
			lv_obj_add_style(lbl, &theme_style_text, 0);
			lv_obj_set_style_text_font(lbl, &font_ui_32, 0);
		}
		lv_obj_center(lbl);
		pin_keys[i] = btn;
		pin_key_lbls[i] = lbl;
	}

	refresh_pin_dots();
	lv_obj_add_event_cb(applock_pin_screen, pin_unloaded_cb, LV_EVENT_SCREEN_UNLOADED, NULL);
	switcher_attach_back_gesture(applock_pin_screen);
	theme_register_refresh(pin_theme_refresh);
}

static void build_settings_screen(gui_config_t *cfg) {
	applock_settings_screen = lv_obj_create(NULL);
	lv_obj_t *container = settingsrow_page(applock_settings_screen, cfg, "applock");

	settingsrow_toggle(container, "applock_enable", &enable_switch, enable_toggle_cb);
	lv_obj_t *pin_row = settingsrow_add(container, "applock_change_pin", NULL, change_pin_cb, NULL);
	pin_row_name = settingsrow_name_label(pin_row);

	app_section_lbl = settingsrow_heading(container, "applock_section_apps");
	for (int i = 0; i < APPLOCK_COUNT; i++) {
		app_rows[i] = settingsrow_toggle(container, APP_DEFS[i].label_key, &app_switches[i], app_toggle_cb);
	}

	refresh_settings_page();
	lv_obj_add_event_cb(applock_settings_screen, settings_loaded_cb, LV_EVENT_SCREEN_LOADED, NULL);
	switcher_attach_back_gesture(applock_settings_screen);
}

void applock_init(gui_config_t *cfg) {
	build_pin_screen(cfg);
	build_settings_screen(cfg);
}
