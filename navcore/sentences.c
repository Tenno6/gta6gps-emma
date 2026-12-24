/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* sentences.c -- census/stage8/nav8.py Sentences + the ladders of nav/phrases.py. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sentences.h"

#define GAP_S 0.06

static const int TURN_LADDER[] = {100, 200, 300, 400, 500, 600, 700, 800, 900, 1320, 2640};
static const int CONT_LADDER[] = {500, 1320, 2640, 5280, 10560, 15840, 21120, 26400, 31680, 36960};
static const int ARRIVE_LADDER[] = {100, 200, 300};
static const int STEP_LADDER[] = {100, 200, 300, 400, 500, 600, 700, 800, 900, 1000, 1320, 1500, 2000, 2640};
#define COUNT(a) ((int)(sizeof(a) / sizeof *(a)))

static const st_clip *part(const char *id)
{
    int lo = 0, hi = st_nclips;
    while (lo < hi) {
        int mid = (lo + hi) / 2, c = strcmp(id, st_clips[mid].id);
        if (!c)
            return &st_clips[mid];
        if (c < 0) hi = mid; else lo = mid + 1;
    }
    return NULL;
}

static double round4(double v)
{
    char b[64];
    snprintf(b, sizeof b, "%.4f", v);
    return strtod(b, NULL);
}

/* Sentences.build: 0 = a clip is missing */
static int build(const st_clip *const *ids, int n, int fb, int32_t fb_street, int rung_ft, st_sent *out)
{
    double secs[3];
    int i;
    st_sent s;
    memset(&s, 0, sizeof s);
    for (i = 0; i < n; i++) {
        if (!ids[i])
            return 0;
        s.part[i] = ids[i];
        secs[i] = ids[i]->seconds;
    }
    s.n = n;
    s.dur = round4(gl_py_sum(secs, n) + GAP_S * (n - 1));
    s.fb = fb;
    s.fb_street = fb_street;
    s.rung_ft = rung_ft;
    *out = s;
    return 1;
}

static const char *turn_id(int kind, int side)      /* GAME_TURN */
{
    int l = side == NAV_SIDE_LEFT;
    if (kind == MK_TURN) return l ? "game:165cedb8" : "game:1a9f77c1";
    if (kind == MK_SLIGHT) return l ? "game:146e6de4" : "game:09510894";
    return l ? "game:08741b8c" : "game:077efa56";
}
#define GAME_UTURN "game:0e82f97c"
#define GAME_ARRIVED "game:049063c9"

static const char *cont_game(int ft)
{
    switch (ft) {
    case 500: return "game:19d84b3f";
    case 1320: return "game:0c3cde16";
    case 2640: return "game:10192c25";
    case 5280: return "game:0a1c1216";
    case 10560: return "game:1bd3434b";
    case 15840: return "game:188c52fd";
    case 21120: return "game:1f06c13e";
    case 26400: return "game:02967e80";
    case 31680: return "game:157b2acb";
    default: return "game:0ca0170e";
    }
}

static void cont_lib(int ft, char *buf, size_t n)
{
    if (ft == 500) snprintf(buf, n, "lib:generic/continue-for-500-feet");
    else if (ft == 1320) snprintf(buf, n, "lib:generic/continue-for-a-quarter-mile");
    else if (ft == 2640) snprintf(buf, n, "lib:generic/continue-for-half-a-mile");
    else snprintf(buf, n, "lib:generic/continue-for-%d-mile%s", ft / 5280, ft == 5280 ? "" : "s");
}

static const char *prefix_id(int ft)
{
    switch (ft) {
    case 100: return "lib:dist/in-100-feet";
    case 200: return "lib:dist/in-200-feet";
    case 300: return "lib:dist/in-300-feet";
    case 400: return "lib:dist/in-400-feet";
    case 500: return "lib:dist/in-500-feet";
    case 600: return "lib:dist/in-600-feet";
    case 700: return "lib:dist/in-700-feet";
    case 800: return "lib:dist/in-800-feet";
    case 900: return "lib:dist/in-900-feet";
    case 1000: return "lib:dist/in-1-000-feet";
    case 1320: return "lib:dist/in-a-quarter-mile";
    case 1500: return "lib:dist/in-1-500-feet";
    case 2000: return "lib:dist/in-2-000-feet";
    case 2640: return "lib:dist/in-half-a-mile";
    default: return NULL;
    }
}

