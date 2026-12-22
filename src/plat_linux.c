/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* plat_linux.c -- the same program on Linux, against a fake console (tests only). */
#include "emma.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static double speed(void)              /* EMMA_SPEED: seconds of program time per real second */
{
    static double s = 0;
    if (s == 0) { const char *e = getenv("EMMA_SPEED"); s = e ? atof(e) : 1.0; if (!(s > 0)) s = 1.0; }
    return s;
}
static const char *env(const char *n, const char *d) { const char *e = getenv(n); return e && *e ? e : d; }
const char *plat_host(void) { return env("EMMA_HOST", "127.0.0.1"); }
int plat_port(void) { return atoi(env("EMMA_PORT", "744")); }
int plat_ctrl_port(void) { return atoi(env("EMMA_CTRL_PORT", "7447")); }
const char *plat_dir(void) { return env("EMMA_DIR", "emma-data"); }
const char *plat_gamedir(void) { return env("EMMA_GAMEDIR", "game"); }
void plat_notify(const char *msg) { (void)msg; }
int plat_stdout(void) { return 1; }
double plat_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return ((double)t.tv_sec + (double)t.tv_nsec * 1e-9) * speed();
}
double plat_wall(void)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}
void plat_sleep(double s)
{
    struct timespec t;
    if (!(s > 0)) return;
    s /= speed();
    t.tv_sec = (time_t)s;
    t.tv_nsec = (long)((s - (double)t.tv_sec) * 1e9);
    nanosleep(&t, NULL);               /* a signal cuts it short: the loops re-check their flags */
}
