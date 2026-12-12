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
#define MAX_RECENTS 20
#define MAX_SAVED_WORDS 200
#define MAX_LIST_ROWS 48
#define MAX_BADGES 8
#define SEARCH_DEBOUNCE_MS 60
#define ROW_HEIGHT 82
#define TAB_BAR_H 42

typedef enum {
	TAB_SEARCH = 0,
	TAB_SAVED,
	TAB_HISTORY,
	TAB_COUNT,
} dict_tab_t;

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

static char saved_words[MAX_SAVED_WORDS][64];
static int saved_word_count = 0;
static dict_entry_t saved_entries[MAX_LIST_ROWS];
static int saved_entry_count = 0;

static dict_tab_t current_tab = TAB_SEARCH;
static bool in_detail = false;
static dict_entry_t detail_entry;
static int detail_index = -1;

static lv_obj_t *field;
static lv_obj_t *clear_btn;
static keyboard_t *keyboard;

static lv_obj_t *tab_bar;
static lv_obj_t *tab_btns[TAB_COUNT];
static lv_obj_t *tab_lbls[TAB_COUNT];

static lv_obj_t *list_box;
static cand_row_t rows[MAX_LIST_ROWS];
static lv_obj_t *empty_label;

static lv_obj_t *detail_box;
static lv_obj_t *detail_word;
static lv_obj_t *star_btn;
static lv_obj_t *star_icon;
static lv_obj_t *phonetic_pill;
static lv_obj_t *detail_phonetic;
static lv_obj_t *badge_row;
static lv_obj_t *badge_pills[MAX_BADGES];
static lv_obj_t *badge_lbls[MAX_BADGES];
static lv_obj_t *div_trans;
static lv_obj_t *detail_trans;
static lv_obj_t *forms_card;
static lv_obj_t *detail_forms_hdr;
static lv_obj_t *detail_forms;
static lv_obj_t *div_def;
static lv_obj_t *detail_def_hdr;
static lv_obj_t *detail_def;
static lv_obj_t *detail_prev_btn;
static lv_obj_t *detail_next_btn;

static lv_obj_t *no_db_box;
static lv_obj_t *no_db_label;

static lv_timer_t *debounce_timer;
static int results_top;
static int content_top;
static int screen_h;
static int keyboard_h;

// ---------------------------------------------------------------------------
// Formatting & lookup helpers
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

static void read_stmt_row(sqlite3_stmt *stmt, dict_entry_t *e) {
	copy_col_text(stmt, 0, e->word, sizeof(e->word));
	copy_col_text(stmt, 1, e->phonetic, sizeof(e->phonetic));
	copy_col_text(stmt, 2, e->translation, sizeof(e->translation));
	copy_col_text(stmt, 3, e->definition, sizeof(e->definition));
	copy_col_text(stmt, 4, e->exchange, sizeof(e->exchange));
	copy_col_text(stmt, 5, e->tag, sizeof(e->tag));
	e->oxford = sqlite3_column_int(stmt, 6);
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

// ---------------------------------------------------------------------------
// Persistent wordbook (.sonix_wordbook.txt on microSD)
// ---------------------------------------------------------------------------

static int saved_find_idx(const char *word) {
	if (!word || !word[0]) {
		return -1;
	}
	for (int i = 0; i < saved_word_count; i++) {
		if (strcmp(saved_words[i], word) == 0) {
			return i;
		}
	}
	return -1;
}

static void wordbook_path(char *buf, size_t sz) {
	const char *root = storage_sd_root();
	snprintf(buf, sz, "%s/.sonix_wordbook.txt", (root && root[0]) ? root : ".");
}

static void wordbook_load(void) {
	saved_word_count = 0;
	if (!gui_card_available()) {
		return;
	}
	char path[512];
	wordbook_path(path, sizeof(path));
	FILE *f = fopen(path, "r");
	if (!f) {
		return;
	}
	char line[128];
	while (saved_word_count < MAX_SAVED_WORDS && fgets(line, sizeof(line), f)) {
		size_t len = strlen(line);
		while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r' || line[len - 1] == ' ')) {
			line[--len] = '\0';
		}
		if (len > 0 && len < sizeof(saved_words[0]) && saved_find_idx(line) < 0) {
			snprintf(saved_words[saved_word_count++], sizeof(saved_words[0]), "%s", line);
		}
	}
	fclose(f);
}

static void wordbook_save(void) {
	if (!gui_card_available() || !storage_sd_writable()) {
		return;
	}
	char path[512];
	wordbook_path(path, sizeof(path));
	FILE *f = fopen(path, "w");
	if (!f) {
		return;
	}
	for (int i = 0; i < saved_word_count; i++) {
		fprintf(f, "%s\n", saved_words[i]);
	}
	fclose(f);
}

