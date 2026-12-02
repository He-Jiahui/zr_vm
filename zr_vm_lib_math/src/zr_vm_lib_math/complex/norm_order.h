#ifndef ZR_MATH_COMPLEX_NORM_ORDER_H
#define ZR_MATH_COMPLEX_NORM_ORDER_H
#include <math.h>
/* Divide both norms by the same power of two before comparing. This preserves the
 * ordering even when neither mathematical magnitude fits into a finite double. */
static inline int zr_complex_norm_order(double x, double y, double u, double v) {
    if (isnan(x) || isnan(y) || isnan(u) || isnan(v)) return 0; /* legacy unordered result */
    int left_inf = isinf(x) || isinf(y), right_inf = isinf(u) || isinf(v);
    if (left_inf || right_inf) return left_inf - right_inf;
    double scale = fmax(fmax(fabs(x), fabs(y)), fmax(fabs(u), fabs(v)));
    if (!scale) return 0;
    int exponent;
    (void)frexp(scale, &exponent);
    double left = hypot(scalbn(x,-exponent), scalbn(y,-exponent));
    double right = hypot(scalbn(u,-exponent), scalbn(v,-exponent));
    return (left > right) - (left < right);
}
#endif
