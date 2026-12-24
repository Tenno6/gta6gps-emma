/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* linebrain_test.h -- what the parity harness (harness/linetest.c) needs beyond the host API: readings in double (a 7r-1
 * recording's projected togo / off) and nav8's feed() path (a replayed line run). */
#ifndef LINEBRAIN_TEST_H
#define LINEBRAIN_TEST_H
#include "linebrain.h"

typedef struct {
    const char *why;                    /* NULL = a reading is present */
    uint32_t flag;
    int n;                              /* points */
    const double *pts;                  /* n x {x,y,z} */
    double togo, line_togo, off, gap, dest[4], snap[3];
} lbt_reading;

typedef struct { uint32_t flag; int n, line; double togo, off, gap, dest[2]; } lbt_gps;

/* feed = 0: the live path (accept, D1) with *rd. feed = 1: gps (NULL = none) as recorded, pts its line (n x 3, only
 * needed for a new line id), why its gps_why. */
int lbt_tick(lb_t *b, const lb_row *row, int feed, const lbt_reading *rd, const lbt_gps *gps, const double *pts,
             int npts, const char *why, int mode, lb_say *out);
int lbt_state(const lb_t *b);           /* 1: a call is in the queue, 2: one is playing, 4: arrived or destination cleared */

#endif