static bool lookup_exact_word(const char *word, dict_entry_t *out) {
	if (!dict_db || !word || !word[0]) {
		return false;
	}
	char qlow[64];
	normalize_query(word, qlow, sizeof(qlow));
	const char *sql =
		"SELECT word, phonetic, translation, definition, exchange, tag, oxford "
		"FROM words WHERE wlow = ?1 LIMIT 5;";
	sqlite3_stmt *stmt = NULL;
	bool found = false;
	if (sqlite3_prepare_v2(dict_db, sql, -1, &stmt, NULL) == SQLITE_OK) {
		sqlite3_bind_text(stmt, 1, qlow, -1, SQLITE_STATIC);
		while (sqlite3_step(stmt) == SQLITE_ROW) {
			dict_entry_t tmp;
			read_stmt_row(stmt, &tmp);
			if (!found) {
				*out = tmp;
				found = true;
			}
			if (strcmp(tmp.word, word) == 0) {
				*out = tmp;
				found = true;
				break;
			}
		}
		sqlite3_finalize(stmt);
	}
	return found;
}

static void refresh_saved_entries(void) {
	saved_entry_count = 0;
	for (int i = 0; i < saved_word_count && saved_entry_count < MAX_LIST_ROWS; i++) {
		if (!lookup_exact_word(saved_words[i], &saved_entries[saved_entry_count])) {
			memset(&saved_entries[saved_entry_count], 0, sizeof(dict_entry_t));
			snprintf(saved_entries[saved_entry_count].word, sizeof(saved_entries[0].word), "%s", saved_words[i]);
		}
		saved_entry_count++;
	}
}

static void paint_star_btn(const char *word) {
	bool starred = saved_find_idx(word) >= 0;
	lv_image_set_src(star_icon, starred ? &icon_star_filled : &icon_star);
	lv_obj_set_style_image_recolor(star_icon, starred ? lv_color_hex(0xF5A623) : theme()->text_secondary, 0);
	lv_obj_set_style_image_recolor_opa(star_icon, LV_OPA_COVER, 0);
}

// ---------------------------------------------------------------------------
// UI layout & rendering
// ---------------------------------------------------------------------------

static void paint_tabs(void) {
	const theme_palette_t *t = theme();
	for (int i = 0; i < TAB_COUNT; i++) {
		bool on = (dict_tab_t)i == current_tab;
		lv_obj_set_style_bg_color(tab_btns[i], on ? t->accent : t->surface_pressed, 0);
		lv_obj_set_style_text_color(tab_lbls[i], on ? lv_color_white() : t->text_primary, 0);
	}
}

