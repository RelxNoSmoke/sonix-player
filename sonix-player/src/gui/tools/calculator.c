#include "calculator.h"

#include <ctype.h>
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
#include "src/system/core/lang.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

lv_obj_t *calculator_screen;

#define EXPR_MAX 256

typedef enum {
	CALC_OK = 0,
	CALC_ERR_SYNTAX,
	CALC_ERR_DIV_ZERO,
	CALC_ERR_DOMAIN,
} calc_err_t;

typedef enum {
	KEY_KIND_NUM = 0,
	KEY_KIND_OP,
	KEY_KIND_SCI,
	KEY_KIND_CLEAR,
	KEY_KIND_EQ,
} key_kind_t;

typedef struct {
	lv_obj_t *btn;
	lv_obj_t *lbl;
	key_kind_t kind;
} calc_btn_t;

// 2 scientific rows * 5 + 5 main rows * 4 = 30 buttons
#define CALC_BTN_MAX 30

static calc_btn_t calc_btns[CALC_BTN_MAX];
static int calc_btn_count;

static lv_obj_t *deg_btn;
static lv_obj_t *deg_lbl;
static lv_obj_t *expr_lbl;
static lv_obj_t *res_lbl;

static char expr[EXPR_MAX];
static double last_ans = 0.0;
static bool has_ans = false;
static bool deg_mode = true;
static bool just_evaluated = false;
static bool in_error = false;

// ---------------------------------------------------------------------------
// Recursive-descent expression evaluator
// ---------------------------------------------------------------------------

typedef struct {
	const char *p;
	calc_err_t err;
} parser_t;

static void skip_ws(parser_t *ps) {
	while (*ps->p == ' ' || *ps->p == '\t') {
		ps->p++;
	}
}

static bool match_str(parser_t *ps, const char *lit) {
	size_t len = strlen(lit);
	if (strncmp(ps->p, lit, len) == 0) {
		ps->p += len;
		return true;
	}
	return false;
}

static bool starts_implicit_mul(const char *p) {
	unsigned char c = (unsigned char)*p;
	if (!c) {
		return false;
	}
	if (c == '(' || (c >= '0' && c <= '9') || c == '.') {
		return true;
	}
	if (strncmp(p, "π", 2) == 0 || strncmp(p, "√", 3) == 0 || strncmp(p, "ANS", 3) == 0) {
		return true;
	}
	if (strncmp(p, "sin(", 4) == 0 || strncmp(p, "cos(", 4) == 0 || strncmp(p, "tan(", 4) == 0 ||
		strncmp(p, "log(", 4) == 0 || strncmp(p, "ln(", 3) == 0) {
		return true;
	}
	return false;
}

static double parse_expr(parser_t *ps);
static double parse_unary(parser_t *ps);

static double apply_trig_arg(double x) { return deg_mode ? (x * (M_PI / 180.0)) : x; }

