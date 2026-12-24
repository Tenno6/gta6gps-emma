/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* linebrain.c -- SPEC-9 part A: the line-mode brain of census/stage8 (nav8.py Brain / CallQueue / LineQueue, gameline.py
 * LineNavigator, nav/announcer.py with the sentence selector), ported operation for operation. No allocation after lb_new.
 *
 * The announcer is here and not navcore's announcer.c: that one is the navproto announcer (game clips, no sentence
 * selector, the old now / ladder rules) and stays as navtest's parity with navproto needs it. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "linebrain.h"
#include "linebrain_test.h"
#include "gameline.h"
#include "sentences.h"
#include "announcer.h"      /* CALL_* (the enum only) */
#include "phrases.h"        /* places */
#include "business.h"

#define FT GL_FT
/* announcer */
#define PREP_TIME 20.0
#define PREP_MIN (300 * FT)
#define PREP_MAX (2640 * FT)
#define EARLY_TIME 45.0
#define EARLY_MIN_SPEED 15.0
#define NOW_MIN 35.0
#define THEN_TIME 8.0
#define THEN_MIN 100.0
#define LEAD 0.5
#define CONT_AFTER0 10.0
#define CONT_AFTER1 250.0
#define CONT_MIN 140.0
#define ARRIVE_TIME 10.0
#define ARRIVED_DIST 10.0
#define NOW_AUDIO 0.5
#define NOW_MARGIN 1.5
#define WARN_MARGIN 0.5                 /* the same for a turn an earlier call has announced (SPEC-9 15), */
#define WARN_V 10.0                     /* the car counted as at least this fast, it may speed up again (m/s), */
#define WARN_WAIT 2.5                   /* and at most this much later than with NOW_MARGIN (s) */
#define STOP_REARM 20.0
/* navigator */
#define SPEED_WINDOW 1.5
#define WARM_SECS 0.4
#define JUMP_MPS 100.0
#define GAP_RESET 1.0
#define NHIST 512
/* gameline */
#define N_MIN 2
#define N_MAX 4096
#define XY_MAX 20000.0
#define STEP_MAX 60.0
#define LEAD_MIN (-1.0)
#define LEAD_MAX 60.0
#define DEST_NEAR 5.0
#define DEST_SAME 1.0
#define DEST_WAIT 3.0
#define TAIL_TOL 0.05
#define SAME_TOL 0.05
#define OFF_M 12.0
#define OFF_TICKS 2
#define WRONG_DEG 120.0
#define WRONG_MPS 3.0
#define TOL_AFTER 5.0
#define TOL_DEG 45.0
#define TOL_OFF 25.0
#define BEHIND_S 2.0
#define UTURN_AGAIN 20.0
#define UTURN_MARK 10.0
#define UTURN_NEAR 150.0
#define E5_DEG 45.0
#define E5_BEHIND 60.0
#define GAP2D_MAX 30.0
#define FAR_MAX (300 * FT)              /* at a business the line may end this far from it (SPEC-9 14) */
#define FAR_LEFT (660 * FT)            /* this far from it the car has left: a new trip */
#define FAR_DZ 5.0                     /* car above or below the line's end: another road */
#define FAR_MOVED (150 * FT)           /* the same waypoint back, the car still this near to where it was said: not a new trip */
#define BLINK_S 3.0                    /* nor when it is back this soon */
#define NOLINE_FREE_S 10.0             /* as main.c: no line for this long lets go of the game's voice */
#define NOLINE_S 5.0
#define PAIR_BEHIND (100 * FT)         /* D6, as gameline.c */
#define PAIR_AHEAD (100 * FT)
#define LOST_S 5.0                     /* a said call the new line does not have keeps its marks this long, for the line after it */
#define LOST_N 8
#define PAST_M 6.0                      /* driven straight on over a call's place: this far past it (m) */
#define PAIR_SAME 12.0                  /* past a call's place, only a call this near is the same one (m) */
#define NOW_AGAIN 8.0                  /* its now call said this recently: the distance ahead may differ this much more (m) */
#define NOW_SLACK 60.0
/* nav8 */
#define WP_MAX 20000.0
#define WP_TINY 1e-3
#define SAME_M 1.0
#define MOVE_M 5.0
#define SLOT_DRIFT_M 20.0      /* SPEC-9 11: a destination taken from the GPS slot may move this far per reading without an event */
#define LINE_ARRIVAL_M (100 * 0.3048)

#define BIT(call) (1u << (call))
#define WARNED 0x80u                    /* in done and spoken: a call that names this turn was handed off before its now call */
#define ALL_CALLS (BIT(CALL_NOW) | BIT(CALL_PREPARE) | BIT(CALL_EARLY) | BIT(CALL_CONTINUE))
#define OUT_CAP (1 << 20)

typedef struct { int set, n, mid[3]; uint8_t bits[3]; } mark_t;     /* marks a call added to done */

typedef struct {
    uint8_t done[GL_NM], spoken[GL_NM], logged[GL_NM];   /* logged: "not_held" already written */
    mark_t marks[CALL_ARRIVED + 1][GL_NM];
    uint8_t has_early[GL_NM];
    double early_t[GL_NM];
    int early_ft[GL_NM];
    uint8_t has_now[GL_NM];
    double now_t[GL_NM];                                 /* when the now call was handed off */
    int arrived, stopped, rearm;
    double stopped_since;
    int wait_mid;                                        /* its now call is due, but it was announced: waits for the shorter margin */
    double wait_t;
} ann_t;

typedef struct { gl_call m; double x, y, ahead, odo, t, early_t, now_t, h; int early_ft; uint8_t marks, has_early, has_now; } lost_t;

typedef struct { int call, mid, has_dist, spoken_ft, priority; double t, dist, speed; st_sent ph; } callout_t;

typedef struct {
    callout_t c;
    int route_serial;           /* -1 = None */
    int gen;
    int has_man, kind, side;
    int32_t from, to;
    double s;
} item_t;

struct lb {
    lb_log_fn log;
    void *u;
    nav_graph_t g;
    gl_ctx *gl;
    gl_route rt[2];
    gl_pt *line_pts, *line_raw, *build_pts, *tail_pts;
    int *map;
    char *out_buf;
    ann_t *ann[2];
    biz_table_t biz;            /* empty = no business is ever named */
    uint32_t seq;
    int far_done;               /* arrived there, until the car has left or a new waypoint: 1 = at the end of a line far from the business, 2 = any other */
    int far_said;               /* and the arrival line was handed off */
    double far_x, far_y, far_cx, far_cy;        /* the destination; the car on arrival */
    int far_moved;              /* the car has been more than FAR_MOVED from there since */
    /* ---- everything below is cleared by lb_reset ---- */
    int cleared_from_here;
    /* LineNavigator */
    int have_dest;
    double dest_x, dest_y;
    int place;
    const char *business;       /* its arrival clip, NULL = at none (SPEC-9 14) */
    int on_icon;
    int cur_rt, have_route, route_serial;
    int cur_ann, have_ann;
    double s;
    int table_valid;
    int nline_pts, have_line, built, pending;
    lbt_gps gps;
    int nomatch;
    int holding, said, offn, tolerant;
    double hold_since, behind_since;
    int has_behind;
    double changed_t, gap2d, line_dest_x, line_dest_y;
    int has_gap;
    double driven, ut_mark, ut;
    double odo;                 /* as driven, but never set back while following */
    lost_t lost[LOST_N];        /* said calls the line lost, oldest first */
    int nlost;
    int has_ut_mark, has_ut;
    int done, first_route;
    double hist_t[NHIST], hist_x[NHIST], hist_y[NHIST];
    int hist_head, hist_n;
    double speed, heading;
    int warm, has_last;
    double last_t, last_x, last_y;
    int line_id, new_line_id, nnew_pts, lines_written;
    double good_t;
    int has_good, noline;
    char why[48];
    /* accept()'s state */
    int has_wd;
    double wd_wx, wd_wy, wd_dx, wd_dy, wd_t;
    int ntail;
    double tail_wx, tail_wy;
    /* CallQueue */
    int playing, waiting;
    double end;
    item_t wait;
    /* Brain */
    int has_prev_ok, prev_bad, in_vehicle, gen, finished;
    int dest_slot;              /* the destination comes from the GPS slot (SPEC-9 11) */
    double prev_x, prev_y, t, pos_x, pos_y, pos_z, bare_t;
    int bare;                   /* no waypoint since bare_t */
    int quiet;                  /* lb_quiet */
    int has_pos;
    int skip_n, skip_mid[4];
    double skip_t[4];
    /* host */
    int mode, said_now, have_last_say, uturn_logged;
    int claim_due;              /* a new claim still owes the next maneuver (SPEC-9 3) */
    item_t last;
    lb_say *say_out;
};

static const char *call_name(int call)
{
    static const char *const n[] = {"status", "continue", "early", "prepare", "now", "approach", "arrived"};
    return n[call];
}

/* ------------------------------------------------------------------ JSON as Python's json.dumps writes it */
typedef struct { char *p; size_t n, cap; } js_t;

static void js_raw(js_t *j, const char *s, size_t n)
{
    if (j->n + n + 1 >= j->cap)
        return;
    memcpy(j->p + j->n, s, n);
    j->n += n;
    j->p[j->n] = 0;
}

static void js_s(js_t *j, const char *s) { js_raw(j, s, strlen(s)); }

static void js_fmt(js_t *j, const char *f, ...)
{
    char b[128];
    va_list ap;
    va_start(ap, f);
    vsnprintf(b, sizeof b, f, ap);
    va_end(ap);
    js_s(j, b);
}

/* repr(float) */
static void js_f(js_t *j, double v)
{
    char e[48], dig[24], out[64];
    int p, nd = 0, ex, i, n = 0, neg;
    char *m;
    if (!nav_isfinite(v)) {
        js_s(j, "null");
        return;
    }
    p = 15;
    snprintf(e, sizeof e, "%.*e", p, v);
    if (strtod(e, NULL) == v) {
        while (p > 0) {
            char t[48];
            snprintf(t, sizeof t, "%.*e", p - 1, v);
            if (strtod(t, NULL) != v)
                break;
            memcpy(e, t, sizeof e);
            p--;
        }
    } else
        snprintf(e, sizeof e, "%.16e", v);
    neg = e[0] == '-';
    for (m = e + neg; *m && *m != 'e'; m++)
        if (*m != '.')
            dig[nd++] = *m;
    ex = atoi(m + 1);
    while (nd > 1 && dig[nd - 1] == '0')
        nd--;
    if (neg)
        out[n++] = '-';
    if (ex >= -4 && ex < 16) {
        if (ex < 0) {
            out[n++] = '0';
            out[n++] = '.';
            for (i = ex + 1; i < 0; i++)
                out[n++] = '0';
            for (i = 0; i < nd; i++)
                out[n++] = dig[i];
        } else {
            for (i = 0; i <= ex; i++)
                out[n++] = i < nd ? dig[i] : '0';
            out[n++] = '.';
            if (nd <= ex + 1)
                out[n++] = '0';
            for (i = ex + 1; i < nd; i++)
                out[n++] = dig[i];
        }
    } else {
        out[n++] = dig[0];
        if (nd > 1) {
            out[n++] = '.';
            for (i = 1; i < nd; i++)
                out[n++] = dig[i];
        }
        n += snprintf(out + n, sizeof out - (size_t)n, "e%+03d", ex);
    }
    js_raw(j, out, (size_t)n);
}

