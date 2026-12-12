#include "calculator.h"

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/gui/fonts/fonts.h"
#include "src/gui/nowplaying/player.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/shell/theme.h"
#include "src/gui/tools/calc_math.h"
#include "src/system/core/lang.h"

lv_obj_t *calculator_screen;

typedef enum {
	MODE_SCI = 0,
	MODE_EQ,
	MODE_SYS,
	MODE_SIMP,
	MODE_UNIT,
	MODE_GRAPH,
	MODE_COUNT,
} calc_mode_t;

static calc_mode_t cur_mode = MODE_SCI;
static lv_obj_t *mode_btns[MODE_COUNT];
static lv_obj_t *mode_lbls[MODE_COUNT];
static lv_obj_t *panels[MODE_COUNT];

// Shared color palette registry for theme refreshes
typedef enum {
	BTN_NUM = 0,
	BTN_OP,
	BTN_SCI,
	BTN_CLEAR,
	BTN_ACCENT,
} btn_style_t;

typedef struct {
	lv_obj_t *btn;
	lv_obj_t *lbl;
	btn_style_t style;
} styled_btn_t;

#define MAX_STYLED_BTNS 256
static styled_btn_t styled_btns[MAX_STYLED_BTNS];
static int styled_btn_count;

static void register_btn(lv_obj_t *btn, lv_obj_t *lbl, btn_style_t st) {
	if (styled_btn_count < MAX_STYLED_BTNS) {
		styled_btns[styled_btn_count++] = (styled_btn_t){btn, lbl, st};
	}
}

static bool tap_blocked(void) { return player_sheet_drag_active() || switcher_back_drag_active(); }

static lv_obj_t *make_flex_row(lv_obj_t *parent, int height, int gap) {
	lv_obj_t *r = lv_obj_create(parent);
	lv_obj_remove_style_all(r);
	lv_obj_set_size(r, lv_pct(100), height);
	lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_column(r, gap, 0);
	lv_obj_set_scrollable(r, false);
	return r;
}

static lv_obj_t *add_styled_key(lv_obj_t *row, const char *label, btn_style_t st, const lv_font_t *font,
								lv_event_cb_t cb, void *user) {
	lv_obj_t *btn = lv_btn_create(row);
	lv_obj_set_height(btn, lv_pct(100));
	lv_obj_set_flex_grow(btn, 1);
	if (st == BTN_ACCENT) {
		lv_obj_add_style(btn, &theme_style_accent_bg, 0);
	} else {
		lv_obj_add_style(btn, &theme_style_card, 0);
	}
	lv_obj_add_style(btn, &theme_style_card_pressed, LV_STATE_PRESSED);
	lv_obj_set_style_radius(btn, 12, 0);
	lv_obj_set_style_border_width(btn, 0, 0);
	lv_obj_set_style_shadow_width(btn, 0, 0);
	lv_obj_set_style_pad_all(btn, 0, 0);
	lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, user);

	lv_obj_t *lbl = lv_label_create(btn);
	lv_label_set_text(lbl, label);
	lv_obj_set_style_text_font(lbl, font, 0);
	lv_obj_center(lbl);

	register_btn(btn, lbl, st);
	return lbl;
}

static lv_obj_t *make_pill_btn(lv_obj_t *parent, int w, int h, const char *text, const lv_font_t *font,
							   lv_event_cb_t cb, void *user, lv_obj_t **lbl_out) {
	lv_obj_t *b = lv_btn_create(parent);
	lv_obj_set_size(b, w, h);
	lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_border_width(b, 0, 0);
	lv_obj_set_style_shadow_width(b, 0, 0);
	lv_obj_set_style_pad_all(b, 0, 0);
	lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, user);

	lv_obj_t *lbl = lv_label_create(b);
	lv_label_set_text(lbl, text);
	lv_obj_set_style_text_font(lbl, font, 0);
	lv_obj_center(lbl);
	if (lbl_out) {
		*lbl_out = lbl;
	}
	return b;
}

// Shared expression token append / backspace helpers
static bool str_append(char *buf, size_t max_sz, const char *tok) {
	size_t cur = strlen(buf);
	size_t add = strlen(tok);
	if (cur + add >= max_sz) {
		return false;
	}
	memcpy(buf + cur, tok, add + 1);
	return true;
}

static void str_backspace_token(char *buf) {
	size_t len = strlen(buf);
	if (len == 0) {
		return;
	}
	static const char *const TOKS[] = {
		"asin(", "acos(", "atan(", "sqrt(", "sin(", "cos(", "tan(", "log(",
		"exp(", "abs(", "10^(", "ln(", "ANS", "√(", "−", "×", "÷", "π",
	};
	for (size_t i = 0; i < sizeof(TOKS) / sizeof(TOKS[0]); i++) {
		size_t tlen = strlen(TOKS[i]);
		if (len >= tlen && strcmp(buf + len - tlen, TOKS[i]) == 0) {
			buf[len - tlen] = '\0';
			return;
		}
	}
	do {
		len--;
	} while (len > 0 && (((unsigned char)buf[len] & 0xC0) == 0x80));
	buf[len] = '\0';
}

// ===========================================================================
// MODE 0: Scientific Calculator
// ===========================================================================

#define SCI_EXPR_MAX 256
#define SCI_HIST_MAX 15

typedef struct {
	char expr[SCI_EXPR_MAX];
	char res[64];
} sci_hist_t;

static char sci_expr[SCI_EXPR_MAX];
static double sci_last_ans = 0.0;
static bool sci_has_ans = false;
static bool sci_deg = true;
static bool sci_frac = false;
static bool sci_second = false;
static bool sci_just_eval = false;
static bool sci_in_err = false;
static bool sci_hist_open = false;

static sci_hist_t sci_hist[SCI_HIST_MAX];
static int sci_hist_n = 0;

static lv_obj_t *sci_deg_btn, *sci_deg_lbl;
static lv_obj_t *sci_frac_btn, *sci_frac_lbl;
static lv_obj_t *sci_2nd_btn, *sci_2nd_lbl;
static lv_obj_t *sci_hist_btn, *sci_hist_lbl;
static lv_obj_t *sci_expr_lbl, *sci_res_lbl;
static lv_obj_t *sci_keypad_box;
static lv_obj_t *sci_hist_box;
static lv_obj_t *sci_hist_btns[SCI_HIST_MAX];
static lv_obj_t *sci_hist_exprs[SCI_HIST_MAX];
static lv_obj_t *sci_hist_ress[SCI_HIST_MAX];
static lv_obj_t *sci_hist_empty;
static lv_obj_t *sci_fn_lbls[10];

typedef struct {
	const char *lbl1;
	const char *tok1;
	const char *lbl2;
	const char *tok2;
} sci_fn_pair_t;

static const sci_fn_pair_t SCI_FNS[10] = {
	{"sin", "sin(", "asin", "asin("},
	{"cos", "cos(", "acos", "acos("},
	{"tan", "tan(", "atan", "atan("},
	{"ln", "ln(", "eˣ", "exp("},
	{"log", "log(", "10ˣ", "10^("},
	{"(", "(", "n!", "!"},
	{")", ")", "|x|", "abs("},
	{"√", "√(", "x²", "^2"},
	{"^", "^", "e", "e"},
	{"π", "π", "π", "π"},
};

static void sci_fit_font(const char *txt) {
	size_t len = strlen(txt);
	const lv_font_t *f = &font_ui_36_bold;
	if (len > 18)
		f = &font_ui_20;
	else if (len > 12)
		f = &font_ui_28;
	lv_obj_set_style_text_font(sci_res_lbl, f, 0);
}

static void sci_paint_top_pills(void) {
	const theme_palette_t *t = theme();
	lv_label_set_text(sci_deg_lbl, tr(sci_deg ? "calc_deg" : "calc_rad"));
	lv_obj_set_style_bg_color(sci_deg_btn, t->surface_pressed, 0);
	lv_obj_set_style_text_color(sci_deg_lbl, t->accent, 0);

	lv_label_set_text(sci_frac_lbl, tr(sci_frac ? "calc_mode_frac" : "calc_mode_dec"));
	lv_obj_set_style_bg_color(sci_frac_btn, sci_frac ? t->accent : t->surface_pressed, 0);
	lv_obj_set_style_text_color(sci_frac_lbl, sci_frac ? lv_color_white() : t->text_primary, 0);

	lv_obj_set_style_bg_color(sci_2nd_btn, sci_second ? t->accent : t->surface_pressed, 0);
	lv_obj_set_style_text_color(sci_2nd_lbl, sci_second ? lv_color_white() : t->text_primary, 0);

	lv_obj_set_style_bg_color(sci_hist_btn, sci_hist_open ? t->accent : t->surface_pressed, 0);
	lv_obj_set_style_text_color(sci_hist_lbl, sci_hist_open ? lv_color_white() : t->text_primary, 0);
}

static bool sci_has_op(const char *s) {
	for (const char *p = s; *p; p++) {
		if (*p == '+' || *p == '-' || *p == '*' || *p == '/' || *p == '^' || *p == '%' || *p == '!' ||
			*p == '(' || *p == 'e' || strncmp(p, "−", 3) == 0 || strncmp(p, "×", 2) == 0 ||
			strncmp(p, "÷", 2) == 0 || strncmp(p, "π", 2) == 0 || strncmp(p, "√", 3) == 0 ||
			strncmp(p, "ANS", 3) == 0 || strncmp(p, "sin(", 4) == 0 || strncmp(p, "cos(", 4) == 0 ||
			strncmp(p, "tan(", 4) == 0 || strncmp(p, "ln(", 3) == 0 || strncmp(p, "log(", 4) == 0 ||
			strncmp(p, "exp(", 4) == 0 || strncmp(p, "abs(", 4) == 0 || strncmp(p, "asin(", 5) == 0 ||
			strncmp(p, "acos(", 5) == 0 || strncmp(p, "atan(", 5) == 0) {
			return true;
		}
	}
	return false;
}

static void sci_update_display(void) {
	lv_label_set_text(sci_expr_lbl, sci_expr[0] ? sci_expr : " ");
	if (sci_in_err)
		return;

	const theme_palette_t *t = theme();
	if (sci_just_eval) {
		char num[64];
		calc_format_smart(sci_last_ans, sci_frac, num, sizeof(num));
		sci_fit_font(num);
		lv_obj_set_style_text_color(sci_res_lbl, t->text_primary, 0);
		lv_label_set_text(sci_res_lbl, num);
		return;
	}
	if (!sci_expr[0]) {
		sci_fit_font("0");
		lv_obj_set_style_text_color(sci_res_lbl, t->text_primary, 0);
		lv_label_set_text(sci_res_lbl, "0");
		return;
	}
	if (sci_has_op(sci_expr)) {
		double val = 0.0;
		if (calc_eval_x(sci_expr, 0.0, sci_deg, sci_last_ans, &val) == CALC_OK) {
			char num[64], shown[72];
			calc_format_smart(val, sci_frac, num, sizeof(num));
			snprintf(shown, sizeof(shown), "= %s", num);
			sci_fit_font(shown);
			lv_obj_set_style_text_color(sci_res_lbl, t->text_secondary, 0);
			lv_label_set_text(sci_res_lbl, shown);
			return;
		}
	}
	sci_fit_font(sci_expr);
	lv_obj_set_style_text_color(sci_res_lbl, t->text_primary, 0);
	lv_label_set_text(sci_res_lbl, sci_expr);
}

static void sci_refresh_hist_ui(void) {
	lv_obj_set_hidden(sci_hist_empty, sci_hist_n > 0);
	for (int i = 0; i < SCI_HIST_MAX; i++) {
		if (i < sci_hist_n) {
			lv_label_set_text(sci_hist_exprs[i], sci_hist[i].expr);
			lv_label_set_text(sci_hist_ress[i], sci_hist[i].res);
			lv_obj_set_hidden(sci_hist_btns[i], false);
		} else {
			lv_obj_set_hidden(sci_hist_btns[i], true);
		}
	}
}

static void sci_toggle_hist(bool open) {
	sci_hist_open = open;
	sci_paint_top_pills();
	lv_obj_set_hidden(sci_keypad_box, open);
	lv_obj_set_hidden(sci_hist_box, !open);
	if (open) {
		sci_refresh_hist_ui();
	}
}

static void sci_push_history(const char *ex, const char *res) {
	if (sci_hist_n == SCI_HIST_MAX) {
		sci_hist_n--;
	}
	if (sci_hist_n > 0) {
		memmove(&sci_hist[1], &sci_hist[0], (size_t)sci_hist_n * sizeof(sci_hist_t));
	}
	snprintf(sci_hist[0].expr, sizeof(sci_hist[0].expr), "%s", ex);
	snprintf(sci_hist[0].res, sizeof(sci_hist[0].res), "= %s", res);
	sci_hist_n++;
}

static void sci_deg_cb(lv_event_t *e) {
	(void)e;
	if (tap_blocked())
		return;
	sci_deg = !sci_deg;
	sci_paint_top_pills();
	if (sci_just_eval && sci_expr[0]) {
		double v = 0.0;
		if (calc_eval_x(sci_expr, 0.0, sci_deg, sci_last_ans, &v) == CALC_OK) {
			sci_last_ans = v;
			sci_has_ans = true;
		}
	}
	sci_update_display();
}

static void sci_frac_cb(lv_event_t *e) {
	(void)e;
	if (tap_blocked())
		return;
	sci_frac = !sci_frac;
	sci_paint_top_pills();
	sci_update_display();
}

static void sci_2nd_cb(lv_event_t *e) {
	(void)e;
	if (tap_blocked())
		return;
	sci_second = !sci_second;
	for (int i = 0; i < 10; i++) {
		lv_label_set_text(sci_fn_lbls[i], sci_second ? SCI_FNS[i].lbl2 : SCI_FNS[i].lbl1);
	}
	sci_paint_top_pills();
}

static void sci_hist_toggle_cb(lv_event_t *e) {
	(void)e;
	if (tap_blocked())
		return;
	sci_toggle_hist(!sci_hist_open);
}

static void sci_hist_row_cb(lv_event_t *e) {
	if (tap_blocked())
		return;
	int idx = (int)(intptr_t)lv_event_get_user_data(e);
	if (idx >= 0 && idx < sci_hist_n) {
		snprintf(sci_expr, sizeof(sci_expr), "%s", sci_hist[idx].expr);
		sci_just_eval = false;
		sci_in_err = false;
		sci_toggle_hist(false);
		sci_update_display();
	}
}

static bool sci_cur_has_dot(void) {
	for (size_t i = strlen(sci_expr); i > 0; i--) {
		char c = sci_expr[i - 1];
		if (c == '.')
			return true;
		if (c < '0' || c > '9')
			break;
	}
	return false;
}