static double parse_primary(parser_t *ps) {
	skip_ws(ps);
	if (ps->err != CALC_OK) {
		return 0.0;
	}

	if (*ps->p == '(') {
		ps->p++;
		double v = parse_expr(ps);
		skip_ws(ps);
		if (*ps->p == ')') {
			ps->p++;
		}
		// Missing closing ')' at end is tolerated so expressions like "sin(30" evaluate cleanly.
		return v;
	}

	if (match_str(ps, "π")) {
		return M_PI;
	}

	if (match_str(ps, "ANS")) {
		return last_ans;
	}

	if (match_str(ps, "sin(")) {
		double arg = parse_expr(ps);
		skip_ws(ps);
		if (*ps->p == ')') {
			ps->p++;
		}
		return sin(apply_trig_arg(arg));
	}

	if (match_str(ps, "cos(")) {
		double arg = parse_expr(ps);
		skip_ws(ps);
		if (*ps->p == ')') {
			ps->p++;
		}
		return cos(apply_trig_arg(arg));
	}

	if (match_str(ps, "tan(")) {
		double arg = parse_expr(ps);
		skip_ws(ps);
		if (*ps->p == ')') {
			ps->p++;
		}
		double rad = apply_trig_arg(arg);
		double c = cos(rad);
		if (fabs(c) < 1e-12) {
			ps->err = CALC_ERR_DOMAIN;
			return 0.0;
		}
		return sin(rad) / c;
	}

	if (match_str(ps, "ln(")) {
		double arg = parse_expr(ps);
		skip_ws(ps);
		if (*ps->p == ')') {
			ps->p++;
		}
		if (ps->err == CALC_OK && arg <= 0.0) {
			ps->err = CALC_ERR_DOMAIN;
			return 0.0;
		}
		return log(arg);
	}

	if (match_str(ps, "log(")) {
		double arg = parse_expr(ps);
		skip_ws(ps);
		if (*ps->p == ')') {
			ps->p++;
		}
		if (ps->err == CALC_OK && arg <= 0.0) {
			ps->err = CALC_ERR_DOMAIN;
			return 0.0;
		}
		return log10(arg);
	}

	if (match_str(ps, "√(") || match_str(ps, "sqrt(")) {
		double arg = parse_expr(ps);
		skip_ws(ps);
		if (*ps->p == ')') {
			ps->p++;
		}
		if (ps->err == CALC_OK && arg < 0.0) {
			ps->err = CALC_ERR_DOMAIN;
			return 0.0;
		}
		return sqrt(arg);
	}

	if (match_str(ps, "√")) {
		double arg = parse_unary(ps);
		if (ps->err == CALC_OK && arg < 0.0) {
			ps->err = CALC_ERR_DOMAIN;
			return 0.0;
		}
		return sqrt(arg);
	}

	if ((*ps->p >= '0' && *ps->p <= '9') || *ps->p == '.') {
		char *end = NULL;
		double v = strtod(ps->p, &end);
		if (!end || end == ps->p) {
			ps->err = CALC_ERR_SYNTAX;
			return 0.0;
		}
		ps->p = end;
		return v;
	}

	ps->err = CALC_ERR_SYNTAX;
	return 0.0;
}

static double parse_postfix(parser_t *ps) {
	double v = parse_primary(ps);
	while (ps->err == CALC_OK) {
		skip_ws(ps);
		if (*ps->p == '%') {
			ps->p++;
			v /= 100.0;
		} else {
			break;
		}
	}
	return v;
}

static double parse_power(parser_t *ps) {
	double base = parse_postfix(ps);
	skip_ws(ps);
	if (ps->err == CALC_OK && *ps->p == '^') {
		ps->p++;
		double exp = parse_unary(ps);
		if (ps->err != CALC_OK) {
			return 0.0;
		}
		double r = pow(base, exp);
		if (isnan(r) || !isfinite(r)) {
			ps->err = (base == 0.0 && exp < 0.0) ? CALC_ERR_DIV_ZERO : CALC_ERR_DOMAIN;
			return 0.0;
		}
		return r;
	}
	return base;
}

static double parse_unary(parser_t *ps) {
	skip_ws(ps);
	if (*ps->p == '+') {
		ps->p++;
		return parse_unary(ps);
	}
	if (*ps->p == '-' || strncmp(ps->p, "−", 3) == 0) {
		ps->p += (*ps->p == '-') ? 1 : 3;
		return -parse_unary(ps);
	}
	return parse_power(ps);
}

static double parse_mul(parser_t *ps) {
	double lhs = parse_unary(ps);
	while (ps->err == CALC_OK) {
		skip_ws(ps);
		if (*ps->p == '*' || strncmp(ps->p, "×", 2) == 0) {
			ps->p += (*ps->p == '*') ? 1 : 2;
			double rhs = parse_unary(ps);
			lhs *= rhs;
		} else if (*ps->p == '/' || strncmp(ps->p, "÷", 2) == 0) {
			ps->p += (*ps->p == '/') ? 1 : 2;
			double rhs = parse_unary(ps);
			if (ps->err == CALC_OK && fabs(rhs) == 0.0) {
				ps->err = CALC_ERR_DIV_ZERO;
				return 0.0;
			}
			lhs /= rhs;
		} else if (starts_implicit_mul(ps->p)) {
			double rhs = parse_unary(ps);
			lhs *= rhs;
		} else {
			break;
		}
	}
	return lhs;
}