static void layout_areas(void) {
	bool kb_visible = keyboard_is_visible(keyboard);
	int height = screen_h - content_top - (kb_visible ? keyboard_h : 0);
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

static const dict_entry_t *active_list(int *count_out) {
	switch (current_tab) {
	case TAB_SAVED:
		*count_out = saved_entry_count;
		return saved_entries;
	case TAB_HISTORY:
		*count_out = recent_count;
		return recents;
	default:
		*count_out = candidate_count;
		return candidates;
	}
}

static void populate_badges(const char *tag, int oxford) {
	static const struct {
		const char *key;
		const char *label;
		uint32_t hex;
	} MAP[] = {
		{"zk", "中考", 0x26A269},
		{"gk", "高考", 0xE05A47},
		{"cet4", "四级", 0x3584E4},
		{"cet6", "六级", 0x6246EA},
		{"ky", "考研", 0x9141AC},
		{"ielts", "雅思", 0xD48806},
		{"toefl", "托福", 0xE66100},
		{"gre", "GRE", 0xC01C28},
	};

	int n = 0;
	if (oxford > 0 && n < MAX_BADGES) {
		lv_label_set_text(badge_lbls[n], "牛津核心");
		lv_obj_set_style_bg_color(badge_pills[n], lv_color_hex(0x2EC27E), 0);
		lv_obj_set_hidden(badge_pills[n], false);
		n++;
	}

	if (tag && tag[0]) {
		char tmp[64];
		snprintf(tmp, sizeof(tmp), "%s", tag);
		char *save = NULL;
		for (char *tok = strtok_r(tmp, " ", &save); tok && n < MAX_BADGES; tok = strtok_r(NULL, " ", &save)) {
			for (size_t i = 0; i < sizeof(MAP) / sizeof(MAP[0]); i++) {
				if (strcmp(tok, MAP[i].key) == 0) {
					lv_label_set_text(badge_lbls[n], MAP[i].label);
					lv_obj_set_style_bg_color(badge_pills[n], lv_color_hex(MAP[i].hex), 0);
					lv_obj_set_hidden(badge_pills[n], false);
					n++;
					break;
				}
			}
		}
	}

	for (int i = n; i < MAX_BADGES; i++) {
		lv_obj_set_hidden(badge_pills[i], true);
	}
	lv_obj_set_hidden(badge_row, n == 0);
}

static void open_detail(const dict_entry_t *e, int idx_in_list) {
	if (!e || !e->word[0]) {
		return;
	}
	detail_entry = *e;
	detail_index = idx_in_list;
	if (current_tab != TAB_HISTORY) {
		push_recent(e);
	}

	lv_label_set_text(detail_word, e->word);
	paint_star_btn(e->word);

	if (e->phonetic[0]) {
		char pbuf[80];
		snprintf(pbuf, sizeof(pbuf), "/%s/", e->phonetic);
		lv_label_set_text(detail_phonetic, pbuf);
		lv_obj_set_hidden(phonetic_pill, false);
	} else {
		lv_obj_set_hidden(phonetic_pill, true);
	}

	populate_badges(e->tag, e->oxford);

	lv_label_set_text(detail_trans, e->translation[0] ? e->translation : "-");

	char fbuf[256];
	format_exchange(e->exchange, fbuf, sizeof(fbuf));
	if (fbuf[0]) {
		lv_label_set_text(detail_forms, fbuf);
		lv_obj_set_hidden(forms_card, false);
	} else {
		lv_obj_set_hidden(forms_card, true);
	}

	if (e->definition[0]) {
		lv_label_set_text(detail_def, e->definition);
		lv_obj_set_hidden(div_def, false);
		lv_obj_set_hidden(detail_def_hdr, false);
		lv_obj_set_hidden(detail_def, false);
	} else {
		lv_obj_set_hidden(div_def, true);
		lv_obj_set_hidden(detail_def_hdr, true);
		lv_obj_set_hidden(detail_def, true);
	}

	int list_cnt = 0;
	active_list(&list_cnt);
	bool has_prev = idx_in_list > 0;
	bool has_next = idx_in_list >= 0 && idx_in_list + 1 < list_cnt;
	lv_obj_set_style_opa(detail_prev_btn, has_prev ? LV_OPA_COVER : LV_OPA_40, 0);
	lv_obj_set_clickable(detail_prev_btn, has_prev);
	lv_obj_set_style_opa(detail_next_btn, has_next ? LV_OPA_COVER : LV_OPA_40, 0);
	lv_obj_set_clickable(detail_next_btn, has_next);

	in_detail = true;
	lv_obj_set_hidden(list_box, true);
	lv_obj_set_hidden(empty_label, true);
	lv_obj_set_hidden(detail_box, false);
	show_keyboard(false);
	lv_obj_scroll_to_y(detail_box, 0, LV_ANIM_OFF);
}

static void render_current_tab(void) {
	int count = 0;
	const dict_entry_t *items = active_list(&count);
	if (count > MAX_LIST_ROWS) {
		count = MAX_LIST_ROWS;
	}

	for (int i = 0; i < MAX_LIST_ROWS; i++) {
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

	if (count == 0) {
		lv_obj_set_hidden(list_box, true);
		if (current_tab == TAB_SAVED) {
			lv_label_set_text(empty_label, tr("dict_saved_empty"));
		} else if (current_tab == TAB_HISTORY) {
			lv_label_set_text(empty_label, tr("dict_history_empty"));
		} else {
			const char *q = lv_textarea_get_text(field);
			lv_label_set_text(empty_label, (q && q[0]) ? tr("dict_no_results") : tr("dict_placeholder"));
		}
		lv_obj_set_hidden(empty_label, false);
	} else {
		lv_obj_set_hidden(empty_label, true);
		lv_obj_set_hidden(list_box, false);
		lv_obj_scroll_to_y(list_box, 0, LV_ANIM_OFF);
	}
}

// ---------------------------------------------------------------------------
// 3-stage smart SQLite search (exact -> core/exam -> all fallback)
// ---------------------------------------------------------------------------

static void collect_rows(sqlite3_stmt *stmt) {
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
}

static bool run_query(const char *raw_query) {
	candidate_count = 0;
	if (!dict_db) {
		return false;
	}

	char qlow[64];
	normalize_query(raw_query, qlow, sizeof(qlow));
	if (!qlow[0]) {
		if (current_tab == TAB_SEARCH) {
			render_current_tab();
		}
		return false;
	}

	bool exact_found = false;
	const char *sql_exact =
		"SELECT word, phonetic, translation, definition, exchange, tag, oxford "
		"FROM words WHERE wlow = ?1 LIMIT 3;";
	sqlite3_stmt *stmt = NULL;
	if (sqlite3_prepare_v2(dict_db, sql_exact, -1, &stmt, NULL) == SQLITE_OK) {
		sqlite3_bind_text(stmt, 1, qlow, -1, SQLITE_STATIC);
		while (candidate_count < MAX_CANDIDATES && sqlite3_step(stmt) == SQLITE_ROW) {
			read_stmt_row(stmt, &candidates[candidate_count++]);
			exact_found = true;
		}
		sqlite3_finalize(stmt);
	}

	char qnext[68];
	build_prefix_upper(qlow, qnext, sizeof(qnext));

	// Stage 2: Common & exam words first via partial index idx_words_core_wlow
	if (candidate_count < MAX_CANDIDATES) {
		const char *sql_core =
			"SELECT word, phonetic, translation, definition, exchange, tag, oxford "
			"FROM words WHERE wlow > ?1 AND wlow < ?2 "
			"AND (frq > 0 OR oxford > 0 OR collins > 0 OR tag != '') "
			"ORDER BY wlow ASC LIMIT 24;";
		stmt = NULL;
		if (sqlite3_prepare_v2(dict_db, sql_core, -1, &stmt, NULL) == SQLITE_OK) {
			sqlite3_bind_text(stmt, 1, qlow, -1, SQLITE_STATIC);
			sqlite3_bind_text(stmt, 2, qnext, -1, SQLITE_STATIC);
			collect_rows(stmt);
			sqlite3_finalize(stmt);
		}
	}

	// Stage 3: Fallback to full index for rare words
	if (candidate_count < MAX_CANDIDATES) {
		const char *sql_all =
			"SELECT word, phonetic, translation, definition, exchange, tag, oxford "
			"FROM words WHERE wlow > ?1 AND wlow < ?2 ORDER BY wlow ASC LIMIT 24;";
		stmt = NULL;
		if (sqlite3_prepare_v2(dict_db, sql_all, -1, &stmt, NULL) == SQLITE_OK) {
			sqlite3_bind_text(stmt, 1, qlow, -1, SQLITE_STATIC);
			sqlite3_bind_text(stmt, 2, qnext, -1, SQLITE_STATIC);
			collect_rows(stmt);
			sqlite3_finalize(stmt);
		}
	}

	if (current_tab == TAB_SEARCH) {
		render_current_tab();
	}
	return exact_found;
}

// ---------------------------------------------------------------------------
// Database lifecycle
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
// Callbacks
// ---------------------------------------------------------------------------

static void debounce_cb(lv_timer_t *timer) {
	lv_timer_pause(timer);
	if (lv_screen_active() == dictpage_screen && dict_db && current_tab == TAB_SEARCH) {
		run_query(lv_textarea_get_text(field));
	}
}

static void field_changed_cb(lv_event_t *e) {
	(void)e;
	refresh_clear_button();
	if (!dict_db) {
		return;
	}
	if (current_tab != TAB_SEARCH) {
		current_tab = TAB_SEARCH;
		paint_tabs();
	}
	const char *txt = lv_textarea_get_text(field);
	if (!txt || !txt[0]) {
		lv_timer_pause(debounce_timer);
		candidate_count = 0;
		render_current_tab();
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
	current_tab = TAB_SEARCH;
	paint_tabs();
	if (in_detail) {
		in_detail = false;
		lv_obj_set_hidden(detail_box, true);
		const char *txt = lv_textarea_get_text(field);
		if (txt && txt[0]) {
			run_query(txt);
		} else {
			render_current_tab();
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
	candidate_count = 0;
	current_tab = TAB_SEARCH;
	paint_tabs();
	if (dict_db) {
		render_current_tab();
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
	current_tab = TAB_SEARCH;
	paint_tabs();
	bool exact = run_query(lv_textarea_get_text(field));
	if (exact && candidate_count > 0) {
		open_detail(&candidates[0], 0);
	} else if (candidate_count == 1) {
		open_detail(&candidates[0], 0);
	} else {
		show_keyboard(false);
	}
}

static void tab_clicked_cb(lv_event_t *e) {
	if (player_sheet_drag_active() || switcher_back_drag_active()) {
		return;
	}
	dict_tab_t t = (dict_tab_t)(intptr_t)lv_event_get_user_data(e);
	if (t == current_tab && !in_detail) {
		return;
	}
	current_tab = t;
	paint_tabs();
	if (t == TAB_SAVED) {
		refresh_saved_entries();
		render_current_tab();
		show_keyboard(false);
	} else if (t == TAB_HISTORY) {
		render_current_tab();
		show_keyboard(false);
	} else {
		const char *txt = lv_textarea_get_text(field);
		if (txt && txt[0]) {
			run_query(txt);
		} else {
			render_current_tab();
		}
		show_keyboard(true);
	}
}

static void row_clicked_cb(lv_event_t *e) {
	if (player_sheet_drag_active() || switcher_back_drag_active()) {
		return;
	}
	int idx = (int)(intptr_t)lv_event_get_user_data(e);
	int cnt = 0;
	const dict_entry_t *items = active_list(&cnt);
	if (idx >= 0 && idx < cnt) {
		open_detail(&items[idx], idx);
	}
}

static void list_scroll_begin_cb(lv_event_t *e) {
	(void)e;
	if (keyboard_is_visible(keyboard)) {
		show_keyboard(false);
	}
}

static void star_clicked_cb(lv_event_t *e) {
	(void)e;
	if (player_sheet_drag_active() || switcher_back_drag_active() || !detail_entry.word[0]) {
		return;
	}
	int idx = saved_find_idx(detail_entry.word);
	if (idx >= 0) {
		memmove(&saved_words[idx], &saved_words[idx + 1], (size_t)(saved_word_count - idx - 1) * sizeof(saved_words[0]));
		saved_word_count--;
	} else {
		if (saved_word_count == MAX_SAVED_WORDS) {
			saved_word_count--;
		}
		if (saved_word_count > 0) {
			memmove(&saved_words[1], &saved_words[0], (size_t)saved_word_count * sizeof(saved_words[0]));
		}
		snprintf(saved_words[0], sizeof(saved_words[0]), "%s", detail_entry.word);
		saved_word_count++;
	}
	wordbook_save();
	paint_star_btn(detail_entry.word);
}

static void detail_nav_cb(lv_event_t *e) {
	if (player_sheet_drag_active() || switcher_back_drag_active()) {
		return;
	}
	int delta = (int)(intptr_t)lv_event_get_user_data(e);
	int cnt = 0;
	const dict_entry_t *items = active_list(&cnt);
	int target = detail_index + delta;
	if (target >= 0 && target < cnt) {
		open_detail(&items[target], target);
	}
}

static bool dict_back_stays(void) { return in_detail; }

static bool dict_back_guard(void) {
	if (!in_detail) {
		return false;
	}
	in_detail = false;
	lv_obj_set_hidden(detail_box, true);
	if (current_tab == TAB_SAVED) {
		refresh_saved_entries();
	}
	render_current_tab();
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
		lv_obj_set_hidden(tab_bar, true);
		lv_obj_set_hidden(list_box, true);
		lv_obj_set_hidden(empty_label, true);
		lv_obj_set_hidden(no_db_box, false);
		keyboard_set_visible(keyboard, false);
		return;
	}

	wordbook_load();
	lv_obj_set_hidden(no_db_box, true);
	lv_obj_set_hidden(field, false);
	lv_obj_set_hidden(tab_bar, false);
	refresh_clear_button();
	paint_tabs();

	if (current_tab == TAB_SAVED) {
		refresh_saved_entries();
		render_current_tab();
		show_keyboard(false);
	} else if (current_tab == TAB_HISTORY) {
		render_current_tab();
		show_keyboard(false);
	} else {
		const char *txt = lv_textarea_get_text(field);
		if (txt && txt[0]) {
			run_query(txt);
		} else {
			render_current_tab();
		}
		show_keyboard(true);
	}
}

static void screen_unloaded_cb(lv_event_t *e) {
	(void)e;
	if (debounce_timer) {
		lv_timer_pause(debounce_timer);
	}
	dict_db_close();
}

static void refresh_theme(void) {
	const theme_palette_t *t = theme();
	paint_tabs();
	if (phonetic_pill) {
		lv_obj_set_style_bg_color(phonetic_pill, t->accent, 0);
	}
	if (detail_phonetic) {
		lv_obj_set_style_text_color(detail_phonetic, t->accent, 0);
	}
	if (div_trans) {
		lv_obj_set_style_bg_color(div_trans, t->text_secondary, 0);
	}
	if (div_def) {
		lv_obj_set_style_bg_color(div_def, t->text_secondary, 0);
	}
	if (forms_card) {
		lv_obj_set_style_bg_color(forms_card, t->surface_pressed, 0);
	}
	if (detail_entry.word[0]) {
		paint_star_btn(detail_entry.word);
	}
}

// ---------------------------------------------------------------------------
// Screen construction
// ---------------------------------------------------------------------------

static lv_obj_t *make_divider(lv_obj_t *parent) {
	lv_obj_t *d = lv_obj_create(parent);
	lv_obj_remove_style_all(d);
	lv_obj_set_size(d, lv_pct(100), 1);
	lv_obj_set_style_bg_color(d, theme()->text_secondary, 0);
	lv_obj_set_style_bg_opa(d, LV_OPA_20, 0);
	lv_obj_set_style_margin_ver(d, 4, 0);
	lv_obj_set_clickable(d, false);
	return d;
}

void dictpage_init(gui_config_t *cfg) {
	dictpage_screen = lv_obj_create(NULL);
	lv_obj_add_style(dictpage_screen, &theme_style_screen, 0);
	settingsrow_title(dictpage_screen, cfg, "dictionary");

	int top = settingsrow_content_top(cfg);
	int pad = cfg->padding;
	int usable_w = cfg->screen_width - 2 * pad;
	screen_h = cfg->screen_height;
	keyboard_h = 316;
	results_top = top + 62 + 8;
	content_top = results_top + TAB_BAR_H + 8;

	// Search box
	field = lv_textarea_create(dictpage_screen);
	lv_textarea_set_one_line(field, true);
	lv_textarea_set_placeholder_text(field, tr("dict_placeholder"));
	lv_obj_set_size(field, usable_w, 62);
	lv_obj_set_scrollbar_mode(field, LV_SCROLLBAR_MODE_OFF);
	lv_obj_align(field, LV_ALIGN_TOP_LEFT, pad, top);
	lv_obj_add_style(field, &theme_style_card, 0);
	lv_obj_set_style_radius(field, 14, 0);
	lv_obj_set_style_border_width(field, 0, 0);
	lv_obj_set_style_shadow_width(field, 0, 0);
	lv_obj_set_style_pad_all(field, 14, 0);
	lv_obj_set_style_pad_right(field, 60, 0);
	lv_obj_set_style_text_font(field, &font_ui_24, 0);
	lv_obj_add_event_cb(field, field_changed_cb, LV_EVENT_VALUE_CHANGED, NULL);
	lv_obj_add_event_cb(field, field_clicked_cb, LV_EVENT_CLICKED, NULL);
	keyboard_style_caret(field);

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

	// 3-tab segmented pill strip
	static const char *const TAB_KEYS[TAB_COUNT] = {"dict_tab_search", "dict_tab_saved", "dict_tab_history"};
	tab_bar = lv_obj_create(dictpage_screen);
	lv_obj_remove_style_all(tab_bar);
	lv_obj_set_size(tab_bar, usable_w, TAB_BAR_H);
	lv_obj_align(tab_bar, LV_ALIGN_TOP_LEFT, pad, results_top);
	lv_obj_set_flex_flow(tab_bar, LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_column(tab_bar, 8, 0);
	lv_obj_set_scrollable(tab_bar, false);
	lv_obj_set_event_bubble(tab_bar, true);

	for (int i = 0; i < TAB_COUNT; i++) {
		lv_obj_t *b = lv_btn_create(tab_bar);
		lv_obj_set_height(b, TAB_BAR_H);
		lv_obj_set_flex_grow(b, 1);
		lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
		lv_obj_set_style_border_width(b, 0, 0);
		lv_obj_set_style_shadow_width(b, 0, 0);
		lv_obj_set_style_pad_all(b, 0, 0);
		lv_obj_add_event_cb(b, tab_clicked_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);

		lv_obj_t *lbl = lv_label_create(b);
		lv_label_set_text(lbl, tr(TAB_KEYS[i]));
		lv_obj_set_style_text_font(lbl, &font_ui_18, 0);
		lv_obj_center(lbl);
		tab_btns[i] = b;
		tab_lbls[i] = lbl;
	}
	paint_tabs();

	// List box
	list_box = lv_obj_create(dictpage_screen);
	lv_obj_set_width(list_box, cfg->screen_width);
	lv_obj_align(list_box, LV_ALIGN_TOP_LEFT, 0, content_top);
	lv_obj_set_style_bg_opa(list_box, 0, 0);
	lv_obj_set_style_border_width(list_box, 0, 0);
	lv_obj_set_style_radius(list_box, 0, 0);
	lv_obj_set_style_pad_hor(list_box, pad, 0);
	lv_obj_set_style_pad_top(list_box, 0, 0);
	lv_obj_set_style_pad_bottom(list_box, 14, 0);
	lv_obj_set_style_pad_row(list_box, 8, 0);
	lv_obj_set_flex_flow(list_box, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_scroll_dir(list_box, LV_DIR_VER);
	lv_obj_set_scrollbar_mode(list_box, LV_SCROLLBAR_MODE_AUTO);
	lv_obj_set_event_bubble(list_box, true);
	lv_obj_add_event_cb(list_box, list_scroll_begin_cb, LV_EVENT_SCROLL_BEGIN, NULL);

	for (int i = 0; i < MAX_LIST_ROWS; i++) {
		lv_obj_t *btn = lv_btn_create(list_box);
		lv_obj_set_size(btn, lv_pct(100), ROW_HEIGHT);
		lv_obj_add_style(btn, &theme_style_card, 0);
		lv_obj_add_style(btn, &theme_style_card_pressed, LV_STATE_PRESSED);
		lv_obj_set_style_radius(btn, 14, 0);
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
		lv_obj_set_style_max_width(wlbl, usable_w - 150, 0);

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

	empty_label = lv_label_create(dictpage_screen);
	lv_label_set_text(empty_label, tr("dict_no_results"));
	lv_label_set_long_mode(empty_label, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(empty_label, usable_w);
	lv_obj_add_style(empty_label, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(empty_label, &font_ui_22, 0);
	lv_obj_align(empty_label, LV_ALIGN_TOP_LEFT, pad, content_top + 16);
	lv_obj_set_hidden(empty_label, true);

	// Detail box
	detail_box = lv_obj_create(dictpage_screen);
	lv_obj_set_width(detail_box, cfg->screen_width);
	lv_obj_align(detail_box, LV_ALIGN_TOP_LEFT, 0, content_top);
	lv_obj_set_style_bg_opa(detail_box, 0, 0);
	lv_obj_set_style_border_width(detail_box, 0, 0);
	lv_obj_set_style_radius(detail_box, 0, 0);
	lv_obj_set_style_pad_hor(detail_box, pad, 0);
	lv_obj_set_style_pad_top(detail_box, 0, 0);
	lv_obj_set_style_pad_bottom(detail_box, 18, 0);
	lv_obj_set_style_pad_row(detail_box, 12, 0);
	lv_obj_set_flex_flow(detail_box, LV_FLEX_FLOW_COLUMN);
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

	lv_obj_t *hdr_row = lv_obj_create(card);
	lv_obj_remove_style_all(hdr_row);
	lv_obj_set_size(hdr_row, lv_pct(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(hdr_row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(hdr_row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_style_pad_column(hdr_row, 8, 0);
	lv_obj_set_scrollable(hdr_row, false);
	lv_obj_set_event_bubble(hdr_row, true);

	detail_word = lv_label_create(hdr_row);
	lv_obj_set_flex_grow(detail_word, 1);
	lv_label_set_long_mode(detail_word, LV_LABEL_LONG_WRAP);
	lv_obj_add_style(detail_word, &theme_style_text, 0);
	lv_obj_set_style_text_font(detail_word, &font_ui_32, 0);

	star_btn = lv_btn_create(hdr_row);
	lv_obj_set_size(star_btn, 48, 48);
	lv_obj_set_style_bg_opa(star_btn, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(star_btn, 0, 0);
	lv_obj_set_style_shadow_width(star_btn, 0, 0);
	lv_obj_set_style_pad_all(star_btn, 0, 0);
	lv_obj_add_event_cb(star_btn, star_clicked_cb, LV_EVENT_CLICKED, NULL);

	star_icon = lv_image_create(star_btn);
	lv_image_set_src(star_icon, &icon_star);
	lv_obj_center(star_icon);

	phonetic_pill = lv_obj_create(card);
	lv_obj_remove_style_all(phonetic_pill);
	lv_obj_set_size(phonetic_pill, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
	lv_obj_set_style_bg_color(phonetic_pill, theme()->accent, 0);
	lv_obj_set_style_bg_opa(phonetic_pill, LV_OPA_10, 0);
	lv_obj_set_style_radius(phonetic_pill, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_pad_hor(phonetic_pill, 12, 0);
	lv_obj_set_style_pad_ver(phonetic_pill, 4, 0);
	lv_obj_set_scrollable(phonetic_pill, false);
	lv_obj_set_clickable(phonetic_pill, false);

	detail_phonetic = lv_label_create(phonetic_pill);
	lv_obj_set_style_text_font(detail_phonetic, &font_ui_20, 0);
	lv_obj_set_style_text_color(detail_phonetic, theme()->accent, 0);

	badge_row = lv_obj_create(card);
	lv_obj_remove_style_all(badge_row);
	lv_obj_set_size(badge_row, lv_pct(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(badge_row, LV_FLEX_FLOW_ROW_WRAP);
	lv_obj_set_style_pad_column(badge_row, 6, 0);
	lv_obj_set_style_pad_row(badge_row, 6, 0);
	lv_obj_set_scrollable(badge_row, false);
	lv_obj_set_clickable(badge_row, false);
	lv_obj_set_event_bubble(badge_row, true);

	for (int i = 0; i < MAX_BADGES; i++) {
		lv_obj_t *pill = lv_obj_create(badge_row);
		lv_obj_remove_style_all(pill);
		lv_obj_set_size(pill, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
		lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, 0);
		lv_obj_set_style_radius(pill, LV_RADIUS_CIRCLE, 0);
		lv_obj_set_style_pad_hor(pill, 10, 0);
		lv_obj_set_style_pad_ver(pill, 3, 0);
		lv_obj_set_scrollable(pill, false);
		lv_obj_set_clickable(pill, false);
		lv_obj_set_hidden(pill, true);

		lv_obj_t *bl = lv_label_create(pill);
		lv_obj_set_style_text_color(bl, lv_color_white(), 0);
		lv_obj_set_style_text_font(bl, &font_ui_14, 0);
		badge_pills[i] = pill;
		badge_lbls[i] = bl;
	}

	div_trans = make_divider(card);

	detail_trans = lv_label_create(card);
	lv_obj_set_width(detail_trans, lv_pct(100));
	lv_label_set_long_mode(detail_trans, LV_LABEL_LONG_WRAP);
	lv_obj_add_style(detail_trans, &theme_style_text, 0);
	lv_obj_set_style_text_font(detail_trans, &font_ui_24, 0);
	lv_obj_set_style_text_line_space(detail_trans, 6, 0);

	forms_card = lv_obj_create(card);
	lv_obj_remove_style_all(forms_card);
	lv_obj_set_width(forms_card, lv_pct(100));
	lv_obj_set_height(forms_card, LV_SIZE_CONTENT);
	lv_obj_set_style_bg_color(forms_card, theme()->surface_pressed, 0);
	lv_obj_set_style_bg_opa(forms_card, LV_OPA_COVER, 0);
	lv_obj_set_style_radius(forms_card, 12, 0);
	lv_obj_set_style_pad_all(forms_card, 12, 0);
	lv_obj_set_style_pad_row(forms_card, 4, 0);
	lv_obj_set_flex_flow(forms_card, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_scrollable(forms_card, false);
	lv_obj_set_clickable(forms_card, false);
	lv_obj_set_event_bubble(forms_card, true);

	detail_forms_hdr = lv_label_create(forms_card);
	lv_label_set_text(detail_forms_hdr, tr("dict_forms"));
	lv_obj_add_style(detail_forms_hdr, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(detail_forms_hdr, &font_ui_16, 0);

	detail_forms = lv_label_create(forms_card);
	lv_obj_set_width(detail_forms, lv_pct(100));
	lv_label_set_long_mode(detail_forms, LV_LABEL_LONG_WRAP);
	lv_obj_add_style(detail_forms, &theme_style_text, 0);
	lv_obj_set_style_text_font(detail_forms, &font_ui_18, 0);
	lv_obj_set_style_text_line_space(detail_forms, 4, 0);

	div_def = make_divider(card);

	detail_def_hdr = lv_label_create(card);
	lv_label_set_text(detail_def_hdr, tr("dict_en_def"));
	lv_obj_add_style(detail_def_hdr, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(detail_def_hdr, &font_ui_16, 0);

	detail_def = lv_label_create(card);
	lv_obj_set_width(detail_def, lv_pct(100));
	lv_label_set_long_mode(detail_def, LV_LABEL_LONG_WRAP);
	lv_obj_add_style(detail_def, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(detail_def, &font_ui_18, 0);
	lv_obj_set_style_text_line_space(detail_def, 4, 0);

	// Bottom Prev/Next navigation bar
	lv_obj_t *nav_row = lv_obj_create(detail_box);
	lv_obj_remove_style_all(nav_row);
	lv_obj_set_size(nav_row, usable_w, 48);
	lv_obj_set_flex_flow(nav_row, LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_column(nav_row, 12, 0);
	lv_obj_set_scrollable(nav_row, false);
	lv_obj_set_event_bubble(nav_row, true);

	detail_prev_btn = lv_btn_create(nav_row);
	lv_obj_set_height(detail_prev_btn, 48);
	lv_obj_set_flex_grow(detail_prev_btn, 1);
	lv_obj_add_style(detail_prev_btn, &theme_style_card, 0);
	lv_obj_add_style(detail_prev_btn, &theme_style_card_pressed, LV_STATE_PRESSED);
	lv_obj_set_style_radius(detail_prev_btn, 12, 0);
	lv_obj_set_style_border_width(detail_prev_btn, 0, 0);
	lv_obj_set_style_shadow_width(detail_prev_btn, 0, 0);
	lv_obj_add_event_cb(detail_prev_btn, detail_nav_cb, LV_EVENT_CLICKED, (void *)(intptr_t)-1);
	lv_obj_t *pl = lv_label_create(detail_prev_btn);
	lv_label_set_text(pl, tr("dict_prev"));
	lv_obj_add_style(pl, &theme_style_text, 0);
	lv_obj_set_style_text_font(pl, &font_ui_18, 0);
	lv_obj_center(pl);

	detail_next_btn = lv_btn_create(nav_row);
	lv_obj_set_height(detail_next_btn, 48);
	lv_obj_set_flex_grow(detail_next_btn, 1);
	lv_obj_add_style(detail_next_btn, &theme_style_card, 0);
	lv_obj_add_style(detail_next_btn, &theme_style_card_pressed, LV_STATE_PRESSED);
	lv_obj_set_style_radius(detail_next_btn, 12, 0);
	lv_obj_set_style_border_width(detail_next_btn, 0, 0);
	lv_obj_set_style_shadow_width(detail_next_btn, 0, 0);
	lv_obj_add_event_cb(detail_next_btn, detail_nav_cb, LV_EVENT_CLICKED, (void *)(intptr_t)1);
	lv_obj_t *nl = lv_label_create(detail_next_btn);
	lv_label_set_text(nl, tr("dict_next"));
	lv_obj_add_style(nl, &theme_style_text, 0);
	lv_obj_set_style_text_font(nl, &font_ui_18, 0);
	lv_obj_center(nl);

	// Missing DB card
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
