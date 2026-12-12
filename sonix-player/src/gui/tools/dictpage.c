#include "dictpage.h"

#include <ctype.h>
#include <malloc.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/gui/fonts/fonts.h"
#include "src/gui/nowplaying/player.h"
#include "src/gui/shell/gui.h"
#include "src/gui/shell/icons.h"
#include "src/gui/shell/keyboard.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/shell/theme.h"
#include "src/system/core/lang.h"
#include "src/system/db/sqlite3.h"
#include "src/system/device/system.h"

lv_obj_t *dictpage_screen;

#define MAX_CANDIDATES 24
#define MAX_RECENTS 15
#define SEARCH_DEBOUNCE_MS 80
#define ROW_HEIGHT 82

typedef struct {
	char word[64];
	char phonetic[64];
	char translation[768];
	char definition[768];
	char exchange[160];
	char tag[64];
	int oxford;
} dict_entry_t;

typedef struct {
	lv_obj_t *btn;
	lv_obj_t *word_lbl;
	lv_obj_t *phonetic_lbl;
	lv_obj_t *meaning_lbl;
} cand_row_t;

static sqlite3 *dict_db = NULL;

static dict_entry_t candidates[MAX_CANDIDATES];
static int candidate_count = 0;

static dict_entry_t recents[MAX_RECENTS];
static int recent_count = 0;

static bool showing_recents = true;
static bool in_detail = false;

static lv_obj_t *field;
static lv_obj_t *clear_btn;
static keyboard_t *keyboard;

static lv_obj_t *list_box;
static lv_obj_t *recent_heading;
static cand_row_t rows[MAX_CANDIDATES];
static lv_obj_t *empty_label;

static lv_obj_t *detail_box;
static lv_obj_t *detail_word;
static lv_obj_t *detail_phonetic;
static lv_obj_t *detail_tags;
static lv_obj_t *detail_trans;
static lv_obj_t *detail_forms_hdr;
static lv_obj_t *detail_forms;
static lv_obj_t *detail_def_hdr;
static lv_obj_t *detail_def;

static lv_obj_t *no_db_box;
static lv_obj_t *no_db_label;

static lv_timer_t *debounce_timer;
static int results_top;
static int screen_h;
static int keyboard_h;

// ---------------------------------------------------------------------------
// Formatting helpers
// ---------------------------------------------------------------------------

static void copy_col_text(sqlite3_stmt *stmt, int col, char *dst, size_t dst_sz) {
	const unsigned char *txt = sqlite3_column_text(stmt, col);
	if (!txt) {
		dst[0] = '\0';
		return;
	}
	snprintf(dst, dst_sz, "%s", (const char *)txt);
}

static void first_line(const char *src, char *dst, size_t dst_sz) {
	if (!src || !src[0] || dst_sz == 0) {
		if (dst_sz > 0) {
			dst[0] = '\0';
		}
		return;
	}
	size_t i = 0;
	while (src[i] && src[i] != '\n' && src[i] != '\r' && i + 1 < dst_sz) {
		dst[i] = src[i];
		i++;
	}
	dst[i] = '\0';
}

static void format_tags(const char *tag, int oxford, char *out, size_t out_sz) {
	out[0] = '\0';
	static const struct {
		const char *key;
		const char *label;
	} MAP[] = {
		{"zk", "中考"}, {"gk", "高考"}, {"cet4", "四级"}, {"cet6", "六级"},
		{"ky", "考研"}, {"ielts", "雅思"}, {"toefl", "托福"}, {"gre", "GRE"},
	};

	char buf[128] = "";
	size_t used = 0;

	if (oxford > 0) {
		int n = snprintf(buf + used, sizeof(buf) - used, "%s牛津核心", used ? " · " : "");
		if (n > 0) {
			used += (size_t)n;
		}
	}

	if (tag && tag[0]) {
		char tmp[64];
		snprintf(tmp, sizeof(tmp), "%s", tag);
		char *save = NULL;
		for (char *tok = strtok_r(tmp, " ", &save); tok; tok = strtok_r(NULL, " ", &save)) {
			const char *mapped = NULL;
			for (size_t i = 0; i < sizeof(MAP) / sizeof(MAP[0]); i++) {
				if (strcmp(tok, MAP[i].key) == 0) {
					mapped = MAP[i].label;
					break;
				}
			}
			if (mapped && used + 16 < sizeof(buf)) {
				int n = snprintf(buf + used, sizeof(buf) - used, "%s%s", used ? " · " : "", mapped);
				if (n > 0) {
					used += (size_t)n;
				}
			}
		}
	}

	snprintf(out, out_sz, "%s", buf);
}