static double parse_expr(parser_t *ps) {
	double lhs = parse_mul(ps);
	while (ps->err == CALC_OK) {
		skip_ws(ps);
		if (*ps->p == '+') {
			ps->p++;
			lhs += parse_mul(ps);
		} else if (*ps->p == '-' || strncmp(ps->p, "−", 3) == 0) {
			ps->p += (*ps->p == '-') ? 1 : 3;
			lhs -= parse_mul(ps);
		} else {
			break;
		}
	}
	return lhs;
}

static calc_err_t eval_expression(const char *src, double *out) {
	if (!src || !src[0]) {
		return CALC_ERR_SYNTAX;
	}
	parser_t ps = {src, CALC_OK};
	double v = parse_expr(&ps);
	skip_ws(&ps);
	if (ps.err == CALC_OK && *ps.p != '\0') {
		ps.err = CALC_ERR_SYNTAX;
	}
	if (ps.err == CALC_OK && (isnan(v) || !isfinite(v))) {
		ps.err = CALC_ERR_DOMAIN;
	}
	if (ps.err == CALC_OK) {
		if (fabs(v) < 1e-12) {
			v = 0.0;
		}
		*out = v;
	}
	return ps.err;
}

static void format_number(double v, char *buf, size_t size) {
	if (fabs(v) < 1e-12) {
		v = 0.0;
	}
	snprintf(buf, size, "%.10g", v);
	if (strcmp(buf, "-0") == 0) {
		snprintf(buf, size, "0");
	}
}

// ---------------------------------------------------------------------------
// Display & input helpers
// ---------------------------------------------------------------------------

static bool expr_has_operation(const char *s) {
	for (const char *p = s; *p; p++) {
		if (*p == '+' || *p == '-' || *p == '*' || *p == '/' || *p == '^' || *p == '%' || *p == '(' ||
			strncmp(p, "−", 3) == 0 || strncmp(p, "×", 2) == 0 || strncmp(p, "÷", 2) == 0 ||
			strncmp(p, "π", 2) == 0 || strncmp(p, "√", 3) == 0 || strncmp(p, "ANS", 3) == 0 ||
			strncmp(p, "sin(", 4) == 0 || strncmp(p, "cos(", 4) == 0 || strncmp(p, "tan(", 4) == 0 ||
			strncmp(p, "ln(", 3) == 0 || strncmp(p, "log(", 4) == 0) {
			return true;
		}
	}
	return false;
}

static void set_result_font_fit(const char *text) {
	size_t len = strlen(text);
	const lv_font_t *font = &font_ui_36_bold;
	if (len > 18) {
		font = &font_ui_22;
	} else if (len > 12) {
		font = &font_ui_28;
	}
	lv_obj_set_style_text_font(res_lbl, font, 0);
}

static void paint_deg_btn(void) {
	if (!deg_btn || !deg_lbl) {
		return;
	}
	lv_label_set_text(deg_lbl, deg_mode ? "DEG" : "RAD");
	lv_obj_set_style_bg_color(deg_btn, theme()->surface_pressed, 0);
	lv_obj_set_style_text_color(deg_lbl, theme()->accent, 0);
}

static void update_display(void) {
	lv_label_set_text(expr_lbl, expr[0] ? expr : " ");

	if (in_error) {
		return;
	}

	if (just_evaluated) {
		char num[64];
		format_number(last_ans, num, sizeof(num));
		set_result_font_fit(num);
		lv_obj_set_style_text_color(res_lbl, theme()->text_primary, 0);
		lv_label_set_text(res_lbl, num);
		return;
	}

	if (!expr[0]) {
		set_result_font_fit("0");
		lv_obj_set_style_text_color(res_lbl, theme()->text_primary, 0);
		lv_label_set_text(res_lbl, "0");
		return;
	}

	if (expr_has_operation(expr)) {
		double val = 0.0;
		if (eval_expression(expr, &val) == CALC_OK) {
			char num[64];
			char shown[72];
			format_number(val, num, sizeof(num));
			snprintf(shown, sizeof(shown), "= %s", num);
			set_result_font_fit(shown);
			lv_obj_set_style_text_color(res_lbl, theme()->text_secondary, 0);
			lv_label_set_text(res_lbl, shown);
			return;
		}
	}

	set_result_font_fit(expr);
	lv_obj_set_style_text_color(res_lbl, theme()->text_primary, 0);
	lv_label_set_text(res_lbl, expr);
}