int st_check(void)
{
    int i, ok = 1;
    for (i = 0; i < 2; i++)
        ok &= part(turn_id(MK_TURN, i + 1)) && part(turn_id(MK_SLIGHT, i + 1)) && part(turn_id(MK_EXIT, i + 1));
    ok &= part(GAME_UTURN) && part(GAME_ARRIVED);
    for (i = 0; i < COUNT(CONT_LADDER); i++)
        ok &= part(cont_game(CONT_LADDER[i])) != NULL;
    return ok;
}

/* voice/make_library.py slug() */
static void slug(const char *s, size_t len, char *out)
{
    size_t i;
    int n = 0, gap = 0;
    for (i = 0; i < len && n < 80; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 'A' && c <= 'Z')
            c = (unsigned char)(c + 32);
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            if (gap && n) {
                out[n++] = '-';
                if (n >= 80)
                    break;
            }
            out[n++] = (char)c;
            gap = 0;
        } else
            gap = 1;
    }
    out[n] = 0;
}

/* nav8 strip_ramp(): "the X ramp" -> X (whole stripped name, any case) */
static const char *strip_ramp(const char *s, size_t *len)
{
    size_t a = 0, b = *len;
    while (a < b && strchr(" \t\r\n\f\v", s[a]))
        a++;
    while (b > a && strchr(" \t\r\n\f\v", s[b - 1]))
        b--;
    if (b - a >= 9 && (s[a] | 32) == 't' && (s[a + 1] | 32) == 'h' && (s[a + 2] | 32) == 'e' && s[a + 3] == ' '
        && s[b - 5] == ' ' && (s[b - 4] | 32) == 'r' && (s[b - 3] | 32) == 'a' && (s[b - 2] | 32) == 'm'
        && (s[b - 1] | 32) == 'p') {
        *len = b - 5 - (a + 4);
        return s + a + 4;
    }
    return s;
}

/* (clip, fallback) for maneuver m; returns 0 = no call */
static int core(const nav_graph_t *g, const gl_call *m, const st_clip **clip, int *fb, int32_t *fb_street)
{
    char sl[96], key[160];
    const char *dir = NULL, *gen = NULL;
    int lr = m->side == NAV_SIDE_LEFT || m->side == NAV_SIDE_RIGHT, left = m->side == NAV_SIDE_LEFT;
    sl[0] = 0;
    *fb = FB_NONE;
    *fb_street = NAV_NONE;
    if (m->to != NAV_NONE && g->name_len[m->to]) {
        size_t len = g->name_len[m->to];
        const char *name = strip_ramp(g->name_ptr[m->to], &len);
        slug(name, len, sl);
    }
    if (m->kind == MK_TURN && lr) {
        dir = left ? "turn-left" : "turn-right";
        gen = turn_id(MK_TURN, m->side);
    } else if (m->kind == MK_SLIGHT && lr) {
        dir = left ? "slight-left" : "slight-right";
        gen = turn_id(MK_SLIGHT, m->side);
    } else if (m->kind == MK_EXIT) {
        dir = "exit-onto";
        gen = lr ? turn_id(MK_EXIT, m->side) : "lib:generic/take-the-next-exit";
    } else if (m->kind == MK_MERGE) {
        dir = "merge-onto";
        gen = "lib:generic/merge";
    } else if (m->kind == MK_CONTINUE) {
        if (!sl[0])
            return 0;
        snprintf(key, sizeof key, "lib:street/continue-onto/%s", sl);
        *clip = part(key);
        return *clip != NULL;
    } else if (m->kind == MK_UTURN) {
        *clip = part(GAME_UTURN);
        return 1;
    } else
        return 0;
    if (sl[0]) {
        snprintf(key, sizeof key, "lib:street/%s/%s", dir, sl);
        *clip = part(key);
        if (*clip)
            return 1;
        *fb = FB_MISSING;
        *fb_street = m->to;
    } else
        *fb = FB_UNNAMED;
    *clip = part(gen);
    return 1;
}