static void format_exchange(const char *exch, char *out, size_t out_sz) {
	out[0] = '\0';
	if (!exch || !exch[0]) {
		return;
	}
	static const struct {
		char code;
		const char *name;
	} KINDS[] = {
		{'p', "过去式"},
		{'d', "过去分词"},
		{'i', "现在分词"},
		{'3', "第三人称单数"},
		{'r', "比较级"},
		{'t', "最高级"},
		{'s', "复数"},
		{'0', "词根/原形"},
	};

	char tmp[160];
	snprintf(tmp, sizeof(tmp), "%s", exch);
	size_t used = 0;
	char *save = NULL;
	for (char *item = strtok_r(tmp, "/", &save); item; item = strtok_r(NULL, "/", &save)) {
		char *colon = strchr(item, ':');
		if (!colon || colon == item || !colon[1]) {
			continue;
		}
		char code = item[0];
		const char *val = colon + 1;
		const char *label = NULL;
		for (size_t i = 0; i < sizeof(KINDS) / sizeof(KINDS[0]); i++) {
			if (KINDS[i].code == code) {
				label = KINDS[i].name;
				break;
			}
		}
		if (!label) {
			continue;
		}
		if (used + strlen(label) + strlen(val) + 6 >= out_sz) {
			break;
		}
		int n = snprintf(out + used, out_sz - used, "%s%s: %s", used ? "\n" : "", label, val);
		if (n > 0) {
			used += (size_t)n;
		}
	}
}

// ---------------------------------------------------------------------------
// Layout & view visibility
// ---------------------------------------------------------------------------

static void layout_areas(void) {
	bool kb_visible = keyboard_is_visible(keyboard);
	int height = screen_h - results_top - (kb_visible ? keyboard_h : 0);
	if (height < 80) {
		height = 80;
	}
	lv_obj_set_height(list_box, height);
	lv_obj_set_height(detail_box, height);
}

static void show_keyboard(bool visible) {
	keyboard_set_visible(keyboard, visible);
	layout_areas();
}

static void refresh_clear_button(void) {
	const char *txt = lv_textarea_get_text(field);
	lv_obj_set_hidden(clear_btn, !(txt && txt[0]));
}

static void push_recent(const dict_entry_t *e) {
	if (!e || !e->word[0]) {
		return;
	}
	int found = -1;
	for (int i = 0; i < recent_count; i++) {
		if (strcmp(recents[i].word, e->word) == 0) {
			found = i;
			break;
		}
	}
	dict_entry_t copy = *e;
	if (found >= 0) {
		memmove(&recents[1], &recents[0], (size_t)found * sizeof(dict_entry_t));
	} else {
		int move_n = recent_count < MAX_RECENTS ? recent_count : (MAX_RECENTS - 1);
		if (move_n > 0) {
			memmove(&recents[1], &recents[0], (size_t)move_n * sizeof(dict_entry_t));
		}
		if (recent_count < MAX_RECENTS) {
			recent_count++;
		}
	}
	recents[0] = copy;
}

static void open_detail(const dict_entry_t *e) {
	if (!e || !e->word[0]) {
		return;
	}
	push_recent(e);

	lv_label_set_text(detail_word, e->word);

	if (e->phonetic[0]) {
		char pbuf[80];
		snprintf(pbuf, sizeof(pbuf), "/%s/", e->phonetic);
		lv_label_set_text(detail_phonetic, pbuf);
		lv_obj_set_hidden(detail_phonetic, false);
	} else {
		lv_obj_set_hidden(detail_phonetic, true);
	}

	char tbuf[128];
	format_tags(e->tag, e->oxford, tbuf, sizeof(tbuf));
	if (tbuf[0]) {
		lv_label_set_text(detail_tags, tbuf);
		lv_obj_set_hidden(detail_tags, false);
	} else {
		lv_obj_set_hidden(detail_tags, true);
	}

	lv_label_set_text(detail_trans, e->translation[0] ? e->translation : "-");

	char fbuf[256];
	format_exchange(e->exchange, fbuf, sizeof(fbuf));
	if (fbuf[0]) {
		lv_label_set_text(detail_forms, fbuf);
		lv_obj_set_hidden(detail_forms_hdr, false);
		lv_obj_set_hidden(detail_forms, false);
	} else {
		lv_obj_set_hidden(detail_forms_hdr, true);
		lv_obj_set_hidden(detail_forms, true);
	}

	if (e->definition[0]) {
		lv_label_set_text(detail_def, e->definition);
		lv_obj_set_hidden(detail_def_hdr, false);
		lv_obj_set_hidden(detail_def, false);
	} else {
		lv_obj_set_hidden(detail_def_hdr, true);
		lv_obj_set_hidden(detail_def, true);
	}

	in_detail = true;
	lv_obj_set_hidden(list_box, true);
	lv_obj_set_hidden(empty_label, true);
	lv_obj_set_hidden(detail_box, false);
	show_keyboard(false);
	lv_obj_scroll_to_y(detail_box, 0, LV_ANIM_OFF);
}