static bool append_token(const char *tok) {
	size_t cur = strlen(expr);
	size_t add = strlen(tok);
	if (cur + add >= sizeof(expr)) {
		return false;
	}
	memcpy(expr + cur, tok, add + 1);
	return true;
}

static bool current_number_has_dot(void) {
	size_t len = strlen(expr);
	for (size_t i = len; i > 0; i--) {
		char c = expr[i - 1];
		if (c == '.') {
			return true;
		}
		if (c < '0' || c > '9') {
			break;
		}
	}
	return false;
}

static void backspace_token(void) {
	size_t len = strlen(expr);
	if (len == 0) {
		return;
	}
	static const char *const MULTI_TOKS[] = {
		"sin(", "cos(", "tan(", "log(", "ln(", "ANS", "√(", "−", "×", "÷", "π",
	};
	for (size_t i = 0; i < sizeof(MULTI_TOKS) / sizeof(MULTI_TOKS[0]); i++) {
		size_t tlen = strlen(MULTI_TOKS[i]);
		if (len >= tlen && strcmp(expr + len - tlen, MULTI_TOKS[i]) == 0) {
			expr[len - tlen] = '\0';
			return;
		}
	}
	// Strip UTF-8 continuation bytes if any unknown multi-byte char appeared
	do {
		len--;
	} while (len > 0 && (((unsigned char)expr[len] & 0xC0) == 0x80));
	expr[len] = '\0';
}

static void show_error(calc_err_t err) {
	const char *key = "calc_error";
	if (err == CALC_ERR_DIV_ZERO) {
		key = "calc_div_zero";
	} else if (err == CALC_ERR_DOMAIN) {
		key = "calc_domain_err";
	}
	const char *msg = tr(key);
	in_error = true;
	just_evaluated = false;
	set_result_font_fit(msg);
	lv_obj_set_style_text_color(res_lbl, lv_color_hex(0xE05A47), 0);
	lv_label_set_text(res_lbl, msg);
}

static bool is_binary_op(const char *tok) {
	return strcmp(tok, "+") == 0 || strcmp(tok, "−") == 0 || strcmp(tok, "×") == 0 || strcmp(tok, "÷") == 0 ||
		   strcmp(tok, "^") == 0 || strcmp(tok, "%") == 0;
}

// ---------------------------------------------------------------------------
// Button callbacks
// ---------------------------------------------------------------------------

static void deg_clicked_cb(lv_event_t *e) {
	(void)e;
	if (player_sheet_drag_active() || switcher_back_drag_active()) {
		return;
	}
	deg_mode = !deg_mode;
	paint_deg_btn();
	if (just_evaluated && expr[0]) {
		double val = 0.0;
		if (eval_expression(expr, &val) == CALC_OK) {
			last_ans = val;
			has_ans = true;
		}
	}
	update_display();
}

