/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* navcore: shared helpers that reproduce Python float semantics bit-for-bit.
 *
 * The prototype (the navproto Python modules) computes in IEEE doubles; the graph stores float32 values that
 * Python widens to double before any arithmetic. Every helper here keeps that order of operations
 * so the C port makes the same decisions on the same input. Build with FP contraction off
 * (no fused multiply-add): clang honours the pragma below, gcc -std=c99 does it by default.
 */
#ifndef NAV_COMMON_H
#define NAV_COMMON_H

#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#endif

#include <math.h>
#include <stddef.h>
#include <stdint.h>

#ifndef NAV_MALLOC            /* the payload may point these at the game's allocator */
#include <stdlib.h>
#define NAV_MALLOC(n) malloc(n)
#define NAV_FREE(p) free(p)
#endif

#define NAV_NONE (-1)

/* Float classification without the libc macros: the PS5 SDK's FreeBSD <math.h> isnan/isinf
 * (_Generic with volatile associations) trip clang's -Wunreachable-code-generic-assoc. */
static inline int nav_isnan(double x) { return x != x; }
static inline int nav_isinf(double x) { return x == HUGE_VAL || x == -HUGE_VAL; }
static inline int nav_isfinite(double x) { return !nav_isnan(x) && !nav_isinf(x); }
#define NAV_UNKNOWN (0.0 / 0.0)   /* "no value" for z / heading (a NaN) */

/* Python float % (result has the sign of the divisor). */
static inline double py_mod(double vx, double wx)
{
    double mod = fmod(vx, wx);
    if (mod != 0.0) {
        if ((wx < 0) != (mod < 0))
            mod += wx;
    } else {
        mod = copysign(0.0, wx);
    }
    return mod;
}

/* Python float // */
static inline double py_floordiv(double vx, double wx)
{
    double mod = fmod(vx, wx), div = (vx - mod) / wx, fd;
    if (mod != 0.0) {
        if ((wx < 0) != (mod < 0))
            div -= 1.0;
    }
    if (div != 0.0) {
        fd = floor(div);
        if (div - fd > 0.5)
            fd += 1.0;
    } else {
        fd = copysign(0.0, vx / wx);
    }
    return fd;
}

/* Error-free product (Veltkamp/Dekker split; exact without FMA for |a|,|b| < 1). */
static inline void nav_two_prod(double a, double b, double *hi, double *lo)
{
    const double split = 134217729.0;   /* 2^27 + 1 */
    double p = a * b, t, ah, al, bh, bl;
    t = split * a; ah = t - (t - a); al = a - ah;
    t = split * b; bh = t - (t - b); bl = b - bh;
    *hi = p;
    *lo = ((ah * bh - p) + ah * bl + al * bh) + al * bl;
}

/* CPython 3.12 math.hypot (vector_norm for two coordinates): correctly rounded in practice, which
 * libm hypot is not guaranteed to be. */
static inline double py_hypot(double x, double y)
{
    double v[2], mx, scale, csum = 1.0, frac1 = 0.0, frac2 = 0.0, h, hi, lo, s, xx;
    int e, i;
    v[0] = fabs(x); v[1] = fabs(y);
    mx = 0.0;
    if (v[0] > mx) mx = v[0];
    if (v[1] > mx) mx = v[1];
    if (nav_isinf(mx)) return mx;
    if (nav_isnan(v[0]) || nav_isnan(v[1])) return v[0] + v[1];
    if (mx == 0.0) return mx;
    frexp(mx, &e);
    if (e < -1021)                       /* subnormal territory: never happens with map metres */
        return sqrt(x * x + y * y);
    scale = ldexp(1.0, -e);
    for (i = 0; i < 2; i++) {
        xx = v[i] * scale;
        nav_two_prod(xx, xx, &hi, &lo);
        s = csum + hi;                   /* dl_fast_sum(csum, hi): |csum| >= |hi| */
        frac2 += (csum - s) + hi;
        csum = s;
        frac1 += lo;
    }
    h = sqrt(csum - 1.0 + (frac1 + frac2));
    nav_two_prod(-h, h, &hi, &lo);
    s = csum + hi;
    frac2 += (csum - s) + hi;
    csum = s;
    frac1 += lo;
    xx = csum - 1.0 + (frac1 + frac2);
    h += xx / (2.0 * h);
    return h / scale;
}

/* math.degrees(math.atan2(dy, dx)) */
static inline double nav_bearing(double dx, double dy)
{
    return atan2(dy, dx) * (180.0 / 3.14159265358979323846);
}

/* Signed smallest difference b - a in degrees, in (-180, 180]. Positive = left turn. */
static inline double nav_angdiff(double a, double b)
{
    double d = py_mod(b - a, 360.0);
    return d > 180.0 ? d - 360.0 : d;
}

/* Python min(a, b) / max(a, b) (first argument wins ties). */
static inline double py_min(double a, double b) { return b < a ? b : a; }
static inline double py_max(double a, double b) { return b > a ? b : a; }

/* Distance from P to segment AB and the parameter t in [0,1] of the closest point. */
static inline double nav_point_seg(double px, double py, double ax, double ay, double bx, double by,
                                   double *t_out)
{
    double dx = bx - ax, dy = by - ay, l2 = dx * dx + dy * dy, t;
    t = l2 == 0 ? 0.0 : py_max(0.0, py_min(1.0, ((px - ax) * dx + (py - ay) * dy) / l2));
    *t_out = t;
    return py_hypot(px - ax - t * dx, py - ay - t * dy);
}

#endif