static double round_n(double v, int nd)          /* round(v, nd) */
{
    char b[400];
    if (!nav_isfinite(v))
        return v;
    snprintf(b, sizeof b, "%.*f", nd, v);
    return strtod(b, NULL);
}

static void js_r(js_t *j, double v, int nd) { js_f(j, round_n(v, nd)); }

static void js_i(js_t *j, double v)              /* round(v) */
{
    if (!nav_isfinite(v))
        js_s(j, "null");
    else
        js_fmt(j, "%.0f", rint(v) + 0.0);
}

static void js_str(js_t *j, const char *s, size_t len)      /* ensure_ascii */
{
    size_t i = 0;
    js_s(j, "\"");
    while (i < len) {
        unsigned char c = (unsigned char)s[i];
        uint32_t cp = c;
        int n = 1;
        if (c >= 0xF0 && i + 3 < len) { cp = c & 7u; n = 4; }
        else if (c >= 0xE0 && i + 2 < len) { cp = c & 15u; n = 3; }
        else if (c >= 0xC0 && i + 1 < len) { cp = c & 31u; n = 2; }
        if (n > 1) {
            int k;
            for (k = 1; k < n; k++)
                cp = (cp << 6) | ((unsigned char)s[i + (size_t)k] & 63u);
        }
        i += (size_t)n;
        if (cp == '"') js_s(j, "\\\"");
        else if (cp == '\\') js_s(j, "\\\\");
        else if (cp == '\n') js_s(j, "\\n");
        else if (cp == '\r') js_s(j, "\\r");
        else if (cp == '\t') js_s(j, "\\t");
        else if (cp >= 32 && cp < 127) { char ch = (char)cp; js_raw(j, &ch, 1); }
        else if (cp >= 0x10000) {
            cp -= 0x10000;
            js_fmt(j, "\\u%04x\\u%04x", 0xD800 + (cp >> 10), 0xDC00 + (cp & 0x3FF));
        } else
            js_fmt(j, "\\u%04x", cp);
    }
    js_s(j, "\"");
}

static void js_z(js_t *j, const char *s) { js_str(j, s, strlen(s)); }

static void js_street(js_t *j, const nav_graph_t *g, int32_t st)
{
    if (st == NAV_NONE)
        js_s(j, "null");
    else
        js_str(j, g->name_ptr[st], g->name_len[st]);
}

static void note(lb_t *b, double t, const char *f, ...)
{
    char text[400], line[480];
    va_list ap;
    int n;
    if (!b->log)
        return;
    va_start(ap, f);
    vsnprintf(text, sizeof text, f, ap);
    va_end(ap);
    n = snprintf(line, sizeof line, "t=%7.1f %s", t, text);
    (void)n;
    b->log(b->u, "log", line);
}

/* ------------------------------------------------------------------ small accessors */
static const gl_route *route(const lb_t *b) { return &b->rt[b->cur_rt]; }
static ann_t *ann(const lb_t *b) { return b->ann[b->cur_ann]; }
static int nms(const lb_t *b) { return b->have_route ? route(b)->nms : 0; }
static const gl_call *call_at(const lb_t *b, int i) { return &route(b)->ms[i]; }

static void phrase_text(const st_sent *ph, char *buf, size_t cap)
{
    int i;
    size_t n = 0;
    buf[0] = 0;
    for (i = 0; i < ph->n && n + 1 < cap; i++)
        n += (size_t)snprintf(buf + n, cap - n, "%s%s", i ? " " : "", ph->part[i]->text);
}

static int next_index(const lb_t *b, double s)
{
    int i, n = nms(b);
    for (i = 0; i < n; i++)
        if (call_at(b, i)->s > s + 2.0 || call_at(b, i)->kind == MK_ARRIVE)
            return i;
    return n - 1;
}

/* ------------------------------------------------------------------ calls.jsonl */
static void write_call(lb_t *b, const item_t *it, double now, const st_sent *ph, const char *why, int has_d,
                       double d_start)
{
    js_t j;
    char text[768];
    const callout_t *c = &it->c;
    int i;
    j.p = b->out_buf; j.n = 0; j.cap = OUT_CAP;
    js_s(&j, "{\"t\": ");
    js_r(&j, c->t, 3);
    js_fmt(&j, ", \"kind\": \"%s\", \"mid\": %d, \"man\": ", call_name(c->call), c->mid);
    if (it->has_man) {
        js_fmt(&j, "{\"kind\": \"%s\", \"side\": ", nav_kind_name(it->kind));
        if (it->side == NAV_SIDE_NONE) js_s(&j, "null");
        else js_z(&j, it->side == NAV_SIDE_LEFT ? "left" : "right");
        js_s(&j, ", \"street_from\": ");
        js_street(&j, &b->g, it->from);
        js_s(&j, ", \"street_to\": ");
        js_street(&j, &b->g, it->to);
        js_s(&j, ", \"s\": ");
        js_r(&j, it->s, 1);
        js_s(&j, "}");
    } else
        js_s(&j, "null");
    phrase_text(ph, text, sizeof text);
    js_s(&j, ", \"text\": ");
    js_z(&j, text);
    js_s(&j, ", \"clips\": [");
    for (i = 0; i < ph->n; i++) {
        js_s(&j, i ? ", {\"id\": " : "{\"id\": ");
        js_z(&j, ph->part[i]->id);
        js_s(&j, ", \"text\": ");
        js_z(&j, ph->part[i]->text);
        js_s(&j, ", \"seconds\": ");
        js_f(&j, ph->part[i]->seconds);
        js_s(&j, "}");
    }
    js_s(&j, "], \"dur\": ");
    js_f(&j, ph->dur);
    js_s(&j, ", \"dist_m\": ");
    if (c->has_dist) js_r(&j, c->dist, 1); else js_s(&j, "null");
    js_s(&j, ", \"dist_ft\": ");
    if (c->has_dist) js_i(&j, c->dist / FT); else js_s(&j, "null");
    js_s(&j, ", \"speed_mps\": ");
    js_r(&j, c->speed, 2);
    js_s(&j, ", \"spoken_ft\": ");
    if (ph->rung_ft >= 0) js_fmt(&j, "%d", ph->rung_ft);
    else if (c->spoken_ft >= 0) js_fmt(&j, "%d", c->spoken_ft);
    else js_s(&j, "null");
    js_s(&j, ", \"fallback\": ");
    if (ph->fb == FB_MISSING) {
        js_s(&j, "[\"missing\", ");
        js_street(&j, &b->g, ph->fb_street);
        js_s(&j, "]");
    } else if (ph->fb == FB_UNNAMED)
        js_s(&j, "[\"unnamed\", null]");
    else
        js_s(&j, "null");
    if (!why) {
        js_s(&j, ", \"state\": \"played\", \"t_start\": ");
        js_r(&j, now, 3);
        js_s(&j, ", \"start\": ");
        js_r(&j, now, 3);
        js_s(&j, ", \"end\": ");
        js_r(&j, now + ph->dur, 3);
        js_s(&j, ", \"queued_s\": ");
        js_r(&j, now - c->t, 3);
        js_s(&j, ", \"start_dist_m\": ");
        if (has_d) js_r(&j, d_start, 1); else js_s(&j, "null");
        js_s(&j, ", \"start_dist_ft\": ");
        if (has_d) js_i(&j, d_start / FT); else js_s(&j, "null");
        js_s(&j, ", \"start_speed_mps\": ");
        js_r(&j, py_max(b->speed, 1.0), 3);
        if (ph->shortv)
            js_fmt(&j, ", \"short\": \"%s\"", ph->shortv == 1 ? "i" : ph->shortv == 2 ? "ii" : "iii");
        note(b, now, "%-8s m%-3d %s%s", call_name(c->call), c->mid, text,
             now - c->t > 0.05 ? " [queued]" : "");
    } else {
        js_s(&j, ", \"state\": \"dropped\", \"drop_t\": ");
        js_r(&j, now, 3);
        js_s(&j, ", \"reason\": ");
        js_z(&j, why);
        note(b, now, "%-8s m%-3d DROPPED: %s (%s)", call_name(c->call), c->mid, why, text);
    }
    js_s(&j, "}");
    if (b->log)
        b->log(b->u, "calls", b->out_buf);
}

static void write_line(lb_t *b, double t)
{
    js_t j;
    int i;
    j.p = b->out_buf; j.n = 0; j.cap = OUT_CAP;
    js_fmt(&j, "{\"id\": %d, \"t\": ", b->new_line_id);
    js_f(&j, t);
    js_fmt(&j, ", \"n\": %d, \"pts\": [", b->nnew_pts);
    for (i = 0; i < b->nnew_pts; i++) {
        js_s(&j, i ? ", [" : "[");
        js_f(&j, b->line_raw[i].x);
        js_s(&j, ", ");
        js_f(&j, b->line_raw[i].y);
        js_s(&j, ", ");
        js_f(&j, b->line_raw[i].z);
        js_s(&j, "]");
    }
    js_s(&j, "]}");
    if (b->log)
        b->log(b->u, "lines", b->out_buf);
}

/* ------------------------------------------------------------------ CallQueue / LineQueue */
static void say_fill(lb_t *b, const callout_t *c, const st_sent *ph, lb_say *out)
{
    int i;
    out->seq = ++b->seq;
    out->kind = call_name(c->call);
    out->mid = c->mid;
    out->nclip = ph->n;
    for (i = 0; i < 3; i++)
        out->clip[i] = i < ph->n ? ph->part[i]->id : NULL;
    out->dur = ph->dur;
    phrase_text(ph, out->text, sizeof out->text);
}

static void rollback(lb_t *b, const item_t *it)      /* C24 (g)16 */
{
    const callout_t *c = &it->c;
    mark_t *m;
    int i, n = 0;
    if (!b->have_ann || it->route_serial != b->route_serial || c->mid < 0)
        return;
    m = &ann(b)->marks[c->call][c->mid];
    if (!m->set)
        return;
    for (i = 0; i < m->n; i++) {
        if (m->mid[i] != c->mid)
            ann(b)->done[m->mid[i]] &= (uint8_t)~m->bits[i];
        else {
            m->mid[n] = m->mid[i];
            m->bits[n++] = m->bits[i];
        }
    }
    m->n = n;
}