static const char *then_id(const gl_call *t)
{
    if (!t)
        return NULL;
    if (t->kind == MK_TURN && t->side == NAV_SIDE_LEFT) return "lib:generic/then-turn-left";
    if (t->kind == MK_TURN && t->side == NAV_SIDE_RIGHT) return "lib:generic/then-turn-right";
    if (t->kind == MK_SLIGHT && t->side == NAV_SIDE_LEFT) return "lib:generic/then-make-a-slight-left";
    if (t->kind == MK_SLIGHT && t->side == NAV_SIDE_RIGHT) return "lib:generic/then-make-a-slight-right";
    if (t->kind == MK_EXIT) return "lib:generic/then-take-the-exit";
    return NULL;
}

static const char *generic(const gl_call *m)
{
    int lr = m->side == NAV_SIDE_LEFT || m->side == NAV_SIDE_RIGHT;
    if ((m->kind == MK_TURN || m->kind == MK_SLIGHT) && lr) return turn_id(m->kind, m->side);
    if (m->kind == MK_EXIT) return lr ? turn_id(MK_EXIT, m->side) : "lib:generic/take-the-next-exit";
    if (m->kind == MK_MERGE) return "lib:generic/merge";
    if (m->kind == MK_UTURN) return GAME_UTURN;
    return NULL;
}

void st_now(const nav_graph_t *g, const gl_call *m, const gl_call *then_m, st_sent *out, int *then_chosen)
{
    const st_clip *ids[3];
    const char *tid = then_id(then_m);
    int fb, n = 1, ok;
    int32_t st;
    out->n = 0;
    out->dur = 0.0;
    *then_chosen = 0;
    if (!core(g, m, &ids[0], &fb, &st))
        return;
    if (tid)
        ids[n++] = part(tid);
    ok = build(ids, n, fb, st, -1, out);
    if (!ok && tid) {
        ok = build(ids, 1, fb, st, -1, out);
        tid = NULL;
    }
    if (!ok) {
        out->n = 0;
        out->dur = 0.0;
        return;
    }
    *then_chosen = tid != NULL;
}

int st_prefixed(const nav_graph_t *g, const gl_call *m, int rung_ft, double d_m, st_sent *out)
{
    const st_clip *ids[2];
    int fb, r = -1, i;
    int32_t st;
    out->n = 0;
    if (m->kind == MK_UTURN)
        return -1;
    if (!core(g, m, &ids[1], &fb, &st))
        return -1;
    if (rung_ft > 0) {
        r = rung_ft;
        while (r > 0 && d_m < 0.9 * r * GL_FT) {
            int lower = -1;
            for (i = 0; i < COUNT(STEP_LADDER); i++)
                if (STEP_LADDER[i] < r)
                    lower = STEP_LADDER[i];
            r = lower;
        }
    }
    if (r < 0 || !prefix_id(r))
        return -1;
    ids[0] = part(prefix_id(r));
    return build(ids, 2, fb, st, r, out) ? r : -1;
}

static int round_floor(double dist_m, const int *ladder, int n)
{
    double ft = dist_m / GL_FT;
    int i, r = -1;
    for (i = 0; i < n; i++)
        if (ladder[i] <= ft)
            r = ladder[i];
    return r;
}

int st_floor_turn(double dist_m) { return round_floor(dist_m, TURN_LADDER, COUNT(TURN_LADDER)); }

