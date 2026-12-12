#include "calc_math.h"

#include <ctype.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#ifndef M_E
#define M_E 2.71828182845904523536
#endif

static double safe_cbrt(double x) {
	if (x == 0.0) {
		return 0.0;
	}
	return (x < 0.0) ? -pow(-x, 1.0 / 3.0) : pow(x, 1.0 / 3.0);
}

// ---------------------------------------------------------------------------
// Formatting & rational approximation
// ---------------------------------------------------------------------------

void calc_format_num(double v, char *buf, size_t sz) {
	if (isnan(v) || !isfinite(v)) {
		snprintf(buf, sz, "NaN");
		return;
	}
	if (fabs(v) < 1e-12) {
		v = 0.0;
	}
	snprintf(buf, sz, "%.10g", v);
	if (strcmp(buf, "-0") == 0) {
		snprintf(buf, sz, "0");
	}
}

bool calc_to_fraction(double v, int64_t *num, int64_t *den) {
	if (isnan(v) || !isfinite(v) || fabs(v) > 1e9) {
		return false;
	}
	if (fabs(v) < 1e-12) {
		*num = 0;
		*den = 1;
		return true;
	}
	double sign = (v < 0.0) ? -1.0 : 1.0;
	double x = fabs(v);
	int64_t h1 = 1, h0 = 0;
	int64_t k1 = 0, k0 = 1;
	double b = x;
	for (int iter = 0; iter < 32; iter++) {
		double a_dbl = floor(b);
		if (a_dbl > 1e9) {
			break;
		}
		int64_t a = (int64_t)a_dbl;
		if (k1 > 0 && a > (10000 - k0) / k1) {
			break;
		}
		int64_t h2 = a * h1 + h0;
		int64_t k2 = a * k1 + k0;
		h0 = h1;
		h1 = h2;
		k0 = k1;
		k1 = k2;
		double err = fabs(x - (double)h1 / (double)k1);
		if (err < 1e-9 * (x > 1.0 ? x : 1.0)) {
			*num = (int64_t)(sign * (double)h1);
			*den = k1;
			return true;
		}
		double rem = b - a_dbl;
		if (rem < 1e-12) {
			break;
		}
		b = 1.0 / rem;
	}
	if (k1 >= 1 && k1 <= 10000) {
		double err = fabs(x - (double)h1 / (double)k1);
		if (err < 1e-9 * (x > 1.0 ? x : 1.0)) {
			*num = (int64_t)(sign * (double)h1);
			*den = k1;
			return true;
		}
	}
	return false;
}

void calc_format_smart(double v, bool prefer_frac, char *buf, size_t sz) {
	int64_t n = 0, d = 1;
	if (prefer_frac && calc_to_fraction(v, &n, &d) && d > 1) {
		snprintf(buf, sz, "%" PRId64 "/%" PRId64, n, d);
		return;
	}
	calc_format_num(v, buf, sz);
}

static void format_with_frac_note(double v, char *buf, size_t sz) {
	char dec[48];
	calc_format_num(v, dec, sizeof(dec));
	int64_t n = 0, d = 1;
	if (calc_to_fraction(v, &n, &d) && d > 1) {
		snprintf(buf, sz, "%" PRId64 "/%" PRId64 " (%s)", n, d, dec);
	} else {
		snprintf(buf, sz, "%s", dec);
	}
}

// ---------------------------------------------------------------------------
// Expression evaluator (supports x, ANS, π, e, !, %, ^, trig, log, abs, exp)
// ---------------------------------------------------------------------------

typedef struct {
	const char *p;
	double x_val;
	bool deg_mode;
	double ans;
	calc_err_t err;
} eval_t;

static void skip_ws(eval_t *ev) {
	while (*ev->p == ' ' || *ev->p == '\t') {
		ev->p++;
	}
}

static bool match_lit(eval_t *ev, const char *lit) {
	size_t len = strlen(lit);
	if (strncmp(ev->p, lit, len) == 0) {
		ev->p += len;
		return true;
	}
	return false;
}

static bool starts_implicit_mul(const char *p) {
	unsigned char c = (unsigned char)*p;
	if (!c) {
		return false;
	}
	if (c == '(' || (c >= '0' && c <= '9') || c == '.' || c == 'x' || c == 'X' || c == 'e') {
		return true;
	}
	if (strncmp(p, "π", 2) == 0 || strncmp(p, "√", 3) == 0 || strncmp(p, "ANS", 3) == 0) {
		return true;
	}
	if (strncmp(p, "asin(", 5) == 0 || strncmp(p, "acos(", 5) == 0 || strncmp(p, "atan(", 5) == 0 ||
		strncmp(p, "sqrt(", 5) == 0 || strncmp(p, "sin(", 4) == 0 || strncmp(p, "cos(", 4) == 0 ||
		strncmp(p, "tan(", 4) == 0 || strncmp(p, "log(", 4) == 0 || strncmp(p, "abs(", 4) == 0 ||
		strncmp(p, "exp(", 4) == 0 || strncmp(p, "ln(", 3) == 0) {
		return true;
	}
	return false;
}

static double ev_expr(eval_t *ev);
static double ev_unary(eval_t *ev);

static double trig_in(const eval_t *ev, double a) { return ev->deg_mode ? a * (M_PI / 180.0) : a; }
static double trig_out(const eval_t *ev, double r) { return ev->deg_mode ? r * (180.0 / M_PI) : r; }

static double ev_arg(eval_t *ev) {
	double v = ev_expr(ev);
	skip_ws(ev);
	if (*ev->p == ')') {
		ev->p++;
	}
	return v;
}

static double ev_primary(eval_t *ev) {
	skip_ws(ev);
	if (ev->err != CALC_OK) {
		return 0.0;
	}

	if (*ev->p == '(') {
		ev->p++;
		return ev_arg(ev);
	}
	if (match_lit(ev, "π")) {
		return M_PI;
	}
	if (match_lit(ev, "ANS")) {
		return ev->ans;
	}
	if (match_lit(ev, "asin(")) {
		double a = ev_arg(ev);
		if (ev->err == CALC_OK && (a < -1.0 || a > 1.0)) {
			ev->err = CALC_ERR_DOMAIN;
			return 0.0;
		}
		return trig_out(ev, asin(a));
	}
	if (match_lit(ev, "acos(")) {
		double a = ev_arg(ev);
		if (ev->err == CALC_OK && (a < -1.0 || a > 1.0)) {
			ev->err = CALC_ERR_DOMAIN;
			return 0.0;
		}
		return trig_out(ev, acos(a));
	}
	if (match_lit(ev, "atan(")) {
		return trig_out(ev, atan(ev_arg(ev)));
	}
	if (match_lit(ev, "sin(")) {
		return sin(trig_in(ev, ev_arg(ev)));
	}
	if (match_lit(ev, "cos(")) {
		return cos(trig_in(ev, ev_arg(ev)));
	}
	if (match_lit(ev, "tan(")) {
		double rad = trig_in(ev, ev_arg(ev));
		double c = cos(rad);
		if (fabs(c) < 1e-12) {
			ev->err = CALC_ERR_DOMAIN;
			return 0.0;
		}
		return sin(rad) / c;
	}
	if (match_lit(ev, "ln(")) {
		double a = ev_arg(ev);
		if (ev->err == CALC_OK && a <= 0.0) {
			ev->err = CALC_ERR_DOMAIN;
			return 0.0;
		}
		return log(a);
	}
	if (match_lit(ev, "log(")) {
		double a = ev_arg(ev);
		if (ev->err == CALC_OK && a <= 0.0) {
			ev->err = CALC_ERR_DOMAIN;
			return 0.0;
		}
		return log10(a);
	}
	if (match_lit(ev, "exp(")) {
		double r = exp(ev_arg(ev));
		if (!isfinite(r)) {
			ev->err = CALC_ERR_DOMAIN;
			return 0.0;
		}
		return r;
	}
	if (match_lit(ev, "abs(")) {
		return fabs(ev_arg(ev));
	}
	if (match_lit(ev, "√(") || match_lit(ev, "sqrt(")) {
		double a = ev_arg(ev);
		if (ev->err == CALC_OK && a < 0.0) {
			ev->err = CALC_ERR_DOMAIN;
			return 0.0;
		}
		return sqrt(a);
	}
	if (match_lit(ev, "√")) {
		double a = ev_unary(ev);
		if (ev->err == CALC_OK && a < 0.0) {
			ev->err = CALC_ERR_DOMAIN;
			return 0.0;
		}
		return sqrt(a);
	}
	if (*ev->p == 'x' || *ev->p == 'X') {
		ev->p++;
		return ev->x_val;
	}
	// Check 'e' as Euler's constant (not before digits/sign of scientific notation, handled by strtod below)
	if (*ev->p == 'e' && !isalpha((unsigned char)ev->p[1])) {
		ev->p++;
		return M_E;
	}
	if ((*ev->p >= '0' && *ev->p <= '9') || *ev->p == '.') {
		char *end = NULL;
		double v = strtod(ev->p, &end);
		if (!end || end == ev->p) {
			ev->err = CALC_ERR_SYNTAX;
			return 0.0;
		}
		ev->p = end;
		return v;
	}

	ev->err = CALC_ERR_SYNTAX;
	return 0.0;
}