static void render_list(const dict_entry_t *items, int count, bool is_recent) {
	showing_recents = is_recent;
	lv_obj_set_hidden(recent_heading, !(is_recent && count > 0));

	for (int i = 0; i < MAX_CANDIDATES; i++) {
		if (i < count) {
			const dict_entry_t *it = &items[i];
			lv_label_set_text(rows[i].word_lbl, it->word);
			if (it->phonetic[0]) {
				char pbuf[72];
				snprintf(pbuf, sizeof(pbuf), "/%s/", it->phonetic);
				lv_label_set_text(rows[i].phonetic_lbl, pbuf);
				lv_obj_set_hidden(rows[i].phonetic_lbl, false);
			} else {
				lv_obj_set_hidden(rows[i].phonetic_lbl, true);
			}
			char mbuf[160];
			first_line(it->translation, mbuf, sizeof(mbuf));
			lv_label_set_text(rows[i].meaning_lbl, mbuf[0] ? mbuf : "-");
			lv_obj_set_hidden(rows[i].btn, false);
		} else {
			lv_obj_set_hidden(rows[i].btn, true);
		}
	}

	if (!dict_db) {
		lv_obj_set_hidden(list_box, true);
		lv_obj_set_hidden(empty_label, true);
		return;
	}

	lv_obj_set_hidden(detail_box, true);
	in_detail = false;

	if (count == 0 && !is_recent) {
		lv_obj_set_hidden(list_box, true);
		lv_obj_set_hidden(empty_label, false);
	} else {
		lv_obj_set_hidden(empty_label, true);
		lv_obj_set_hidden(list_box, false);
		lv_obj_scroll_to_y(list_box, 0, LV_ANIM_OFF);
	}
}

// ---------------------------------------------------------------------------
// SQLite dictionary queries
// ---------------------------------------------------------------------------

static void normalize_query(const char *raw, char *qlow, size_t sz) {
	if (!raw || sz == 0) {
		if (sz > 0) {
			qlow[0] = '\0';
		}
		return;
	}
	while (*raw && isspace((unsigned char)*raw)) {
		raw++;
	}
	size_t n = 0;
	while (raw[n] && n + 1 < sz) {
		qlow[n] = (char)tolower((unsigned char)raw[n]);
		n++;
	}
	while (n > 0 && isspace((unsigned char)qlow[n - 1])) {
		n--;
	}
	qlow[n] = '\0';
}

static void build_prefix_upper(const char *qlow, char *qnext, size_t sz) {
	snprintf(qnext, sz, "%s", qlow);
	size_t len = strlen(qnext);
	for (size_t i = len; i > 0; i--) {
		unsigned char b = (unsigned char)qnext[i - 1];
		if (b < 0xff) {
			qnext[i - 1] = (char)(b + 1);
			qnext[i] = '\0';
			return;
		}
	}
	if (len + 1 < sz) {
		qnext[len] = '\x7f';
		qnext[len + 1] = '\0';
	}
}

static void read_stmt_row(sqlite3_stmt *stmt, dict_entry_t *e) {
	copy_col_text(stmt, 0, e->word, sizeof(e->word));
	copy_col_text(stmt, 1, e->phonetic, sizeof(e->phonetic));
	copy_col_text(stmt, 2, e->translation, sizeof(e->translation));
	copy_col_text(stmt, 3, e->definition, sizeof(e->definition));
	copy_col_text(stmt, 4, e->exchange, sizeof(e->exchange));
	copy_col_text(stmt, 5, e->tag, sizeof(e->tag));
	e->oxford = sqlite3_column_int(stmt, 6);
}