static void key_clicked_cb(lv_event_t *e) {
	if (player_sheet_drag_active() || switcher_back_drag_active()) {
		return;
	}
	const char *tok = (const char *)lv_event_get_user_data(e);
	if (!tok) {
		return;
	}

	if (strcmp(tok, "AC") == 0) {
		expr[0] = '\0';
		in_error = false;
		just_evaluated = false;
		update_display();
		return;
	}

	if (strcmp(tok, "DEL") == 0) {
		in_error = false;
		if (just_evaluated) {
			just_evaluated = false;
		}
		backspace_token();
		update_display();
		return;
	}

	if (strcmp(tok, "=") == 0) {
		if (!expr[0]) {
			return;
		}
		double val = 0.0;
		calc_err_t err = eval_expression(expr, &val);
		if (err != CALC_OK) {
			show_error(err);
			return;
		}
		last_ans = val;
		has_ans = true;
		in_error = false;
		just_evaluated = true;
		update_display();
		return;
	}

	// Normal token entry
	if (in_error) {
		expr[0] = '\0';
		in_error = false;
	}

	if (just_evaluated) {
		just_evaluated = false;
		if (is_binary_op(tok)) {
			if (has_ans) {
				snprintf(expr, sizeof(expr), "ANS");
			}
		} else {
			expr[0] = '\0';
		}
	}

	if (strcmp(tok, ".") == 0) {
		if (current_number_has_dot()) {
			return;
		}
		size_t len = strlen(expr);
		if (len == 0 || expr[len - 1] < '0' || expr[len - 1] > '9') {
			append_token("0");
		}
	}

	// Avoid two consecutive binary infix operators: replace the previous one
	if (strcmp(tok, "+") == 0 || strcmp(tok, "×") == 0 || strcmp(tok, "÷") == 0 || strcmp(tok, "^") == 0) {
		size_t len = strlen(expr);
		if (len == 0) {
			if (has_ans) {
				snprintf(expr, sizeof(expr), "ANS");
			} else {
				return;
			}
		} else {
			const char *prev_ops[] = {"+", "−", "×", "÷", "^"};
			for (size_t i = 0; i < sizeof(prev_ops) / sizeof(prev_ops[0]); i++) {
				size_t olen = strlen(prev_ops[i]);
				if (len >= olen && strcmp(expr + len - olen, prev_ops[i]) == 0) {
					if (len == olen) {
						return; // don't replace leading unary '-' with '*'
					}
					expr[len - olen] = '\0';
					break;
				}
			}
		}
	}

	append_token(tok);
	update_display();
}

// ---------------------------------------------------------------------------
// Theme refresh & screen build
// ---------------------------------------------------------------------------

static void style_buttons(void) {
	const theme_palette_t *t = theme();
	for (int i = 0; i < calc_btn_count; i++) {
		calc_btn_t *b = &calc_btns[i];
		switch (b->kind) {
		case KEY_KIND_NUM:
			lv_obj_set_style_bg_color(b->btn, t->surface, 0);
			lv_obj_set_style_text_color(b->lbl, t->text_primary, 0);
			break;
		case KEY_KIND_OP:
			lv_obj_set_style_bg_color(b->btn, t->surface, 0);
			lv_obj_set_style_text_color(b->lbl, t->accent, 0);
			break;
		case KEY_KIND_SCI:
			lv_obj_set_style_bg_color(b->btn, t->surface_pressed, 0);
			lv_obj_set_style_text_color(b->lbl, t->text_primary, 0);
			break;
		case KEY_KIND_CLEAR:
			lv_obj_set_style_bg_color(b->btn, t->surface, 0);
			lv_obj_set_style_text_color(b->lbl, lv_color_hex(0xE05A47), 0);
			break;
		case KEY_KIND_EQ:
			lv_obj_set_style_text_color(b->lbl, lv_color_white(), 0);
			break;
		}
	}
	paint_deg_btn();
	update_display();
}

static void refresh_theme(void) { style_buttons(); }

static lv_obj_t *make_row(lv_obj_t *parent, int height, int gap) {
	lv_obj_t *row = lv_obj_create(parent);
	lv_obj_remove_style_all(row);
	lv_obj_set_size(row, lv_pct(100), height);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
	lv_obj_set_style_pad_column(row, gap, 0);
	lv_obj_set_scrollable(row, false);
	return row;
}

static void add_key(lv_obj_t *row, const char *label, const char *tok, key_kind_t kind, const lv_font_t *font) {
	lv_obj_t *btn = lv_btn_create(row);
	lv_obj_set_height(btn, lv_pct(100));
	lv_obj_set_flex_grow(btn, 1);
	if (kind == KEY_KIND_EQ) {
		lv_obj_add_style(btn, &theme_style_accent_bg, 0);
	} else {
		lv_obj_add_style(btn, &theme_style_card, 0);
	}
	lv_obj_add_style(btn, &theme_style_card_pressed, LV_STATE_PRESSED);
	lv_obj_set_style_radius(btn, 12, 0);
	lv_obj_set_style_border_width(btn, 0, 0);
	lv_obj_set_style_shadow_width(btn, 0, 0);
	lv_obj_set_style_pad_all(btn, 0, 0);
	lv_obj_add_event_cb(btn, key_clicked_cb, LV_EVENT_CLICKED, (void *)tok);

	lv_obj_t *lbl = lv_label_create(btn);
	lv_label_set_text(lbl, label);
	lv_obj_set_style_text_font(lbl, font, 0);
	lv_obj_center(lbl);

	if (calc_btn_count < CALC_BTN_MAX) {
		calc_btns[calc_btn_count++] = (calc_btn_t){btn, lbl, kind};
	}
}