static double ev_postfix(eval_t *ev) {
	double v = ev_primary(ev);
	while (ev->err == CALC_OK) {
		skip_ws(ev);
		if (*ev->p == '%') {
			ev->p++;
			v /= 100.0;
		} else if (*ev->p == '!') {
			ev->p++;
			if (v < 0.0 || v > 170.0 || fabs(v - floor(v + 0.5)) > 1e-9) {
				ev->err = CALC_ERR_DOMAIN;
				return 0.0;
			}
			int n = (int)floor(v + 0.5);
			double r = 1.0;
			for (int i = 2; i <= n; i++) {
				r *= (double)i;
			}
			v = r;
		} else {
			break;
		}
	}
	return v;
}

static double ev_power(eval_t *ev) {
	double base = ev_postfix(ev);
	skip_ws(ev);
	if (ev->err == CALC_OK && *ev->p == '^') {
		ev->p++;
		double expo = ev_unary(ev);
		if (ev->err != CALC_OK) {
			return 0.0;
		}
		double r = pow(base, expo);
		if (isnan(r) || !isfinite(r)) {
			ev->err = (base == 0.0 && expo < 0.0) ? CALC_ERR_DIV_ZERO : CALC_ERR_DOMAIN;
			return 0.0;
		}
		return r;
	}
	return base;
}

static double ev_unary(eval_t *ev) {
	skip_ws(ev);
	if (*ev->p == '+') {
		ev->p++;
		return ev_unary(ev);
	}
	if (*ev->p == '-' || strncmp(ev->p, "−", 3) == 0) {
		ev->p += (*ev->p == '-') ? 1 : 3;
		return -ev_unary(ev);
	}
	return ev_power(ev);
}

static double ev_mul(eval_t *ev) {
	double lhs = ev_unary(ev);
	while (ev->err == CALC_OK) {
		skip_ws(ev);
		if (*ev->p == '*' || strncmp(ev->p, "×", 2) == 0) {
			ev->p += (*ev->p == '*') ? 1 : 2;
			lhs *= ev_unary(ev);
		} else if (*ev->p == '/' || strncmp(ev->p, "÷", 2) == 0) {
			ev->p += (*ev->p == '/') ? 1 : 2;
			double rhs = ev_unary(ev);
			if (ev->err == CALC_OK && fabs(rhs) == 0.0) {
				ev->err = CALC_ERR_DIV_ZERO;
				return 0.0;
			}
			lhs /= rhs;
		} else if (starts_implicit_mul(ev->p)) {
			lhs *= ev_unary(ev);
		} else {
			break;
		}
	}
	return lhs;
}

static double ev_expr(eval_t *ev) {
	double lhs = ev_mul(ev);
	while (ev->err == CALC_OK) {
		skip_ws(ev);
		if (*ev->p == '+') {
			ev->p++;
			lhs += ev_mul(ev);
		} else if (*ev->p == '-' || strncmp(ev->p, "−", 3) == 0) {
			ev->p += (*ev->p == '-') ? 1 : 3;
			lhs -= ev_mul(ev);
		} else {
			break;
		}
	}
	return lhs;
}

calc_err_t calc_eval_x(const char *src, double x_val, bool deg_mode, double ans, double *out) {
	if (!src || !src[0]) {
		return CALC_ERR_SYNTAX;
	}
	eval_t ev = {src, x_val, deg_mode, ans, CALC_OK};
	double v = ev_expr(&ev);
	skip_ws(&ev);
	if (ev.err == CALC_OK && *ev.p != '\0') {
		ev.err = CALC_ERR_SYNTAX;
	}
	if (ev.err == CALC_OK && (isnan(v) || !isfinite(v))) {
		ev.err = CALC_ERR_DOMAIN;
	}
	if (ev.err == CALC_OK && out) {
		*out = (fabs(v) < 1e-12) ? 0.0 : v;
	}
	return ev.err;
}

// ---------------------------------------------------------------------------
// Equation solvers
// ---------------------------------------------------------------------------

void calc_solve_linear(double a, double b, char *out, size_t sz) {
	if (fabs(a) < 1e-12) {
		snprintf(out, sz, fabs(b) < 1e-12 ? "无穷多解 (0 = 0)" : "无解 (a = 0 且 b ≠ 0)");
		return;
	}
	double x = -b / a;
	char buf[80];
	format_with_frac_note(x, buf, sizeof(buf));
	snprintf(out, sz, "x = %s", buf);
}

void calc_solve_quadratic(double a, double b, double c, char *out, size_t sz) {
	if (fabs(a) < 1e-12) {
		calc_solve_linear(b, c, out, sz);
		return;
	}
	double disc = b * b - 4.0 * a * c;
	double vx = -b / (2.0 * a);
	double vy = a * vx * vx + b * vx + c;
	char dstr[48], vx_s[48], vy_s[48];
	calc_format_num(disc, dstr, sizeof(dstr));
	calc_format_num(vx, vx_s, sizeof(vx_s));
	calc_format_num(vy, vy_s, sizeof(vy_s));

	if (disc > 1e-11) {
		double s = sqrt(disc);
		double x1 = (-b + s) / (2.0 * a);
		double x2 = (-b - s) / (2.0 * a);
		char r1[80], r2[80];
		format_with_frac_note(x1, r1, sizeof(r1));
		format_with_frac_note(x2, r2, sizeof(r2));
		snprintf(out, sz, "两个不等实根 (Δ = %s)\nx₁ = %s\nx₂ = %s\n顶点: (%s, %s)", dstr, r1, r2, vx_s, vy_s);
	} else if (fabs(disc) <= 1e-11) {
		char r1[80];
		format_with_frac_note(vx, r1, sizeof(r1));
		snprintf(out, sz, "重根 (Δ = 0)\nx₁ = x₂ = %s\n顶点: (%s, %s)", r1, vx_s, vy_s);
	} else {
		double im = sqrt(-disc) / fabs(2.0 * a);
		char ims[48];
		calc_format_num(im, ims, sizeof(ims));
		snprintf(out, sz, "一对共轭复根 (Δ = %s)\nx₁ = %s + %si\nx₂ = %s − %si\n顶点: (%s, %s)",
				 dstr, vx_s, ims, vx_s, ims, vx_s, vy_s);
	}
}