static bool sci_is_bin_op(const char *tok) {
	return strcmp(tok, "+") == 0 || strcmp(tok, "−") == 0 || strcmp(tok, "×") == 0 || strcmp(tok, "÷") == 0 ||
		   strcmp(tok, "^") == 0 || strcmp(tok, "%") == 0 || strcmp(tok, "!") == 0;
}

static void sci_append_token(const char *tok) {
	if (strcmp(tok, "AC") == 0) {
		sci_expr[0] = '\0';
		sci_in_err = false;
		sci_just_eval = false;
		sci_update_display();
		return;
	}
	if (strcmp(tok, "DEL") == 0) {
		sci_in_err = false;
		sci_just_eval = false;
		str_backspace_token(sci_expr);
		sci_update_display();
		return;
	}
	if (strcmp(tok, "=") == 0) {
		if (!sci_expr[0])
			return;
		double val = 0.0;
		calc_err_t err = calc_eval_x(sci_expr, 0.0, sci_deg, sci_last_ans, &val);
		if (err != CALC_OK) {
			const char *k = (err == CALC_ERR_DIV_ZERO) ? "calc_div_zero"
														: ((err == CALC_ERR_DOMAIN) ? "calc_domain_err" : "calc_error");
			const char *msg = tr(k);
			sci_in_err = true;
			sci_just_eval = false;
			sci_fit_font(msg);
			lv_obj_set_style_text_color(sci_res_lbl, lv_color_hex(0xE05A47), 0);
			lv_label_set_text(sci_res_lbl, msg);
			return;
		}
		sci_last_ans = val;
		sci_has_ans = true;
		sci_in_err = false;
		sci_just_eval = true;
		char res_txt[64];
		calc_format_smart(val, sci_frac, res_txt, sizeof(res_txt));
		sci_push_history(sci_expr, res_txt);
		sci_update_display();
		return;
	}

	if (sci_in_err) {
		sci_expr[0] = '\0';
		sci_in_err = false;
	}
	if (sci_just_eval) {
		sci_just_eval = false;
		if (sci_is_bin_op(tok)) {
			if (sci_has_ans)
				snprintf(sci_expr, sizeof(sci_expr), "ANS");
		} else {
			sci_expr[0] = '\0';
		}
	}
	if (strcmp(tok, ".") == 0) {
		if (sci_cur_has_dot())
			return;
		size_t l = strlen(sci_expr);
		if (l == 0 || sci_expr[l - 1] < '0' || sci_expr[l - 1] > '9')
			str_append(sci_expr, sizeof(sci_expr), "0");
	}
	if (strcmp(tok, "+") == 0 || strcmp(tok, "×") == 0 || strcmp(tok, "÷") == 0 || strcmp(tok, "^") == 0) {
		size_t l = strlen(sci_expr);
		if (l == 0) {
			if (sci_has_ans)
				snprintf(sci_expr, sizeof(sci_expr), "ANS");
			else
				return;
		} else {
			static const char *const OPS[] = {"+", "−", "×", "÷", "^"};
			for (size_t i = 0; i < sizeof(OPS) / sizeof(OPS[0]); i++) {
				size_t ol = strlen(OPS[i]);
				if (l >= ol && strcmp(sci_expr + l - ol, OPS[i]) == 0) {
					if (l == ol)
						return;
					sci_expr[l - ol] = '\0';
					break;
				}
			}
		}
	}
	str_append(sci_expr, sizeof(sci_expr), tok);
	sci_update_display();
}

static void sci_fn_cb(lv_event_t *e) {
	if (tap_blocked())
		return;
	int idx = (int)(intptr_t)lv_event_get_user_data(e);
	if (idx >= 0 && idx < 10) {
		sci_append_token(sci_second ? SCI_FNS[idx].tok2 : SCI_FNS[idx].tok1);
	}
}

static void sci_key_cb(lv_event_t *e) {
	if (tap_blocked())
		return;
	const char *tok = (const char *)lv_event_get_user_data(e);
	if (tok)
		sci_append_token(tok);
}