static void drop(lb_t *b, item_t *it, double now, const char *why)
{
    const callout_t *c = &it->c;
    if (c->call == CALL_EARLY && b->have_ann && it->route_serial == b->route_serial && c->mid >= 0)
        ann(b)->has_early[c->mid] = 0;
    rollback(b, it);
    write_call(b, it, now, &c->ph, why, 0, 0);
    if (c->call == CALL_NOW && c->mid >= 0 && b->have_ann && it->route_serial == b->route_serial
        && call_at(b, c->mid)->kind == MK_UTURN && strncmp(why, "passed", 6) && strncmp(why, "no longer", 9))
        ann(b)->done[c->mid] &= (uint8_t)~BIT(CALL_NOW);    /* E3: a U-turn's only call stays due until the car is there */
}

static double s_now(const lb_t *b) { return b->s + b->driven; }

typedef struct { int ok, has_d, changed; double d; st_sent ph; char why[128]; } check_t;

static void recheck(const lb_t *b, const item_t *it, int fresh, check_t *r)
{
    const callout_t *c = &it->c;
    const gl_call *m;
    double v = py_max(b->speed, 1.0), d, d_start;
    r->ok = 0;
    r->has_d = 0;
    r->changed = 0;
    r->d = 0;
    r->ph = c->ph;
    r->why[0] = 0;
    if (c->mid < 0) {                                       /* E2: nothing but the vehicle check */
        r->ok = b->in_vehicle;
        strcpy(r->why, "on foot");
        return;
    }
    if (c->call == CALL_ARRIVED) {
        r->ok = 1;
        if (b->have_route && c->mid < nms(b)) {
            r->has_d = 1;
            r->d = call_at(b, c->mid)->s - b->s - v * LEAD;
        }
        return;
    }
    if (!fresh) {
        if (it->gen != b->gen || !b->have_route || it->route_serial != b->route_serial || !b->have_dest || !b->have_ann) {
            strcpy(r->why, "route or destination changed while queued");
            return;
        }
        if (!b->in_vehicle) {
            strcpy(r->why, "on foot");
            return;
        }
        if (next_index(b, s_now(b)) != c->mid) {
            strcpy(r->why, "no longer the next maneuver ahead (passed)");
            return;
        }
    }
    if (c->mid >= nms(b)) {
        strcpy(r->why, "no longer the next maneuver ahead (passed)");
        return;
    }
    m = call_at(b, c->mid);
    d = m->s - s_now(b);
    d_start = d - v * LEAD;
    r->has_d = 1;
    r->d = d_start;
    if (d_start <= 0) {
        strcpy(r->why, "passed (distance at clip start <= 0)");
        return;
    }
    if (!fresh && (c->call == CALL_PREPARE || c->call == CALL_EARLY)) {
        st_sent p2;
        if (st_prefixed(&b->g, m, c->ph.rung_ft, d_start, &p2) < 0) {
            snprintf(r->why, sizeof r->why, "spoken distance no longer true (%.0f ft) and no lower rung",
                     rint(d / FT) + 0.0);
            return;
        }
        r->ok = 1;
        r->ph = p2;
        r->changed = 1;
        return;
    }
    if (!fresh && c->call == CALL_CONTINUE) {
        st_sent p2;
        if (st_cont(d_start, &p2) < 0 || !p2.n) {
            strcpy(r->why, "no_rung");
            return;
        }
        r->ok = 1;
        r->ph = p2;
        r->changed = 1;
        return;
    }
    if (c->call == CALL_NOW && d_start < v * c->ph.dur) {
        st_sent p2;
        if (!st_shorter(m, &c->ph, d_start, v, &p2)) {
            if (m->kind == MK_UTURN) {                       /* E3 */
                r->ok = 1;
                return;
            }
            strcpy(r->why, "too_late (the clip could not end before the turn)");
            return;
        }
        r->ok = 1;
        r->ph = p2;
        r->changed = 1;
        return;
    }
    r->ok = 1;
}

static int off_direction(const lb_t *b, double s)       /* E5 */
{
    const gl_route *rt = route(b);
    int i, k, behind = 0;
    double line, len;
    if (!b->have_route || !b->has_last)
        return 0;
    for (i = 0; i < rt->ncor && !behind; i++) {
        const gl_corner *c = &rt->cor[i];
        if (!(c->s0 < s && s <= c->s1 + E5_BEHIND))
            continue;
        for (k = 0; k < rt->nms; k++) {
            const gl_call *m = &rt->ms[k];
            if (m->kind != MK_CONTINUE && m->kind != MK_ARRIVE && c->s0 - 8 <= m->s && m->s <= py_min(c->s1 + 8, s)) {
                behind = 1;
                break;
            }
        }
    }
    if (!behind)
        return 0;
    len = rt->r.length;
    line = gl_bearing_at(rt, py_max(0, py_min(s, len - 1)), py_min(len, s + 6));
    return fabs(nav_angdiff(line, b->heading)) > E5_DEG;
}

static void uturn_started(lb_t *b, double now)
{
    b->ut = b->ut_mark = now;
    b->has_ut = b->has_ut_mark = 1;
}

static void warned(ann_t *a, int mid)
{
    a->done[mid] |= WARNED;                              /* in both, so a changed line carries it as it does a said call */
    a->spoken[mid] |= WARNED;
}

static void q_start(lb_t *b, item_t *it, double now, int check)
{
    check_t r;
    const callout_t *c = &it->c;
    int mine = c->mid >= 0 && b->have_route && it->route_serial == b->route_serial;
    recheck(b, it, !check, &r);
    /* E5: a now or prepare call (never a U-turn) while the car does not head along the line behind a corner: it waits */
    if ((c->call == CALL_NOW || c->call == CALL_PREPARE) && c->mid >= 0 && b->in_vehicle && c->mid < nms(b)
        && call_at(b, c->mid)->kind != MK_UTURN && off_direction(b, s_now(b)) && r.ok) {
        b->wait = *it;
        b->waiting = 1;
        return;
    }
    if (!r.ok) {
        drop(b, it, now, r.why);
        return;
    }
    if (b->mode == LB_NOT_HELD) {                        /* SPEC-9 3: logged once, its marks taken back */
        int first;
        if (c->mid < 0) {
            first = !b->uturn_logged;
            b->uturn_logged = 1;
            b->said = 0;                                 /* not spoken: due again while the line stays behind */
        } else {
            first = !(ann(b)->logged[c->mid] & BIT(c->call));
            ann(b)->logged[c->mid] |= (uint8_t)BIT(c->call);
        }
        if (mine) {
            mark_t *m = &ann(b)->marks[c->call][c->mid];
            int i;
            if (m->set)
                for (i = 0; i < m->n; i++)
                    ann(b)->done[m->mid[i]] &= (uint8_t)~m->bits[i];
            if (c->call == CALL_EARLY)
                ann(b)->has_early[c->mid] = 0;
        }
        if (first)
            write_call(b, it, now, &c->ph, "not_held", 0, 0);
        return;
    }
    if (c->call == CALL_EARLY && b->have_ann && it->route_serial == b->route_serial && r.ph.rung_ft >= 0) {
        ann(b)->has_early[c->mid] = 1;                    /* C22f/C20: "started" = hand-off time */
        ann(b)->early_t[c->mid] = now;
        ann(b)->early_ft[c->mid] = r.ph.rung_ft;
    }
    if (r.changed && st_has_then(&c->ph) && !st_has_then(&r.ph))
        rollback(b, it);
    if (mine && b->have_ann) {                           /* C23c: carry only what was actually handed off */
        mark_t *m = &ann(b)->marks[c->call][c->mid];
        int i;
        if (m->set)
            for (i = 0; i < m->n; i++)
                ann(b)->spoken[m->mid[i]] |= m->bits[i];
        ann(b)->spoken[c->mid] |= (uint8_t)BIT(c->call);
        if (c->call == CALL_PREPARE || c->call == CALL_EARLY)
            warned(ann(b), c->mid);
        else if (c->call == CALL_NOW && st_has_then(&r.ph) && c->mid + 1 < nms(b))
            warned(ann(b), c->mid + 1);
        if (c->call == CALL_NOW) {
            ann(b)->has_now[c->mid] = 1;
            ann(b)->now_t[c->mid] = now;
        }
    }
    if (c->call == CALL_ARRIVED)
        b->far_said = 1;
    b->playing = 1;
    b->end = now + r.ph.dur;
    write_call(b, it, now, &r.ph, NULL, r.has_d, r.d);
    b->last = *it;
    b->last.c.ph = r.ph;
    b->have_last_say = 1;
    if (b->say_out) {
        say_fill(b, c, &r.ph, b->say_out);
        b->said_now = 1;
    }
    if (c->mid < 0)
        uturn_started(b, now);                           /* E2 counts from its start */
}

static void q_service(lb_t *b, double now)
{
    int e2 = b->waiting && b->wait.c.mid < 0;
    /* a held call is kept, not started; on foot it goes on to recheck and is dropped there. SPEC-9 LB_PAUSED: the same. */
    if ((b->in_vehicle && (b->holding || b->nomatch) && !e2) || b->mode == LB_PAUSED) {
        if (b->playing && now >= b->end)
            b->playing = 0;
        return;
    }
    if (b->playing && now >= b->end)
        b->playing = 0;
    if (!b->playing && b->waiting) {
        item_t it = b->wait;
        b->waiting = 0;
        q_start(b, &it, now, 1);
    }
}

static const int RANK[CALL_ARRIVED + 1] = {0, 2, 3, 4, 5, 1, 6};

static void q_drop_waiting(lb_t *b, double now, const char *why)
{
    item_t w = b->wait;
    b->waiting = 0;
    drop(b, &w, now, why);
}

static void q_say(lb_t *b, const callout_t *c, double now)
{
    item_t it;
    char why[64];
    q_service(b, now);
    if (b->waiting) {                                   /* C22f: re-check a waiting call before comparing ranks */
        check_t r;
        recheck(b, &b->wait, 0, &r);
        if (!r.ok)
            q_drop_waiting(b, now, r.why);
    }
    memset(&it, 0, sizeof it);
    it.c = *c;
    it.route_serial = b->have_route ? b->route_serial : -1;
    it.gen = b->gen;
    if (c->mid >= 0 && c->mid < nms(b)) {
        const gl_call *m = call_at(b, c->mid);
        it.has_man = 1;
        it.kind = m->kind;
        it.side = m->side;
        it.from = m->from;
        it.to = m->to;
        it.s = m->s;
    }
    if (!b->playing && !b->waiting && b->mode != LB_PAUSED)
        q_start(b, &it, now, 0);
    else if (!b->waiting || RANK[c->call] >= RANK[b->wait.c.call]) {
        if (b->waiting) {
            snprintf(why, sizeof why, "superseded by a %s call", call_name(c->call));
            drop(b, &b->wait, now, why);
        }
        b->wait = it;
        b->waiting = 1;
    } else {
        snprintf(why, sizeof why, "outranked by the waiting %s call", call_name(b->wait.c.call));
        drop(b, &it, now, why);
    }
}