void calc_solve_cubic(double a, double b, double c, double d, char *out, size_t sz) {
	if (fabs(a) < 1e-12) {
		calc_solve_quadratic(b, c, d, out, sz);
		return;
	}
	// Depressed cubic t^3 + p*t + q = 0 via x = t - b/(3a)
	double b1 = b / a, c1 = c / a, d1 = d / a;
	double p = c1 - (b1 * b1) / 3.0;
	double q = (2.0 * b1 * b1 * b1) / 27.0 - (b1 * c1) / 3.0 + d1;
	double disc = (q * q) / 4.0 + (p * p * p) / 27.0;
	double shift = -b1 / 3.0;

	if (disc > 1e-12) {
		double s = sqrt(disc);
		double u = safe_cbrt(-q / 2.0 + s);
		double v = safe_cbrt(-q / 2.0 - s);
		double x1 = u + v + shift;
		double re = -0.5 * (u + v) + shift;
		double im = (sqrt(3.0) / 2.0) * fabs(u - v);
		char r1[80], res[48], ims[48];
		format_with_frac_note(x1, r1, sizeof(r1));
		calc_format_num(re, res, sizeof(res));
		calc_format_num(im, ims, sizeof(ims));
		snprintf(out, sz, "1 实根 + 2 共轭复根\nx₁ = %s\nx₂ = %s + %si\nx₃ = %s − %si", r1, res, ims, res, ims);
	} else if (fabs(p) < 1e-12 && fabs(q) < 1e-12) {
		char r1[80];
		format_with_frac_note(shift, r1, sizeof(r1));
		snprintf(out, sz, "三重实根\nx₁ = x₂ = x₃ = %s", r1);
	} else {
		// 3 real roots via trigonometric method
		double r = 2.0 * sqrt(-p / 3.0);
		double arg = (3.0 * q) / (2.0 * p) * sqrt(-3.0 / p);
		if (arg < -1.0)
			arg = -1.0;
		if (arg > 1.0)
			arg = 1.0;
		double phi = acos(arg);
		double x1 = r * cos(phi / 3.0) + shift;
		double x2 = r * cos((phi + 2.0 * M_PI) / 3.0) + shift;
		double x3 = r * cos((phi + 4.0 * M_PI) / 3.0) + shift;
		char s1[80], s2[80], s3[80];
		format_with_frac_note(x1, s1, sizeof(s1));
		format_with_frac_note(x2, s2, sizeof(s2));
		format_with_frac_note(x3, s3, sizeof(s3));
		snprintf(out, sz, "三个实根\nx₁ = %s\nx₂ = %s\nx₃ = %s", s1, s2, s3);
	}
}

static bool eval_eq_residual(const char *lhs, const char *rhs, double x, bool deg_mode, double ans, double *out) {
	double lv = 0.0, rv = 0.0;
	if (calc_eval_x(lhs, x, deg_mode, ans, &lv) != CALC_OK) {
		return false;
	}
	if (rhs && rhs[0]) {
		if (calc_eval_x(rhs, x, deg_mode, ans, &rv) != CALC_OK) {
			return false;
		}
		*out = lv - rv;
	} else {
		*out = lv;
	}
	return isfinite(*out);
}

static void add_unique_root(double *roots, int *n, int max_n, double r) {
	if (fabs(r) < 1e-7) {
		r = 0.0;
	}
	for (int i = 0; i < *n; i++) {
		if (fabs(roots[i] - r) < 1e-4) {
			return;
		}
	}
	if (*n < max_n) {
		roots[(*n)++] = r;
	}
}

void calc_solve_general(const char *eq_str, bool deg_mode, double ans, char *out, size_t sz) {
	if (!eq_str || !eq_str[0]) {
		snprintf(out, sz, "请输入方程，如 x^2-5x+6=0");
		return;
	}
	char lhs[256];
	snprintf(lhs, sizeof(lhs), "%s", eq_str);
	char *eq_pos = strchr(lhs, '=');
	const char *rhs = NULL;
	if (eq_pos) {
		*eq_pos = '\0';
		rhs = eq_pos + 1;
		if (!lhs[0] || !rhs[0]) {
			snprintf(out, sz, "等号两侧都需要表达式");
			return;
		}
	}

	// Quick syntax sanity check at x = 0.123
	double probe = 0.0;
	if (!eval_eq_residual(lhs, rhs, 0.123, deg_mode, ans, &probe) &&
		!eval_eq_residual(lhs, rhs, 1.37, deg_mode, ans, &probe)) {
		snprintf(out, sz, "表达式语法错误或定义域无效");
		return;
	}

	double roots[8];
	int nroots = 0;

	static const struct {
		double lo, hi, step;
	} RANGES[] = {
		{-10.0, 10.0, 0.05},
		{-100.0, 100.0, 0.5},
	};

	for (size_t ri = 0; ri < sizeof(RANGES) / sizeof(RANGES[0]); ri++) {
		double lo = RANGES[ri].lo, hi = RANGES[ri].hi, step = RANGES[ri].step;
		double x0 = lo, y0 = 0.0;
		bool ok0 = eval_eq_residual(lhs, rhs, x0, deg_mode, ans, &y0);
		double prev_abs = ok0 ? fabs(y0) : 1e30;
		double x_prev = x0;
		bool ok_prev = ok0;

		for (double x1 = lo + step; x1 <= hi + step * 0.1; x1 += step) {
			double y1 = 0.0;
			bool ok1 = eval_eq_residual(lhs, rhs, x1, deg_mode, ans, &y1);
			if (ok0 && ok1) {
				if (fabs(y1) < 1e-10) {
					add_unique_root(roots, &nroots, 8, x1);
				} else if ((y0 < 0.0 && y1 > 0.0) || (y0 > 0.0 && y1 < 0.0)) {
					// Avoid vertical asymptotes where jump is huge and derivative grows
					if (fabs(y1 - y0) < 1e4) {
						double a = x0, b = x1, fa = y0, fb = y1;
						for (int it = 0; it < 60; it++) {
							double m = 0.5 * (a + b), fm = 0.0;
							if (!eval_eq_residual(lhs, rhs, m, deg_mode, ans, &fm)) {
								break;
							}
							if (fabs(fm) < 1e-11 || fabs(b - a) < 1e-11) {
								a = b = m;
								break;
							}
							if ((fa < 0.0 && fm > 0.0) || (fa > 0.0 && fm < 0.0)) {
								b = m;
								fb = fm;
							} else {
								a = m;
								fa = fm;
							}
						}
						double root = 0.5 * (a + b), fr = 0.0;
						if (eval_eq_residual(lhs, rhs, root, deg_mode, ans, &fr) && fabs(fr) < 1e-3) {
							add_unique_root(roots, &nroots, 8, root);
						}
					}
				} else if (ok_prev && fabs(y0) < prev_abs && fabs(y0) < fabs(y1) && fabs(y0) < 0.5) {
					// Local minimum of |f(x)| for tangent/even-multiplicity roots like (x-2)^2=0
					double l = x_prev, r = x1;
					for (int it = 0; it < 50; it++) {
						double m1 = l + (r - l) / 3.0;
						double m2 = r - (r - l) / 3.0;
						double f1 = 0.0, f2 = 0.0;
						if (!eval_eq_residual(lhs, rhs, m1, deg_mode, ans, &f1) ||
							!eval_eq_residual(lhs, rhs, m2, deg_mode, ans, &f2)) {
							break;
						}
						if (fabs(f1) < fabs(f2)) {
							r = m2;
						} else {
							l = m1;
						}
					}
					double xm = 0.5 * (l + r), fm = 0.0;
					if (eval_eq_residual(lhs, rhs, xm, deg_mode, ans, &fm) && fabs(fm) < 1e-5) {
						add_unique_root(roots, &nroots, 8, xm);
					}
				}
			}
			prev_abs = ok0 ? fabs(y0) : 1e30;
			x_prev = x0;
			ok_prev = ok0;
			x0 = x1;
			y0 = y1;
			ok0 = ok1;
		}
	}

	if (nroots == 0) {
		snprintf(out, sz, "在 [-100, 100] 内未找到实数解");
		return;
	}

	// Sort roots ascending
	for (int i = 0; i < nroots - 1; i++) {
		for (int j = i + 1; j < nroots; j++) {
			if (roots[j] < roots[i]) {
				double t = roots[i];
				roots[i] = roots[j];
				roots[j] = t;
			}
		}
	}

	size_t used = 0;
	used += (size_t)snprintf(out + used, sz - used, "找到 %d 个实数解 (区间 [-100, 100]):", nroots);
	for (int i = 0; i < nroots && used + 16 < sz; i++) {
		char rbuf[80];
		format_with_frac_note(roots[i], rbuf, sizeof(rbuf));
		used += (size_t)snprintf(out + used, sz - used, "\nx%d = %s", i + 1, rbuf);
	}
}