static bool run_query(const char *raw_query) {
	candidate_count = 0;
	if (!dict_db) {
		return false;
	}

	char qlow[64];
	normalize_query(raw_query, qlow, sizeof(qlow));
	if (!qlow[0]) {
		render_list(recents, recent_count, true);
		return false;
	}

	bool exact_found = false;

	// 1) Exact match first (instant B-tree equality lookup)
	const char *sql_exact =
		"SELECT word, phonetic, translation, definition, exchange, tag, oxford "
		"FROM words WHERE wlow = ?1 LIMIT 3;";
	sqlite3_stmt *stmt = NULL;
	if (sqlite3_prepare_v2(dict_db, sql_exact, -1, &stmt, NULL) == SQLITE_OK) {
		sqlite3_bind_text(stmt, 1, qlow, -1, SQLITE_STATIC);
		while (candidate_count < MAX_CANDIDATES && sqlite3_step(stmt) == SQLITE_ROW) {
			read_stmt_row(stmt, &candidates[candidate_count]);
			candidate_count++;
			exact_found = true;
		}
		sqlite3_finalize(stmt);
	}

	// 2) Prefix matches via B-tree range scan (wlow > qlow AND wlow < qnext)
	if (candidate_count < MAX_CANDIDATES) {
		char qnext[68];
		build_prefix_upper(qlow, qnext, sizeof(qnext));
		const char *sql_prefix =
			"SELECT word, phonetic, translation, definition, exchange, tag, oxford "
			"FROM words WHERE wlow > ?1 AND wlow < ?2 ORDER BY wlow ASC LIMIT 24;";
		stmt = NULL;
		if (sqlite3_prepare_v2(dict_db, sql_prefix, -1, &stmt, NULL) == SQLITE_OK) {
			sqlite3_bind_text(stmt, 1, qlow, -1, SQLITE_STATIC);
			sqlite3_bind_text(stmt, 2, qnext, -1, SQLITE_STATIC);
			while (candidate_count < MAX_CANDIDATES && sqlite3_step(stmt) == SQLITE_ROW) {
				dict_entry_t tmp;
				read_stmt_row(stmt, &tmp);
				bool dup = false;
				for (int i = 0; i < candidate_count; i++) {
					if (strcmp(candidates[i].word, tmp.word) == 0) {
						dup = true;
						break;
					}
				}
				if (!dup) {
					candidates[candidate_count++] = tmp;
				}
			}
			sqlite3_finalize(stmt);
		}
	}

	render_list(candidates, candidate_count, false);
	return exact_found;
}

// ---------------------------------------------------------------------------
// Database lifecycle (lazy open on load, close on unload)
// ---------------------------------------------------------------------------

static void dict_db_close(void) {
	if (dict_db) {
		sqlite3_close(dict_db);
		dict_db = NULL;
		malloc_trim(0);
	}
}