int st_cont(double d_m, st_sent *out)
{
    const st_clip *ids[1];
    double d = py_max(d_m, 1.0), v = d / GL_FT, best = 0;
    int i, ft = 0;
    char key[96];
    out->n = 0;
    for (i = 0; i < COUNT(CONT_LADDER); i++) {
        double k = fabs(CONT_LADDER[i] - v) / CONT_LADDER[i];
        if (i == 0 || k < best) {
            best = k;
            ft = CONT_LADDER[i];
        }
    }
    if (fabs(ft * GL_FT - d) > 0.25 * d) {
        ft = -1;
        for (i = 0; i < COUNT(CONT_LADDER); i++)
            if (d >= 0.9 * CONT_LADDER[i] * GL_FT)
                ft = CONT_LADDER[i];
        if (ft < 0)
            return -1;
    }
    ids[0] = part(cont_game(ft));
    if (!build(ids, 1, FB_NONE, NAV_NONE, ft, out)) {
        cont_lib(ft, key, sizeof key);
        ids[0] = part(key);
        if (!build(ids, 1, FB_NONE, NAV_NONE, ft, out))
            out->n = 0;
    }
    return ft;
}

int st_approach(int side, double d_m, st_sent *out)
{
    const st_clip *ids[1];
    int ft = round_floor(d_m, ARRIVE_LADDER, COUNT(ARRIVE_LADDER));
    if (ft <= 0)
        ft = 100;
    ids[0] = part(side == NAV_SIDE_LEFT ? "lib:generic/your-destination-is-on-the-left"
                  : side == NAV_SIDE_RIGHT ? "lib:generic/your-destination-is-on-the-right"
                  : "lib:generic/your-destination-is-ahead");
    out->n = 0;
    build(ids, 1, FB_NONE, NAV_NONE, ft, out);
    return ft;
}

void st_arrived(const char *business, int certain, const char *place, st_sent *out)
{
    const st_clip *ids[1];
    char sl[96], key[160];
    out->n = 0;
    ids[0] = business && certain ? part(business) : NULL;
    if (build(ids, 1, FB_NONE, NAV_NONE, -1, out))
        return;
    if (place && *place) {
        slug(place, strlen(place), sl);
        snprintf(key, sizeof key, "lib:place/arrived/%s", sl);
        ids[0] = part(key);
        if (build(ids, 1, FB_NONE, NAV_NONE, -1, out))
            return;
    }
    ids[0] = business ? part(business) : NULL;
    if (build(ids, 1, FB_NONE, NAV_NONE, -1, out))
        return;
    ids[0] = part(GAME_ARRIVED);
    build(ids, 1, FB_NONE, NAV_NONE, -1, out);
}

int st_has_then(const st_sent *ph)
{
    int i;
    for (i = 0; i < ph->n; i++)
        if (!strncmp(ph->part[i]->id, "lib:generic/then-", 17))
            return 1;
    return 0;
}

int st_shorter(const gl_call *m, const st_sent *ph, double d_start, double v, st_sent *out)
{
    const char *gen = generic(m);
    const st_clip *gc = gen ? part(gen) : NULL, *then = NULL, *cand[3][3];
    int len[3] = {0, 0, 0}, tag, i, j, k;
    for (i = 0; i < ph->n && !then; i++)
        if (!strncmp(ph->part[i]->id, "lib:generic/then-", 17))
            then = ph->part[i];
    if (gen) {
        cand[0][len[0]++] = gc;
        if (then)
            cand[0][len[0]++] = then;
        cand[2][len[2]++] = gc;
    }
    cand[1][len[1]++] = ph->part[0];
    for (tag = 0; tag < 3; tag++) {
        int tried;
        st_sent s;
        if (!len[tag])
            continue;
        /* identical to the phrase or to a variant tried before: skipped */
        tried = len[tag] == ph->n;
        for (i = 0; tried && i < len[tag]; i++)
            tried = cand[tag][i] == ph->part[i];
        for (j = 0; !tried && j < tag; j++) {
            if (len[j] != len[tag])
                continue;
            for (k = 0; k < len[tag] && cand[j][k] == cand[tag][k]; k++)
                ;
            tried = k == len[tag];
        }
        if (tried)
            continue;
        if (build(cand[tag], len[tag], ph->fb, ph->fb_street, ph->rung_ft, &s) && d_start >= v * (s.dur + 0.5)) {
            s.shortv = tag + 1;
            *out = s;
            return 1;
        }
    }
    return 0;
}