// ---------------------------------------------------------------------------
// Linear systems (2x2 and 3x3 with partial pivoting & rank diagnostics)
// ---------------------------------------------------------------------------

static void solve_linear_system(int n, const double *aug_in, char *out, size_t sz) {
	double a[3][4];
	for (int r = 0; r < n; r++) {
		for (int c = 0; c <= n; c++) {
			a[r][c] = aug_in[r * (n + 1) + c];
		}
	}

	int rank_a = 0;
	for (int col = 0; col < n && rank_a < n; col++) {
		int piv = rank_a;
		for (int r = rank_a + 1; r < n; r++) {
			if (fabs(a[r][col]) > fabs(a[piv][col])) {
				piv = r;
			}
		}
		if (fabs(a[piv][col]) < 1e-10) {
			continue;
		}
		if (piv != rank_a) {
			for (int c = 0; c <= n; c++) {
				double t = a[rank_a][c];
				a[rank_a][c] = a[piv][c];
				a[piv][c] = t;
			}
		}
		double div = a[rank_a][col];
		for (int c = col; c <= n; c++) {
			a[rank_a][c] /= div;
		}
		for (int r = 0; r < n; r++) {
			if (r != rank_a && fabs(a[r][col]) > 1e-12) {
				double f = a[r][col];
				for (int c = col; c <= n; c++) {
					a[r][c] -= f * a[rank_a][c];
				}
			}
		}
		rank_a++;
	}

	if (rank_a < n) {
		for (int r = rank_a; r < n; r++) {
			if (fabs(a[r][n]) > 1e-9) {
				snprintf(out, sz, "方程组无解（矛盾方程）");
				return;
			}
		}
		snprintf(out, sz, "方程组有无穷多解（方程线性相关）");
		return;
	}

	static const char *const VARS[3] = {"x", "y", "z"};
	size_t used = 0;
	used += (size_t)snprintf(out + used, sz - used, "唯一解:");
	for (int i = 0; i < n && used + 16 < sz; i++) {
		char vbuf[80];
		format_with_frac_note(a[i][n], vbuf, sizeof(vbuf));
		used += (size_t)snprintf(out + used, sz - used, "\n%s = %s", VARS[i], vbuf);
	}
}

void calc_solve_2x2(const double m[2][3], char *out, size_t sz) {
	solve_linear_system(2, &m[0][0], out, sz);
}

void calc_solve_3x3(const double m[3][4], char *out, size_t sz) {
	solve_linear_system(3, &m[0][0], out, sz);
}

// ---------------------------------------------------------------------------
// Simplifier (Exact Fractions, Prime Factoring, Radicals, Polynomials + Factoring)
// ---------------------------------------------------------------------------

typedef struct {
	int64_t n;
	int64_t d;
} frac_t;

static int64_t i64_abs(int64_t x) { return x < 0 ? -x : x; }

static int64_t i64_gcd(int64_t a, int64_t b) {
	a = i64_abs(a);
	b = i64_abs(b);
	while (b) {
		int64_t t = a % b;
		a = b;
		b = t;
	}
	return a ? a : 1;
}

static frac_t f_norm(int64_t n, int64_t d) {
	if (d == 0) {
		return (frac_t){0, 0};
	}
	if (n == 0) {
		return (frac_t){0, 1};
	}
	if (d < 0) {
		n = -n;
		d = -d;
	}
	int64_t g = i64_gcd(n, d);
	return (frac_t){n / g, d / g};
}

static frac_t f_add(frac_t a, frac_t b) {
	if (a.d == 0 || b.d == 0)
		return (frac_t){0, 0};
	int64_t g = i64_gcd(a.d, b.d);
	return f_norm(a.n * (b.d / g) + b.n * (a.d / g), (a.d / g) * b.d);
}

static frac_t f_sub(frac_t a, frac_t b) {
	return f_add(a, (frac_t){-b.n, b.d});
}

static frac_t f_mul(frac_t a, frac_t b) {
	if (a.d == 0 || b.d == 0)
		return (frac_t){0, 0};
	int64_t g1 = i64_gcd(a.n, b.d);
	int64_t g2 = i64_gcd(b.n, a.d);
	return f_norm((a.n / g1) * (b.n / g2), (a.d / g2) * (b.d / g1));
}

static frac_t f_div(frac_t a, frac_t b) {
	if (b.n == 0 || a.d == 0 || b.d == 0)
		return (frac_t){0, 0};
	return f_mul(a, (frac_t){b.d, b.n});
}

static frac_t f_pow(frac_t a, int exp) {
	if (a.d == 0)
		return a;
	if (exp < 0) {
		if (a.n == 0)
			return (frac_t){0, 0};
		a = f_norm(a.d, a.n);
		exp = -exp;
	}
	frac_t res = {1, 1};
	for (int i = 0; i < exp; i++) {
		res = f_mul(res, a);
	}
	return res;
}

static void append_sup(char *buf, size_t sz, int exp) {
	static const char *const SUP[10] = {"⁰", "¹", "²", "³", "⁴", "⁵", "⁶", "⁷", "⁸", "⁹"};
	char digits[16];
	snprintf(digits, sizeof(digits), "%d", exp);
	size_t used = strlen(buf);
	for (size_t i = 0; digits[i] && used + 4 < sz; i++) {
		int d = digits[i] - '0';
		if (d >= 0 && d <= 9) {
			used += (size_t)snprintf(buf + used, sz - used, "%s", SUP[d]);
		}
	}
}

// --- 1) Rational Polynomial Simplifier + Degree 2-3 Factorization ---

#define POLY_MAX_DEG 12

typedef struct {
	frac_t c[POLY_MAX_DEG + 1];
} poly_t;

typedef struct {
	const char *p;
	bool err;
	bool div_zero;
} pparse_t;

static void p_skip(pparse_t *pp) {
	while (*pp->p == ' ' || *pp->p == '\t') {
		pp->p++;
	}
}

static poly_t poly_zero(void) {
	poly_t z;
	for (int i = 0; i <= POLY_MAX_DEG; i++) {
		z.c[i] = (frac_t){0, 1};
	}
	return z;
}

static int poly_deg(const poly_t *p) {
	for (int i = POLY_MAX_DEG; i >= 0; i--) {
		if (p->c[i].n != 0)
			return i;
	}
	return 0;
}

static poly_t poly_add(poly_t a, poly_t b, int sign) {
	poly_t r = poly_zero();
	for (int i = 0; i <= POLY_MAX_DEG; i++) {
		r.c[i] = (sign > 0) ? f_add(a.c[i], b.c[i]) : f_sub(a.c[i], b.c[i]);
	}
	return r;
}

static poly_t poly_mul(poly_t a, poly_t b, bool *overflow) {
	poly_t r = poly_zero();
	for (int i = 0; i <= POLY_MAX_DEG; i++) {
		if (a.c[i].n == 0)
			continue;
		for (int j = 0; j <= POLY_MAX_DEG; j++) {
			if (b.c[j].n == 0)
				continue;
			if (i + j > POLY_MAX_DEG) {
				*overflow = true;
				return r;
			}
			r.c[i + j] = f_add(r.c[i + j], f_mul(a.c[i], b.c[j]));
		}
	}
	return r;
}