static void q_flush(lb_t *b, double now, const char *why, int keep_arrival)
{
    if (b->waiting && !(keep_arrival && b->wait.c.call == CALL_ARRIVED))
        q_drop_waiting(b, now, why);
}

static void q_resume(lb_t *b, double now)
{
    if (b->waiting && b->wait.c.mid < 0)
        q_drop_waiting(b, now, "line no longer behind");
}

static void q_say_uturn(lb_t *b, double now)
{
    item_t it;
    gl_call m;
    int then;
    if (b->waiting)
        q_drop_waiting(b, now, "replaced by the U-turn call");
    memset(&m, 0, sizeof m);
    m.kind = MK_UTURN;
    m.side = NAV_SIDE_LEFT;
    m.from = m.to = NAV_NONE;
    memset(&it, 0, sizeof it);
    st_now(&b->g, &m, NULL, &it.c.ph, &then);
    it.c.t = now;
    it.c.call = CALL_NOW;
    it.c.mid = -1;
    it.c.speed = b->speed;
    it.c.spoken_ft = -1;
    it.c.priority = 2;
    it.route_serial = -1;
    it.gen = b->gen;
    if (!b->playing && b->mode != LB_PAUSED)
        q_start(b, &it, now, 0);
    else {
        b->wait = it;
        b->waiting = 1;
    }
}

/* Navigator hook after a line change (C23c) */
static void q_replanned(lb_t *b, const int *map, const ann_t *old)
{
    callout_t *c = &b->wait.c;
    const mark_t *om;
    mark_t nm;
    const gl_call *m;
    int nid, i, own = 0;
    if (!b->waiting || c->mid < 0)
        return;
    nid = map[c->mid];
    if (nid < 0) {
        q_drop_waiting(b, b->t, "route_changed");
        return;
    }
    om = &old->marks[c->call][c->mid];
    memset(&nm, 0, sizeof nm);
    nm.set = 1;
    if (om->set)
        for (i = 0; i < om->n; i++) {
            int to = map[om->mid[i]];
            uint8_t bits = om->bits[i];
            if (om->mid[i] == c->mid) {
                bits |= (uint8_t)BIT(c->call);
                own = 1;
            }
            if (to >= 0) {
                nm.mid[nm.n] = to;
                nm.bits[nm.n++] = bits;
            }
        }
    if (!own && nm.n < 3) {
        nm.mid[nm.n] = nid;
        nm.bits[nm.n++] = (uint8_t)BIT(c->call);
    }
    for (i = 0; i < nm.n; i++)
        ann(b)->done[nm.mid[i]] |= nm.bits[i];
    ann(b)->marks[c->call][nid] = nm;
    c->mid = nid;
    m = call_at(b, nid);
    b->wait.route_serial = b->route_serial;
    b->wait.has_man = 1;
    b->wait.kind = m->kind;
    b->wait.side = m->side;
    b->wait.from = m->from;
    b->wait.to = m->to;
    b->wait.s = m->s;
}

/* ------------------------------------------------------------------ the announcer (nav/announcer.py, sentence selector) */
static double prep_dist(double v) { return py_min(py_max(v * PREP_TIME, PREP_MIN), PREP_MAX); }

static const gl_call *then_of(const lb_t *b, int i, double v)
{
    if (i + 1 < nms(b)) {
        const gl_call *m = call_at(b, i), *m2 = call_at(b, i + 1);
        if (m2->kind != MK_ARRIVE && m2->kind != MK_CONTINUE && m2->s - m->s <= py_max(v * THEN_TIME, THEN_MIN))
            return m2;
    }
    return NULL;
}

/* how far before the call m its now call (dur seconds long) is due, without LEAD */
static double now_dist(double v, double dur) { return py_max(v * (dur + NOW_AUDIO + NOW_MARGIN), NOW_MIN); }

/* the same for a turn the driver has heard of: a shorter margin. Exits, merges and U-turns keep the full one: at speed, or missed at
 * the first gap */
static double now_dist_warned(const gl_call *m, double v, double dur)
{
    if (m->kind != MK_TURN && m->kind != MK_SLIGHT)
        return now_dist(v, dur);
    return py_min(py_max(v, WARN_V) * (dur + NOW_AUDIO + WARN_MARGIN), now_dist(v, dur));
}

static void callout(callout_t *c, double now, int call, int mid, double d, double v, int ft, int prio)
{
    c->t = now; c->call = call; c->mid = mid; c->has_dist = 1; c->dist = d; c->speed = v; c->spoken_ft = ft;
    c->priority = prio;
}

static void skip(lb_t *b, double now, int mid, const char *why)
{
    if (!strcmp(why, "dropped: no_rung") && b->skip_n < 4) {
        b->skip_t[b->skip_n] = now;
        b->skip_mid[b->skip_n++] = mid;
    }
    note(b, now, "CALL  m%-3d skipped (%s)", mid, why);
}

static int ann_update_(lb_t *b, double now, double s, double v, callout_t *out)
{
    ann_t *a = ann(b);
    const gl_call *m, *then_m;
    double raw_v = v, lead, d, prev_s, d_now;
    int i, ft, then_chosen = 0;
    st_sent nsel;
    if (a->arrived)
        return 0;
    if (v < 1.0) {
        if (!a->stopped) {
            a->stopped = 1;
            a->stopped_since = now;
        }
    } else
        a->stopped = 0;
    v = py_max(v, 1.0);
    lead = v * LEAD;
    i = next_index(b, s);
    m = call_at(b, i);
    d = m->s - s;
    prev_s = i > 0 ? call_at(b, i - 1)->s : 0.0;
    if (m->kind == MK_ARRIVE) {                                                 /* ---- arrival ---- */
        if (d <= py_max(ARRIVED_DIST, v * 1.0) || s >= route(b)->r.length - 3) {
            a->arrived = 1;
            st_arrived(b->business, b->on_icon, b->place >= 0 ? nav_places[b->place].text : NULL, &out->ph);
            callout(out, now, CALL_ARRIVED, m->id, d, v, -1, 3);
            return 1;
        }
        {
            double x = py_min(py_max(v * ARRIVE_TIME, 100 * FT), 300 * FT) / FT;
            int appr = x >= 300 ? 300 : x >= 200 ? 200 : x >= 100 ? 100 : 100;
            if (!(a->done[m->id] & BIT(CALL_APPROACH)) && d <= appr * FT + lead && d > 20) {
                ft = st_approach(m->side, d, &out->ph);
                a->done[m->id] |= (uint8_t)BIT(CALL_APPROACH);
                callout(out, now, CALL_APPROACH, m->id, d, v, ft, 2);
                return 1;
            }
        }
    }
    /* ---- after-turn "continue for N" ---- */
    if (a->wait_mid != m->id && !(a->done[m->id] & BIT(CALL_CONTINUE)) && CONT_AFTER0 <= s - prev_s && s - prev_s <= CONT_AFTER1) {
        double prep = prep_dist(v);
        if (d >= CONT_MIN && d - prep > v * 8) {
            ft = st_cont(d - lead, &out->ph);
            a->done[m->id] |= (uint8_t)(BIT(CALL_CONTINUE) | BIT(CALL_EARLY));      /* the distance was just given */
            if (ft < 0 || !out->ph.n) {
                skip(b, now, m->id, "dropped: no_rung");
                return 0;
            }
            callout(out, now, CALL_CONTINUE, m->id, d, v, ft, 1);
            return 1;
        }
    }
    if (m->kind == MK_ARRIVE)
        return 0;
    then_m = then_of(b, i, v);
    st_now(&b->g, m, then_m, &nsel, &then_chosen);
    d_now = now_dist(v, nsel.dur);
    if (d <= d_now + lead || a->wait_mid == m->id) {                            /* ---- now ---- */
        int again = 0;
        if (a->stopped && now - a->stopped_since > STOP_REARM && (a->done[m->id] & BIT(CALL_NOW)))
            a->rearm = m->id;
        if (a->rearm == m->id && raw_v > 2.5) {
            a->rearm = -1;
            a->done[m->id] &= (uint8_t)~BIT(CALL_NOW);
            again = 1;
        }
        if (!(a->done[m->id] & BIT(CALL_NOW)) && a->rearm != m->id) {
            /* announced before: later. Not with a call in the queue, which would then start in front of this one */
            if ((a->spoken[m->id] & WARNED) && !again && !b->waiting && d > now_dist_warned(m, v, nsel.dur) + lead) {
                if (a->wait_mid != m->id) {
                    a->wait_mid = m->id;
                    a->wait_t = now;
                }
                if (now - a->wait_t < WARN_WAIT)
                    return 0;
            }
            a->wait_mid = -1;
            a->done[m->id] |= (uint8_t)ALL_CALLS;
            if (then_chosen)
                a->done[then_m->id] |= (uint8_t)(BIT(CALL_PREPARE) | BIT(CALL_EARLY) | BIT(CALL_CONTINUE));
            if (nsel.n) {
                out->ph = nsel;
                callout(out, now, CALL_NOW, m->id, d, v, -1, 2);
                return 1;
            }
        }
        return 0;
    }
    if (m->kind == MK_CONTINUE)
        return 0;                                                               /* name changes get only the "now" call */
    /* ---- prepare / early ---- */
    {
        int prep_ft = st_floor_turn(prep_dist(v)), early_ft = -1;
        if (v >= EARLY_MIN_SPEED) {
            early_ft = st_floor_turn(py_min(v * EARLY_TIME, PREP_MAX));
            if (early_ft <= 0 || early_ft < 2 * prep_ft)
                early_ft = -1;
        }
        if (early_ft > 0 && !(a->done[m->id] & BIT(CALL_EARLY)) && s - prev_s >= CONT_AFTER0
            && prep_ft * FT + v * 6 < d && d <= early_ft * FT + lead) {
            st_sent p2;
            ft = st_prefixed(&b->g, m, early_ft, d - lead, &out->ph);
            if (ft >= 0) {                                              /* C19: skip an early call prepare would repeat */
                int pft = st_prefixed(&b->g, m, prep_ft, d - lead, &p2);
                if ((pft >= 0 && ft <= pft) || (d - prep_ft * FT - lead) / v <= 5.0) {
                    ft = -1;
                    skip(b, now, m->id, "skip_early_dup");
                }
            }
            a->done[m->id] |= (uint8_t)(BIT(CALL_EARLY) | BIT(CALL_CONTINUE));
            if (ft >= 0) {
                a->has_early[m->id] = 1;
                a->early_t[m->id] = now;
                a->early_ft[m->id] = ft;
                callout(out, now, CALL_EARLY, m->id, d, v, ft, 1);
                return 1;
            }
            return 0;
        }
        if (!(a->done[m->id] & BIT(CALL_PREPARE)) && d <= prep_ft * FT + lead) {
            a->done[m->id] |= (uint8_t)(BIT(CALL_PREPARE) | BIT(CALL_EARLY));
            if (d - d_now > v * 4 && d >= 100 * FT - lead) {            /* enough time before the "now" call */
                ft = st_prefixed(&b->g, m, prep_ft, d - lead, &out->ph);
                if (ft >= 0 && d - lead - v * (out->ph.dur + NOW_AUDIO) < d_now) {
                    ft = -1;
                    skip(b, now, m->id, "skip_prepare_late");
                }
                if (ft >= 0 && a->has_early[m->id]) {                   /* C20 */
                    double et = a->early_t[m->id];
                    if (now - et < 5.0 || (now - et < 10.0 && ft >= 0.75 * a->early_ft[m->id])) {
                        ft = -1;
                        skip(b, now, m->id, "skip_prepare_dup");
                    }
                }
                if (ft >= 0) {
                    callout(out, now, CALL_PREPARE, m->id, d, v, ft, 1);
                    return 1;
                }
            }
        }
    }
    return 0;
}

