/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* plat_ps5.c -- the console: notifications, clock, fixed paths and ports. No kernel_* calls. */
#include "emma.h"
#include <stdio.h>
#include <time.h>

struct notify_req { char u[45]; char msg[3075]; };                    /* shared/gta6probe.h */
int sceKernelSendNotificationRequest(int, struct notify_req *, unsigned long, int);

const char *plat_host(void) { return "127.0.0.1"; }
int plat_port(void) { return 744; }
int plat_ctrl_port(void) { return 7447; }
const char *plat_dir(void) { return "/data/gta6gps/emma"; }
const char *plat_gamedir(void) { return "/mnt/sandbox/pfsmnt/" TITLE_ID "-app0"; }   /* there while the game runs */
int plat_stdout(void) { return 0; }                                    /* the loader's socket may never be read: it could block */
void plat_notify(const char *msg)
{
    static struct notify_req r;
    memset(&r, 0, sizeof r);
    snprintf(r.msg, sizeof r.msg, "%s", msg);
    sceKernelSendNotificationRequest(0, &r, sizeof r, 0);
}
double plat_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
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
    t.tv_sec = (time_t)s;
    t.tv_nsec = (long)((s - (double)t.tv_sec) * 1e9);
    nanosleep(&t, NULL);
}