static bool p_starts_implicit(const char *p) {
	unsigned char c = (unsigned char)*p;
	return c == '(' || (c >= '0' && c <= '9') || c == 'x' || c == 'X' || c == '.';
}

static poly_t p_expr(pparse_t *pp);
static poly_t p_unary(pparse_t *pp);

static poly_t p_primary(pparse_t *pp) {
	p_skip(pp);
	poly_t res = poly_zero();
	if (pp->err)
		return res;

	if (*pp->p == '(') {
		pp->p++;
		res = p_expr(pp);
		p_skip(pp);
		if (*pp->p == ')')
			pp->p++;
		return res;
	}
	if (*pp->p == 'x' || *pp->p == 'X') {
		pp->p++;
		res.c[1] = (frac_t){1, 1};
		return res;
	}
	if ((*pp->p >= '0' && *pp->p <= '9') || *pp->p == '.') {
		char *end = NULL;
		double dv = strtod(pp->p, &end);
		if (!end || end == pp->p) {
			pp->err = true;
			return res;
		}
		pp->p = end;
		int64_t n = 0, d = 1;
		if (!calc_to_fraction(dv, &n, &d)) {
			pp->err = true;
			return res;
		}
		res.c[0] = f_norm(n, d);
		return res;
	}
	pp->err = true;
	return res;
}

static poly_t p_power(pparse_t *pp) {
	poly_t base = p_primary(pp);
	p_skip(pp);
	if (!pp->err && *pp->p == '^') {
		pp->p++;
		poly_t expo = p_unary(pp);
		if (pp->err || poly_deg(&expo) != 0 || expo.c[0].d != 1 || expo.c[0].n < 0 ||
			expo.c[0].n > POLY_MAX_DEG) {
			pp->err = true;
			return poly_zero();
		}
		int e = (int)expo.c[0].n;
		poly_t r = poly_zero();
		r.c[0] = (frac_t){1, 1};
		for (int i = 0; i < e; i++) {
			r = poly_mul(r, base, &pp->err);
			if (pp->err)
				return poly_zero();
		}
		return r;
	}
	return base;
}

static poly_t p_unary(pparse_t *pp) {
	p_skip(pp);
	if (*pp->p == '+') {
		pp->p++;
		return p_unary(pp);
	}
	if (*pp->p == '-' || strncmp(pp->p, "−", 3) == 0) {
		pp->p += (*pp->p == '-') ? 1 : 3;
		poly_t v = p_unary(pp);
		for (int i = 0; i <= POLY_MAX_DEG; i++) {
			v.c[i].n = -v.c[i].n;
		}
		return v;
	}
	return p_power(pp);
}

static poly_t p_mul(pparse_t *pp) {
	poly_t lhs = p_unary(pp);
	while (!pp->err) {
		p_skip(pp);
		if (*pp->p == '*' || strncmp(pp->p, "×", 2) == 0) {
			pp->p += (*pp->p == '*') ? 1 : 2;
			lhs = poly_mul(lhs, p_unary(pp), &pp->err);
		} else if (*pp->p == '/' || strncmp(pp->p, "÷", 2) == 0) {
			pp->p += (*pp->p == '/') ? 1 : 2;
			poly_t rhs = p_unary(pp);
			if (poly_deg(&rhs) != 0) {
				pp->err = true;
				return poly_zero();
			}
			if (rhs.c[0].n == 0) {
				pp->err = true;
				pp->div_zero = true;
				return poly_zero();
			}
			for (int i = 0; i <= POLY_MAX_DEG; i++) {
				lhs.c[i] = f_div(lhs.c[i], rhs.c[0]);
			}
		} else if (p_starts_implicit(pp->p)) {
			lhs = poly_mul(lhs, p_unary(pp), &pp->err);
		} else {
			break;
		}
	}
	return lhs;
}

static poly_t p_expr(pparse_t *pp) {
	poly_t lhs = p_mul(pp);
	while (!pp->err) {
		p_skip(pp);
		if (*pp->p == '+') {
			pp->p++;
			lhs = poly_add(lhs, p_mul(pp), 1);
		} else if (*pp->p == '-' || strncmp(pp->p, "−", 3) == 0) {
			pp->p += (*pp->p == '-') ? 1 : 3;
			lhs = poly_add(lhs, p_mul(pp), -1);
		} else {
			break;
		}
	}
	return lhs;
}

static void poly_format(const poly_t *p, char *buf, size_t sz) {
	buf[0] = '\0';
	bool first = true;
	for (int d = POLY_MAX_DEG; d >= 0; d--) {
		frac_t c = p->c[d];
		if (c.n == 0)
			continue;
		bool neg = c.n < 0;
		frac_t ac = f_norm(i64_abs(c.n), c.d);
		size_t used = strlen(buf);
		if (first) {
			if (neg)
				used += (size_t)snprintf(buf + used, sz - used, "−");
		} else {
			used += (size_t)snprintf(buf + used, sz - used, neg ? " − " : " + ");
		}
		first = false;
		if (d == 0 || ac.n != 1 || ac.d != 1) {
			if (ac.d == 1)
				used += (size_t)snprintf(buf + used, sz - used, "%" PRId64, ac.n);
			else
				used += (size_t)snprintf(buf + used, sz - used, "%" PRId64 "/%" PRId64, ac.n, ac.d);
		}
		if (d >= 1) {
			used += (size_t)snprintf(buf + used, sz - used, "x");
			if (d >= 2)
				append_sup(buf, sz, d);
		}
	}
	if (first) {
		snprintf(buf, sz, "0");
	}
}

static void append_linear_factor(char *buf, size_t sz, frac_t root) {
	// Format (q*x - p) when root = p/q
	int64_t p = root.n, q = root.d;
	size_t used = strlen(buf);
	if (p == 0) {
		snprintf(buf + used, sz - used, "x");
		return;
	}
	if (q == 1) {
		snprintf(buf + used, sz - used, p > 0 ? "(x − %" PRId64 ")" : "(x + %" PRId64 ")", i64_abs(p));
	} else {
		snprintf(buf + used, sz - used, p > 0 ? "(%" PRId64 "x − %" PRId64 ")" : "(%" PRId64 "x + %" PRId64 ")",
				 q, i64_abs(p));
	}
}