/* marks a call added: the difference of `done` over the maneuvers an update can touch */
static void set_marks(ann_t *a, int call, int mid, const uint8_t *before, int n)
{
    mark_t *m = &a->marks[call][mid];
    int i, lo = mid - 1 > 0 ? mid - 1 : 0, hi = mid + 2 < n ? mid + 2 : n;
    m->set = 1;
    m->n = 0;
    for (i = lo; i < hi && m->n < 3; i++) {
        uint8_t added = (uint8_t)(a->done[i] & ~before[i - lo]);
        if (added) {
            m->mid[m->n] = i;
            m->bits[m->n++] = added;
        }
    }
}

static int ann_update(lb_t *b, double now, double s, double v, callout_t *out)
{
    ann_t *a = ann(b);
    uint8_t before[GL_NM];
    int n = nms(b), got;
    memcpy(before, a->done, (size_t)n);
    memset(out, 0, sizeof *out);
    got = ann_update_(b, now, s, v, out);
    if (got) {
        int lo = out->mid - 1 > 0 ? out->mid - 1 : 0;
        set_marks(a, out->call, out->mid, before + lo, n);
    }
    return got;
}

static void ann_reset(ann_t *a)
{
    memset(a, 0, sizeof *a);
    a->rearm = a->wait_mid = -1;
}

/* ------------------------------------------------------------------ LineNavigator */
static void end_hold(lb_t *b, double now, const char *why)
{
    if (!b->holding)
        return;
    note(b, now, "RESUME after %.1f s (%s)", now - b->hold_since, why);
    b->holding = 0;
    q_resume(b, now);
}

static void reset_line(lb_t *b)
{
    b->have_route = 0;
    b->have_ann = 0;
    b->s = 0.0;
    b->table_valid = 0;
    b->have_line = 0;
    b->built = -1;
    b->pending = 0;
    b->nomatch = 0;
    b->holding = 0;
    b->has_behind = 0;
    b->offn = 0;
    b->tolerant = 0;
    b->said = 0;
    b->changed_t = -1e9;
    b->has_gap = 0;
    b->driven = b->odo = 0.0;
    b->nlost = 0;
    b->has_ut_mark = 0;
}

static void reset_all(lb_t *b)
{
    reset_line(b);
    b->done = 0;
    b->first_route = 1;
}

static int finite3(double x, double y, double z) { return nav_isfinite(x) && nav_isfinite(y) && nav_isfinite(z); }

static int intact(const lbt_reading *r)
{
    double length = 0.0;
    int i;
    if (!finite3(r->line_togo, r->togo, r->off) || !nav_isfinite(r->gap) || !finite3(r->snap[0], r->snap[1], r->snap[2]))
        return 0;
    for (i = 0; i < r->n; i++) {
        const double *p = r->pts + 3 * i;
        if (!finite3(p[0], p[1], p[2]) || !(fabs(p[0]) <= XY_MAX) || !(fabs(p[1]) <= XY_MAX))
            return 0;
    }
    for (i = 0; i + 1 < r->n; i++) {
        double d = gl_dist3((const gl_pt *)(const void *)(r->pts + 3 * i), (const gl_pt *)(const void *)(r->pts + 3 * i + 3));
        if (d > STEP_MAX)
            return 0;
        length += d;
    }
    return LEAD_MIN <= length - r->line_togo && length - r->line_togo <= LEAD_MAX;
}

/* accept(): NULL = ok, else why */
static const char *accept_reading(lb_t *b, const lbt_reading *r, double now, char *buf, size_t cap)
{
    double wx = b->dest_x, wy = b->dest_y, dx, dy;
    int d_ok, other;
    if (!b->have_dest) {
        b->has_wd = 0;
        return "no_waypoint";
    }
    if (!r)
        return "no_reading";
    dx = r->dest[0];
    dy = r->dest[1];
    d_ok = nav_isfinite(dx) && nav_isfinite(dy) && fabs(dx) <= XY_MAX && fabs(dy) <= XY_MAX;
    if (d_ok && (!b->has_wd || py_hypot(b->wd_wx - wx, b->wd_wy - wy) > DEST_SAME
                 || py_hypot(b->wd_dx - dx, b->wd_dy - dy) > DEST_SAME)) {
        b->has_wd = 1;
        b->wd_wx = wx; b->wd_wy = wy; b->wd_dx = dx; b->wd_dy = dy; b->wd_t = now;
    }
    if (!(r->flag & 1)) {
        snprintf(buf, cap, "flag_%u", (unsigned)r->flag);
        return buf;
    }
    if (r->n < N_MIN)
        return "no_points";
    if (r->n > N_MAX || !d_ok || !intact(r))
        return "line_torn";
    other = py_hypot(dx - wx, dy - wy) > DEST_NEAR;
    if (!other && b->ntail && py_hypot(b->tail_wx - wx, b->tail_wy - wy) > DEST_NEAR) {     /* MOVED: the old line's end? */
        int k = b->ntail, i;
        other = r->n >= k;
        for (i = 0; other && i < k; i++)
            other = gl_dist3(&b->tail_pts[i], (const gl_pt *)(const void *)(r->pts + 3 * (r->n - k + i))) <= TAIL_TOL;
    }
    if (other && now - b->wd_t < DEST_WAIT)
        return "line_other_dest";
    return NULL;
}

static void take_line(lb_t *b, int id, const double *pts, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        b->line_pts[i].x = pts[3 * i];
        b->line_pts[i].y = pts[3 * i + 1];
        b->line_pts[i].z = pts[3 * i + 2];
    }
    memcpy(b->line_raw, b->line_pts, (size_t)n * sizeof *b->line_pts);
    b->nline_pts = n;
    b->nnew_pts = n;
    b->have_line = 1;
    b->line_id = id;
    b->new_line_id = id;
}

static int same_line(const lb_t *b, const double *pts, int n)     /* D1 */
{
    int k, i;
    if (!n || n > b->nline_pts)
        return 0;
    k = n < 3 ? n : 3;
    if (n - 2 > k)
        k = n - 2;
    for (i = 0; i < k; i++)
        if (!(gl_dist3(&b->line_pts[b->nline_pts - k + i], (const gl_pt *)(const void *)(pts + 3 * (n - k + i)))
              <= SAME_TOL))
            return 0;
    return 1;
}

static void offer(lb_t *b, double now, const lbt_reading *r)
{
    char buf[48];
    const char *why = accept_reading(b, r, now, buf, sizeof buf);
    int k;
    if (why) {
        b->pending = 0;
        snprintf(b->why, sizeof b->why, "%s", why);
        return;
    }
    b->why[0] = 0;
    if (!b->have_line || !same_line(b, r->pts, r->n))
        take_line(b, b->line_id + 1, r->pts, r->n);
    k = b->nline_pts < 3 ? b->nline_pts : 3;
    memcpy(b->tail_pts, b->line_pts + b->nline_pts - k, (size_t)k * sizeof *b->tail_pts);
    b->ntail = k;
    b->tail_wx = b->dest_x;
    b->tail_wy = b->dest_y;
    b->gps.flag = r->flag;
    b->gps.n = r->n;
    b->gps.togo = r->togo;
    b->gps.off = r->off;
    b->gps.gap = r->gap;
    b->gps.dest[0] = r->dest[0];
    b->gps.dest[1] = r->dest[1];
    b->gps.line = b->line_id;
    b->pending = 1;
}

static void no_line(lb_t *b, double now, const char *reason)       /* D7: once per outage */
{
    if (!b->noline) {
        b->noline = 1;
        note(b, now, "NO LINE (%s)", reason);
    }
}

/* D6: the car is clearly past the place (x, y) of the call m, not just standing there: on the line past the end of its corner,
 * or straight on over it (h: the line's heading there) */
static int passed(const lb_t *b, const gl_call *m, double x, double y, double h, double ahead)
{
    const double k = h * (3.14159265358979323846 / 180.0);
    return ahead + (m->has_cor ? m->c1 - m->s : 0.0) <= -PAIR_SAME || (fabs(nav_angdiff(h, b->heading)) < 60
                          && (b->last_x - x) * cos(k) + (b->last_y - y) * sin(k) > PAST_M);
}

/* D6: said calls (not the arrival) still ahead that the new line does not have are kept for the next lines */
static void lose(lb_t *b, double now, const gl_route *rt, const ann_t *a, double s)
{
    int i, n = 0;
    for (i = 0; i < b->nlost; i++)
        if (now - b->lost[i].t <= LOST_S)
            b->lost[n++] = b->lost[i];
    b->nlost = n;
    for (i = 0; i < rt->nms; i++) {
        const gl_call *m = &rt->ms[i];
        const uint8_t marks = a->done[i] & a->spoken[i];
        lost_t *e;
        if (b->map[i] >= 0 || m->kind == MK_ARRIVE || m->s - s < -PAIR_BEHIND || !marks)
            continue;
        if (b->nlost == LOST_N) {
            memmove(b->lost, b->lost + 1, (LOST_N - 1) * sizeof *b->lost);
            b->nlost--;
        }
        e = &b->lost[b->nlost++];
        e->m = *m;
        gl_at(rt, m->s, &e->x, &e->y);
        e->ahead = m->s - s;
        e->odo = b->odo;
        e->t = now;
        e->marks = marks;
        e->h = gl_approach(rt, m);
        e->has_early = a->has_early[i]; e->early_t = a->early_t[i]; e->early_ft = a->early_ft[i];
        e->has_now = a->has_now[i]; e->now_t = a->now_t[i];
    }
}