static void build_sci_panel(lv_obj_t *parent, int w, int h) {
	int disp_h = 148;
	lv_obj_t *disp = lv_obj_create(parent);
	lv_obj_set_size(disp, w, disp_h);
	lv_obj_align(disp, LV_ALIGN_TOP_LEFT, 0, 0);
	lv_obj_add_style(disp, &theme_style_card, 0);
	lv_obj_set_style_radius(disp, 16, 0);
	lv_obj_set_style_border_width(disp, 0, 0);
	lv_obj_set_style_shadow_width(disp, 0, 0);
	lv_obj_set_style_pad_hor(disp, 14, 0);
	lv_obj_set_style_pad_ver(disp, 10, 0);
	lv_obj_set_scrollable(disp, false);
	lv_obj_set_event_bubble(disp, true);

	lv_obj_t *pill_row = lv_obj_create(disp);
	lv_obj_remove_style_all(pill_row);
	lv_obj_set_size(pill_row, lv_pct(100), 30);
	lv_obj_align(pill_row, LV_ALIGN_TOP_LEFT, 0, 0);
	lv_obj_set_flex_flow(pill_row, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(pill_row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_scrollable(pill_row, false);

	sci_deg_btn = make_pill_btn(pill_row, 70, 30, tr("calc_deg"), &font_ui_14, sci_deg_cb, NULL, &sci_deg_lbl);
	sci_frac_btn = make_pill_btn(pill_row, 74, 30, tr("calc_mode_dec"), &font_ui_14, sci_frac_cb, NULL, &sci_frac_lbl);
	sci_2nd_btn = make_pill_btn(pill_row, 68, 30, tr("calc_second"), &font_ui_14, sci_2nd_cb, NULL, &sci_2nd_lbl);
	sci_hist_btn = make_pill_btn(pill_row, 78, 30, tr("calc_history"), &font_ui_14, sci_hist_toggle_cb, NULL, &sci_hist_lbl);

	sci_expr_lbl = lv_label_create(disp);
	lv_obj_set_width(sci_expr_lbl, w - 28);
	lv_label_set_long_mode(sci_expr_lbl, LV_LABEL_LONG_CLIP);
	lv_obj_add_style(sci_expr_lbl, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(sci_expr_lbl, &font_ui_22, 0);
	lv_obj_set_style_text_align(sci_expr_lbl, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_align(sci_expr_lbl, LV_ALIGN_TOP_RIGHT, 0, 36);

	sci_res_lbl = lv_label_create(disp);
	lv_obj_set_width(sci_res_lbl, w - 28);
	lv_label_set_long_mode(sci_res_lbl, LV_LABEL_LONG_CLIP);
	lv_obj_add_style(sci_res_lbl, &theme_style_text, 0);
	lv_obj_set_style_text_align(sci_res_lbl, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_align(sci_res_lbl, LV_ALIGN_BOTTOM_RIGHT, 0, 0);

	int ktop = disp_h + 10;
	int kh = h - ktop;
	int gap = 8;
	int unit_h = kh - 6 * gap;
	int sci_h = (unit_h * 4) / 33;
	int main_h = (unit_h - 2 * sci_h) / 5;

	sci_keypad_box = lv_obj_create(parent);
	lv_obj_remove_style_all(sci_keypad_box);
	lv_obj_set_size(sci_keypad_box, w, kh);
	lv_obj_align(sci_keypad_box, LV_ALIGN_TOP_LEFT, 0, ktop);
	lv_obj_set_flex_flow(sci_keypad_box, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(sci_keypad_box, gap, 0);
	lv_obj_set_scrollable(sci_keypad_box, false);

	lv_obj_t *s1 = make_flex_row(sci_keypad_box, sci_h, 8);
	for (int i = 0; i < 5; i++) {
		sci_fn_lbls[i] = add_styled_key(s1, SCI_FNS[i].lbl1, BTN_SCI, &font_ui_18, sci_fn_cb, (void *)(intptr_t)i);
	}
	lv_obj_t *s2 = make_flex_row(sci_keypad_box, sci_h, 8);
	for (int i = 5; i < 10; i++) {
		sci_fn_lbls[i] = add_styled_key(s2, SCI_FNS[i].lbl1, BTN_SCI, &font_ui_20, sci_fn_cb, (void *)(intptr_t)i);
	}

	lv_obj_t *r1 = make_flex_row(sci_keypad_box, main_h, 10);
	add_styled_key(r1, tr("calc_clear"), BTN_CLEAR, &font_ui_20_bold, sci_key_cb, "AC");
	add_styled_key(r1, "⌫", BTN_OP, &font_ui_24_bold, sci_key_cb, "DEL");
	add_styled_key(r1, "%", BTN_OP, &font_ui_24, sci_key_cb, "%");
	add_styled_key(r1, "÷", BTN_OP, &font_ui_28, sci_key_cb, "÷");

	lv_obj_t *r2 = make_flex_row(sci_keypad_box, main_h, 10);
	add_styled_key(r2, "7", BTN_NUM, &font_ui_26, sci_key_cb, "7");
	add_styled_key(r2, "8", BTN_NUM, &font_ui_26, sci_key_cb, "8");
	add_styled_key(r2, "9", BTN_NUM, &font_ui_26, sci_key_cb, "9");
	add_styled_key(r2, "×", BTN_OP, &font_ui_28, sci_key_cb, "×");

	lv_obj_t *r3 = make_flex_row(sci_keypad_box, main_h, 10);
	add_styled_key(r3, "4", BTN_NUM, &font_ui_26, sci_key_cb, "4");
	add_styled_key(r3, "5", BTN_NUM, &font_ui_26, sci_key_cb, "5");
	add_styled_key(r3, "6", BTN_NUM, &font_ui_26, sci_key_cb, "6");
	add_styled_key(r3, "−", BTN_OP, &font_ui_28, sci_key_cb, "−");

	lv_obj_t *r4 = make_flex_row(sci_keypad_box, main_h, 10);
	add_styled_key(r4, "1", BTN_NUM, &font_ui_26, sci_key_cb, "1");
	add_styled_key(r4, "2", BTN_NUM, &font_ui_26, sci_key_cb, "2");
	add_styled_key(r4, "3", BTN_NUM, &font_ui_26, sci_key_cb, "3");
	add_styled_key(r4, "+", BTN_OP, &font_ui_28, sci_key_cb, "+");

	lv_obj_t *r5 = make_flex_row(sci_keypad_box, main_h, 10);
	add_styled_key(r5, tr("calc_ans"), BTN_SCI, &font_ui_18, sci_key_cb, "ANS");
	add_styled_key(r5, "0", BTN_NUM, &font_ui_26, sci_key_cb, "0");
	add_styled_key(r5, ".", BTN_NUM, &font_ui_26, sci_key_cb, ".");
	add_styled_key(r5, "=", BTN_ACCENT, &font_ui_28, sci_key_cb, "=");

	// History overlay box
	sci_hist_box = lv_obj_create(parent);
	lv_obj_set_size(sci_hist_box, w, kh);
	lv_obj_align(sci_hist_box, LV_ALIGN_TOP_LEFT, 0, ktop);
	lv_obj_set_style_bg_opa(sci_hist_box, 0, 0);
	lv_obj_set_style_border_width(sci_hist_box, 0, 0);
	lv_obj_set_style_pad_all(sci_hist_box, 0, 0);
	lv_obj_set_style_pad_row(sci_hist_box, 8, 0);
	lv_obj_set_flex_flow(sci_hist_box, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_scroll_dir(sci_hist_box, LV_DIR_VER);
	lv_obj_set_hidden(sci_hist_box, true);

	sci_hist_empty = lv_label_create(sci_hist_box);
	lv_label_set_text(sci_hist_empty, tr("calc_hist_empty"));
	lv_obj_add_style(sci_hist_empty, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(sci_hist_empty, &font_ui_20, 0);

	for (int i = 0; i < SCI_HIST_MAX; i++) {
		lv_obj_t *b = lv_btn_create(sci_hist_box);
		lv_obj_set_size(b, lv_pct(100), 68);
		lv_obj_add_style(b, &theme_style_card, 0);
		lv_obj_add_style(b, &theme_style_card_pressed, LV_STATE_PRESSED);
		lv_obj_set_style_radius(b, 12, 0);
		lv_obj_set_style_border_width(b, 0, 0);
		lv_obj_set_style_shadow_width(b, 0, 0);
		lv_obj_set_style_pad_hor(b, 14, 0);
		lv_obj_set_style_pad_ver(b, 8, 0);
		lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
		lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
		lv_obj_set_scrollable(b, false);
		lv_obj_add_event_cb(b, sci_hist_row_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
		lv_obj_set_hidden(b, true);

		lv_obj_t *el = lv_label_create(b);
		lv_obj_set_width(el, lv_pct(100));
		lv_label_set_long_mode(el, LV_LABEL_LONG_DOT);
		lv_obj_add_style(el, &theme_style_text_dim, 0);
		lv_obj_set_style_text_font(el, &font_ui_16, 0);
		lv_obj_set_style_text_align(el, LV_TEXT_ALIGN_RIGHT, 0);

		lv_obj_t *rl = lv_label_create(b);
		lv_obj_set_width(rl, lv_pct(100));
		lv_label_set_long_mode(rl, LV_LABEL_LONG_DOT);
		lv_obj_add_style(rl, &theme_style_text, 0);
		lv_obj_set_style_text_font(rl, &font_ui_22_bold, 0);
		lv_obj_set_style_text_align(rl, LV_TEXT_ALIGN_RIGHT, 0);

		sci_hist_btns[i] = b;
		sci_hist_exprs[i] = el;
		sci_hist_ress[i] = rl;
	}
}

// ===========================================================================
// MODE 1: Equation Solver (Linear, Quadratic, Cubic, General f(x)=0)
// ===========================================================================

typedef enum { EQ_LIN = 0, EQ_QUAD, EQ_CUBIC, EQ_GEN, EQ_SUB_CNT } eq_sub_t;

static eq_sub_t eq_sub = EQ_QUAD;
static char eq_coeffs[4][24] = {"1", "-5", "6", "0"};
static int eq_active_coeff = 0;
static char eq_gen_expr[192] = "x^2-5x+6=0";

static lv_obj_t *eq_sub_btns[EQ_SUB_CNT], *eq_sub_lbls[EQ_SUB_CNT];
static lv_obj_t *eq_formula_lbl;
static lv_obj_t *eq_coeff_row;
static lv_obj_t *eq_chip_btns[4], *eq_chip_lbls[4];
static lv_obj_t *eq_gen_bar, *eq_gen_lbl;
static lv_obj_t *eq_presets_row;
static lv_obj_t *eq_res_lbl;
static lv_obj_t *eq_num_pad, *eq_alg_pad;

static int eq_coeff_needed(void) {
	if (eq_sub == EQ_LIN)
		return 2;
	if (eq_sub == EQ_QUAD)
		return 3;
	return 4;
}

static void eq_paint_chips(void) {
	const theme_palette_t *t = theme();
	static const char *const NAMES[4] = {"a", "b", "c", "d"};
	int need = eq_coeff_needed();
	if (eq_active_coeff >= need)
		eq_active_coeff = 0;

	for (int i = 0; i < 4; i++) {
		lv_obj_set_hidden(eq_chip_btns[i], i >= need);
		bool active = (i == eq_active_coeff);
		lv_obj_set_style_border_width(eq_chip_btns[i], active ? 2 : 0, 0);
		lv_obj_set_style_border_color(eq_chip_btns[i], t->accent, 0);
		lv_label_set_text_fmt(eq_chip_lbls[i], "%s=%s", NAMES[i], eq_coeffs[i][0] ? eq_coeffs[i] : "0");
	}
}

static void eq_paint_subbar(void) {
	const theme_palette_t *t = theme();
	for (int i = 0; i < EQ_SUB_CNT; i++) {
		bool on = (eq_sub_t)i == eq_sub;
		lv_obj_set_style_bg_color(eq_sub_btns[i], on ? t->accent : t->surface_pressed, 0);
		lv_obj_set_style_text_color(eq_sub_lbls[i], on ? lv_color_white() : t->text_primary, 0);
	}
}

static double parse_coeff(const char *s) {
	if (!s || !s[0])
		return 0.0;
	double v = 0.0;
	if (calc_eval_x(s, 0.0, true, 0.0, &v) == CALC_OK)
		return v;
	return strtod(s, NULL);
}

static void eq_solve_now(void) {
	char res[384];
	if (eq_sub == EQ_LIN) {
		calc_solve_linear(parse_coeff(eq_coeffs[0]), parse_coeff(eq_coeffs[1]), res, sizeof(res));
	} else if (eq_sub == EQ_QUAD) {
		calc_solve_quadratic(parse_coeff(eq_coeffs[0]), parse_coeff(eq_coeffs[1]), parse_coeff(eq_coeffs[2]),
							 res, sizeof(res));
	} else if (eq_sub == EQ_CUBIC) {
		calc_solve_cubic(parse_coeff(eq_coeffs[0]), parse_coeff(eq_coeffs[1]), parse_coeff(eq_coeffs[2]),
						 parse_coeff(eq_coeffs[3]), res, sizeof(res));
	} else {
		calc_solve_general(eq_gen_expr, sci_deg, sci_last_ans, res, sizeof(res));
	}
	lv_label_set_text(eq_res_lbl, res);
}

static void eq_sync_ui(void) {
	eq_paint_subbar();
	static const char *const FORMS[EQ_SUB_CNT] = {
		"ax + b = 0",
		"ax² + bx + c = 0",
		"ax³ + bx² + cx + d = 0",
		"f(x) = 0  (支持任意初等函数)",
	};
	lv_label_set_text(eq_formula_lbl, FORMS[eq_sub]);

	bool is_gen = (eq_sub == EQ_GEN);
	lv_obj_set_hidden(eq_coeff_row, is_gen);
	lv_obj_set_hidden(eq_num_pad, is_gen);
	lv_obj_set_hidden(eq_gen_bar, !is_gen);
	lv_obj_set_hidden(eq_presets_row, !is_gen);
	lv_obj_set_hidden(eq_alg_pad, !is_gen);

	if (is_gen) {
		lv_label_set_text(eq_gen_lbl, eq_gen_expr[0] ? eq_gen_expr : " ");
	} else {
		eq_paint_chips();
	}
}

static void eq_sub_cb(lv_event_t *e) {
	if (tap_blocked())
		return;
	eq_sub = (eq_sub_t)(intptr_t)lv_event_get_user_data(e);
	eq_sync_ui();
	eq_solve_now();
}

static void eq_chip_cb(lv_event_t *e) {
	if (tap_blocked())
		return;
	eq_active_coeff = (int)(intptr_t)lv_event_get_user_data(e);
	eq_paint_chips();
}

static void eq_num_cb(lv_event_t *e) {
	if (tap_blocked())
		return;
	const char *tok = (const char *)lv_event_get_user_data(e);
	char *buf = eq_coeffs[eq_active_coeff];
	if (strcmp(tok, "AC") == 0) {
		buf[0] = '\0';
	} else if (strcmp(tok, "DEL") == 0) {
		str_backspace_token(buf);
	} else if (strcmp(tok, "NEXT") == 0) {
		eq_active_coeff = (eq_active_coeff + 1) % eq_coeff_needed();
	} else if (strcmp(tok, "SOLVE") == 0) {
		eq_solve_now();
		return;
	} else if (strcmp(tok, "±") == 0) {
		if (buf[0] == '-') {
			memmove(buf, buf + 1, strlen(buf));
		} else if (strlen(buf) + 1 < sizeof(eq_coeffs[0])) {
			memmove(buf + 1, buf, strlen(buf) + 1);
			buf[0] = '-';
		}
	} else {
		str_append(buf, sizeof(eq_coeffs[0]), tok);
	}
	eq_paint_chips();
}

static void eq_alg_cb(lv_event_t *e) {
	if (tap_blocked())
		return;
	const char *tok = (const char *)lv_event_get_user_data(e);
	if (strcmp(tok, "AC") == 0) {
		eq_gen_expr[0] = '\0';
	} else if (strcmp(tok, "DEL") == 0) {
		str_backspace_token(eq_gen_expr);
	} else if (strcmp(tok, "SOLVE") == 0) {
		eq_solve_now();
		return;
	} else {
		str_append(eq_gen_expr, sizeof(eq_gen_expr), tok);
	}
	lv_label_set_text(eq_gen_lbl, eq_gen_expr[0] ? eq_gen_expr : " ");
}

static void eq_preset_cb(lv_event_t *e) {
	if (tap_blocked())
		return;
	const char *expr_s = (const char *)lv_event_get_user_data(e);
	snprintf(eq_gen_expr, sizeof(eq_gen_expr), "%s", expr_s);
	lv_label_set_text(eq_gen_lbl, eq_gen_expr);
	eq_solve_now();
}

static void build_eq_panel(lv_obj_t *parent, int w, int h) {
	static const char *const SUB_KEYS[EQ_SUB_CNT] = {"calc_eq_lin", "calc_eq_quad", "calc_eq_cubic", "calc_eq_gen"};
	lv_obj_t *sub = make_flex_row(parent, 34, 6);
	lv_obj_align(sub, LV_ALIGN_TOP_LEFT, 0, 0);
	for (int i = 0; i < EQ_SUB_CNT; i++) {
		eq_sub_btns[i] = make_pill_btn(sub, 60, 34, tr(SUB_KEYS[i]), &font_ui_16, eq_sub_cb, (void *)(intptr_t)i,
									   &eq_sub_lbls[i]);
		lv_obj_set_flex_grow(eq_sub_btns[i], i == EQ_GEN ? 2 : 1);
	}

	eq_formula_lbl = lv_label_create(parent);
	lv_obj_set_width(eq_formula_lbl, w);
	lv_obj_add_style(eq_formula_lbl, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(eq_formula_lbl, &font_ui_16, 0);
	lv_obj_align(eq_formula_lbl, LV_ALIGN_TOP_LEFT, 4, 40);

	// Coefficient chips row (linear/quad/cubic)
	eq_coeff_row = make_flex_row(parent, 46, 8);
	lv_obj_align(eq_coeff_row, LV_ALIGN_TOP_LEFT, 0, 66);
	for (int i = 0; i < 4; i++) {
		lv_obj_t *b = lv_btn_create(eq_coeff_row);
		lv_obj_set_height(b, 46);
		lv_obj_set_flex_grow(b, 1);
		lv_obj_add_style(b, &theme_style_card, 0);
		lv_obj_set_style_radius(b, 10, 0);
		lv_obj_set_style_shadow_width(b, 0, 0);
		lv_obj_set_style_pad_hor(b, 4, 0);
		lv_obj_add_event_cb(b, eq_chip_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);

		lv_obj_t *lbl = lv_label_create(b);
		lv_obj_add_style(lbl, &theme_style_text, 0);
		lv_obj_set_style_text_font(lbl, &font_ui_18, 0);
		lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
		lv_obj_set_style_max_width(lbl, lv_pct(100), 0);
		lv_obj_center(lbl);
		eq_chip_btns[i] = b;
		eq_chip_lbls[i] = lbl;
	}

	// General f(x)=0 input bar & presets
	eq_gen_bar = make_flex_row(parent, 46, 8);
	lv_obj_align(eq_gen_bar, LV_ALIGN_TOP_LEFT, 0, 66);
	lv_obj_t *gbox = lv_obj_create(eq_gen_bar);
	lv_obj_set_height(gbox, 46);
	lv_obj_set_flex_grow(gbox, 1);
	lv_obj_add_style(gbox, &theme_style_card, 0);
	lv_obj_set_style_radius(gbox, 12, 0);
	lv_obj_set_style_border_width(gbox, 0, 0);
	lv_obj_set_style_shadow_width(gbox, 0, 0);
	lv_obj_set_style_pad_hor(gbox, 12, 0);
	lv_obj_set_scrollable(gbox, false);

	eq_gen_lbl = lv_label_create(gbox);
	lv_obj_set_width(eq_gen_lbl, lv_pct(100));
	lv_label_set_long_mode(eq_gen_lbl, LV_LABEL_LONG_CLIP);
	lv_obj_add_style(eq_gen_lbl, &theme_style_text, 0);
	lv_obj_set_style_text_font(eq_gen_lbl, &font_ui_20, 0);
	lv_obj_align(eq_gen_lbl, LV_ALIGN_LEFT_MID, 0, 0);

	lv_obj_t *gsolve = lv_btn_create(eq_gen_bar);
	lv_obj_set_size(gsolve, 76, 46);
	lv_obj_add_style(gsolve, &theme_style_accent_bg, 0);
	lv_obj_add_style(gsolve, &theme_style_card_pressed, LV_STATE_PRESSED);
	lv_obj_set_style_radius(gsolve, 12, 0);
	lv_obj_set_style_border_width(gsolve, 0, 0);
	lv_obj_set_style_shadow_width(gsolve, 0, 0);
	lv_obj_add_event_cb(gsolve, eq_alg_cb, LV_EVENT_CLICKED, "SOLVE");
	lv_obj_t *gsl = lv_label_create(gsolve);
	lv_label_set_text(gsl, tr("calc_solve"));
	lv_obj_set_style_text_font(gsl, &font_ui_18, 0);
	lv_obj_center(gsl);
	register_btn(gsolve, gsl, BTN_ACCENT);

	eq_presets_row = make_flex_row(parent, 32, 6);
	lv_obj_align(eq_presets_row, LV_ALIGN_TOP_LEFT, 0, 118);
	static const char *const EQ_PRESETS[] = {"x^2-5x+6=0", "x^3-2x-5=0", "sin(x)=0.5x"};
	for (int i = 0; i < 3; i++) {
		add_styled_key(eq_presets_row, EQ_PRESETS[i], BTN_SCI, &font_ui_14, eq_preset_cb, (void *)EQ_PRESETS[i]);
	}

	// Result card
	int res_y = 156;
	int res_h = 118;
	lv_obj_t *rcard = lv_obj_create(parent);
	lv_obj_set_size(rcard, w, res_h);
	lv_obj_align(rcard, LV_ALIGN_TOP_LEFT, 0, res_y);
	lv_obj_add_style(rcard, &theme_style_card, 0);
	lv_obj_set_style_radius(rcard, 14, 0);
	lv_obj_set_style_border_width(rcard, 0, 0);
	lv_obj_set_style_shadow_width(rcard, 0, 0);
	lv_obj_set_style_pad_all(rcard, 12, 0);
	lv_obj_set_scroll_dir(rcard, LV_DIR_VER);

	eq_res_lbl = lv_label_create(rcard);
	lv_obj_set_width(eq_res_lbl, w - 24);
	lv_label_set_long_mode(eq_res_lbl, LV_LABEL_LONG_WRAP);
	lv_obj_add_style(eq_res_lbl, &theme_style_text, 0);
	lv_obj_set_style_text_font(eq_res_lbl, &font_ui_18, 0);
	lv_obj_set_style_text_line_space(eq_res_lbl, 4, 0);

	// Numeric keypad for coeff mode
	int pad_y = res_y + res_h + 10;
	int pad_h = h - pad_y;
	int gap = 8;
	int kh4 = (pad_h - 3 * gap) / 4;

	eq_num_pad = lv_obj_create(parent);
	lv_obj_remove_style_all(eq_num_pad);
	lv_obj_set_size(eq_num_pad, w, pad_h);
	lv_obj_align(eq_num_pad, LV_ALIGN_TOP_LEFT, 0, pad_y);
	lv_obj_set_flex_flow(eq_num_pad, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(eq_num_pad, gap, 0);
	lv_obj_set_scrollable(eq_num_pad, false);

	lv_obj_t *nr1 = make_flex_row(eq_num_pad, kh4, 8);
	add_styled_key(nr1, "7", BTN_NUM, &font_ui_24, eq_num_cb, "7");
	add_styled_key(nr1, "8", BTN_NUM, &font_ui_24, eq_num_cb, "8");
	add_styled_key(nr1, "9", BTN_NUM, &font_ui_24, eq_num_cb, "9");
	add_styled_key(nr1, "⌫", BTN_OP, &font_ui_24_bold, eq_num_cb, "DEL");

	lv_obj_t *nr2 = make_flex_row(eq_num_pad, kh4, 8);
	add_styled_key(nr2, "4", BTN_NUM, &font_ui_24, eq_num_cb, "4");
	add_styled_key(nr2, "5", BTN_NUM, &font_ui_24, eq_num_cb, "5");
	add_styled_key(nr2, "6", BTN_NUM, &font_ui_24, eq_num_cb, "6");
	add_styled_key(nr2, tr("calc_clear"), BTN_CLEAR, &font_ui_20_bold, eq_num_cb, "AC");

	lv_obj_t *nr3 = make_flex_row(eq_num_pad, kh4, 8);
	add_styled_key(nr3, "1", BTN_NUM, &font_ui_24, eq_num_cb, "1");
	add_styled_key(nr3, "2", BTN_NUM, &font_ui_24, eq_num_cb, "2");
	add_styled_key(nr3, "3", BTN_NUM, &font_ui_24, eq_num_cb, "3");
	add_styled_key(nr3, tr("calc_next_field"), BTN_SCI, &font_ui_18, eq_num_cb, "NEXT");

	lv_obj_t *nr4 = make_flex_row(eq_num_pad, kh4, 8);
	add_styled_key(nr4, "±", BTN_OP, &font_ui_24, eq_num_cb, "±");
	add_styled_key(nr4, "0", BTN_NUM, &font_ui_24, eq_num_cb, "0");
	add_styled_key(nr4, ".", BTN_NUM, &font_ui_24, eq_num_cb, ".");
	add_styled_key(nr4, tr("calc_solve"), BTN_ACCENT, &font_ui_20_bold, eq_num_cb, "SOLVE");

	// Algebra keypad for f(x)=0 mode
	int kh5 = (pad_h - 4 * gap) / 5;
	eq_alg_pad = lv_obj_create(parent);
	lv_obj_remove_style_all(eq_alg_pad);
	lv_obj_set_size(eq_alg_pad, w, pad_h);
	lv_obj_align(eq_alg_pad, LV_ALIGN_TOP_LEFT, 0, pad_y);
	lv_obj_set_flex_flow(eq_alg_pad, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(eq_alg_pad, gap, 0);
	lv_obj_set_scrollable(eq_alg_pad, false);

	lv_obj_t *ar1 = make_flex_row(eq_alg_pad, kh5, 6);
	add_styled_key(ar1, "x", BTN_SCI, &font_ui_20_bold, eq_alg_cb, "x");
	add_styled_key(ar1, "=", BTN_OP, &font_ui_22, eq_alg_cb, "=");
	add_styled_key(ar1, "(", BTN_SCI, &font_ui_20, eq_alg_cb, "(");
	add_styled_key(ar1, ")", BTN_SCI, &font_ui_20, eq_alg_cb, ")");
	add_styled_key(ar1, "^", BTN_SCI, &font_ui_20, eq_alg_cb, "^");

	lv_obj_t *ar2 = make_flex_row(eq_alg_pad, kh5, 6);
	add_styled_key(ar2, "sin", BTN_SCI, &font_ui_18, eq_alg_cb, "sin(");
	add_styled_key(ar2, "cos", BTN_SCI, &font_ui_18, eq_alg_cb, "cos(");
	add_styled_key(ar2, "ln", BTN_SCI, &font_ui_18, eq_alg_cb, "ln(");
	add_styled_key(ar2, "√", BTN_SCI, &font_ui_20, eq_alg_cb, "√(");
	add_styled_key(ar2, "⌫", BTN_OP, &font_ui_22_bold, eq_alg_cb, "DEL");

	lv_obj_t *ar3 = make_flex_row(eq_alg_pad, kh5, 6);
	add_styled_key(ar3, "7", BTN_NUM, &font_ui_22, eq_alg_cb, "7");
	add_styled_key(ar3, "8", BTN_NUM, &font_ui_22, eq_alg_cb, "8");
	add_styled_key(ar3, "9", BTN_NUM, &font_ui_22, eq_alg_cb, "9");
	add_styled_key(ar3, "+", BTN_OP, &font_ui_22, eq_alg_cb, "+");
	add_styled_key(ar3, tr("calc_clear"), BTN_CLEAR, &font_ui_18, eq_alg_cb, "AC");

	lv_obj_t *ar4 = make_flex_row(eq_alg_pad, kh5, 6);
	add_styled_key(ar4, "4", BTN_NUM, &font_ui_22, eq_alg_cb, "4");
	add_styled_key(ar4, "5", BTN_NUM, &font_ui_22, eq_alg_cb, "5");
	add_styled_key(ar4, "6", BTN_NUM, &font_ui_22, eq_alg_cb, "6");
	add_styled_key(ar4, "−", BTN_OP, &font_ui_22, eq_alg_cb, "-");
	add_styled_key(ar4, "×", BTN_OP, &font_ui_22, eq_alg_cb, "*");

	lv_obj_t *ar5 = make_flex_row(eq_alg_pad, kh5, 6);
	add_styled_key(ar5, "1", BTN_NUM, &font_ui_22, eq_alg_cb, "1");
	add_styled_key(ar5, "2", BTN_NUM, &font_ui_22, eq_alg_cb, "2");
	add_styled_key(ar5, "3", BTN_NUM, &font_ui_22, eq_alg_cb, "3");
	add_styled_key(ar5, "0", BTN_NUM, &font_ui_22, eq_alg_cb, "0");
	add_styled_key(ar5, ".", BTN_NUM, &font_ui_22, eq_alg_cb, ".");
	add_styled_key(ar5, "÷", BTN_OP, &font_ui_22, eq_alg_cb, "/");

	eq_sync_ui();
	eq_solve_now();
}

// ===========================================================================
// MODE 2: Linear Systems (2x2 and 3x3)
// ===========================================================================

static bool sys_is_3x3 = false;
static char sys_cells[3][4][16] = {
	{"2", "1", "5", "9"},
	{"1", "-1", "1", "2"},
	{"1", "2", "-1", "3"},
};
static int sys_act_r = 0, sys_act_c = 0;

static lv_obj_t *sys_sub_btns[2], *sys_sub_lbls[2];
static lv_obj_t *sys_rows[3];
static lv_obj_t *sys_btns[3][4], *sys_lbls[3][4];
static lv_obj_t *sys_var_lbls[3][3];
static lv_obj_t *sys_res_lbl;

static void sys_paint_sub(void) {
	const theme_palette_t *t = theme();
	for (int i = 0; i < 2; i++) {
		bool on = (i == (sys_is_3x3 ? 1 : 0));
		lv_obj_set_style_bg_color(sys_sub_btns[i], on ? t->accent : t->surface_pressed, 0);
		lv_obj_set_style_text_color(sys_sub_lbls[i], on ? lv_color_white() : t->text_primary, 0);
	}
}

static void sys_paint_grid(void) {
	const theme_palette_t *t = theme();
	int n = sys_is_3x3 ? 3 : 2;
	if (sys_act_r >= n)
		sys_act_r = 0;
	if (sys_act_c > n)
		sys_act_c = 0;

	for (int r = 0; r < 3; r++) {
		lv_obj_set_hidden(sys_rows[r], r >= n);
		for (int c = 0; c < 4; c++) {
			lv_obj_set_hidden(sys_btns[r][c], c > n);
			bool active = (r == sys_act_r && c == sys_act_c);
			lv_obj_set_style_border_width(sys_btns[r][c], active ? 2 : 0, 0);
			lv_obj_set_style_border_color(sys_btns[r][c], t->accent, 0);
			lv_label_set_text(sys_lbls[r][c], sys_cells[r][c][0] ? sys_cells[r][c] : "0");
		}
		if (sys_is_3x3) {
			lv_label_set_text(sys_var_lbls[r][0], "x+");
			lv_label_set_text(sys_var_lbls[r][1], "y+");
			lv_label_set_text(sys_var_lbls[r][2], "z=");
			lv_obj_set_hidden(sys_var_lbls[r][2], false);
		} else {
			lv_label_set_text(sys_var_lbls[r][0], "x+");
			lv_label_set_text(sys_var_lbls[r][1], "y=");
			lv_obj_set_hidden(sys_var_lbls[r][2], true);
		}
	}
}

static void sys_solve_now(void) {
	char res[384];
	if (sys_is_3x3) {
		double m[3][4];
		for (int r = 0; r < 3; r++)
			for (int c = 0; c < 4; c++)
				m[r][c] = parse_coeff(sys_cells[r][c]);
		calc_solve_3x3(m, res, sizeof(res));
	} else {
		double m[2][3];
		for (int r = 0; r < 2; r++)
			for (int c = 0; c < 3; c++)
				m[r][c] = parse_coeff(sys_cells[r][c]);
		calc_solve_2x2(m, res, sizeof(res));
	}
	lv_label_set_text(sys_res_lbl, res);
}

static void sys_sub_cb(lv_event_t *e) {
	if (tap_blocked())
		return;
	sys_is_3x3 = ((int)(intptr_t)lv_event_get_user_data(e)) == 1;
	sys_paint_sub();
	sys_paint_grid();
	sys_solve_now();
}

static void sys_cell_cb(lv_event_t *e) {
	if (tap_blocked())
		return;
	int packed = (int)(intptr_t)lv_event_get_user_data(e);
	sys_act_r = packed / 4;
	sys_act_c = packed % 4;
	sys_paint_grid();
}

static void sys_key_cb(lv_event_t *e) {
	if (tap_blocked())
		return;
	const char *tok = (const char *)lv_event_get_user_data(e);
	char *buf = sys_cells[sys_act_r][sys_act_c];
	int n = sys_is_3x3 ? 3 : 2;

	if (strcmp(tok, "AC") == 0) {
		buf[0] = '\0';
	} else if (strcmp(tok, "DEL") == 0) {
		str_backspace_token(buf);
	} else if (strcmp(tok, "NEXT") == 0) {
		sys_act_c++;
		if (sys_act_c > n) {
			sys_act_c = 0;
			sys_act_r = (sys_act_r + 1) % n;
		}
	} else if (strcmp(tok, "SOLVE") == 0) {
		sys_solve_now();
		return;
	} else if (strcmp(tok, "±") == 0) {
		if (buf[0] == '-') {
			memmove(buf, buf + 1, strlen(buf));
		} else if (strlen(buf) + 1 < sizeof(sys_cells[0][0])) {
			memmove(buf + 1, buf, strlen(buf) + 1);
			buf[0] = '-';
		}
	} else {
		str_append(buf, sizeof(sys_cells[0][0]), tok);
	}
	sys_paint_grid();
}

static void build_sys_panel(lv_obj_t *parent, int w, int h) {
	lv_obj_t *sub = make_flex_row(parent, 34, 8);
	lv_obj_align(sub, LV_ALIGN_TOP_LEFT, 0, 0);
	sys_sub_btns[0] = make_pill_btn(sub, 100, 34, tr("calc_sys_2x2"), &font_ui_16, sys_sub_cb, (void *)(intptr_t)0,
									&sys_sub_lbls[0]);
	sys_sub_btns[1] = make_pill_btn(sub, 100, 34, tr("calc_sys_3x3"), &font_ui_16, sys_sub_cb, (void *)(intptr_t)1,
									&sys_sub_lbls[1]);
	lv_obj_set_flex_grow(sys_sub_btns[0], 1);
	lv_obj_set_flex_grow(sys_sub_btns[1], 1);

	lv_obj_t *mat = lv_obj_create(parent);
	lv_obj_remove_style_all(mat);
	lv_obj_set_size(mat, w, 128);
	lv_obj_align(mat, LV_ALIGN_TOP_LEFT, 0, 42);
	lv_obj_set_flex_flow(mat, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(mat, 6, 0);
	lv_obj_set_scrollable(mat, false);

	for (int r = 0; r < 3; r++) {
		sys_rows[r] = make_flex_row(mat, 38, 4);
		lv_obj_set_flex_align(sys_rows[r], LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
		for (int c = 0; c < 4; c++) {
			lv_obj_t *b = lv_btn_create(sys_rows[r]);
			lv_obj_set_height(b, 38);
			lv_obj_set_flex_grow(b, 1);
			lv_obj_add_style(b, &theme_style_card, 0);
			lv_obj_set_style_radius(b, 8, 0);
			lv_obj_set_style_shadow_width(b, 0, 0);
			lv_obj_set_style_pad_hor(b, 2, 0);
			lv_obj_add_event_cb(b, sys_cell_cb, LV_EVENT_CLICKED, (void *)(intptr_t)(r * 4 + c));

			lv_obj_t *lbl = lv_label_create(b);
			lv_obj_add_style(lbl, &theme_style_text, 0);
			lv_obj_set_style_text_font(lbl, &font_ui_16, 0);
			lv_label_set_long_mode(lbl, LV_LABEL_LONG_CLIP);
			lv_obj_center(lbl);
			sys_btns[r][c] = b;
			sys_lbls[r][c] = lbl;

			if (c < 3) {
				lv_obj_t *vl = lv_label_create(sys_rows[r]);
				lv_obj_add_style(vl, &theme_style_text_dim, 0);
				lv_obj_set_style_text_font(vl, &font_ui_16, 0);
				sys_var_lbls[r][c] = vl;
			}
		}
	}

	int res_y = 176;
	int res_h = 114;
	lv_obj_t *rcard = lv_obj_create(parent);
	lv_obj_set_size(rcard, w, res_h);
	lv_obj_align(rcard, LV_ALIGN_TOP_LEFT, 0, res_y);
	lv_obj_add_style(rcard, &theme_style_card, 0);
	lv_obj_set_style_radius(rcard, 14, 0);
	lv_obj_set_style_border_width(rcard, 0, 0);
	lv_obj_set_style_shadow_width(rcard, 0, 0);
	lv_obj_set_style_pad_all(rcard, 12, 0);
	lv_obj_set_scroll_dir(rcard, LV_DIR_VER);

	sys_res_lbl = lv_label_create(rcard);
	lv_obj_set_width(sys_res_lbl, w - 24);
	lv_label_set_long_mode(sys_res_lbl, LV_LABEL_LONG_WRAP);
	lv_obj_add_style(sys_res_lbl, &theme_style_text, 0);
	lv_obj_set_style_text_font(sys_res_lbl, &font_ui_18, 0);
	lv_obj_set_style_text_line_space(sys_res_lbl, 4, 0);

	int pad_y = res_y + res_h + 10;
	int pad_h = h - pad_y;
	int gap = 8;
	int kh = (pad_h - 3 * gap) / 4;
	lv_obj_t *pad = lv_obj_create(parent);
	lv_obj_remove_style_all(pad);
	lv_obj_set_size(pad, w, pad_h);
	lv_obj_align(pad, LV_ALIGN_TOP_LEFT, 0, pad_y);
	lv_obj_set_flex_flow(pad, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(pad, gap, 0);
	lv_obj_set_scrollable(pad, false);

	lv_obj_t *sr1 = make_flex_row(pad, kh, 8);
	add_styled_key(sr1, "7", BTN_NUM, &font_ui_24, sys_key_cb, "7");
	add_styled_key(sr1, "8", BTN_NUM, &font_ui_24, sys_key_cb, "8");
	add_styled_key(sr1, "9", BTN_NUM, &font_ui_24, sys_key_cb, "9");
	add_styled_key(sr1, "⌫", BTN_OP, &font_ui_24_bold, sys_key_cb, "DEL");

	lv_obj_t *sr2 = make_flex_row(pad, kh, 8);
	add_styled_key(sr2, "4", BTN_NUM, &font_ui_24, sys_key_cb, "4");
	add_styled_key(sr2, "5", BTN_NUM, &font_ui_24, sys_key_cb, "5");
	add_styled_key(sr2, "6", BTN_NUM, &font_ui_24, sys_key_cb, "6");
	add_styled_key(sr2, tr("calc_clear"), BTN_CLEAR, &font_ui_20_bold, sys_key_cb, "AC");

	lv_obj_t *sr3 = make_flex_row(pad, kh, 8);
	add_styled_key(sr3, "1", BTN_NUM, &font_ui_24, sys_key_cb, "1");
	add_styled_key(sr3, "2", BTN_NUM, &font_ui_24, sys_key_cb, "2");
	add_styled_key(sr3, "3", BTN_NUM, &font_ui_24, sys_key_cb, "3");
	add_styled_key(sr3, tr("calc_next_field"), BTN_SCI, &font_ui_18, sys_key_cb, "NEXT");

	lv_obj_t *sr4 = make_flex_row(pad, kh, 8);
	add_styled_key(sr4, "±", BTN_OP, &font_ui_24, sys_key_cb, "±");
	add_styled_key(sr4, "0", BTN_NUM, &font_ui_24, sys_key_cb, "0");
	add_styled_key(sr4, ".", BTN_NUM, &font_ui_24, sys_key_cb, ".");
	add_styled_key(sr4, tr("calc_solve"), BTN_ACCENT, &font_ui_20_bold, sys_key_cb, "SOLVE");

	sys_paint_sub();
	sys_paint_grid();
	sys_solve_now();
}

// ===========================================================================
// MODE 3: Simplifier (Polynomials + Factoring, Radicals, Fractions, Primes)
// ===========================================================================

static char simp_expr[192] = "(x+2)(x-3)";
static lv_obj_t *simp_expr_lbl, *simp_res_lbl;

static void simp_run(void) {
	char res[384];
	calc_simplify(simp_expr, res, sizeof(res));
	lv_label_set_text(simp_res_lbl, res);
}

static void simp_key_cb(lv_event_t *e) {
	if (tap_blocked())
		return;
	const char *tok = (const char *)lv_event_get_user_data(e);
	if (strcmp(tok, "AC") == 0) {
		simp_expr[0] = '\0';
	} else if (strcmp(tok, "DEL") == 0) {
		str_backspace_token(simp_expr);
	} else if (strcmp(tok, "SIMP") == 0) {
		simp_run();
		return;
	} else {
		str_append(simp_expr, sizeof(simp_expr), tok);
	}
	lv_label_set_text(simp_expr_lbl, simp_expr[0] ? simp_expr : " ");
}

static void simp_preset_cb(lv_event_t *e) {
	if (tap_blocked())
		return;
	const char *ex = (const char *)lv_event_get_user_data(e);
	snprintf(simp_expr, sizeof(simp_expr), "%s", ex);
	lv_label_set_text(simp_expr_lbl, simp_expr);
	simp_run();
}

static void build_simp_panel(lv_obj_t *parent, int w, int h) {
	lv_obj_t *prow = make_flex_row(parent, 32, 6);
	lv_obj_align(prow, LV_ALIGN_TOP_LEFT, 0, 0);
	static const char *const PRESETS[] = {"(x+2)(x-3)", "√48+√12", "12/18+5/6", "360"};
	for (int i = 0; i < 4; i++) {
		add_styled_key(prow, PRESETS[i], BTN_SCI, &font_ui_14, simp_preset_cb, (void *)PRESETS[i]);
	}

	lv_obj_t *ibar = make_flex_row(parent, 48, 8);
	lv_obj_align(ibar, LV_ALIGN_TOP_LEFT, 0, 40);
	lv_obj_t *ibox = lv_obj_create(ibar);
	lv_obj_set_height(ibox, 48);
	lv_obj_set_flex_grow(ibox, 1);
	lv_obj_add_style(ibox, &theme_style_card, 0);
	lv_obj_set_style_radius(ibox, 12, 0);
	lv_obj_set_style_border_width(ibox, 0, 0);
	lv_obj_set_style_shadow_width(ibox, 0, 0);
	lv_obj_set_style_pad_hor(ibox, 12, 0);
	lv_obj_set_scrollable(ibox, false);

	simp_expr_lbl = lv_label_create(ibox);
	lv_obj_set_width(simp_expr_lbl, lv_pct(100));
	lv_label_set_long_mode(simp_expr_lbl, LV_LABEL_LONG_CLIP);
	lv_obj_add_style(simp_expr_lbl, &theme_style_text, 0);
	lv_obj_set_style_text_font(simp_expr_lbl, &font_ui_22, 0);
	lv_label_set_text(simp_expr_lbl, simp_expr);
	lv_obj_align(simp_expr_lbl, LV_ALIGN_LEFT_MID, 0, 0);

	lv_obj_t *sbtn = lv_btn_create(ibar);
	lv_obj_set_size(sbtn, 76, 48);
	lv_obj_add_style(sbtn, &theme_style_accent_bg, 0);
	lv_obj_add_style(sbtn, &theme_style_card_pressed, LV_STATE_PRESSED);
	lv_obj_set_style_radius(sbtn, 12, 0);
	lv_obj_set_style_border_width(sbtn, 0, 0);
	lv_obj_set_style_shadow_width(sbtn, 0, 0);
	lv_obj_add_event_cb(sbtn, simp_key_cb, LV_EVENT_CLICKED, "SIMP");
	lv_obj_t *sl = lv_label_create(sbtn);
	lv_label_set_text(sl, tr("calc_tab_simp"));
	lv_obj_set_style_text_font(sl, &font_ui_18, 0);
	lv_obj_center(sl);
	register_btn(sbtn, sl, BTN_ACCENT);

	int res_y = 96;
	int res_h = 152;
	lv_obj_t *rcard = lv_obj_create(parent);
	lv_obj_set_size(rcard, w, res_h);
	lv_obj_align(rcard, LV_ALIGN_TOP_LEFT, 0, res_y);
	lv_obj_add_style(rcard, &theme_style_card, 0);
	lv_obj_set_style_radius(rcard, 14, 0);
	lv_obj_set_style_border_width(rcard, 0, 0);
	lv_obj_set_style_shadow_width(rcard, 0, 0);
	lv_obj_set_style_pad_all(rcard, 14, 0);
	lv_obj_set_scroll_dir(rcard, LV_DIR_VER);

	simp_res_lbl = lv_label_create(rcard);
	lv_obj_set_width(simp_res_lbl, w - 28);
	lv_label_set_long_mode(simp_res_lbl, LV_LABEL_LONG_WRAP);
	lv_obj_add_style(simp_res_lbl, &theme_style_text, 0);
	lv_obj_set_style_text_font(simp_res_lbl, &font_ui_20, 0);
	lv_obj_set_style_text_line_space(simp_res_lbl, 4, 0);

	int pad_y = res_y + res_h + 10;
	int pad_h = h - pad_y;
	int gap = 8;
	int kh = (pad_h - 4 * gap) / 5;
	lv_obj_t *pad = lv_obj_create(parent);
	lv_obj_remove_style_all(pad);
	lv_obj_set_size(pad, w, pad_h);
	lv_obj_align(pad, LV_ALIGN_TOP_LEFT, 0, pad_y);
	lv_obj_set_flex_flow(pad, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(pad, gap, 0);
	lv_obj_set_scrollable(pad, false);

	lv_obj_t *r1 = make_flex_row(pad, kh, 6);
	add_styled_key(r1, "x", BTN_SCI, &font_ui_20_bold, simp_key_cb, "x");
	add_styled_key(r1, "^", BTN_SCI, &font_ui_20, simp_key_cb, "^");
	add_styled_key(r1, "√", BTN_SCI, &font_ui_20, simp_key_cb, "√(");
	add_styled_key(r1, "(", BTN_SCI, &font_ui_20, simp_key_cb, "(");
	add_styled_key(r1, ")", BTN_SCI, &font_ui_20, simp_key_cb, ")");

	lv_obj_t *r2 = make_flex_row(pad, kh, 6);
	add_styled_key(r2, "7", BTN_NUM, &font_ui_22, simp_key_cb, "7");
	add_styled_key(r2, "8", BTN_NUM, &font_ui_22, simp_key_cb, "8");
	add_styled_key(r2, "9", BTN_NUM, &font_ui_22, simp_key_cb, "9");
	add_styled_key(r2, "+", BTN_OP, &font_ui_22, simp_key_cb, "+");
	add_styled_key(r2, tr("calc_clear"), BTN_CLEAR, &font_ui_18, simp_key_cb, "AC");

	lv_obj_t *r3 = make_flex_row(pad, kh, 6);
	add_styled_key(r3, "4", BTN_NUM, &font_ui_22, simp_key_cb, "4");
	add_styled_key(r3, "5", BTN_NUM, &font_ui_22, simp_key_cb, "5");
	add_styled_key(r3, "6", BTN_NUM, &font_ui_22, simp_key_cb, "6");
	add_styled_key(r3, "−", BTN_OP, &font_ui_22, simp_key_cb, "-");
	add_styled_key(r3, "⌫", BTN_OP, &font_ui_22_bold, simp_key_cb, "DEL");

	lv_obj_t *r4 = make_flex_row(pad, kh, 6);
	add_styled_key(r4, "1", BTN_NUM, &font_ui_22, simp_key_cb, "1");
	add_styled_key(r4, "2", BTN_NUM, &font_ui_22, simp_key_cb, "2");
	add_styled_key(r4, "3", BTN_NUM, &font_ui_22, simp_key_cb, "3");
	add_styled_key(r4, "×", BTN_OP, &font_ui_22, simp_key_cb, "*");
	add_styled_key(r4, "÷", BTN_OP, &font_ui_22, simp_key_cb, "/");

	lv_obj_t *r5 = make_flex_row(pad, kh, 6);
	add_styled_key(r5, "0", BTN_NUM, &font_ui_22, simp_key_cb, "0");
	add_styled_key(r5, ".", BTN_NUM, &font_ui_22, simp_key_cb, ".");
	add_styled_key(r5, "x²", BTN_SCI, &font_ui_18, simp_key_cb, "^2");
	add_styled_key(r5, "x³", BTN_SCI, &font_ui_18, simp_key_cb, "^3");
	add_styled_key(r5, "=", BTN_ACCENT, &font_ui_24, simp_key_cb, "SIMP");

	simp_run();
}

// ===========================================================================
// MODE 4: Unit Converter (11 categories)
// ===========================================================================

static int unit_cat = 0;
static int unit_from = 2; // m
static int unit_to = 3;   // km
static char unit_in[32] = "1000";

static lv_obj_t *unit_cat_btns[CALC_UNIT_CAT_COUNT], *unit_cat_lbls[CALC_UNIT_CAT_COUNT];
static lv_obj_t *unit_from_sym, *unit_from_name, *unit_from_val;
static lv_obj_t *unit_to_sym, *unit_to_name, *unit_to_val;

static void unit_paint_cats(void) {
	const theme_palette_t *t = theme();
	for (int i = 0; i < CALC_UNIT_CAT_COUNT; i++) {
		bool on = (i == unit_cat);
		lv_obj_set_style_bg_color(unit_cat_btns[i], on ? t->accent : t->surface_pressed, 0);
		lv_obj_set_style_text_color(unit_cat_lbls[i], on ? lv_color_white() : t->text_primary, 0);
	}
}

static void unit_update_display(void) {
	const calc_unit_cat_t *c = calc_unit_category(unit_cat);
	if (unit_from >= c->unit_count)
		unit_from = 0;
	if (unit_to >= c->unit_count)
		unit_to = c->unit_count > 1 ? 1 : 0;

	lv_label_set_text_fmt(unit_from_sym, "%s ▾", c->names[unit_from]);
	lv_label_set_text(unit_from_name, c->symbols[unit_from]);
	lv_label_set_text(unit_from_val, unit_in[0] ? unit_in : "0");

	double iv = strtod(unit_in[0] ? unit_in : "0", NULL);
	double ov = calc_unit_convert(unit_cat, unit_from, unit_to, iv);
	char obuf[48];
	calc_format_num(ov, obuf, sizeof(obuf));

	lv_label_set_text_fmt(unit_to_sym, "%s ▾", c->names[unit_to]);
	lv_label_set_text(unit_to_name, c->symbols[unit_to]);
	lv_label_set_text(unit_to_val, obuf);
	lv_obj_set_style_text_color(unit_to_val, theme()->accent, 0);
}

static void unit_cat_cb(lv_event_t *e) {
	if (tap_blocked())
		return;
	unit_cat = (int)(intptr_t)lv_event_get_user_data(e);
	const calc_unit_cat_t *c = calc_unit_category(unit_cat);
	unit_from = 0;
	unit_to = c->unit_count > 1 ? 1 : 0;
	snprintf(unit_in, sizeof(unit_in), "1");
	unit_paint_cats();
	unit_update_display();
}

static void unit_pick_cb(lv_event_t *e) {
	if (tap_blocked())
		return;
	bool is_to = ((int)(intptr_t)lv_event_get_user_data(e)) == 1;
	const calc_unit_cat_t *c = calc_unit_category(unit_cat);
	if (is_to)
		unit_to = (unit_to + 1) % c->unit_count;
	else
		unit_from = (unit_from + 1) % c->unit_count;
	unit_update_display();
}

static void unit_key_cb(lv_event_t *e) {
	if (tap_blocked())
		return;
	const char *tok = (const char *)lv_event_get_user_data(e);
	if (strcmp(tok, "AC") == 0) {
		unit_in[0] = '\0';
	} else if (strcmp(tok, "DEL") == 0) {
		str_backspace_token(unit_in);
	} else if (strcmp(tok, "SWAP") == 0) {
		int t = unit_from;
		unit_from = unit_to;
		unit_to = t;
	} else if (strcmp(tok, "±") == 0) {
		if (unit_in[0] == '-') {
			memmove(unit_in, unit_in + 1, strlen(unit_in));
		} else if (strlen(unit_in) + 1 < sizeof(unit_in)) {
			memmove(unit_in + 1, unit_in, strlen(unit_in) + 1);
			unit_in[0] = '-';
		}
	} else if (strcmp(tok, ".") == 0) {
		if (!strchr(unit_in, '.')) {
			if (!unit_in[0])
				str_append(unit_in, sizeof(unit_in), "0");
			str_append(unit_in, sizeof(unit_in), ".");
		}
	} else {
		if (strcmp(unit_in, "0") == 0)
			unit_in[0] = '\0';
		str_append(unit_in, sizeof(unit_in), tok);
	}
	unit_update_display();
}

static void make_unit_card(lv_obj_t *parent, int y, int w, int is_to, lv_obj_t **sym_out, lv_obj_t **name_out,
						   lv_obj_t **val_out) {
	lv_obj_t *card = lv_obj_create(parent);
	lv_obj_set_size(card, w, 74);
	lv_obj_align(card, LV_ALIGN_TOP_LEFT, 0, y);
	lv_obj_add_style(card, &theme_style_card, 0);
	lv_obj_set_style_radius(card, 14, 0);
	lv_obj_set_style_border_width(card, 0, 0);
	lv_obj_set_style_shadow_width(card, 0, 0);
	lv_obj_set_style_pad_hor(card, 12, 0);
	lv_obj_set_style_pad_ver(card, 8, 0);
	lv_obj_set_flex_flow(card, LV_FLEX_FLOW_ROW);
	lv_obj_set_flex_align(card, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
	lv_obj_set_scrollable(card, false);

	lv_obj_t *ubtn = lv_btn_create(card);
	lv_obj_set_size(ubtn, 156, 54);
	lv_obj_add_style(ubtn, &theme_style_card_pressed, LV_STATE_PRESSED);
	lv_obj_set_style_bg_opa(ubtn, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(ubtn, 0, 0);
	lv_obj_set_style_shadow_width(ubtn, 0, 0);
	lv_obj_set_style_pad_all(ubtn, 0, 0);
	lv_obj_set_flex_flow(ubtn, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(ubtn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
	lv_obj_add_event_cb(ubtn, unit_pick_cb, LV_EVENT_CLICKED, (void *)(intptr_t)is_to);

	*sym_out = lv_label_create(ubtn);
	lv_obj_add_style(*sym_out, &theme_style_text, 0);
	lv_obj_set_style_text_font(*sym_out, &font_ui_20_bold, 0);
	lv_label_set_long_mode(*sym_out, LV_LABEL_LONG_DOT);
	lv_obj_set_style_max_width(*sym_out, 154, 0);

	*name_out = lv_label_create(ubtn);
	lv_obj_add_style(*name_out, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(*name_out, &font_ui_14, 0);

	*val_out = lv_label_create(card);
	lv_obj_set_flex_grow(*val_out, 1);
	lv_label_set_long_mode(*val_out, LV_LABEL_LONG_CLIP);
	lv_obj_add_style(*val_out, &theme_style_text, 0);
	lv_obj_set_style_text_font(*val_out, &font_ui_28, 0);
	lv_obj_set_style_text_align(*val_out, LV_TEXT_ALIGN_RIGHT, 0);
}

static void build_unit_panel(lv_obj_t *parent, int w, int h) {
	lv_obj_t *cats = lv_obj_create(parent);
	lv_obj_remove_style_all(cats);
	lv_obj_set_size(cats, w, 38);
	lv_obj_align(cats, LV_ALIGN_TOP_LEFT, 0, 0);
	lv_obj_set_flex_flow(cats, LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_column(cats, 6, 0);
	lv_obj_set_scroll_dir(cats, LV_DIR_HOR);
	lv_obj_set_scrollbar_mode(cats, LV_SCROLLBAR_MODE_OFF);

	for (int i = 0; i < CALC_UNIT_CAT_COUNT; i++) {
		const calc_unit_cat_t *c = calc_unit_category(i);
		lv_obj_t *b = make_pill_btn(cats, LV_SIZE_CONTENT, 36, tr(c->cat_key), &font_ui_16, unit_cat_cb,
									(void *)(intptr_t)i, &unit_cat_lbls[i]);
		lv_obj_set_style_pad_hor(b, 14, 0);
		unit_cat_btns[i] = b;
	}

	make_unit_card(parent, 46, w, 0, &unit_from_sym, &unit_from_name, &unit_from_val);
	make_unit_card(parent, 128, w, 1, &unit_to_sym, &unit_to_name, &unit_to_val);

	int pad_y = 212;
	int pad_h = h - pad_y;
	int gap = 8;
	int kh = (pad_h - 3 * gap) / 4;
	lv_obj_t *pad = lv_obj_create(parent);
	lv_obj_remove_style_all(pad);
	lv_obj_set_size(pad, w, pad_h);
	lv_obj_align(pad, LV_ALIGN_TOP_LEFT, 0, pad_y);
	lv_obj_set_flex_flow(pad, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(pad, gap, 0);
	lv_obj_set_scrollable(pad, false);

	lv_obj_t *ur1 = make_flex_row(pad, kh, 10);
	add_styled_key(ur1, "7", BTN_NUM, &font_ui_26, unit_key_cb, "7");
	add_styled_key(ur1, "8", BTN_NUM, &font_ui_26, unit_key_cb, "8");
	add_styled_key(ur1, "9", BTN_NUM, &font_ui_26, unit_key_cb, "9");
	add_styled_key(ur1, "⌫", BTN_OP, &font_ui_24_bold, unit_key_cb, "DEL");

	lv_obj_t *ur2 = make_flex_row(pad, kh, 10);
	add_styled_key(ur2, "4", BTN_NUM, &font_ui_26, unit_key_cb, "4");
	add_styled_key(ur2, "5", BTN_NUM, &font_ui_26, unit_key_cb, "5");
	add_styled_key(ur2, "6", BTN_NUM, &font_ui_26, unit_key_cb, "6");
	add_styled_key(ur2, tr("calc_clear"), BTN_CLEAR, &font_ui_20_bold, unit_key_cb, "AC");

	lv_obj_t *ur3 = make_flex_row(pad, kh, 10);
	add_styled_key(ur3, "1", BTN_NUM, &font_ui_26, unit_key_cb, "1");
	add_styled_key(ur3, "2", BTN_NUM, &font_ui_26, unit_key_cb, "2");
	add_styled_key(ur3, "3", BTN_NUM, &font_ui_26, unit_key_cb, "3");
	add_styled_key(ur3, "±", BTN_OP, &font_ui_26, unit_key_cb, "±");

	lv_obj_t *ur4 = make_flex_row(pad, kh, 10);
	add_styled_key(ur4, "0", BTN_NUM, &font_ui_26, unit_key_cb, "0");
	add_styled_key(ur4, "00", BTN_NUM, &font_ui_22, unit_key_cb, "00");
	add_styled_key(ur4, ".", BTN_NUM, &font_ui_26, unit_key_cb, ".");
	add_styled_key(ur4, "⇅", BTN_ACCENT, &font_ui_24, unit_key_cb, "SWAP");

	unit_paint_cats();
	unit_update_display();
}

// ===========================================================================
// MODE 5: Interactive Function Grapher
// ===========================================================================

static char graph_f[2][160] = {"x^2-2", "sin(x)"};
static int graph_active_fn = 0;
static bool graph_editing = false;
static bool graph_trace = false;
static double g_cx = 0.0, g_cy = 0.0;
static double g_xspan = 12.0; // full horizontal span
static double g_trace_x = 0.0;

static lv_obj_t *gf_btns[2], *gf_lbls[2];
static lv_obj_t *gf_edit_btn, *gf_edit_lbl;
static lv_obj_t *graph_canvas, *graph_info_lbl, *graph_toolbar;
static lv_obj_t *graph_trace_btn, *graph_trace_lbl;
static lv_obj_t *graph_ed_box, *graph_ed_lbl;
static lv_obj_t *graph_corner_xl, *graph_corner_xr, *graph_corner_yt, *graph_corner_yb;

static bool g_dragging = false;
static lv_point_t g_drag_prev;

static void graph_paint_chips(void) {
	const theme_palette_t *t = theme();
	lv_label_set_text_fmt(gf_lbls[0], "f₁: %s", graph_f[0][0] ? graph_f[0] : "-");
	lv_label_set_text_fmt(gf_lbls[1], "f₂: %s", graph_f[1][0] ? graph_f[1] : "-");
	for (int i = 0; i < 2; i++) {
		bool act = (i == graph_active_fn);
		lv_obj_set_style_border_width(gf_btns[i], act ? 2 : 0, 0);
		lv_obj_set_style_border_color(gf_btns[i], i == 0 ? lv_color_hex(0x3584E4) : lv_color_hex(0xFF7800), 0);
	}
	lv_obj_set_style_bg_color(gf_edit_btn, graph_editing ? t->accent : t->surface_pressed, 0);
	lv_obj_set_style_text_color(gf_edit_lbl, graph_editing ? lv_color_white() : t->text_primary, 0);
	lv_label_set_text(gf_edit_lbl, graph_editing ? tr("calc_done") : tr("calc_edit"));

	if (graph_trace_btn && graph_trace_lbl) {
		lv_obj_set_style_bg_color(graph_trace_btn, graph_trace ? t->accent : t->surface_pressed, 0);
		lv_obj_set_style_text_color(graph_trace_lbl, graph_trace ? lv_color_white() : t->text_primary, 0);
	}
}

static void graph_update_info(void) {
	if (!graph_info_lbl)
		return;
	int cw = lv_obj_get_width(graph_canvas);
	int ch = lv_obj_get_height(graph_canvas);
	double yspan = (cw > 0) ? (g_xspan * (double)ch / (double)cw) : g_xspan;
	double x0 = g_cx - g_xspan * 0.5, x1 = g_cx + g_xspan * 0.5;
	double y0 = g_cy - yspan * 0.5, y1 = g_cy + yspan * 0.5;

	if (graph_corner_xl) {
		char b[24];
		calc_format_num(x0, b, sizeof(b));
		lv_label_set_text(graph_corner_xl, b);
		calc_format_num(x1, b, sizeof(b));
		lv_label_set_text(graph_corner_xr, b);
		calc_format_num(y1, b, sizeof(b));
		lv_label_set_text(graph_corner_yt, b);
		calc_format_num(y0, b, sizeof(b));
		lv_label_set_text(graph_corner_yb, b);
	}

	if (graph_trace) {
		char sx[24], sy1[24], sy2[24];
		calc_format_num(g_trace_x, sx, sizeof(sx));
		double v1 = 0.0, v2 = 0.0;
		if (graph_f[0][0] && calc_eval_x(graph_f[0], g_trace_x, false, 0.0, &v1) == CALC_OK)
			calc_format_num(v1, sy1, sizeof(sy1));
		else
			snprintf(sy1, sizeof(sy1), "--");
		if (graph_f[1][0] && calc_eval_x(graph_f[1], g_trace_x, false, 0.0, &v2) == CALC_OK)
			calc_format_num(v2, sy2, sizeof(sy2));
		else
			snprintf(sy2, sizeof(sy2), "--");
		lv_label_set_text_fmt(graph_info_lbl, "x=%s  f₁=%s  f₂=%s", sx, sy1, sy2);
	} else {
		char lx[24], rx[24];
		calc_format_num(x0, lx, sizeof(lx));
		calc_format_num(x1, rx, sizeof(rx));
		lv_label_set_text_fmt(graph_info_lbl, "横轴:[%s, %s] · %s", lx, rx, tr("calc_graph_hint"));
	}
}

static double nice_grid_step(double span) {
	double raw = span / 6.0;
	if (raw <= 0.0)
		return 1.0;
	double mag = pow(10.0, floor(log10(raw)));
	double norm = raw / mag;
	if (norm < 1.5)
		return 1.0 * mag;
	if (norm < 3.5)
		return 2.0 * mag;
	if (norm < 7.5)
		return 5.0 * mag;
	return 10.0 * mag;
}

static void draw_clipped_line(lv_layer_t *layer, const lv_area_t *area, float x1, float y1, float x2, float y2,
							  int width, lv_color_t color, lv_opa_t opa) {
	// Skip segments completely outside vertical bounds
	if ((y1 < (float)area->y1 && y2 < (float)area->y1) || (y1 > (float)area->y2 && y2 > (float)area->y2)) {
		return;
	}
	// Clip vertically to [area->y1, area->y2] linearly
	if (y1 != y2) {
		if (y1 < (float)area->y1) {
			float t = ((float)area->y1 - y1) / (y2 - y1);
			x1 += t * (x2 - x1);
			y1 = (float)area->y1;
		} else if (y1 > (float)area->y2) {
			float t = ((float)area->y2 - y1) / (y2 - y1);
			x1 += t * (x2 - x1);
			y1 = (float)area->y2;
		}
		if (y2 < (float)area->y1) {
			float t = ((float)area->y1 - y1) / (y2 - y1);
			x2 = x1 + t * (x2 - x1);
			y2 = (float)area->y1;
		} else if (y2 > (float)area->y2) {
			float t = ((float)area->y2 - y1) / (y2 - y1);
			x2 = x1 + t * (x2 - x1);
			y2 = (float)area->y2;
		}
	}

	lv_draw_line_dsc_t dsc;
	lv_draw_line_dsc_init(&dsc);
	dsc.p1.x = (lv_value_precise_t)lroundf(x1);
	dsc.p1.y = (lv_value_precise_t)lroundf(y1);
	dsc.p2.x = (lv_value_precise_t)lroundf(x2);
	dsc.p2.y = (lv_value_precise_t)lroundf(y2);
	dsc.width = width;
	dsc.color = color;
	dsc.opa = opa;
	dsc.round_start = 1;
	dsc.round_end = 1;
	lv_draw_line(layer, &dsc);
}

static void graph_draw_cb(lv_event_t *e) {
	lv_obj_t *obj = lv_event_get_current_target(e);
	lv_layer_t *layer = lv_event_get_layer(e);
	if (!layer)
		return;

	lv_area_t area;
	lv_obj_get_coords(obj, &area);
	float w = (float)lv_area_get_width(&area);
	float h = (float)lv_area_get_height(&area);
	if (w <= 4.0f || h <= 4.0f)
		return;

	const theme_palette_t *t = theme();
	double yspan = g_xspan * ((double)h / (double)w);
	double xmin = g_cx - g_xspan * 0.5;
	double xmax = g_cx + g_xspan * 0.5;
	double ymin = g_cy - yspan * 0.5;
	double ymax = g_cy + yspan * 0.5;
	double step = nice_grid_step(g_xspan);

	// Grid lines
	double gx0 = ceil(xmin / step) * step;
	for (double gx = gx0; gx <= xmax; gx += step) {
		float sx = (float)area.x1 + (float)((gx - xmin) / g_xspan) * w;
		if (sx >= (float)area.x1 && sx <= (float)area.x2) {
			draw_clipped_line(layer, &area, sx, (float)area.y1, sx, (float)area.y2, 1, t->text_secondary, LV_OPA_20);
		}
	}
	double gy0 = ceil(ymin / step) * step;
	for (double gy = gy0; gy <= ymax; gy += step) {
		float sy = (float)area.y2 - (float)((gy - ymin) / yspan) * h;
		if (sy >= (float)area.y1 && sy <= (float)area.y2) {
			draw_clipped_line(layer, &area, (float)area.x1, sy, (float)area.x2, sy, 1, t->text_secondary, LV_OPA_20);
		}
	}

	// Coordinate axes
	if (xmin <= 0.0 && xmax >= 0.0) {
		float ax = (float)area.x1 + (float)((0.0 - xmin) / g_xspan) * w;
		draw_clipped_line(layer, &area, ax, (float)area.y1, ax, (float)area.y2, 2, t->text_secondary, LV_OPA_60);
	}
	if (ymin <= 0.0 && ymax >= 0.0) {
		float ay = (float)area.y2 - (float)((0.0 - ymin) / yspan) * h;
		draw_clipped_line(layer, &area, (float)area.x1, ay, (float)area.x2, ay, 2, t->text_secondary, LV_OPA_60);
	}

	// Plot f1 and f2 (note: grapher plots in radians so trig waves look standard!)
	static const uint32_t COLORS[2] = {0x3584E4, 0xFF7800};
	int samples = (int)w / 2;
	if (samples < 60)
		samples = 60;

	for (int fi = 0; fi < 2; fi++) {
		if (!graph_f[fi][0])
			continue;
		lv_color_t col = lv_color_hex(COLORS[fi]);
		bool prev_ok = false;
		float prev_sx = 0.0f, prev_sy = 0.0f;
		double prev_y = 0.0;

		for (int i = 0; i <= samples; i++) {
			double frac = (double)i / (double)samples;
			double xv = xmin + frac * g_xspan;
			double yv = 0.0;
			bool ok = (calc_eval_x(graph_f[fi], xv, false, 0.0, &yv) == CALC_OK);
			float sx = (float)area.x1 + (float)(frac * (double)w);
			float sy = ok ? ((float)area.y2 - (float)((yv - ymin) / yspan) * h) : 0.0f;

			if (ok && prev_ok && fabs(yv - prev_y) < yspan * 1.4) {
				draw_clipped_line(layer, &area, prev_sx, prev_sy, sx, sy, 3, col, LV_OPA_COVER);
			}
			prev_ok = ok;
			prev_sx = sx;
			prev_sy = sy;
			prev_y = yv;
		}
	}

	// Trace crosshair & dots
	if (graph_trace && g_trace_x >= xmin && g_trace_x <= xmax) {
		float tx = (float)area.x1 + (float)((g_trace_x - xmin) / g_xspan) * w;
		draw_clipped_line(layer, &area, tx, (float)area.y1, tx, (float)area.y2, 1, t->accent, LV_OPA_80);
		for (int fi = 0; fi < 2; fi++) {
			if (!graph_f[fi][0])
				continue;
			double yv = 0.0;
			if (calc_eval_x(graph_f[fi], g_trace_x, false, 0.0, &yv) == CALC_OK) {
				float ty = (float)area.y2 - (float)((yv - ymin) / yspan) * h;
				if (ty >= (float)area.y1 && ty <= (float)area.y2) {
					lv_draw_rect_dsc_t cd;
					lv_draw_rect_dsc_init(&cd);
					cd.bg_color = lv_color_hex(COLORS[fi]);
					cd.radius = LV_RADIUS_CIRCLE;
					lv_area_t ca = {(int32_t)lroundf(tx - 5), (int32_t)lroundf(ty - 5), (int32_t)lroundf(tx + 5),
									(int32_t)lroundf(ty + 5)};
					lv_draw_rect(layer, &cd, &ca);
				}
			}
		}
	}
}

static void graph_touch_cb(lv_event_t *e) {
	lv_event_code_t code = lv_event_get_code(e);
	lv_indev_t *indev = lv_indev_active();
	if (!indev)
		return;
	lv_point_t pt;
	lv_indev_get_point(indev, &pt);

	if (code == LV_EVENT_PRESSED) {
		g_dragging = true;
		g_drag_prev = pt;
		back_gesture_blocked(true);
		if (graph_trace) {
			lv_area_t area;
			lv_obj_get_coords(graph_canvas, &area);
			int cw = lv_area_get_width(&area);
			if (cw > 0) {
				double frac = (double)(pt.x - area.x1) / (double)cw;
				if (frac < 0.0)
					frac = 0.0;
				if (frac > 1.0)
					frac = 1.0;
				g_trace_x = (g_cx - g_xspan * 0.5) + frac * g_xspan;
				graph_update_info();
				lv_obj_invalidate(graph_canvas);
			}
		}
		return;
	}
	if (!g_dragging)
		return;
	if (code == LV_EVENT_PRESSING) {
		lv_area_t area;
		lv_obj_get_coords(graph_canvas, &area);
		int cw = lv_area_get_width(&area);
		int ch = lv_area_get_height(&area);
		if (cw > 0 && ch > 0) {
			if (graph_trace) {
				double frac = (double)(pt.x - area.x1) / (double)cw;
				if (frac < 0.0)
					frac = 0.0;
				if (frac > 1.0)
					frac = 1.0;
				g_trace_x = (g_cx - g_xspan * 0.5) + frac * g_xspan;
			} else {
				double yspan = g_xspan * ((double)ch / (double)cw);
				int dx = pt.x - g_drag_prev.x;
				int dy = pt.y - g_drag_prev.y;
				g_cx -= ((double)dx / (double)cw) * g_xspan;
				g_cy += ((double)dy / (double)ch) * yspan;
			}
			g_drag_prev = pt;
			graph_update_info();
			lv_obj_invalidate(graph_canvas);
		}
		return;
	}
	if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
		g_dragging = false;
		back_gesture_blocked(false);
	}
}

static void graph_set_editing(bool ed) {
	graph_editing = ed;
	if (ed)
		lv_label_set_text(graph_ed_lbl, graph_f[graph_active_fn][0] ? graph_f[graph_active_fn] : " ");
	lv_obj_set_hidden(graph_canvas, ed);
	lv_obj_set_hidden(graph_info_lbl, ed);
	lv_obj_set_hidden(graph_toolbar, ed);
	lv_obj_set_hidden(graph_ed_box, !ed);
	graph_paint_chips();
	if (!ed) {
		graph_update_info();
		lv_obj_invalidate(graph_canvas);
	}
}

static void graph_fn_chip_cb(lv_event_t *e) {
	if (tap_blocked())
		return;
	int fi = (int)(intptr_t)lv_event_get_user_data(e);
	graph_active_fn = fi;
	if (!graph_editing)
		graph_set_editing(true);
	else {
		lv_label_set_text(graph_ed_lbl, graph_f[fi][0] ? graph_f[fi] : " ");
		graph_paint_chips();
	}
}

static void graph_edit_toggle_cb(lv_event_t *e) {
	(void)e;
	if (tap_blocked())
		return;
	graph_set_editing(!graph_editing);
}

static void graph_ed_key_cb(lv_event_t *e) {
	if (tap_blocked())
		return;
	const char *tok = (const char *)lv_event_get_user_data(e);
	char *buf = graph_f[graph_active_fn];
	if (strcmp(tok, "AC") == 0)
		buf[0] = '\0';
	else if (strcmp(tok, "DEL") == 0)
		str_backspace_token(buf);
	else if (strcmp(tok, "DONE") == 0) {
		graph_set_editing(false);
		return;
	} else
		str_append(buf, sizeof(graph_f[0]), tok);
	lv_label_set_text(graph_ed_lbl, buf[0] ? buf : " ");
	graph_paint_chips();
}

static void graph_preset_cb(lv_event_t *e) {
	if (tap_blocked())
		return;
	const char *ex = (const char *)lv_event_get_user_data(e);
	snprintf(graph_f[graph_active_fn], sizeof(graph_f[0]), "%s", ex);
	lv_label_set_text(graph_ed_lbl, ex);
	graph_paint_chips();
}

static void graph_find_roots_now(void) {
	double xmin = g_cx - g_xspan * 0.5, xmax = g_cx + g_xspan * 0.5;
	double step = g_xspan / 200.0;
	const char *f1 = graph_f[0];
	const char *f2 = graph_f[1];
	double roots[4];
	int nr = 0;

	// Prefer intersections if both f1 & f2 exist, otherwise zeros of active fn
	bool inter = (f1[0] && f2[0]);
	const char *fn = graph_f[graph_active_fn][0] ? graph_f[graph_active_fn] : f1;
	if (!inter && (!fn || !fn[0]))
		return;

	double x0 = xmin, y0 = 0.0, a0 = 0.0, b0 = 0.0;
	bool ok0 = inter ? (calc_eval_x(f1, x0, false, 0.0, &a0) == CALC_OK &&
						calc_eval_x(f2, x0, false, 0.0, &b0) == CALC_OK)
					 : (calc_eval_x(fn, x0, false, 0.0, &y0) == CALC_OK);
	if (inter && ok0)
		y0 = a0 - b0;

	for (double x1 = xmin + step; x1 <= xmax && nr < 4; x1 += step) {
		double y1 = 0.0, a1 = 0.0, b1 = 0.0;
		bool ok1 = inter ? (calc_eval_x(f1, x1, false, 0.0, &a1) == CALC_OK &&
							calc_eval_x(f2, x1, false, 0.0, &b1) == CALC_OK)
						 : (calc_eval_x(fn, x1, false, 0.0, &y1) == CALC_OK);
		if (inter && ok1)
			y1 = a1 - b1;
		if (ok0 && ok1 && ((y0 <= 0.0 && y1 >= 0.0) || (y0 >= 0.0 && y1 <= 0.0)) && fabs(y1 - y0) < g_xspan * 4.0) {
			double lo = x0, hi = x1, flo = y0;
			for (int it = 0; it < 40; it++) {
				double m = 0.5 * (lo + hi), fm = 0.0, am = 0.0, bm = 0.0;
				bool okm = inter ? (calc_eval_x(f1, m, false, 0.0, &am) == CALC_OK &&
									calc_eval_x(f2, m, false, 0.0, &bm) == CALC_OK)
								 : (calc_eval_x(fn, m, false, 0.0, &fm) == CALC_OK);
				if (!okm)
					break;
				if (inter)
					fm = am - bm;
				if ((flo <= 0.0 && fm >= 0.0) || (flo >= 0.0 && fm <= 0.0))
					hi = m;
				else {
					lo = m;
					flo = fm;
				}
			}
			double r = 0.5 * (lo + hi);
			if (nr == 0 || fabs(r - roots[nr - 1]) > step * 0.5)
				roots[nr++] = r;
		}
		x0 = x1;
		y0 = y1;
		ok0 = ok1;
	}

	if (nr == 0) {
		lv_label_set_text(graph_info_lbl, inter ? tr("calc_no_inter") : tr("calc_no_roots"));
		return;
	}
	char out[128];
	size_t used = (size_t)snprintf(out, sizeof(out), inter ? "交点 x=" : "零点 x=");
	for (int i = 0; i < nr; i++) {
		char b[24];
		calc_format_num(roots[i], b, sizeof(b));
		used += (size_t)snprintf(out + used, sizeof(out) - used, "%s%s", i ? ", " : "", b);
	}
	lv_label_set_text(graph_info_lbl, out);
	g_trace_x = roots[0];
	graph_trace = true;
	graph_paint_chips();
	lv_obj_invalidate(graph_canvas);
}

static void graph_tool_cb(lv_event_t *e) {
	if (tap_blocked())
		return;
	int op = (int)(intptr_t)lv_event_get_user_data(e);
	if (op == 0) { // Zoom In
		if (g_xspan > 0.2)
			g_xspan *= 0.65;
	} else if (op == 1) { // Zoom Out
		if (g_xspan < 2000.0)
			g_xspan *= 1.5;
	} else if (op == 2) { // Reset 1:1
		g_cx = 0.0;
		g_cy = 0.0;
		g_xspan = 12.0;
		g_trace_x = 0.0;
	} else if (op == 3) { // Toggle Trace
		graph_trace = !graph_trace;
		if (graph_trace)
			g_trace_x = g_cx;
		graph_paint_chips();
	} else if (op == 4) { // Zeros / Intersections
		graph_find_roots_now();
		return;
	}
	graph_update_info();
	lv_obj_invalidate(graph_canvas);
}

static void build_graph_panel(lv_obj_t *parent, int w, int h) {
	lv_obj_t *top = make_flex_row(parent, 38, 6);
	lv_obj_align(top, LV_ALIGN_TOP_LEFT, 0, 0);

	for (int i = 0; i < 2; i++) {
		lv_obj_t *b = lv_btn_create(top);
		lv_obj_set_height(b, 38);
		lv_obj_set_flex_grow(b, 2);
		lv_obj_add_style(b, &theme_style_card, 0);
		lv_obj_set_style_radius(b, 10, 0);
		lv_obj_set_style_shadow_width(b, 0, 0);
		lv_obj_set_style_pad_hor(b, 8, 0);
		lv_obj_add_event_cb(b, graph_fn_chip_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);

		lv_obj_t *l = lv_label_create(b);
		lv_obj_set_width(l, lv_pct(100));
		lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
		lv_obj_add_style(l, &theme_style_text, 0);
		lv_obj_set_style_text_font(l, &font_ui_16, 0);
		lv_obj_center(l);
		gf_btns[i] = b;
		gf_lbls[i] = l;
	}
	gf_edit_btn = make_pill_btn(top, 76, 38, tr("calc_edit"), &font_ui_16, graph_edit_toggle_cb, NULL, &gf_edit_lbl);

	// Canvas card
	int cy = 46;
	int tb_h = 44;
	int info_h = 26;
	int ch = h - cy - info_h - tb_h - 14;
	if (ch < 200)
		ch = 200;

	graph_canvas = lv_obj_create(parent);
	lv_obj_set_size(graph_canvas, w, ch);
	lv_obj_align(graph_canvas, LV_ALIGN_TOP_LEFT, 0, cy);
	lv_obj_add_style(graph_canvas, &theme_style_card, 0);
	lv_obj_set_style_radius(graph_canvas, 14, 0);
	lv_obj_set_style_border_width(graph_canvas, 0, 0);
	lv_obj_set_style_shadow_width(graph_canvas, 0, 0);
	lv_obj_set_style_pad_all(graph_canvas, 0, 0);
	lv_obj_set_scrollable(graph_canvas, false);
	lv_obj_add_event_cb(graph_canvas, graph_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
	lv_obj_add_event_cb(graph_canvas, graph_touch_cb, LV_EVENT_PRESSED, NULL);
	lv_obj_add_event_cb(graph_canvas, graph_touch_cb, LV_EVENT_PRESSING, NULL);
	lv_obj_add_event_cb(graph_canvas, graph_touch_cb, LV_EVENT_RELEASED, NULL);
	lv_obj_add_event_cb(graph_canvas, graph_touch_cb, LV_EVENT_PRESS_LOST, NULL);

	graph_corner_yt = lv_label_create(graph_canvas);
	lv_obj_add_style(graph_corner_yt, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(graph_corner_yt, &font_ui_14, 0);
	lv_obj_align(graph_corner_yt, LV_ALIGN_TOP_MID, 0, 4);

	graph_corner_yb = lv_label_create(graph_canvas);
	lv_obj_add_style(graph_corner_yb, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(graph_corner_yb, &font_ui_14, 0);
	lv_obj_align(graph_corner_yb, LV_ALIGN_BOTTOM_MID, 0, -4);

	graph_corner_xl = lv_label_create(graph_canvas);
	lv_obj_add_style(graph_corner_xl, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(graph_corner_xl, &font_ui_14, 0);
	lv_obj_align(graph_corner_xl, LV_ALIGN_LEFT_MID, 6, 0);

	graph_corner_xr = lv_label_create(graph_canvas);
	lv_obj_add_style(graph_corner_xr, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(graph_corner_xr, &font_ui_14, 0);
	lv_obj_align(graph_corner_xr, LV_ALIGN_RIGHT_MID, -6, 0);

	graph_info_lbl = lv_label_create(parent);
	lv_obj_set_size(graph_info_lbl, w, info_h);
	lv_obj_align(graph_info_lbl, LV_ALIGN_TOP_LEFT, 0, cy + ch + 4);
	lv_label_set_long_mode(graph_info_lbl, LV_LABEL_LONG_DOT);
	lv_obj_add_style(graph_info_lbl, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(graph_info_lbl, &font_ui_16, 0);

	graph_toolbar = make_flex_row(parent, tb_h, 6);
	lv_obj_align(graph_toolbar, LV_ALIGN_BOTTOM_LEFT, 0, 0);
	add_styled_key(graph_toolbar, "+", BTN_NUM, &font_ui_24, graph_tool_cb, (void *)(intptr_t)0);
	add_styled_key(graph_toolbar, "−", BTN_NUM, &font_ui_24, graph_tool_cb, (void *)(intptr_t)1);
	add_styled_key(graph_toolbar, tr("calc_reset"), BTN_SCI, &font_ui_16, graph_tool_cb, (void *)(intptr_t)2);
	graph_trace_btn = make_pill_btn(graph_toolbar, 80, tb_h, tr("calc_trace"), &font_ui_16, graph_tool_cb,
									(void *)(intptr_t)3, &graph_trace_lbl);
	lv_obj_set_flex_grow(graph_trace_btn, 1);
	lv_obj_set_style_radius(graph_trace_btn, 12, 0);
	add_styled_key(graph_toolbar, tr("calc_roots"), BTN_SCI, &font_ui_16, graph_tool_cb, (void *)(intptr_t)4);

	// Formula editor overlay
	int ed_h = h - cy;
	graph_ed_box = lv_obj_create(parent);
	lv_obj_remove_style_all(graph_ed_box);
	lv_obj_set_size(graph_ed_box, w, ed_h);
	lv_obj_align(graph_ed_box, LV_ALIGN_TOP_LEFT, 0, cy);
	lv_obj_set_scrollable(graph_ed_box, false);
	lv_obj_set_hidden(graph_ed_box, true);

	lv_obj_t *ed_bar = make_flex_row(graph_ed_box, 52, 8);
	lv_obj_align(ed_bar, LV_ALIGN_TOP_LEFT, 0, 0);

	lv_obj_t *ed_disp = lv_obj_create(ed_bar);
	lv_obj_set_height(ed_disp, 52);
	lv_obj_set_flex_grow(ed_disp, 1);
	lv_obj_add_style(ed_disp, &theme_style_card, 0);
	lv_obj_set_style_radius(ed_disp, 12, 0);
	lv_obj_set_style_border_width(ed_disp, 0, 0);
	lv_obj_set_style_shadow_width(ed_disp, 0, 0);
	lv_obj_set_style_pad_hor(ed_disp, 14, 0);
	lv_obj_set_scrollable(ed_disp, false);

	graph_ed_lbl = lv_label_create(ed_disp);
	lv_obj_set_width(graph_ed_lbl, lv_pct(100));
	lv_label_set_long_mode(graph_ed_lbl, LV_LABEL_LONG_CLIP);
	lv_obj_add_style(graph_ed_lbl, &theme_style_text, 0);
	lv_obj_set_style_text_font(graph_ed_lbl, &font_ui_24, 0);
	lv_obj_align(graph_ed_lbl, LV_ALIGN_LEFT_MID, 0, 0);

	lv_obj_t *plot_btn = lv_btn_create(ed_bar);
	lv_obj_set_size(plot_btn, 78, 52);
	lv_obj_add_style(plot_btn, &theme_style_accent_bg, 0);
	lv_obj_add_style(plot_btn, &theme_style_card_pressed, LV_STATE_PRESSED);
	lv_obj_set_style_radius(plot_btn, 12, 0);
	lv_obj_set_style_border_width(plot_btn, 0, 0);
	lv_obj_set_style_shadow_width(plot_btn, 0, 0);
	lv_obj_add_event_cb(plot_btn, graph_ed_key_cb, LV_EVENT_CLICKED, "DONE");
	lv_obj_t *pl = lv_label_create(plot_btn);
	lv_label_set_text(pl, tr("calc_plot"));
	lv_obj_set_style_text_font(pl, &font_ui_18, 0);
	lv_obj_center(pl);
	register_btn(plot_btn, pl, BTN_ACCENT);

	lv_obj_t *gpr = make_flex_row(graph_ed_box, 34, 6);
	lv_obj_align(gpr, LV_ALIGN_TOP_LEFT, 0, 60);
	static const char *const G_PRESETS[] = {"x^2-2", "sin(x)", "1/x", "ln(x)", "x^3-3x"};
	for (int i = 0; i < 5; i++) {
		add_styled_key(gpr, G_PRESETS[i], BTN_SCI, &font_ui_14, graph_preset_cb, (void *)G_PRESETS[i]);
	}

	int kp_y = 102;
	int kp_h = ed_h - kp_y;
	int gap = 8;
	int kh5 = (kp_h - 4 * gap) / 5;
	lv_obj_t *gpad = lv_obj_create(graph_ed_box);
	lv_obj_remove_style_all(gpad);
	lv_obj_set_size(gpad, w, kp_h);
	lv_obj_align(gpad, LV_ALIGN_TOP_LEFT, 0, kp_y);
	lv_obj_set_flex_flow(gpad, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(gpad, gap, 0);
	lv_obj_set_scrollable(gpad, false);

	lv_obj_t *gr1 = make_flex_row(gpad, kh5, 6);
	add_styled_key(gr1, "x", BTN_SCI, &font_ui_22_bold, graph_ed_key_cb, "x");
	add_styled_key(gr1, "^", BTN_SCI, &font_ui_20, graph_ed_key_cb, "^");
	add_styled_key(gr1, "(", BTN_SCI, &font_ui_20, graph_ed_key_cb, "(");
	add_styled_key(gr1, ")", BTN_SCI, &font_ui_20, graph_ed_key_cb, ")");
	add_styled_key(gr1, "π", BTN_SCI, &font_ui_20, graph_ed_key_cb, "π");

	lv_obj_t *gr2 = make_flex_row(gpad, kh5, 6);
	add_styled_key(gr2, "sin", BTN_SCI, &font_ui_18, graph_ed_key_cb, "sin(");
	add_styled_key(gr2, "cos", BTN_SCI, &font_ui_18, graph_ed_key_cb, "cos(");
	add_styled_key(gr2, "ln", BTN_SCI, &font_ui_18, graph_ed_key_cb, "ln(");
	add_styled_key(gr2, "√", BTN_SCI, &font_ui_20, graph_ed_key_cb, "√(");
	add_styled_key(gr2, "⌫", BTN_OP, &font_ui_22_bold, graph_ed_key_cb, "DEL");

	lv_obj_t *gr3 = make_flex_row(gpad, kh5, 6);
	add_styled_key(gr3, "7", BTN_NUM, &font_ui_22, graph_ed_key_cb, "7");
	add_styled_key(gr3, "8", BTN_NUM, &font_ui_22, graph_ed_key_cb, "8");
	add_styled_key(gr3, "9", BTN_NUM, &font_ui_22, graph_ed_key_cb, "9");
	add_styled_key(gr3, "+", BTN_OP, &font_ui_22, graph_ed_key_cb, "+");
	add_styled_key(gr3, tr("calc_clear"), BTN_CLEAR, &font_ui_18, graph_ed_key_cb, "AC");

	lv_obj_t *gr4 = make_flex_row(gpad, kh5, 6);
	add_styled_key(gr4, "4", BTN_NUM, &font_ui_22, graph_ed_key_cb, "4");
	add_styled_key(gr4, "5", BTN_NUM, &font_ui_22, graph_ed_key_cb, "5");
	add_styled_key(gr4, "6", BTN_NUM, &font_ui_22, graph_ed_key_cb, "6");
	add_styled_key(gr4, "−", BTN_OP, &font_ui_22, graph_ed_key_cb, "-");
	add_styled_key(gr4, "×", BTN_OP, &font_ui_22, graph_ed_key_cb, "*");

	lv_obj_t *gr5 = make_flex_row(gpad, kh5, 6);
	add_styled_key(gr5, "1", BTN_NUM, &font_ui_22, graph_ed_key_cb, "1");
	add_styled_key(gr5, "2", BTN_NUM, &font_ui_22, graph_ed_key_cb, "2");
	add_styled_key(gr5, "3", BTN_NUM, &font_ui_22, graph_ed_key_cb, "3");
	add_styled_key(gr5, "0", BTN_NUM, &font_ui_22, graph_ed_key_cb, "0");
	add_styled_key(gr5, ".", BTN_NUM, &font_ui_22, graph_ed_key_cb, ".");
	add_styled_key(gr5, "÷", BTN_OP, &font_ui_22, graph_ed_key_cb, "/");

	graph_paint_chips();
	graph_update_info();
}

// ===========================================================================
// Top Mode Strip & Theme Management
// ===========================================================================

static void paint_mode_strip(void) {
	const theme_palette_t *t = theme();
	for (int i = 0; i < MODE_COUNT; i++) {
		bool on = (calc_mode_t)i == cur_mode;
		lv_obj_set_style_bg_color(mode_btns[i], on ? t->accent : t->surface_pressed, 0);
		lv_obj_set_style_text_color(mode_lbls[i], on ? lv_color_white() : t->text_primary, 0);
	}
}

static void switch_mode(calc_mode_t m) {
	cur_mode = m;
	paint_mode_strip();
	for (int i = 0; i < MODE_COUNT; i++) {
		lv_obj_set_hidden(panels[i], (calc_mode_t)i != m);
	}
	if (m == MODE_GRAPH && !graph_editing) {
		graph_update_info();
		lv_obj_invalidate(graph_canvas);
	}
}

static void mode_clicked_cb(lv_event_t *e) {
	if (tap_blocked())
		return;
	calc_mode_t m = (calc_mode_t)(intptr_t)lv_event_get_user_data(e);
	switch_mode(m);
}

static void style_all_buttons(void) {
	const theme_palette_t *t = theme();
	for (int i = 0; i < styled_btn_count; i++) {
		styled_btn_t *b = &styled_btns[i];
		switch (b->style) {
		case BTN_NUM:
			lv_obj_set_style_bg_color(b->btn, t->surface, 0);
			lv_obj_set_style_text_color(b->lbl, t->text_primary, 0);
			break;
		case BTN_OP:
			lv_obj_set_style_bg_color(b->btn, t->surface, 0);
			lv_obj_set_style_text_color(b->lbl, t->accent, 0);
			break;
		case BTN_SCI:
			lv_obj_set_style_bg_color(b->btn, t->surface_pressed, 0);
			lv_obj_set_style_text_color(b->lbl, t->text_primary, 0);
			break;
		case BTN_CLEAR:
			lv_obj_set_style_bg_color(b->btn, t->surface, 0);
			lv_obj_set_style_text_color(b->lbl, lv_color_hex(0xE05A47), 0);
			break;
		case BTN_ACCENT:
			lv_obj_set_style_text_color(b->lbl, lv_color_white(), 0);
			break;
		}
	}
	paint_mode_strip();
	sci_paint_top_pills();
	sci_update_display();
	eq_paint_subbar();
	eq_paint_chips();
	sys_paint_sub();
	sys_paint_grid();
	unit_paint_cats();
	unit_update_display();
	graph_paint_chips();
	if (graph_canvas)
		lv_obj_invalidate(graph_canvas);
}

static void refresh_theme(void) { style_all_buttons(); }

static bool calc_back_stays(void) {
	return (cur_mode == MODE_SCI && sci_hist_open) || (cur_mode == MODE_GRAPH && graph_editing);
}

static bool calc_back_guard(void) {
	if (cur_mode == MODE_SCI && sci_hist_open) {
		sci_toggle_hist(false);
		return true;
	}
	if (cur_mode == MODE_GRAPH && graph_editing) {
		graph_set_editing(false);
		return true;
	}
	return false;
}

static void screen_unloaded_cb(lv_event_t *e) {
	(void)e;
	g_dragging = false;
	back_gesture_blocked(false);
}

void calculator_init(gui_config_t *cfg) {
	calculator_screen = lv_obj_create(NULL);
	lv_obj_add_style(calculator_screen, &theme_style_screen, 0);
	settingsrow_title(calculator_screen, cfg, "calculator");

	int top = settingsrow_content_top(cfg);
	int pad = cfg->padding;
	int usable_w = cfg->screen_width - 2 * pad;

	static const char *const MODE_KEYS[MODE_COUNT] = {
		"calc_tab_sci", "calc_tab_eq", "calc_tab_sys", "calc_tab_simp", "calc_tab_unit", "calc_tab_graph",
	};

	lv_obj_t *strip = lv_obj_create(calculator_screen);
	lv_obj_remove_style_all(strip);
	lv_obj_set_size(strip, usable_w, 42);
	lv_obj_align(strip, LV_ALIGN_TOP_LEFT, pad, top);
	lv_obj_set_flex_flow(strip, LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_column(strip, 6, 0);
	lv_obj_set_scroll_dir(strip, LV_DIR_HOR);
	lv_obj_set_scrollbar_mode(strip, LV_SCROLLBAR_MODE_OFF);

	for (int i = 0; i < MODE_COUNT; i++) {
		lv_obj_t *b = make_pill_btn(strip, LV_SIZE_CONTENT, 38, tr(MODE_KEYS[i]), &font_ui_16, mode_clicked_cb,
									(void *)(intptr_t)i, &mode_lbls[i]);
		lv_obj_set_style_pad_hor(b, 14, 0);
		mode_btns[i] = b;
	}

	int body_top = top + 42 + 8;
	int body_h = cfg->screen_height - body_top - pad;
	for (int i = 0; i < MODE_COUNT; i++) {
		panels[i] = lv_obj_create(calculator_screen);
		lv_obj_remove_style_all(panels[i]);
		lv_obj_set_size(panels[i], usable_w, body_h);
		lv_obj_align(panels[i], LV_ALIGN_TOP_LEFT, pad, body_top);
		lv_obj_set_scrollable(panels[i], false);
		lv_obj_set_hidden(panels[i], i != MODE_SCI);
	}

	build_sci_panel(panels[MODE_SCI], usable_w, body_h);
	build_eq_panel(panels[MODE_EQ], usable_w, body_h);
	build_sys_panel(panels[MODE_SYS], usable_w, body_h);
	build_simp_panel(panels[MODE_SIMP], usable_w, body_h);
	build_unit_panel(panels[MODE_UNIT], usable_w, body_h);
	build_graph_panel(panels[MODE_GRAPH], usable_w, body_h);

	style_all_buttons();
	theme_register_refresh(refresh_theme);
	switcher_set_back_guard(calculator_screen, calc_back_guard);
	switcher_set_back_guard_peek(calculator_screen, calc_back_stays);
	lv_obj_add_event_cb(calculator_screen, screen_unloaded_cb, LV_EVENT_SCREEN_UNLOADED, NULL);
	switcher_attach_back_gesture(calculator_screen);
}