static void try_factor_poly(const poly_t *pin, char *out, size_t sz) {
	out[0] = '\0';
	int orig_deg = poly_deg(pin);
	if (orig_deg < 2 || orig_deg > 3)
		return;

	frac_t orig_lead = pin->c[orig_deg];
	int deg = orig_deg;

	// Convert rational polynomial to integer polynomial scaled by common denominator
	int64_t lcm = 1;
	for (int i = 0; i <= deg; i++) {
		int64_t g = i64_gcd(lcm, pin->c[i].d);
		lcm = (lcm / g) * pin->c[i].d;
		if (lcm > 1000000)
			return;
	}
	int64_t ic[4] = {0};
	for (int i = 0; i <= deg; i++) {
		ic[i] = pin->c[i].n * (lcm / pin->c[i].d);
	}
	// Divide out integer GCD
	int64_t cg = 0;
	for (int i = 0; i <= deg; i++) {
		if (ic[i] != 0)
			cg = cg ? i64_gcd(cg, ic[i]) : i64_abs(ic[i]);
	}
	if (cg == 0)
		return;
	if (ic[deg] < 0)
		cg = -cg;
	for (int i = 0; i <= deg; i++)
		ic[i] /= cg;

	frac_t roots[3];
	int nroots = 0;

	// Pull out x=0 factors
	int x_pow = 0;
	while (deg >= 1 && ic[0] == 0) {
		x_pow++;
		for (int i = 0; i < deg; i++)
			ic[i] = ic[i + 1];
		ic[deg] = 0;
		deg--;
	}

	// Rational root test for deg == 3
	if (deg == 3) {
		int64_t c0 = i64_abs(ic[0]), c3 = i64_abs(ic[3]);
		bool found_r = false;
		for (int64_t p = 1; p * p <= c0 && p <= 2000 && !found_r; p++) {
			if (c0 % p != 0)
				continue;
			int64_t ps[2] = {p, c0 / p};
			for (int pi = 0; pi < 2 && !found_r; pi++) {
				for (int64_t q = 1; q * q <= c3 && q <= 200 && !found_r; q++) {
					if (c3 % q != 0)
						continue;
					int64_t qs[2] = {q, c3 / q};
					for (int qi = 0; qi < 2 && !found_r; qi++) {
						for (int s = -1; s <= 1 && !found_r; s += 2) {
							int64_t rn = s * ps[pi], rd = qs[qi];
							if (i64_gcd(rn, rd) != 1)
								continue;
							int64_t val = ic[3] * rn * rn * rn + ic[2] * rn * rn * rd +
										  ic[1] * rn * rd * rd + ic[0] * rd * rd * rd;
							if (val == 0) {
								roots[nroots++] = f_norm(rn, rd);
								// Divide (rd*x - rn)
								int64_t b2 = ic[3] / rd;
								int64_t b1 = (ic[2] + b2 * rn) / rd;
								int64_t b0 = (ic[1] + b1 * rn) / rd;
								ic[2] = b2;
								ic[1] = b1;
								ic[0] = b0;
								ic[3] = 0;
								deg = 2;
								found_r = true;
							}
						}
					}
				}
			}
		}
	}

	if (deg == 2) {
		int64_t a = ic[2], b = ic[1], c = ic[0];
		int64_t disc = b * b - 4 * a * c;
		if (disc >= 0) {
			int64_t sd = (int64_t)floor(sqrt((double)disc) + 0.5);
			if (sd * sd == disc) {
				roots[nroots++] = f_norm(-b + sd, 2 * a);
				roots[nroots++] = f_norm(-b - sd, 2 * a);
				deg = 0;
			}
		}
	}

	if (nroots == 0 && x_pow == 0)
		return;
	if (deg == 1) {
		roots[nroots++] = f_norm(-ic[0], ic[1]);
		deg = 0;
	}

	// Build factored string: scalar = orig_lead / (product(q_i) * remaining_lead)
	frac_t scalar = orig_lead;
	for (int i = 0; i < nroots; i++) {
		scalar = f_div(scalar, (frac_t){roots[i].d, 1});
	}
	if (deg == 2) {
		scalar = f_div(scalar, (frac_t){ic[2], 1});
	}

	size_t used = 0;
	if (scalar.n != 1 || scalar.d != 1) {
		if (scalar.n == -1 && scalar.d == 1)
			used += (size_t)snprintf(out + used, sz - used, "−");
		else if (scalar.d == 1)
			used += (size_t)snprintf(out + used, sz - used, "%" PRId64, scalar.n);
		else
			used += (size_t)snprintf(out + used, sz - used, "(%" PRId64 "/%" PRId64 ")", scalar.n, scalar.d);
	}
	if (x_pow == 1)
		used += (size_t)snprintf(out + used, sz - used, "x");
	else if (x_pow >= 2) {
		used += (size_t)snprintf(out + used, sz - used, "x");
		append_sup(out, sz, x_pow);
	}
	for (int i = 0; i < nroots; i++) {
		append_linear_factor(out, sz, roots[i]);
	}
	if (deg == 2) {
		poly_t rem = poly_zero();
		rem.c[2] = (frac_t){ic[2], 1};
		rem.c[1] = (frac_t){ic[1], 1};
		rem.c[0] = (frac_t){ic[0], 1};
		char rbuf[96];
		poly_format(&rem, rbuf, sizeof(rbuf));
		snprintf(out + strlen(out), sz - strlen(out), "(%s)", rbuf);
	}
}

// --- 2) Radical Simplifier: sum of coeff * sqrt(rad) ---

#define RAD_TERMS_MAX 10

typedef struct {
	int n;
	frac_t c[RAD_TERMS_MAX];
	int64_t r[RAD_TERMS_MAX];
} rad_t;

typedef struct {
	const char *p;
	bool err;
	bool div_zero;
} rparse_t;

static void simplify_sqrt_int(int64_t v, int64_t *k_out, int64_t *r_out) {
	if (v <= 0) {
		*k_out = 0;
		*r_out = 1;
		return;
	}
	int64_t k = 1, r = 1;
	for (int64_t p = 2; p * p <= v; p++) {
		int cnt = 0;
		while (v % p == 0) {
			v /= p;
			cnt++;
		}
		for (int i = 0; i < cnt / 2; i++)
			k *= p;
		if (cnt % 2)
			r *= p;
	}
	if (v > 1)
		r *= v;
	*k_out = k;
	*r_out = r;
}

static void rad_add_term(rad_t *dst, frac_t c, int64_t r) {
	if (c.n == 0 || c.d == 0 || r <= 0)
		return;
	int64_t k = 1, sr = 1;
	simplify_sqrt_int(r, &k, &sr);
	c = f_mul(c, (frac_t){k, 1});
	for (int i = 0; i < dst->n; i++) {
		if (dst->r[i] == sr) {
			dst->c[i] = f_add(dst->c[i], c);
			if (dst->c[i].n == 0) {
				dst->c[i] = dst->c[dst->n - 1];
				dst->r[i] = dst->r[dst->n - 1];
				dst->n--;
			}
			return;
		}
	}
	if (dst->n < RAD_TERMS_MAX) {
		dst->c[dst->n] = c;
		dst->r[dst->n] = sr;
		dst->n++;
	}
}

static rad_t rad_add(rad_t a, rad_t b, int sign) {
	rad_t out = a;
	for (int i = 0; i < b.n; i++) {
		frac_t bc = (sign > 0) ? b.c[i] : (frac_t){-b.c[i].n, b.c[i].d};
		rad_add_term(&out, bc, b.r[i]);
	}
	return out;
}

static rad_t rad_mul(rad_t a, rad_t b) {
	rad_t out = {0};
	for (int i = 0; i < a.n; i++) {
		for (int j = 0; j < b.n; j++) {
			rad_add_term(&out, f_mul(a.c[i], b.c[j]), a.r[i] * b.r[j]);
		}
	}
	return out;
}

static void r_skip(rparse_t *rp) {
	while (*rp->p == ' ' || *rp->p == '\t')
		rp->p++;
}

static bool r_starts_implicit(const char *p) {
	unsigned char c = (unsigned char)*p;
	return c == '(' || (c >= '0' && c <= '9') || strncmp(p, "√", 3) == 0 || strncmp(p, "sqrt(", 5) == 0;
}

static rad_t r_expr(rparse_t *rp);
static rad_t r_unary(rparse_t *rp);

