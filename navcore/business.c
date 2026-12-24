/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* business.c -- see business.h. The rule (SPEC-9 14): on a business's map icon it is that business; else the nearest within 25 ft of its
 * middle or its icon, unless another name is equally near. */
#include "business.h"
#include <math.h>
#include <string.h>
#include "nav_common.h"
#include "phrases.h"         /* nav_places */

#define ON_ICON 1.0                     /* a waypoint put on an icon has the icon's position */
#define AT_SHOP (25 * BIZ_FT)

static uint32_t u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static double f32(const uint8_t *p) { float v; memcpy(&v, p, 4); return v; }

const biz_name_t *biz_find(uint32_t hash)
{
    int lo = 0, hi = biz_n_names;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (biz_names[mid].hash == hash)
            return &biz_names[mid];
        if (biz_names[mid].hash < hash) lo = mid + 1; else hi = mid;
    }
    return NULL;
}

int biz_place_find(uint32_t hash)
{
    int lo = 0, hi = nav_n_places;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (nav_places[mid].hash == hash)
            return mid;
        if (nav_places[mid].hash < hash) lo = mid + 1; else hi = mid;
    }
    return -1;
}

int biz_open(biz_table_t *t, const void *data, size_t len)
{
    const uint8_t *b = data, *q, *prev = NULL;
    uint32_t nb, ni, np, nv, i, sum = 0;
    memset(t, 0, sizeof *t);
    if (!b || len < BIZ_HEAD || memcmp(b, "EMBZ", 4) || u32(b + 4) != 2)
        return -1;
    nb = u32(b + 8);
    ni = u32(b + 12);
    np = u32(b + 16);
    nv = u32(b + 20);
    if (nb > BIZ_MAX || ni > BIZ_MAX || np > BIZ_PARTS || nv > BIZ_VERTS
        || len != BIZ_HEAD + (size_t)nb * BIZ_REC + (size_t)ni * BIZ_ICON + (size_t)np * BIZ_PART + (size_t)nv * BIZ_VERT)
        return -1;
    q = b + BIZ_HEAD;
    for (i = 0; i < nb; i++, q += BIZ_REC)
        if (!biz_find(u32(q)) || !nav_isfinite(f32(q + 4)) || !nav_isfinite(f32(q + 8)) || u32(q + 12) > 1)
            return -1;
    for (i = 0; i < ni; i++, q += BIZ_ICON)
        if (!nav_isfinite(f32(q)) || !nav_isfinite(f32(q + 4)) || (u32(q + 8) >= nb && u32(q + 8) != BIZ_NO_OWNER))
            return -1;
    for (i = 0; i < np; i++, prev = q, q += BIZ_PART) {
        uint32_t o = u32(q + 4), last = prev ? u32(prev + 4) : 0, n = u32(q + 8);
        if (biz_place_find(u32(q)) < 0 || (o != last && (!prev || o != last + 1)) || (prev && o == last && u32(q) != u32(prev))
            || n < 3 || n > nv - sum)
            return -1;
        sum += n;
    }
    if (sum != nv)
        return -1;
    t->biz = b + BIZ_HEAD;
    t->icon = t->biz + nb * BIZ_REC;
    t->part = t->icon + ni * BIZ_ICON;
    t->vert = q;
    t->nbiz = (int)nb;
    t->nicon = (int)ni;
    t->npart = (int)np;
    return 0;
}

static double coord(const uint8_t *p) { int32_t v; memcpy(&v, p, 4); return v / BIZ_UNIT; }

/* as nav/router.py place_at, to the bit: the outline with the smallest box that holds the point; its parts may lie apart */
int biz_place_at(const biz_table_t *t, double x, double y)
{
    const uint8_t *v = t->vert;
    int i = 0, best = -1;
    double best_area = 0;
    while (i < t->npart) {
        const uint8_t *p = t->part + i * BIZ_PART;
        uint32_t outline = u32(p + 4);
        double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9, area;
        int hit = 0;
        for (; i < t->npart && u32(t->part + i * BIZ_PART + 4) == outline; i++) {
            int n = (int)u32(t->part + i * BIZ_PART + 8), k, inside = 0;
            const uint8_t *a = v + (n - 1) * BIZ_VERT;
            for (k = 0; k < n; k++, a = v, v += BIZ_VERT) {
                double xi = coord(v), yi = coord(v + 4), xj = coord(a), yj = coord(a + 4);
                if ((yi > y) != (yj > y) && x < (xj - xi) * (y - yi) / (yj - yi) + xi)
                    inside = !inside;
                if (xi < x0) x0 = xi;
                if (xi > x1) x1 = xi;
                if (yi < y0) y0 = yi;
                if (yi > y1) y1 = yi;
            }
            hit |= inside;
        }
        area = (x1 - x0) * (y1 - y0);
        if (hit && x0 <= x && x <= x1 && y0 <= y && y <= y1 && (best < 0 || area < best_area)) {
            best = biz_place_find(u32(p));
            best_area = area;
        }
    }
    return best;
}

/* candidate i: the businesses' middles, then the icons. Returns the business or -1 (an icon of a place we have no name for) */
static int cand(const biz_table_t *t, int i, double x, double y, double *d)
{
    int icon = i >= t->nbiz;
    const uint8_t *r = icon ? t->icon + (i - t->nbiz) * BIZ_ICON : t->biz + i * BIZ_REC + 4;
    double dx = f32(r) - x, dy = f32(r + 4) - y;
    *d = sqrt(dx * dx + dy * dy);
    if (!icon)
        return i;
    return u32(r + 8) == BIZ_NO_OWNER ? -1 : (int)u32(r + 8);
}
static const char *clip_of(const biz_table_t *t, int j) { return biz_find(u32(t->biz + j * BIZ_REC))->clip; }
static int kind_of(const biz_table_t *t, int j) { return (int)u32(t->biz + j * BIZ_REC + 12); }

const char *biz_at(const biz_table_t *t, double x, double y, int *on_icon)
{
    int i, j, n = t->nbiz + t->nicon, found = 0, best = -1, kind;
    double d, k, best_d = 0, best_k = 0;
    const char *clip;
    *on_icon = 0;
    if (!nav_isfinite(x) || !nav_isfinite(y))
        return NULL;
    for (i = t->nbiz; i < n; i++) {                             /* on an icon */
        j = cand(t, i, x, y, &d);
        if (d <= ON_ICON && (!found || d < best_d)) {
            found = 1;
            best = j;
            best_d = d;
        }
    }
    if (found) {
        *on_icon = best >= 0;
        return best < 0 ? NULL : clip_of(t, best);
    }
    for (i = 0; i < n; i++) {                                   /* the nearest; equally near: a name of the map before a shop record's */
        j = cand(t, i, x, y, &d);
        k = d + (j >= 0 && kind_of(t, j) ? BIZ_TIE : 0);
        if (d <= AT_SHOP && (!found || k < best_k)) {
            found = 1;
            best = j;
            best_d = d;
            best_k = k;
        }
    }
    if (best < 0)
        return NULL;
    clip = clip_of(t, best);
    kind = kind_of(t, best);
    for (i = 0; i < n; i++) {                                   /* in doubt? */
        j = cand(t, i, x, y, &d);
        if (d - best_d >= BIZ_TIE || j == best || (j >= 0 && kind_of(t, j) != kind))
            continue;
        if (j < 0 || !clip || !clip_of(t, j) || strcmp(clip, clip_of(t, j)))
            return NULL;
    }
    return clip;
}