void calculator_init(gui_config_t *cfg) {
	calculator_screen = lv_obj_create(NULL);
	lv_obj_add_style(calculator_screen, &theme_style_screen, 0);
	settingsrow_title(calculator_screen, cfg, "calculator");

	int top = settingsrow_content_top(cfg);
	int pad = cfg->padding;
	int usable_w = cfg->screen_width - 2 * pad;
	int avail_h = cfg->screen_height - top - pad;

	int disp_h = avail_h * 25 / 100;
	if (disp_h < 138) {
		disp_h = 138;
	}
	int gap = 10;
	int pad_top_gap = 12;

	// Display card
	lv_obj_t *disp = lv_obj_create(calculator_screen);
	lv_obj_set_size(disp, usable_w, disp_h);
	lv_obj_align(disp, LV_ALIGN_TOP_LEFT, pad, top);
	lv_obj_add_style(disp, &theme_style_card, 0);
	lv_obj_set_style_radius(disp, 16, 0);
	lv_obj_set_style_border_width(disp, 0, 0);
	lv_obj_set_style_shadow_width(disp, 0, 0);
	lv_obj_set_style_pad_hor(disp, 16, 0);
	lv_obj_set_style_pad_ver(disp, 12, 0);
	lv_obj_set_scrollable(disp, false);
	lv_obj_set_event_bubble(disp, true);

	deg_btn = lv_btn_create(disp);
	lv_obj_set_size(deg_btn, 68, 32);
	lv_obj_align(deg_btn, LV_ALIGN_TOP_LEFT, 0, 0);
	lv_obj_set_style_radius(deg_btn, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_border_width(deg_btn, 0, 0);
	lv_obj_set_style_shadow_width(deg_btn, 0, 0);
	lv_obj_set_style_pad_all(deg_btn, 0, 0);
	lv_obj_add_event_cb(deg_btn, deg_clicked_cb, LV_EVENT_CLICKED, NULL);

	deg_lbl = lv_label_create(deg_btn);
	lv_obj_set_style_text_font(deg_lbl, &font_ui_16, 0);
	lv_obj_center(deg_lbl);

	expr_lbl = lv_label_create(disp);
	lv_obj_set_width(expr_lbl, usable_w - 32);
	lv_label_set_long_mode(expr_lbl, LV_LABEL_LONG_CLIP);
	lv_obj_add_style(expr_lbl, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(expr_lbl, &font_ui_22, 0);
	lv_obj_set_style_text_align(expr_lbl, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_align(expr_lbl, LV_ALIGN_TOP_RIGHT, 0, 38);

	res_lbl = lv_label_create(disp);
	lv_obj_set_width(res_lbl, usable_w - 32);
	lv_label_set_long_mode(res_lbl, LV_LABEL_LONG_CLIP);
	lv_obj_add_style(res_lbl, &theme_style_text, 0);
	lv_obj_set_style_text_align(res_lbl, LV_TEXT_ALIGN_RIGHT, 0);
	lv_obj_align(res_lbl, LV_ALIGN_BOTTOM_RIGHT, 0, 0);

	// Keypad container
	int keypad_top = top + disp_h + pad_top_gap;
	int keypad_h = cfg->screen_height - keypad_top - pad;
	int row_gap = 8;
	// 2 scientific rows (weight 4 each) + 5 main rows (weight 5 each) => total 33 units
	int total_gaps = 6 * row_gap;
	int unit_h = (keypad_h - total_gaps);
	int sci_h = (unit_h * 4) / 33;
	int main_h = (unit_h - 2 * sci_h) / 5;

	lv_obj_t *pad_box = lv_obj_create(calculator_screen);
	lv_obj_remove_style_all(pad_box);
	lv_obj_set_size(pad_box, usable_w, keypad_h);
	lv_obj_align(pad_box, LV_ALIGN_TOP_LEFT, pad, keypad_top);
	lv_obj_set_flex_flow(pad_box, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_style_pad_row(pad_box, row_gap, 0);
	lv_obj_set_scrollable(pad_box, false);

	// Scientific rows (5 cols)
	lv_obj_t *r_s1 = make_row(pad_box, sci_h, 8);
	add_key(r_s1, "sin", "sin(", KEY_KIND_SCI, &font_ui_20);
	add_key(r_s1, "cos", "cos(", KEY_KIND_SCI, &font_ui_20);
	add_key(r_s1, "tan", "tan(", KEY_KIND_SCI, &font_ui_20);
	add_key(r_s1, "ln", "ln(", KEY_KIND_SCI, &font_ui_20);
	add_key(r_s1, "log", "log(", KEY_KIND_SCI, &font_ui_20);

	lv_obj_t *r_s2 = make_row(pad_box, sci_h, 8);
	add_key(r_s2, "(", "(", KEY_KIND_SCI, &font_ui_22);
	add_key(r_s2, ")", ")", KEY_KIND_SCI, &font_ui_22);
	add_key(r_s2, "√", "√(", KEY_KIND_SCI, &font_ui_22);
	add_key(r_s2, "^", "^", KEY_KIND_SCI, &font_ui_22);
	add_key(r_s2, "π", "π", KEY_KIND_SCI, &font_ui_22);

	// Main rows (4 cols)
	lv_obj_t *r1 = make_row(pad_box, main_h, gap);
	add_key(r1, "AC", "AC", KEY_KIND_CLEAR, &font_ui_24_bold);
	add_key(r1, "⌫", "DEL", KEY_KIND_OP, &font_ui_24_bold);
	add_key(r1, "%", "%", KEY_KIND_OP, &font_ui_26);
	add_key(r1, "÷", "÷", KEY_KIND_OP, &font_ui_28);

	lv_obj_t *r2 = make_row(pad_box, main_h, gap);
	add_key(r2, "7", "7", KEY_KIND_NUM, &font_ui_28);
	add_key(r2, "8", "8", KEY_KIND_NUM, &font_ui_28);
	add_key(r2, "9", "9", KEY_KIND_NUM, &font_ui_28);
	add_key(r2, "×", "×", KEY_KIND_OP, &font_ui_28);

	lv_obj_t *r3 = make_row(pad_box, main_h, gap);
	add_key(r3, "4", "4", KEY_KIND_NUM, &font_ui_28);
	add_key(r3, "5", "5", KEY_KIND_NUM, &font_ui_28);
	add_key(r3, "6", "6", KEY_KIND_NUM, &font_ui_28);
	add_key(r3, "−", "−", KEY_KIND_OP, &font_ui_28);

	lv_obj_t *r4 = make_row(pad_box, main_h, gap);
	add_key(r4, "1", "1", KEY_KIND_NUM, &font_ui_28);
	add_key(r4, "2", "2", KEY_KIND_NUM, &font_ui_28);
	add_key(r4, "3", "3", KEY_KIND_NUM, &font_ui_28);
	add_key(r4, "+", "+", KEY_KIND_OP, &font_ui_28);

	lv_obj_t *r5 = make_row(pad_box, main_h, gap);
	add_key(r5, "ANS", "ANS", KEY_KIND_SCI, &font_ui_20_bold);
	add_key(r5, "0", "0", KEY_KIND_NUM, &font_ui_28);
	add_key(r5, ".", ".", KEY_KIND_NUM, &font_ui_28);
	add_key(r5, "=", "=", KEY_KIND_EQ, &font_ui_28);

	style_buttons();
	theme_register_refresh(refresh_theme);
	switcher_attach_back_gesture(calculator_screen);
	switcher_attach_back_gesture(disp);
	player_sheet_attach_drag(disp, true);
}