static rad_t r_primary(rparse_t *rp) {
	r_skip(rp);
	rad_t res = {0};
	if (rp->err)
		return res;

	if (*rp->p == '(') {
		rp->p++;
		res = r_expr(rp);
		r_skip(rp);
		if (*rp->p == ')')
			rp->p++;
		return res;
	}

	bool has_sqrt = false;
	bool paren_sqrt = false;
	if (strncmp(rp->p, "√(", 4) == 0) {
		rp->p += 4;
		has_sqrt = true;
		paren_sqrt = true;
	} else if (strncmp(rp->p, "sqrt(", 5) == 0) {
		rp->p += 5;
		has_sqrt = true;
		paren_sqrt = true;
	} else if (strncmp(rp->p, "√", 3) == 0) {
		rp->p += 3;
		has_sqrt = true;
	}

	if (has_sqrt) {
		rad_t inside = paren_sqrt ? r_expr(rp) : r_unary(rp);
		if (paren_sqrt) {
			r_skip(rp);
			if (*rp->p == ')')
				rp->p++;
		}
		if (rp->err || inside.n > 1 || (inside.n == 1 && inside.r[0] != 1)) {
			rp->err = true;
			return res;
		}
		frac_t val = (inside.n == 0) ? (frac_t){0, 1} : inside.c[0];
		if (val.n < 0) {
			rp->err = true;
			return res;
		}
		if (val.n == 0)
			return res;
		// sqrt(n/d) = sqrt(n*d) / d
		rad_add_term(&res, f_norm(1, val.d), val.n * val.d);
		return res;
	}

	if ((*rp->p >= '0' && *rp->p <= '9') || *rp->p == '.') {
		char *end = NULL;
		double dv = strtod(rp->p, &end);
		if (!end || end == rp->p) {
			rp->err = true;
			return res;
		}
		rp->p = end;
		int64_t n = 0, d = 1;
		if (!calc_to_fraction(dv, &n, &d)) {
			rp->err = true;
			return res;
		}
		rad_add_term(&res, f_norm(n, d), 1);
		return res;
	}

	rp->err = true;
	return res;
}

static rad_t r_power(rparse_t *rp) {
	rad_t base = r_primary(rp);
	r_skip(rp);
	if (!rp->err && *rp->p == '^') {
		rp->p++;
		rad_t expo = r_unary(rp);
		if (rp->err || expo.n > 1 || (expo.n == 1 && (expo.r[0] != 1 || expo.c[0].d != 1)) ||
			(expo.n == 1 && (expo.c[0].n < 0 || expo.c[0].n > 8))) {
			rp->err = true;
			return (rad_t){0};
		}
		int e = (expo.n == 0) ? 0 : (int)expo.c[0].n;
		rad_t r = {0};
		rad_add_term(&r, (frac_t){1, 1}, 1);
		for (int i = 0; i < e; i++)
			r = rad_mul(r, base);
		return r;
	}
	return base;
}

static rad_t r_unary(rparse_t *rp) {
	r_skip(rp);
	if (*rp->p == '+') {
		rp->p++;
		return r_unary(rp);
	}
	if (*rp->p == '-' || strncmp(rp->p, "−", 3) == 0) {
		rp->p += (*rp->p == '-') ? 1 : 3;
		rad_t v = r_unary(rp);
		for (int i = 0; i < v.n; i++)
			v.c[i].n = -v.c[i].n;
		return v;
	}
	return r_power(rp);
}

static rad_t r_mul(rparse_t *rp) {
	rad_t lhs = r_unary(rp);
	while (!rp->err) {
		r_skip(rp);
		if (*rp->p == '*' || strncmp(rp->p, "×", 2) == 0) {
			rp->p += (*rp->p == '*') ? 1 : 2;
			lhs = rad_mul(lhs, r_unary(rp));
		} else if (*rp->p == '/' || strncmp(rp->p, "÷", 2) == 0) {
			rp->p += (*rp->p == '/') ? 1 : 2;
			rad_t rhs = r_unary(rp);
			if (rhs.n == 0) {
				rp->err = true;
				rp->div_zero = true;
				return (rad_t){0};
			}
			if (rhs.n != 1) {
				rp->err = true;
				return (rad_t){0};
			}
			// lhs / (c * sqrt(r)) = (lhs * sqrt(r)) / (c * r)
			rad_t sqr = {0};
			rad_add_term(&sqr, f_div((frac_t){1, 1}, f_mul(rhs.c[0], (frac_t){rhs.r[0], 1})), rhs.r[0]);
			lhs = rad_mul(lhs, sqr);
		} else if (r_starts_implicit(rp->p)) {
			lhs = rad_mul(lhs, r_unary(rp));
		} else {
			break;
		}
	}
	return lhs;
}

static rad_t r_expr(rparse_t *rp) {
	rad_t lhs = r_mul(rp);
	while (!rp->err) {
		r_skip(rp);
		if (*rp->p == '+') {
			rp->p++;
			lhs = rad_add(lhs, r_mul(rp), 1);
		} else if (*rp->p == '-' || strncmp(rp->p, "−", 3) == 0) {
			rp->p += (*rp->p == '-') ? 1 : 3;
			lhs = rad_add(lhs, r_mul(rp), -1);
		} else {
			break;
		}
	}
	return lhs;
}

static void rad_format(const rad_t *rad, char *buf, size_t sz) {
	if (rad->n == 0) {
		snprintf(buf, sz, "0");
		return;
	}
	// Sort r=1 first, then ascending radicand
	rad_t s = *rad;
	for (int i = 0; i < s.n - 1; i++) {
		for (int j = i + 1; j < s.n; j++) {
			if (s.r[j] < s.r[i]) {
				frac_t tc = s.c[i];
				s.c[i] = s.c[j];
				s.c[j] = tc;
				int64_t tr = s.r[i];
				s.r[i] = s.r[j];
				s.r[j] = tr;
			}
		}
	}
	buf[0] = '\0';
	for (int i = 0; i < s.n; i++) {
		frac_t c = s.c[i];
		int64_t r = s.r[i];
		bool neg = c.n < 0;
		frac_t ac = f_norm(i64_abs(c.n), c.d);
		size_t used = strlen(buf);
		if (i == 0) {
			if (neg)
				used += (size_t)snprintf(buf + used, sz - used, "−");
		} else {
			used += (size_t)snprintf(buf + used, sz - used, neg ? " − " : " + ");
		}
		if (r == 1) {
			if (ac.d == 1)
				snprintf(buf + used, sz - used, "%" PRId64, ac.n);
			else
				snprintf(buf + used, sz - used, "%" PRId64 "/%" PRId64, ac.n, ac.d);
		} else if (ac.d == 1) {
			if (ac.n == 1)
				snprintf(buf + used, sz - used, "√%" PRId64, r);
			else
				snprintf(buf + used, sz - used, "%" PRId64 "√%" PRId64, ac.n, r);
		} else {
			if (ac.n == 1)
				snprintf(buf + used, sz - used, "√%" PRId64 "/%" PRId64, r, ac.d);
			else
				snprintf(buf + used, sz - used, "%" PRId64 "√%" PRId64 "/%" PRId64, ac.n, r, ac.d);
		}
	}
}

static bool try_pure_integer(const char *src, int64_t *out) {
	while (*src == ' ')
		src++;
	if (*src < '0' || *src > '9')
		return false;
	char *end = NULL;
	unsigned long long v = strtoull(src, &end, 10);
	while (*end == ' ')
		end++;
	if (*end != '\0' || v < 2 || v > 1000000000000ULL)
		return false;
	*out = (int64_t)v;
	return true;
}

static void format_prime_factors(int64_t n, char *out, size_t sz) {
	int64_t orig = n;
	size_t used = (size_t)snprintf(out, sz, "质因数分解:\n%" PRId64 " = ", orig);
	bool first = true;
	int factors = 0;
	for (int64_t p = 2; p * p <= n; p++) {
		int e = 0;
		while (n % p == 0) {
			n /= p;
			e++;
		}
		if (e > 0) {
			factors += e;
			if (!first)
				used += (size_t)snprintf(out + used, sz - used, " × ");
			first = false;
			used += (size_t)snprintf(out + used, sz - used, "%" PRId64, p);
			if (e > 1)
				append_sup(out, sz, e);
		}
	}
	if (n > 1) {
		factors++;
		if (!first)
			used += (size_t)snprintf(out + used, sz - used, " × ");
		snprintf(out + used, sz - used, "%" PRId64, n);
	}
	if (factors == 1) {
		snprintf(out, sz, "%" PRId64 " 是质数", orig);
	}
}