/* D6 for a call an earlier line had and the one before this did not: same class, side and place, and as far ahead as it would
 * be by now. Newest first; each is used once. Once the car is past the place, only a call at that very place. */
static void find_lost(lb_t *b, double now, const gl_route *rt, ann_t *a, double s, int nold)
{
    static uint8_t taken[GL_NM];
    int i, k;
    memset(taken, 0, sizeof taken);
    for (i = 0; i < nold; i++)
        if (b->map[i] >= 0)
            taken[b->map[i]] = 1;
    for (k = b->nlost - 1; k >= 0; k--) {
        const lost_t *e = &b->lost[k];
        const double da = e->ahead - (b->odo - e->odo);
        double slack = py_max(PAIR_AHEAD, 0.2 * da), bd = 0;
        int best = -1;
        const int past = passed(b, &e->m, e->x, e->y, e->h, da);
        if (e->has_now && now - e->now_t <= NOW_AGAIN)
            slack = py_max(slack, NOW_SLACK);
        if (da < -PAIR_BEHIND)
            continue;
        for (i = 0; i < rt->nms; i++) {
            const gl_call *m = &rt->ms[i];
            double x, y, d;
            if (taken[i] || !gl_may_pair(&e->m, m) || fabs(m->s - s - da) > slack)
                continue;
            gl_at(rt, m->s, &x, &y);
            d = py_hypot(e->x - x, e->y - y);
            if (d <= (past ? PAIR_SAME : gl_pair_m(&e->m, m)) && (best < 0 || d < bd)) {
                bd = d;
                best = i;
            }
        }
        if (best < 0)
            continue;
        taken[best] = 1;
        a->done[best] |= e->marks;
        a->spoken[best] |= e->marks;
        if (e->has_early) {
            a->has_early[best] = 1; a->early_t[best] = e->early_t; a->early_ft[best] = e->early_ft;
        }
        if (e->has_now) {
            a->has_now[best] = 1; a->now_t[best] = e->now_t;
        }
        memmove(&b->lost[k], &b->lost[k + 1], (size_t)(b->nlost - k - 1) * sizeof *b->lost);
        b->nlost--;
    }
}

static void build(lb_t *b, double now, const lbt_gps *gps)
{
    gl_route *old = b->have_route ? &b->rt[b->cur_rt] : NULL, *nw = &b->rt[1 - b->cur_rt];
    int had_ann = b->have_ann, old_ann_i = b->cur_ann, n = b->nline_pts, i, ok;
    const gl_pt *pts = b->line_pts;
    double share = 0, dest[2], s_new, s_old = 0;
    ann_t *a;
    if (old && !b->nomatch) {                               /* no prefix from a route left over from before a NO MATCH */
        n = gl_prefix(old->q, old->nq, b->line_pts, b->nline_pts, b->build_pts);
        pts = b->build_pts;
    }
    b->built = b->line_id;
    dest[0] = gps->dest[0];
    dest[1] = gps->dest[1];
    ok = gl_build(b->gl, pts, n, b->table_valid, dest, nw, &share);
    if (!ok && pts != b->line_pts)                          /* the old piece in front may be what does not match */
        ok = gl_build(b->gl, b->line_pts, b->nline_pts, b->table_valid, dest, nw, &share);
    if (!ok) {
        b->nomatch = 1;
        note(b, now, "NO MATCH (line %d, %.0f%% matched)", b->line_id, 100 * share);
        end_hold(b, now, "no match");
        return;
    }
    b->nomatch = 0;
    b->table_valid = 1;
    a = b->ann[1 - old_ann_i];
    ann_reset(a);
    s_new = nw->r.length - gps->togo;
    if (had_ann) {
        const ann_t *oa = b->ann[old_ann_i];
        s_old = b->s + b->driven;                           /* D6 */
        gl_pair(b->gl, old, s_old, nw, s_new, b->map);
        for (i = 0; i < old->nms; i++) {                    /* a U-turn driven past: the next gap is a new instruction */
            const gl_call *m = &old->ms[i];
            double x, y, x2, y2;
            if (b->map[i] < 0 || !(fabs(m->angle) >= 130))
                continue;
            gl_at(old, m->s, &x, &y);
            gl_at(nw, nw->ms[b->map[i]].s, &x2, &y2);
            if (passed(b, m, x, y, gl_approach(old, m), m->s - s_old) && py_hypot(x - x2, y - y2) > PAIR_SAME)
                b->map[i] = -1;
        }
        for (i = 0; i < old->nms; i++) {
            int to = b->map[i];
            if (to < 0)
                continue;
            a->done[to] |= (uint8_t)(oa->done[i] & oa->spoken[i]);      /* only marks of calls handed off are carried */
            a->spoken[to] |= (uint8_t)(oa->done[i] & oa->spoken[i]);
            a->logged[to] |= oa->logged[i];
            if (oa->has_early[i]) {
                a->has_early[to] = 1;
                a->early_t[to] = oa->early_t[i];
                a->early_ft[to] = oa->early_ft[i];
            }
            if (oa->has_now[i]) {
                a->has_now[to] = 1;
                a->now_t[to] = oa->now_t[i];
            }
        }
        if (oa->wait_mid >= 0 && b->map[oa->wait_mid] >= 0) {
            a->wait_mid = b->map[oa->wait_mid];
            a->wait_t = oa->wait_t;
        }
        lose(b, now, old, oa, s_old);
        find_lost(b, now, nw, a, s_new, old->nms);
        note(b, now, "LINE CHANGED (line %d, %.0f ft, %d calls)", b->line_id, nw->r.length / FT, nw->nms);
    } else
        note(b, now, "LINE ADOPTED (line %d, %.0f ft, %d calls)", b->line_id, nw->r.length / FT, nw->nms);
    b->cur_rt = 1 - b->cur_rt;
    b->have_route = 1;
    b->route_serial++;
    b->cur_ann = 1 - old_ann_i;
    b->have_ann = 1;
    b->s = s_new;
    b->driven = 0.0;
    b->changed_t = now;
    b->tolerant = 0;
    if (had_ann)
        q_replanned(b, b->map, b->ann[old_ann_i]);
    if (b->first_route) {
        b->first_route = 0;
        note(b, now, "ROUTE: %.0f m, %d maneuvers", nw->r.length, nw->nms);
    }
}

static int held(lb_t *b, double now, double heading, double v, double off)    /* E1 and E2 */
{
    const gl_route *rt = route(b);
    double dh = fabs(nav_angdiff(gl_bearing_at(rt, py_max(0, b->s - 1), py_min(rt->r.length, b->s + 6)), heading));
    int wrong = dh > WRONG_DEG && v > WRONG_MPS;
    if (off <= OFF_M)
        b->tolerant = 0;
    b->offn = off > OFF_M && !b->tolerant ? b->offn + 1 : 0;
    if (wrong) {
        if (!b->has_behind) {
            b->has_behind = 1;
            b->behind_since = now;
        }
    } else
        b->has_behind = 0;
    if (!b->holding) {
        if (b->offn < OFF_TICKS && !wrong)
            return 0;
        b->holding = 1;
        b->hold_since = now;
        b->said = 0;
        b->uturn_logged = 0;
        note(b, now, "HOLD: %.0f ft off, line %.0f deg from the car's heading", off / FT, dh);
    }
    if (off <= OFF_M && !wrong) {
        end_hold(b, now, "on the line");
        return 0;
    }
    if (now - py_max(b->hold_since, b->changed_t) >= TOL_AFTER && dh <= TOL_DEG && off < TOL_OFF) {
        b->tolerant = 1;                                  /* a wide or parallel road the game accepts */
        b->offn = 0;
        end_hold(b, now, "beside the line");
        return 0;
    }
    if (wrong && now - b->behind_since >= BEHIND_S && !b->said && (!b->has_ut || now - b->ut >= UTURN_AGAIN)) {
        b->said = 1;
        q_say_uturn(b, now);
    }
    return 1;
}

static void there(lb_t *b, int kind)
{
    b->done = 1;
    b->far_done = kind;
    b->far_x = b->dest_x;
    b->far_y = b->dest_y;
    b->far_cx = b->pos_x;
    b->far_cy = b->pos_y;
    b->far_moved = 0;
}

/* SPEC-9 14: a business further from the road than E4 allows is named at the end of the game's line: once, and only by a car on the
 * line and at its end, also in height (0 = the line has none) */
static void far_arrival(lb_t *b, double now, double v, double off)
{
    const gl_route *rt = route(b);
    const gl_pt *e = &rt->q[rt->nq - 1];
    callout_t c;
    if (!b->business || b->gap2d > FAR_MAX || off > OFF_M || py_hypot(b->pos_x - e->x, b->pos_y - e->y) > GAP2D_MAX
        || (nav_isfinite(e->z) && e->z != 0.0 && fabs(b->pos_z - e->z) > FAR_DZ))
        return;
    there(b, 1);
    memset(&c, 0, sizeof c);
    st_arrived(b->business, b->on_icon, b->place >= 0 ? nav_places[b->place].text : NULL, &c.ph);
    callout(&c, now, CALL_ARRIVED, call_at(b, nms(b) - 1)->id, py_max(rt->r.length - b->s, 0.0), py_max(v, 1.0), -1, 3);
    note(b, now, "ARRIVED at the end of the line, %.0f ft from the business", b->gap2d / FT);
    q_say(b, &c, now);
}

static void follow(lb_t *b, double now, double heading, double v, const lbt_gps *gps)
{
    const gl_route *rt = route(b);
    ann_t *a = ann(b);
    callout_t c;
    b->s = rt->r.length - gps->togo;
    b->driven = 0.0;
    b->line_dest_x = gps->dest[0];
    b->line_dest_y = gps->dest[1];
    b->has_gap = 1;
    b->gap2d = py_hypot(rt->q[rt->nq - 1].x - b->line_dest_x, rt->q[rt->nq - 1].y - b->line_dest_y);
    if (b->has_ut_mark && now - b->ut_mark <= UTURN_MARK) {
        int i = next_index(b, b->s);
        if (call_at(b, i)->kind == MK_UTURN) {
            if (call_at(b, i)->s - b->s <= UTURN_NEAR) {          /* E2 already said it */
                a->done[i] |= (uint8_t)ALL_CALLS;
                a->spoken[i] |= (uint8_t)ALL_CALLS;
            } else
                b->has_ut_mark = 0;                               /* a new instruction: E2's 10 s end */
        }
    }
    if (held(b, now, heading, v, gps->off) || !b->warm)
        return;
    if (ann_update(b, now, b->s, v, &c)
        && !(b->gap2d > GAP2D_MAX && (c.call == CALL_APPROACH || c.call == CALL_ARRIVED)))   /* E4 */
        q_say(b, &c, now);
    if (ann(b)->arrived && b->gap2d <= GAP2D_MAX)
        there(b, 2);
    else if (ann(b)->arrived)
        far_arrival(b, now, v, gps->off);
}

