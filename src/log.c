/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Tenno6 */
/* log.c -- run directory and log files (SPEC-9 7). Nothing here can stop the program: every error is ignored. */
#include "emma.h"
#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#define KEEP_RUNS 10
static const char *const FN[LF_N] = { "ticks.jsonl", "lines.jsonl", "calls.jsonl", "holds.jsonl" };
static FILE *txt, *lf[LF_N];
static double last_flush;

static int cmp_num(const void *a, const void *b)
{
    long x = *(const long *)a, y = *(const long *)b;
    return x < y ? -1 : x > y;
}

/* delete the oldest runs: only directories with an all-digit name, only our own file names inside */
static void prune(const char *logs)
{
    static long id[512];
    int n = 0, i, k;
    struct dirent *e;
    char p[600];
    DIR *d = opendir(logs);
    if (!d) return;
    while ((e = readdir(d)) && n < 512) {
        char *end;
        long v = strtol(e->d_name, &end, 10);
        if (v > 0 && !*end) id[n++] = v;
    }
    closedir(d);
    qsort(id, (size_t)n, sizeof id[0], cmp_num);
    for (i = 0; i < n - KEEP_RUNS; i++) {
        snprintf(p, sizeof p, "%s/%ld/log.txt", logs, id[i]);
        unlink(p);
        for (k = 0; k < LF_N; k++) { snprintf(p, sizeof p, "%s/%ld/%s", logs, id[i], FN[k]); unlink(p); }
        snprintf(p, sizeof p, "%s/%ld", logs, id[i]);
        rmdir(p);
    }
}

int log_open(const char *dir)
{
    char logs[400], run[460], p[540];
    int i;
    long id = (long)plat_wall();
    snprintf(logs, sizeof logs, "%s/logs", dir);
    mkdir(logs, 0777);
    for (i = 0; i < 20; i++, id++) {
        snprintf(run, sizeof run, "%s/%ld", logs, id);
        if (mkdir(run, 0777) == 0) break;
    }
    if (i == 20) return -1;
    snprintf(p, sizeof p, "%s/log.txt", run);
    txt = fopen(p, "w");
    for (i = 0; i < LF_N; i++) { snprintf(p, sizeof p, "%s/%s", run, FN[i]); lf[i] = fopen(p, "w"); }
    prune(logs);
    return txt ? 0 : -1;
}

void log_close(void)
{
    int i;
    if (txt) fclose(txt);
    txt = NULL;
    for (i = 0; i < LF_N; i++) { if (lf[i]) fclose(lf[i]); lf[i] = NULL; }
}

static void flush_all(void)
{
    int i;
    if (txt) { fflush(txt); clearerr(txt); }
    for (i = 0; i < LF_N; i++) if (lf[i]) { fflush(lf[i]); clearerr(lf[i]); }
}

void log_tick(double now)
{
    if (now - last_flush < 1.0) return;
    last_flush = now;
    flush_all();
}

void logf_(const char *fmt, ...)
{
    static char b[4096];
    va_list ap;
    double t = S.t0 > 0 ? plat_now() - S.t0 : 0;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (txt) fprintf(txt, "t=%8.2f %s\n", t, b);
    if (plat_stdout()) { printf("t=%8.2f %s\n", t, b); fflush(stdout); }
}

void log_line(int f, const char *line)
{
    if (f < 0 || f >= LF_N || !lf[f]) return;
    fputs(line, lf[f]);
    if (!*line || line[strlen(line) - 1] != '\n') fputc('\n', lf[f]);
}

size_t json_str(char *o, size_t cap, const char *s)
{
    size_t n = 0;
    if (cap < 3) return 0;
    o[n++] = '"';
    for (; *s && n + 8 < cap; s++) {
        unsigned char ch = (unsigned char)*s;
        if (ch == '"' || ch == '\\') { o[n++] = '\\'; o[n++] = (char)ch; }
        else if (ch < 32) n += (size_t)snprintf(o + n, cap - n, "\\u%04x", ch);
        else o[n++] = (char)ch;
    }
    o[n++] = '"';
    o[n] = 0;
    return n;
}