void calc_simplify(const char *src, char *out, size_t sz) {
	if (!src || !src[0]) {
		snprintf(out, sz, "请输入待化简的式子或整数");
		return;
	}

	// 1. Polynomial in x
	if (strchr(src, 'x') || strchr(src, 'X')) {
		pparse_t pp = {src, false, false};
		poly_t p = p_expr(&pp);
		p_skip(&pp);
		if (!pp.err && *pp.p == '\0') {
			char expanded[160], factored[160];
			poly_format(&p, expanded, sizeof(expanded));
			try_factor_poly(&p, factored, sizeof(factored));
			if (factored[0]) {
				snprintf(out, sz, "展开化简:\n%s\n\n因式分解:\n%s", expanded, factored);
			} else {
				snprintf(out, sz, "化简结果:\n%s", expanded);
			}
			return;
		}
		if (pp.div_zero) {
			snprintf(out, sz, "除以 0 错误");
			return;
		}
	}

	// 2. Pure positive integer prime factorization
	int64_t iv = 0;
	if (try_pure_integer(src, &iv)) {
		format_prime_factors(iv, out, sz);
		return;
	}

	// 3. Radical / Exact Fraction simplification
	if (strstr(src, "√") || strstr(src, "sqrt(")) {
		rparse_t rp = {src, false, false};
		rad_t r = r_expr(&rp);
		r_skip(&rp);
		if (!rp.err && *rp.p == '\0') {
			char exact[160], approx[48];
			rad_format(&r, exact, sizeof(exact));
			double dv = 0.0;
			for (int i = 0; i < r.n; i++) {
				dv += ((double)r.c[i].n / (double)r.c[i].d) * sqrt((double)r.r[i]);
			}
			calc_format_num(dv, approx, sizeof(approx));
			snprintf(out, sz, "最简根式:\n%s\n\n数值 ≈ %s", exact, approx);
			return;
		}
		if (rp.div_zero) {
			snprintf(out, sz, "除以 0 错误");
			return;
		}
	}

	// 4. Exact fraction / arithmetic via radical parser (which handles exact rationals cleanly)
	rparse_t rp = {src, false, false};
	rad_t r = r_expr(&rp);
	r_skip(&rp);
	if (!rp.err && *rp.p == '\0' && (r.n == 0 || (r.n == 1 && r.r[0] == 1))) {
		char exact[64], approx[48];
		rad_format(&r, exact, sizeof(exact));
		double dv = (r.n == 0) ? 0.0 : ((double)r.c[0].n / (double)r.c[0].d);
		calc_format_num(dv, approx, sizeof(approx));
		if (r.n == 1 && r.c[0].d > 1) {
			snprintf(out, sz, "最简分数:\n%s\n\n小数 = %s", exact, approx);
		} else {
			snprintf(out, sz, "化简结果:\n%s", approx);
		}
		return;
	}

	// 5. Fallback general numeric evaluation
	double dv = 0.0;
	calc_err_t err = calc_eval_x(src, 0.0, true, 0.0, &dv);
	if (err == CALC_OK) {
		char fbuf[96];
		format_with_frac_note(dv, fbuf, sizeof(fbuf));
		snprintf(out, sz, "数值结果:\n%s", fbuf);
	} else {
		snprintf(out, sz, "无法解析该表达式");
	}
}

// ---------------------------------------------------------------------------
// Unit Converter (11 categories)
// ---------------------------------------------------------------------------

typedef struct {
	calc_unit_cat_t meta;
	double factor[CALC_UNIT_MAX_PER_CAT]; // value * factor -> base SI unit
} unit_cat_def_t;

static const unit_cat_def_t UNIT_CATS[CALC_UNIT_CAT_COUNT] = {
	// 0: Length (base: m)
	{{"unit_len", 7, {"mm", "cm", "m", "km", "in", "ft", "mi"}, {"毫米", "厘米", "米", "千米", "英寸", "英尺", "英里"}},
	 {0.001, 0.01, 1.0, 1000.0, 0.0254, 0.3048, 1609.344}},
	// 1: Area (base: m^2)
	{{"unit_area", 6, {"cm²", "m²", "亩", "公顷", "km²", "ft²"}, {"平方厘米", "平方米", "亩", "公顷", "平方千米", "平方英尺"}},
	 {1e-4, 1.0, 2000.0 / 3.0, 10000.0, 1e6, 0.09290304}},
	// 2: Volume (base: L)
	{{"unit_vol", 6, {"mL", "L", "m³", "fl oz", "gal", "cm³"}, {"毫升", "升", "立方米", "美制液盎司", "美制加仑", "立方厘米"}},
	 {0.001, 1.0, 1000.0, 0.0295735295625, 3.785411784, 0.001}},
	// 3: Mass (base: kg)
	{{"unit_mass", 6, {"mg", "g", "kg", "t", "斤", "lb"}, {"毫克", "克", "千克", "吨", "市斤", "磅"}},
	 {1e-6, 0.001, 1.0, 1000.0, 0.5, 0.45359237}},
	// 4: Temperature (special-cased in calc_unit_convert)
	{{"unit_temp", 3, {"°C", "°F", "K"}, {"摄氏度", "华氏度", "开尔文"}},
	 {1.0, 1.0, 1.0}},
	// 5: Speed (base: m/s)
	{{"unit_speed", 5, {"m/s", "km/h", "mph", "kn", "Mach"}, {"米/秒", "千米/小时", "英里/小时", "节", "马赫"}},
	 {1.0, 1.0 / 3.6, 0.44704, 1852.0 / 3600.0, 340.29}},
	// 6: Time (base: s)
	{{"unit_time", 6, {"ms", "s", "min", "h", "d", "wk"}, {"毫秒", "秒", "分钟", "小时", "天", "周"}},
	 {0.001, 1.0, 60.0, 3600.0, 86400.0, 604800.0}},
	// 7: Energy (base: J)
	{{"unit_energy", 5, {"J", "kJ", "cal", "kcal", "kWh"}, {"焦耳", "千焦", "卡路里", "千卡/大卡", "千瓦时/度"}},
	 {1.0, 1000.0, 4.184, 4184.0, 3600000.0}},
	// 8: Pressure (base: Pa)
	{{"unit_press", 5, {"Pa", "kPa", "bar", "atm", "mmHg"}, {"帕斯卡", "千帕", "巴", "标准大气压", "毫米汞柱"}},
	 {1.0, 1000.0, 100000.0, 101325.0, 133.322387415}},
	// 9: Angle (base: rad)
	{{"unit_angle", 4, {"°", "rad", "′", "″"}, {"度", "弧度", "角分", "角秒"}},
	 {M_PI / 180.0, 1.0, M_PI / 10800.0, M_PI / 648000.0}},
	// 10: Data Storage (base: B)
	{{"unit_data", 6, {"B", "KB", "MB", "GB", "TB", "bit"}, {"字节", "千字节", "兆字节", "吉字节", "太字节", "比特"}},
	 {1.0, 1024.0, 1048576.0, 1073741824.0, 1099511627776.0, 0.125}},
};

const calc_unit_cat_t *calc_unit_category(int cat) {
	if (cat < 0 || cat >= CALC_UNIT_CAT_COUNT) {
		return &UNIT_CATS[0].meta;
	}
	return &UNIT_CATS[cat].meta;
}

double calc_unit_convert(int cat, int from_u, int to_u, double val) {
	if (cat < 0 || cat >= CALC_UNIT_CAT_COUNT) {
		return val;
	}
	const unit_cat_def_t *c = &UNIT_CATS[cat];
	if (from_u < 0 || from_u >= c->meta.unit_count || to_u < 0 || to_u >= c->meta.unit_count) {
		return val;
	}
	if (cat == 4) {
		// Temperature: convert to Celsius first
		double celsius = val;
		if (from_u == 1)
			celsius = (val - 32.0) * (5.0 / 9.0);
		else if (from_u == 2)
			celsius = val - 273.15;

		if (to_u == 1)
			return celsius * (9.0 / 5.0) + 32.0;
		if (to_u == 2)
			return celsius + 273.15;
		return celsius;
	}
	double base = val * c->factor[from_u];
	return base / c->factor[to_u];
}