static bool dict_db_open(void) {
	dict_db_close();
	if (!gui_card_available()) {
		return false;
	}
	const char *root = storage_sd_root();
	if (!root || !root[0]) {
		return false;
	}

	const char *rel_paths[] = {"dict.db", "Dict/dict.db"};
	char path[512];
	for (size_t i = 0; i < sizeof(rel_paths) / sizeof(rel_paths[0]); i++) {
		snprintf(path, sizeof(path), "%s/%s", root, rel_paths[i]);
		if (sqlite3_open_v2(path, &dict_db, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK) {
			// Verify the expected table exists before trusting the DB file
			sqlite3_stmt *chk = NULL;
			if (sqlite3_prepare_v2(dict_db, "SELECT 1 FROM words LIMIT 1;", -1, &chk, NULL) == SQLITE_OK) {
				sqlite3_finalize(chk);
				sqlite3_exec(dict_db, "PRAGMA cache_size = -512; PRAGMA mmap_size = 0; PRAGMA query_only = ON;",
							 NULL, NULL, NULL);
				return true;
			}
			sqlite3_finalize(chk);
			dict_db_close();
		} else if (dict_db) {
			dict_db_close();
		}
	}
	return false;
}

// ---------------------------------------------------------------------------
// Events & callbacks
// ---------------------------------------------------------------------------

static void debounce_cb(lv_timer_t *timer) {
	lv_timer_pause(timer);
	if (lv_screen_active() == dictpage_screen && dict_db) {
		run_query(lv_textarea_get_text(field));
	}
}

static void field_changed_cb(lv_event_t *e) {
	(void)e;
	refresh_clear_button();
	if (!dict_db) {
		return;
	}
	const char *txt = lv_textarea_get_text(field);
	if (!txt || !txt[0]) {
		lv_timer_pause(debounce_timer);
		render_list(recents, recent_count, true);
		return;
	}
	lv_timer_reset(debounce_timer);
	lv_timer_resume(debounce_timer);
}

static void field_clicked_cb(lv_event_t *e) {
	(void)e;
	if (!dict_db) {
		return;
	}
	if (in_detail) {
		in_detail = false;
		lv_obj_set_hidden(detail_box, true);
		const char *txt = lv_textarea_get_text(field);
		if (txt && txt[0]) {
			run_query(txt);
		} else {
			render_list(recents, recent_count, true);
		}
	}
	show_keyboard(true);
}

static void clear_clicked_cb(lv_event_t *e) {
	(void)e;
	if (player_sheet_drag_active() || switcher_back_drag_active()) {
		return;
	}
	lv_textarea_set_text(field, "");
	refresh_clear_button();
	if (debounce_timer) {
		lv_timer_pause(debounce_timer);
	}
	if (dict_db) {
		render_list(recents, recent_count, true);
		show_keyboard(true);
	}
}

static void kb_search_cb(lv_event_t *e) {
	(void)e;
	if (!dict_db) {
		return;
	}
	if (debounce_timer) {
		lv_timer_pause(debounce_timer);
	}
	bool exact = run_query(lv_textarea_get_text(field));
	if (exact && candidate_count > 0) {
		open_detail(&candidates[0]);
	} else if (candidate_count == 1) {
		open_detail(&candidates[0]);
	} else {
		show_keyboard(false);
	}
}

static void row_clicked_cb(lv_event_t *e) {
	if (player_sheet_drag_active() || switcher_back_drag_active()) {
		return;
	}
	int idx = (int)(intptr_t)lv_event_get_user_data(e);
	const dict_entry_t *arr = showing_recents ? recents : candidates;
	int max_n = showing_recents ? recent_count : candidate_count;
	if (idx >= 0 && idx < max_n) {
		open_detail(&arr[idx]);
	}
}

static bool dict_back_stays(void) { return in_detail; }

static bool dict_back_guard(void) {
	if (!in_detail) {
		return false;
	}
	in_detail = false;
	lv_obj_set_hidden(detail_box, true);
	const char *txt = lv_textarea_get_text(field);
	if (txt && txt[0]) {
		render_list(candidates, candidate_count, false);
	} else {
		render_list(recents, recent_count, true);
	}
	show_keyboard(false);
	return true;
}

static void screen_loaded_cb(lv_event_t *e) {
	(void)e;
	in_detail = false;
	lv_obj_set_hidden(detail_box, true);

	if (!dict_db_open()) {
		lv_obj_set_hidden(field, true);
		lv_obj_set_hidden(clear_btn, true);
		lv_obj_set_hidden(list_box, true);
		lv_obj_set_hidden(empty_label, true);
		lv_obj_set_hidden(no_db_box, false);
		keyboard_set_visible(keyboard, false);
		return;
	}

	lv_obj_set_hidden(no_db_box, true);
	lv_obj_set_hidden(field, false);
	refresh_clear_button();

	const char *txt = lv_textarea_get_text(field);
	if (txt && txt[0]) {
		run_query(txt);
	} else {
		render_list(recents, recent_count, true);
	}
	show_keyboard(true);
}

static void screen_unloaded_cb(lv_event_t *e) {
	(void)e;
	if (debounce_timer) {
		lv_timer_pause(debounce_timer);
	}
	dict_db_close();
}

static void refresh_theme(void) {
	if (detail_phonetic) {
		lv_obj_set_style_text_color(detail_phonetic, theme()->accent, 0);
	}
	if (detail_tags) {
		lv_obj_set_style_text_color(detail_tags, theme()->accent, 0);
	}
}

// ---------------------------------------------------------------------------
// Screen initialization
// ---------------------------------------------------------------------------

void dictpage_init(gui_config_t *cfg) {
	dictpage_screen = lv_obj_create(NULL);
	lv_obj_add_style(dictpage_screen, &theme_style_screen, 0);
	settingsrow_title(dictpage_screen, cfg, "dictionary");

	int top = settingsrow_content_top(cfg);
	int pad = cfg->padding;
	int usable_w = cfg->screen_width - 2 * pad;
	screen_h = cfg->screen_height;
	keyboard_h = 316;
	results_top = top + 62 + 10;

	// Search input field
	field = lv_textarea_create(dictpage_screen);
	lv_textarea_set_one_line(field, true);
	lv_textarea_set_placeholder_text(field, tr("dict_placeholder"));
	lv_obj_set_size(field, usable_w, 62);
	lv_obj_set_scrollbar_mode(field, LV_SCROLLBAR_MODE_OFF);
	lv_obj_align(field, LV_ALIGN_TOP_LEFT, pad, top);
	lv_obj_add_style(field, &theme_style_card, 0);
	lv_obj_set_style_radius(field, 12, 0);
	lv_obj_set_style_border_width(field, 0, 0);
	lv_obj_set_style_shadow_width(field, 0, 0);
	lv_obj_set_style_pad_all(field, 14, 0);
	lv_obj_set_style_pad_right(field, 60, 0);
	lv_obj_set_style_text_font(field, &font_ui_24, 0);
	lv_obj_add_event_cb(field, field_changed_cb, LV_EVENT_VALUE_CHANGED, NULL);
	lv_obj_add_event_cb(field, field_clicked_cb, LV_EVENT_CLICKED, NULL);
	keyboard_style_caret(field);

	// Clear button
	clear_btn = lv_btn_create(dictpage_screen);
	lv_obj_set_size(clear_btn, 56, 56);
	lv_obj_align(clear_btn, LV_ALIGN_TOP_RIGHT, -pad - 4, top + (62 - 56) / 2);
	lv_obj_set_style_bg_opa(clear_btn, LV_OPA_TRANSP, 0);
	lv_obj_set_style_shadow_width(clear_btn, 0, 0);
	lv_obj_set_style_border_width(clear_btn, 0, 0);
	lv_obj_set_style_pad_all(clear_btn, 0, 0);
	lv_obj_set_hidden(clear_btn, true);
	lv_obj_add_event_cb(clear_btn, clear_clicked_cb, LV_EVENT_CLICKED, NULL);

	lv_obj_t *clear_icon = lv_image_create(clear_btn);
	lv_image_set_src(clear_icon, &icon_clear);
	lv_obj_add_style(clear_icon, &theme_style_icon, 0);
	lv_obj_set_style_image_opa(clear_icon, LV_OPA_70, 0);
	lv_obj_center(clear_icon);

	// Scrollable candidate / recent list
	list_box = lv_obj_create(dictpage_screen);
	lv_obj_set_width(list_box, cfg->screen_width);
	lv_obj_align(list_box, LV_ALIGN_TOP_LEFT, 0, results_top);
	lv_obj_set_style_bg_opa(list_box, 0, 0);
	lv_obj_set_style_border_width(list_box, 0, 0);
	lv_obj_set_style_radius(list_box, 0, 0);
	lv_obj_set_style_pad_hor(list_box, pad, 0);
	lv_obj_set_style_pad_top(list_box, 0, 0);
	lv_obj_set_style_pad_bottom(list_box, 12, 0);
	lv_obj_set_style_pad_row(list_box, 8, 0);
	lv_obj_set_flex_flow(list_box, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_scroll_dir(list_box, LV_DIR_VER);
	lv_obj_set_scrollbar_mode(list_box, LV_SCROLLBAR_MODE_AUTO);
	lv_obj_set_event_bubble(list_box, true);

	recent_heading = lv_label_create(list_box);
	lv_label_set_text(recent_heading, tr("dict_recent"));
	lv_obj_add_style(recent_heading, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(recent_heading, &font_ui_18, 0);
	lv_obj_set_style_pad_left(recent_heading, 4, 0);
	lv_obj_set_hidden(recent_heading, true);

	for (int i = 0; i < MAX_CANDIDATES; i++) {
		lv_obj_t *btn = lv_btn_create(list_box);
		lv_obj_set_size(btn, lv_pct(100), ROW_HEIGHT);
		lv_obj_add_style(btn, &theme_style_card, 0);
		lv_obj_add_style(btn, &theme_style_card_pressed, LV_STATE_PRESSED);
		lv_obj_set_style_radius(btn, 12, 0);
		lv_obj_set_style_border_width(btn, 0, 0);
		lv_obj_set_style_shadow_width(btn, 0, 0);
		lv_obj_set_style_pad_hor(btn, 16, 0);
		lv_obj_set_style_pad_ver(btn, 10, 0);
		lv_obj_set_style_pad_row(btn, 2, 0);
		lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_COLUMN);
		lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
		lv_obj_set_scrollable(btn, false);
		lv_obj_set_event_bubble(btn, true);
		lv_obj_add_event_cb(btn, row_clicked_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
		lv_obj_set_hidden(btn, true);

		lv_obj_t *top_row = lv_obj_create(btn);
		lv_obj_remove_style_all(top_row);
		lv_obj_set_size(top_row, lv_pct(100), LV_SIZE_CONTENT);
		lv_obj_set_flex_flow(top_row, LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(top_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
		lv_obj_set_style_pad_column(top_row, 10, 0);
		lv_obj_set_scrollable(top_row, false);
		lv_obj_set_clickable(top_row, false);

		lv_obj_t *wlbl = lv_label_create(top_row);
		lv_obj_add_style(wlbl, &theme_style_text, 0);
		lv_obj_set_style_text_font(wlbl, &font_ui_22_bold, 0);
		lv_label_set_long_mode(wlbl, LV_LABEL_LONG_DOT);
		lv_obj_set_style_max_width(wlbl, usable_w - 140, 0);

		lv_obj_t *plbl = lv_label_create(top_row);
		lv_obj_add_style(plbl, &theme_style_text_dim, 0);
		lv_obj_set_style_text_font(plbl, &font_ui_16, 0);
		lv_label_set_long_mode(plbl, LV_LABEL_LONG_CLIP);

		lv_obj_t *mlbl = lv_label_create(btn);
		lv_obj_set_width(mlbl, lv_pct(100));
		lv_obj_add_style(mlbl, &theme_style_text_dim, 0);
		lv_obj_set_style_text_font(mlbl, &font_ui_18, 0);
		lv_label_set_long_mode(mlbl, LV_LABEL_LONG_DOT);

		rows[i] = (cand_row_t){btn, wlbl, plbl, mlbl};
	}

	// Empty search label
	empty_label = lv_label_create(dictpage_screen);
	lv_label_set_text(empty_label, tr("dict_no_results"));
	lv_obj_add_style(empty_label, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(empty_label, &font_ui_24, 0);
	lv_obj_align(empty_label, LV_ALIGN_TOP_LEFT, pad, results_top + 16);
	lv_obj_set_hidden(empty_label, true);

	// Word detail scroll card
	detail_box = lv_obj_create(dictpage_screen);
	lv_obj_set_width(detail_box, cfg->screen_width);
	lv_obj_align(detail_box, LV_ALIGN_TOP_LEFT, 0, results_top);
	lv_obj_set_style_bg_opa(detail_box, 0, 0);
	lv_obj_set_style_border_width(detail_box, 0, 0);
	lv_obj_set_style_radius(detail_box, 0, 0);
	lv_obj_set_style_pad_hor(detail_box, pad, 0);
	lv_obj_set_style_pad_top(detail_box, 0, 0);
	lv_obj_set_style_pad_bottom(detail_box, 18, 0);
	lv_obj_set_scroll_dir(detail_box, LV_DIR_VER);
	lv_obj_set_scrollbar_mode(detail_box, LV_SCROLLBAR_MODE_AUTO);
	lv_obj_set_hidden(detail_box, true);

	lv_obj_t *card = lv_obj_create(detail_box);
	lv_obj_set_width(card, usable_w);
	lv_obj_set_height(card, LV_SIZE_CONTENT);
	lv_obj_add_style(card, &theme_style_card, 0);
	lv_obj_set_style_radius(card, 16, 0);
	lv_obj_set_style_border_width(card, 0, 0);
	lv_obj_set_style_shadow_width(card, 0, 0);
	lv_obj_set_style_pad_all(card, 20, 0);
	lv_obj_set_style_pad_row(card, 10, 0);
	lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_scrollable(card, false);
	lv_obj_set_event_bubble(card, true);

	detail_word = lv_label_create(card);
	lv_obj_set_width(detail_word, lv_pct(100));
	lv_label_set_long_mode(detail_word, LV_LABEL_LONG_WRAP);
	lv_obj_add_style(detail_word, &theme_style_text, 0);
	lv_obj_set_style_text_font(detail_word, &font_ui_32, 0);

	detail_phonetic = lv_label_create(card);
	lv_obj_set_width(detail_phonetic, lv_pct(100));
	lv_label_set_long_mode(detail_phonetic, LV_LABEL_LONG_WRAP);
	lv_obj_set_style_text_font(detail_phonetic, &font_ui_20, 0);
	lv_obj_set_style_text_color(detail_phonetic, theme()->accent, 0);

	detail_tags = lv_label_create(card);
	lv_obj_set_width(detail_tags, lv_pct(100));
	lv_label_set_long_mode(detail_tags, LV_LABEL_LONG_WRAP);
	lv_obj_set_style_text_font(detail_tags, &font_ui_16, 0);
	lv_obj_set_style_text_color(detail_tags, theme()->accent, 0);

	detail_trans = lv_label_create(card);
	lv_obj_set_width(detail_trans, lv_pct(100));
	lv_label_set_long_mode(detail_trans, LV_LABEL_LONG_WRAP);
	lv_obj_add_style(detail_trans, &theme_style_text, 0);
	lv_obj_set_style_text_font(detail_trans, &font_ui_24, 0);
	lv_obj_set_style_pad_top(detail_trans, 4, 0);

	detail_forms_hdr = lv_label_create(card);
	lv_label_set_text(detail_forms_hdr, tr("dict_forms"));
	lv_obj_add_style(detail_forms_hdr, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(detail_forms_hdr, &font_ui_16, 0);
	lv_obj_set_style_pad_top(detail_forms_hdr, 8, 0);

	detail_forms = lv_label_create(card);
	lv_obj_set_width(detail_forms, lv_pct(100));
	lv_label_set_long_mode(detail_forms, LV_LABEL_LONG_WRAP);
	lv_obj_add_style(detail_forms, &theme_style_text, 0);
	lv_obj_set_style_text_font(detail_forms, &font_ui_18, 0);

	detail_def_hdr = lv_label_create(card);
	lv_label_set_text(detail_def_hdr, tr("dict_en_def"));
	lv_obj_add_style(detail_def_hdr, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(detail_def_hdr, &font_ui_16, 0);
	lv_obj_set_style_pad_top(detail_def_hdr, 8, 0);

	detail_def = lv_label_create(card);
	lv_obj_set_width(detail_def, lv_pct(100));
	lv_label_set_long_mode(detail_def, LV_LABEL_LONG_WRAP);
	lv_obj_add_style(detail_def, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(detail_def, &font_ui_18, 0);

	// Missing DB help card
	no_db_box = lv_obj_create(dictpage_screen);
	lv_obj_set_width(no_db_box, usable_w);
	lv_obj_set_height(no_db_box, LV_SIZE_CONTENT);
	lv_obj_align(no_db_box, LV_ALIGN_CENTER, 0, top / 2);
	lv_obj_add_style(no_db_box, &theme_style_card, 0);
	lv_obj_set_style_radius(no_db_box, 16, 0);
	lv_obj_set_style_border_width(no_db_box, 0, 0);
	lv_obj_set_style_shadow_width(no_db_box, 0, 0);
	lv_obj_set_style_pad_all(no_db_box, 24, 0);
	lv_obj_set_style_pad_row(no_db_box, 16, 0);
	lv_obj_set_flex_flow(no_db_box, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(no_db_box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_hidden(no_db_box, true);

	lv_obj_t *sd_ic = lv_image_create(no_db_box);
	lv_image_set_src(sd_ic, &icon_sd_card);
	lv_obj_add_style(sd_ic, &theme_style_icon, 0);

	no_db_label = lv_label_create(no_db_box);
	lv_obj_set_width(no_db_label, lv_pct(100));
	lv_label_set_text(no_db_label, tr("dict_no_db"));
	lv_label_set_long_mode(no_db_label, LV_LABEL_LONG_WRAP);
	lv_obj_add_style(no_db_label, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(no_db_label, &font_ui_22, 0);
	lv_obj_set_style_text_align(no_db_label, LV_TEXT_ALIGN_CENTER, 0);

	keyboard = keyboard_create(dictpage_screen, cfg->screen_width, keyboard_h, field, &icon_search, NULL, kb_search_cb,
							   NULL);
	layout_areas();

	debounce_timer = lv_timer_create(debounce_cb, SEARCH_DEBOUNCE_MS, NULL);
	lv_timer_pause(debounce_timer);

	theme_register_refresh(refresh_theme);
	switcher_set_back_guard(dictpage_screen, dict_back_guard);
	switcher_set_back_guard_peek(dictpage_screen, dict_back_stays);
	lv_obj_add_event_cb(dictpage_screen, screen_loaded_cb, LV_EVENT_SCREEN_LOADED, NULL);
	lv_obj_add_event_cb(dictpage_screen, screen_unloaded_cb, LV_EVENT_SCREEN_UNLOADED, NULL);
	switcher_attach_back_gesture(dictpage_screen);
	switcher_attach_back_gesture(list_box);
	switcher_attach_back_gesture(detail_box);
	player_sheet_attach_drag(dictpage_screen, true);
}
