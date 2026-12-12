#ifndef CALC_MATH_H
#define CALC_MATH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
	CALC_OK = 0,
	CALC_ERR_SYNTAX,
	CALC_ERR_DIV_ZERO,
	CALC_ERR_DOMAIN,
} calc_err_t;

calc_err_t calc_eval_x(const char *src, double x_val, bool deg_mode, double ans, double *out);
void calc_format_num(double v, char *buf, size_t sz);
bool calc_to_fraction(double v, int64_t *num, int64_t *den);
void calc_format_smart(double v, bool prefer_frac, char *buf, size_t sz);

// Equations
void calc_solve_linear(double a, double b, char *out, size_t sz);
void calc_solve_quadratic(double a, double b, double c, char *out, size_t sz);
void calc_solve_cubic(double a, double b, double c, double d, char *out, size_t sz);
void calc_solve_general(const char *eq_str, bool deg_mode, double ans, char *out, size_t sz);

// Linear systems
void calc_solve_2x2(const double m[2][3], char *out, size_t sz);
void calc_solve_3x3(const double m[3][4], char *out, size_t sz);

// Symbolic / radical / fraction / integer simplifier
void calc_simplify(const char *src, char *out, size_t sz);

// Unit converter metadata & engine
#define CALC_UNIT_CAT_COUNT 11
#define CALC_UNIT_MAX_PER_CAT 10

typedef struct {
	const char *cat_key;
	int unit_count;
	const char *symbols[CALC_UNIT_MAX_PER_CAT];
	const char *names[CALC_UNIT_MAX_PER_CAT];
} calc_unit_cat_t;

const calc_unit_cat_t *calc_unit_category(int cat);
double calc_unit_convert(int cat, int from_u, int to_u, double val);

#endif // CALC_MATH_H