/* E3: a U-turn has one call only, so it is made at its place also while no line is read, as long as the car keeps to the line
 * it had. */
static void blind_uturn(lb_t *b, double now, double x, double y, double heading, double v)
{
    const gl_route *rt;
    const gl_call *m;
    callout_t c;
    st_sent nsel;
    double s, px, py;
    int i, then_chosen = 0;
    if (!b->have_route || !b->have_ann || b->nomatch || b->holding || !b->warm || !strncmp(b->why, "flag_", 5))
        return;
    rt = route(b);
    s = b->s + b->driven;
    v = py_max(v, 1.0);
    i = next_index(b, s);
    m = call_at(b, i);
    if (m->kind != MK_UTURN)
        return;
    gl_at(rt, s, &px, &py);
    if (py_hypot(px - x, py - y) > OFF_M
        || fabs(nav_angdiff(gl_bearing_at(rt, py_max(0, s - 1), py_min(rt->r.length, s + 6)), heading)) > TOL_DEG)
        return;
    st_now(&b->g, m, then_of(b, i, v), &nsel, &then_chosen);
    if (m->s - s <= now_dist(v, nsel.dur) + v * LEAD && ann_update(b, now, s, v, &c))
        q_say(b, &c, now);
}

static double speed_of(lb_t *b, double now, double x, double y)
{
    double dt;
    int h;
    if (b->hist_n == NHIST) {
        b->hist_head = (b->hist_head + 1) % NHIST;
        b->hist_n--;
    }
    h = (b->hist_head + b->hist_n) % NHIST;
    b->hist_t[h] = now; b->hist_x[h] = x; b->hist_y[h] = y;
    b->hist_n++;
    while (b->hist_n > 2 && now - b->hist_t[(b->hist_head + 1) % NHIST] >= SPEED_WINDOW) {
        b->hist_head = (b->hist_head + 1) % NHIST;
        b->hist_n--;
    }
    dt = now - b->hist_t[b->hist_head];
    if (dt >= 0.4)
        b->speed = py_hypot(x - b->hist_x[b->hist_head], y - b->hist_y[b->hist_head]) / dt;
    return b->speed;
}

static void nav_tick_(lb_t *b, double now, double x, double y, double heading, int in_vehicle)
{
    double step = 0.0, v;
    lbt_gps gps;
    int have;
    if (b->has_last && now > b->last_t) {
        step = py_hypot(x - b->last_x, y - b->last_y);
        if (step / (now - b->last_t) > JUMP_MPS) {                /* C22c: drop the line, carry nothing */
            b->hist_n = 0;
            b->speed = step = 0.0;
            reset_line(b);
            q_flush(b, now, "position jump", 0);
        }
    }
    b->has_last = 1;
    b->last_t = now;
    b->last_x = x;
    b->last_y = y;
    b->heading = heading;
    if (!in_vehicle || (b->hist_n && now - b->hist_t[(b->hist_head + b->hist_n - 1) % NHIST] > GAP_RESET)) {
        b->hist_n = 0;
        b->speed = 0.0;
    }
    v = in_vehicle ? speed_of(b, now, x, y) : 0.0;
    b->warm = in_vehicle && b->hist_n && now - b->hist_t[b->hist_head] >= WARM_SECS;
    have = b->pending;
    gps = b->gps;
    b->pending = 0;
    if (!b->have_dest || b->done || !in_vehicle) {
        b->has_good = 0;
        return;
    }
    b->driven += step;
    b->odo += step;
    if (!b->has_good) {
        b->has_good = 1;
        b->good_t = now;
    }
    if (!have) {                                        /* s stays, the announcer is not updated */
        b->offn = 0;
        if (now - b->good_t > NOLINE_S)
            no_line(b, now, b->why[0] ? b->why : "no_reading");
        blind_uturn(b, now, x, y, heading, v);
        return;
    }
    if (b->built != b->line_id)
        build(b, now, &gps);
    if (b->nomatch) {
        no_line(b, now, "no_match");
        return;
    }
    b->good_t = now;
    b->noline = 0;
    follow(b, now, heading, v, &gps);
}

/* ------------------------------------------------------------------ Brain */
static int plausible(int has, double x, double y)
{
    if (!has || !nav_isfinite(x) || !nav_isfinite(y) || fabs(x) > WP_MAX || fabs(y) > WP_MAX || (x == 0.0 && y == 0.0))
        return 0;
    return fabs(x) >= WP_TINY && fabs(y) >= WP_TINY;
}

static void dest_event(lb_t *b, int cleared, int moved, double x, double y, double t)
{
    if (cleared) {
        int near = 0, arrival;
        if (b->has_pos) {
            near = py_hypot(b->pos_x - b->dest_x, b->pos_y - b->dest_y) <= LINE_ARRIVAL_M;
            if (b->has_gap)
                near |= py_hypot(b->pos_x - b->line_dest_x, b->pos_y - b->line_dest_y) <= LINE_ARRIVAL_M;
        }
        arrival = b->done || near;
        if (arrival && !b->done && b->have_route && b->have_ann && nms(b)) {      /* C12 */
            const gl_call *m = call_at(b, nms(b) - 1);
            callout_t c;
            memset(&c, 0, sizeof c);
            st_arrived(b->business, b->on_icon, b->place >= 0 ? nav_places[b->place].text : NULL, &c.ph);
            callout(&c, t, CALL_ARRIVED, m->id, py_max(m->s - b->s, 0.0), py_max(b->speed, 1.0), -1, 3);
            q_say(b, &c, t);
        }
        note(b, t, "DEST CLEARED%s", arrival ? " (arrival)" : "");
        b->gen++;
        q_flush(b, t, "destination cleared", 1);
        b->have_dest = 0;
        b->has_good = 0;                                    /* clear_dest */
        b->noline = 0;
        b->finished = 1;
        reset_all(b);
    } else {
        int place = biz_place_at(&b->biz, x, y);
        int blink = b->bare && t - b->bare_t <= BLINK_S;
        /* a new trip, unless it is the arrival's own waypoint: after lb_reset, after a blink (the slot's destination jitters), or far
         * from the business with the car still at the place (elsewhere the game clears the waypoint on arrival: the same one again is
         * a new wish) */
        if (moved || py_hypot(x - b->far_x, y - b->far_y) > (blink ? MOVE_M : SAME_M)
            || (b->bare && !blink && (b->far_done == 2 || b->far_moved)))
            b->far_done = 0;
        if (!b->far_done)
            b->far_said = 0;
        note(b, t, "DEST %s %.1f, %.1f", moved ? "MOVED" : "SET", x, y);
        b->gen++;
        q_flush(b, t, moved ? "destination moved" : "destination set", b->far_done);
        b->dest_x = x;
        b->dest_y = y;
        b->have_dest = 1;
        b->place = place;
        b->business = biz_at(&b->biz, x, y, &b->on_icon);
        if (b->business)
            note(b, t, "DEST BUSINESS %s (%s)", b->business, b->on_icon ? "its icon" : "near");
        b->finished = 0;
        reset_all(b);
        b->done = b->far_done != 0;
    }
}

/* the slot's destination moved a little: no event, the route and its calls stay */
static void shift_dest(lb_t *b, double x, double y)
{
    b->dest_x = x;
    b->dest_y = y;
    b->place = biz_place_at(&b->biz, x, y);
    b->business = biz_at(&b->biz, x, y, &b->on_icon);
    if (b->ntail) {
        b->tail_wx = x;
        b->tail_wy = y;
    }
}

/* slot: the destination of the live route in GPS slot 0 (1 = sx, sy; 0 = no live route; -1 = not known this tick), used
 * where the game's waypoint gives none (map icon, mission route) */
static void waypoint(lb_t *b, const lb_row *row, int slot, double sx, double sy)
{
    double x = row->wp_x, y = row->wp_y;
    int ok = plausible(row->has_wp, x, y), from_slot = 0;
    if (!ok) {
        if (slot > 0) {
            x = sx;
            y = sy;
            ok = from_slot = 1;
        } else if (slot < 0 && b->dest_slot && b->have_dest)
            return;                                         /* a missed reading says nothing about the destination */
    }
    if (ok) {
        b->dest_slot = from_slot;
        if (from_slot && b->have_dest && py_hypot(x - b->dest_x, y - b->dest_y) <= SLOT_DRIFT_M) {
            if (!b->done && (x != b->dest_x || y != b->dest_y))     /* after the arrival the place stays where it was */
                shift_dest(b, x, y);
        } else if (b->has_prev_ok && py_hypot(x - b->prev_x, y - b->prev_y) <= (from_slot ? SLOT_DRIFT_M : SAME_M)) {
            if (!b->have_dest)
                dest_event(b, 0, 0, x, y, row->t);
            else if (py_hypot(x - b->dest_x, y - b->dest_y) > MOVE_M)
                dest_event(b, 0, 1, x, y, row->t);
        }
        b->has_prev_ok = 1;
        b->prev_x = x;
        b->prev_y = y;
        b->prev_bad = 0;
        if (b->have_dest)
            b->bare = 0;
    } else {
        if (!b->bare)
            b->bare_t = row->t;
        b->bare = 1;
        if (b->prev_bad && b->have_dest)
            dest_event(b, 1, 0, 0, 0, row->t);
        b->has_prev_ok = 0;
        b->prev_bad = 1;
    }
}

/* SPEC-9 3, after LB_CLAIMED: nothing started yet: say the next maneuver as it stands now */
static void catch_up(lb_t *b, double now)
{
    const gl_call *m, *then_m;
    ann_t *a;
    callout_t c;
    st_sent nsel;
    uint8_t before[GL_NM];
    double s, v, lead, d, d_now;
    int i, ft, then_chosen = 0, n = nms(b);
    if (!b->have_route || !b->have_ann || !b->have_dest || b->done || !b->in_vehicle || b->holding || b->nomatch
        || b->playing || b->waiting || !n)
        return;
    a = ann(b);
    s = s_now(b);
    v = py_max(b->speed, 1.0);
    lead = v * LEAD;
    i = next_index(b, s);
    m = call_at(b, i);
    d = m->s - s;
    memcpy(before, a->done, (size_t)n);
    memset(&c, 0, sizeof c);
    if (m->kind != MK_ARRIVE) {
        then_m = then_of(b, i, v);
        st_now(&b->g, m, then_m, &nsel, &then_chosen);
        d_now = now_dist(v, nsel.dur);
        if (nsel.n && d <= d_now + lead) {
            a->done[m->id] |= (uint8_t)ALL_CALLS;
            if (then_chosen)
                a->done[then_m->id] |= (uint8_t)(BIT(CALL_PREPARE) | BIT(CALL_EARLY) | BIT(CALL_CONTINUE));
            c.ph = nsel;
            callout(&c, now, CALL_NOW, m->id, d, v, -1, 2);
        } else if (m->kind != MK_CONTINUE && d - lead <= 2640 * FT) {
            ft = st_prefixed(&b->g, m, st_floor_turn(d - lead), d - lead, &c.ph);
            if (ft >= 0) {
                a->done[m->id] |= (uint8_t)(BIT(CALL_PREPARE) | BIT(CALL_EARLY) | BIT(CALL_CONTINUE));
                callout(&c, now, CALL_PREPARE, m->id, d, v, ft, 1);
            }
        }
    }
    if (!c.call) {
        ft = st_cont(d - lead, &c.ph);
        if (ft < 0 || !c.ph.n || (m->kind == MK_ARRIVE && d < CONT_MIN))
            return;
        a->done[m->id] |= (uint8_t)(BIT(CALL_CONTINUE) | BIT(CALL_EARLY));
        callout(&c, now, CALL_CONTINUE, m->id, d, v, ft, 1);
    }
    set_marks(a, c.call, m->id, before + (m->id > 0 ? m->id - 1 : 0), n);
    q_say(b, &c, now);
}

typedef struct { const lbt_gps *gps; const double *pts; int npts; const char *why; } feed_t;

/* Brain.tick: waypoint, offer / feed, nav, queue, watch; then lines.jsonl's row */
static int tick(lb_t *b, const lb_row *row, int mode, lb_say *out, const feed_t *feed, const lbt_reading *rd)
{
    double t = row->t, hd;
    int i, slot = -1;
    double sx = 0, sy = 0;
    if (!row->ped_ok)
        return 0;
    if (feed ? feed->gps != NULL : rd && !rd->why) {
        sx = feed ? feed->gps->dest[0] : rd->dest[0];
        sy = feed ? feed->gps->dest[1] : rd->dest[1];
        slot = ((feed ? feed->gps->flag : rd->flag) & 1) && plausible(1, sx, sy);
    }
    b->mode = mode;
    b->said_now = 0;
    b->say_out = out;
    b->t = t;
    b->pos_x = row->x;
    b->pos_y = row->y;
    b->has_pos = 1;
    b->in_vehicle = row->in_vehicle != 0;
    b->pos_z = row->z;
    if (py_hypot(row->x - b->far_cx, row->y - b->far_cy) > FAR_MOVED)
        b->far_moved = 1;
    /* the car must have moved too: a waypoint that is not where the game's line ended would make every tick here a new trip */
    if (b->far_done && b->far_moved && py_hypot(row->x - b->far_x, row->y - b->far_y) > FAR_LEFT) {
        b->far_done = b->far_said = 0;
        if (b->have_dest && b->done) {
            note(b, t, "LEFT the destination, guiding there again");
            b->gen++;
            b->have_last_say = 0;
            reset_all(b);
            b->offn = OFF_TICKS;        /* still off the line = off it from the first tick on: no arrival from across the country */
        }
    }
    waypoint(b, row, slot, sx, sy);
    if (!feed) {
        offer(b, t, rd && !rd->why ? rd : NULL);
        if (!b->pending && rd && rd->why && rd->why[0])
            snprintf(b->why, sizeof b->why, "%s", rd->why);
    } else {                                            /* Brain.line_input of a replay: feed() */
        snprintf(b->why, sizeof b->why, "%s", feed->why ? feed->why : "");
        if (feed->gps && (feed->gps->line != b->line_id || !b->have_line))
            take_line(b, feed->gps->line, feed->pts, feed->npts);
        b->pending = feed->gps != NULL;
        if (feed->gps)
            b->gps = *feed->gps;
    }
    hd = nav_bearing(row->fwd_x, row->fwd_y);
    nav_tick_(b, t, row->x, row->y, hd, b->in_vehicle);
    q_service(b, t);
    for (i = 0; i < b->skip_n; i++) {
        js_t j;
        j.p = b->out_buf; j.n = 0; j.cap = OUT_CAP;
        js_s(&j, "{\"t\": ");
        js_r(&j, b->skip_t[i], 3);
        js_fmt(&j, ", \"kind\": \"continue\", \"mid\": %d, \"state\": \"dropped\", \"reason\": \"no_rung\"}",
               b->skip_mid[i]);
        if (b->log)
            b->log(b->u, "calls", b->out_buf);
    }
    b->skip_n = 0;
    if (mode == LB_CLAIMED)
        b->claim_due = 1;
    else if (mode == LB_NOT_HELD)
        b->claim_due = 0;
    if (b->claim_due && !b->said_now && mode != LB_PAUSED)
        catch_up(b, t);                                 /* tried until something was said (off the line at the claim, ...) */
    if (b->said_now)
        b->claim_due = 0;
    if (b->new_line_id && b->new_line_id != b->lines_written) {
        b->lines_written = b->new_line_id;
        write_line(b, t);
    }
    b->quiet = b->far_done && b->far_said && (b->have_dest ? b->done : b->quiet && b->bare && t - b->bare_t < BLINK_S);
    b->say_out = NULL;
    return b->said_now;
}

int lbt_tick(lb_t *b, const lb_row *row, int feed, const lbt_reading *rd, const lbt_gps *gps, const double *pts,
             int npts, const char *why, int mode, lb_say *out)
{
    if (!feed)
        return tick(b, row, mode, out, NULL, rd);
    {
        feed_t f;
        f.gps = gps; f.pts = pts; f.npts = npts; f.why = why;
        return tick(b, row, mode, out, &f, NULL);
    }
}

int lb_tick(lb_t *b, const lb_row *row, const lb_reading *rd, int mode, lb_say *out)
{
    lbt_reading r;
    static double dummy[3];
    double *pts = (double *)(void *)b->build_pts;          /* scratch: n x 3 doubles (gl_pt) */
    int i, n = 0;
    memset(&r, 0, sizeof r);
    if (!rd)
        r.why = "";
    else if (rd->why)
        r.why = rd->why;
    else {
        r.flag = rd->have_flag ? rd->flag : 0;
        n = rd->npts < 0 ? 0 : rd->npts > N_MAX + 1 ? N_MAX + 1 : rd->npts;
        for (i = 0; i < n; i++) {
            pts[3 * i] = rd->pts[4 * i];
            pts[3 * i + 1] = rd->pts[4 * i + 1];
            pts[3 * i + 2] = rd->pts[4 * i + 2];
        }
        r.n = n;
        r.pts = n ? pts : dummy;
        r.togo = r.line_togo = rd->togo;
        r.off = rd->off;
        r.gap = rd->gap;
        for (i = 0; i < 4; i++)
            r.dest[i] = rd->dest[i];
        for (i = 0; i < 3; i++)
            r.snap[i] = rd->snap[i];
    }
    return tick(b, row, mode, out, NULL, &r);
}

int lb_replay(lb_t *b, double now, lb_say *out)
{
    check_t r;
    if (!b->have_last_say)
        return 0;
    recheck(b, &b->last, 0, &r);
    if (b->last.c.call == CALL_ARRIVED && b->have_dest && !b->done)
        r.ok = 0;                                           /* already on the way somewhere else */
    if (!r.ok) {
        const callout_t *c = &b->last.c;
        if ((c->call == CALL_PREPARE || c->call == CALL_EARLY) && b->have_ann && b->last.route_serial == b->route_serial) {
            ann(b)->done[c->mid] &= (uint8_t)~WARNED;       /* nobody heard it */
            ann(b)->spoken[c->mid] &= (uint8_t)~WARNED;
        }
        b->have_last_say = 0;
        return 0;
    }
    say_fill(b, &b->last.c, &r.ph, out);
    b->playing = 1;
    b->end = now + r.ph.dur;
    b->last.c.ph = r.ph;
    return 1;
}

void lb_busy(lb_t *b, double until)
{
    b->playing = 1;
    b->end = until;
}

/* the game's lines are held while this is 1, so never when there is nothing to say: arrived (the waypoint may stay set), or no line.
 * A call in the queue is something to say, also after the arrival or without a waypoint; but without a line for 10 s only while a
 * menu keeps it, because then it may wait for good (off the line, heading away) */
int lb_has_line(const lb_t *b)
{
    int fresh = lb_noline_s(b) <= NOLINE_FREE_S;
    return (b->have_route && b->have_dest && !b->done && fresh) || (b->waiting && (fresh || b->mode == LB_PAUSED));
}

/* the arrival was said and its waypoint is still set (or gone for a moment only): nothing to say, but the game would go on guiding there */
int lb_quiet(const lb_t *b) { return b->quiet; }

int lbt_state(const lb_t *b) { return b->waiting | b->playing << 1 | (b->done || b->finished) << 2; }

int lb_finished(const lb_t *b)
{
    return (b->finished || b->done) && !(b->playing && b->t < b->end) && !b->waiting;
}

double lb_noline_s(const lb_t *b)
{
    return b->has_good && b->in_vehicle && b->have_dest && !b->done ? b->t - b->good_t : 0.0;
}

int lb_business(lb_t *b, const void *table, size_t len) { return biz_open(&b->biz, table, len); }

void lb_reset(lb_t *b)
{
    size_t from = offsetof(struct lb, cleared_from_here);
    memset((char *)b + from, 0, sizeof *b - from);
    ann_reset(b->ann[0]);
    ann_reset(b->ann[1]);
    b->place = -1;
    b->built = -1;
    b->changed_t = -1e9;
    b->first_route = 1;
}

#define A(p, n) (((p) = NAV_MALLOC((size_t)(n) * sizeof *(p))) != NULL)
lb_t *lb_new(const void *graph, size_t graph_len, lb_log_fn log, void *u)
{
    lb_t *b = NAV_MALLOC(sizeof *b);
    int ok = 1;
    if (!b)
        return NULL;
    memset(b, 0, sizeof *b);
    b->log = log;
    b->u = u;
    if (nav_graph_init(&b->g, graph, graph_len) != 0 || !st_check())
        return NULL;
    ok &= (b->gl = gl_new(&b->g)) != NULL;
    ok &= gl_route_init(&b->rt[0]) == 0;
    ok &= gl_route_init(&b->rt[1]) == 0;
    ok &= A(b->line_pts, GL_NQ);
    ok &= A(b->line_raw, GL_NQ);
    ok &= A(b->build_pts, GL_NQ);
    ok &= A(b->tail_pts, 3);
    ok &= A(b->map, GL_NM);
    ok &= A(b->out_buf, OUT_CAP);
    ok &= A(b->ann[0], 1);
    ok &= A(b->ann[1], 1);
    if (!ok)
        return NULL;
    lb_reset(b);
    return b;
}
