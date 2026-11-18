/* Хост-тест рушія MerdenOS: розбирає HTML-файл і, якщо зависає, друкує стек.
 * Збірка (з кореня проєкту):   sh webtest/build.sh
 * Запуск:                      ./webtest/webtest page.html [ширина] [секунд]            */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <signal.h>
#include <unistd.h>
#include <execinfo.h>
#include <time.h>
#include "web.h"

const uint8_t font8x18[256][18] = {{0}};
void *web_raw_alloc(uint32_t n) { return malloc(n); }
void  web_raw_free(void *p)     { free(p); }

static const char *stage = "start";
static void on_alarm(int sig) {
    (void)sig;
    void *bt[48];
    int n = backtrace(bt, 48);
    fprintf(stderr, "\n*** ЗАВИСАННЯ на етапі '%s'. Стек:\n", stage);
    backtrace_symbols_fd(bt, n, 2);
    _exit(3);
}

static int h_fetch(void *u, const char *url, char *buf, int cap) { (void)u; (void)buf; (void)cap; fprintf(stderr, "[fetch] %s -> (пропущено)\n", url); return -1; }
static void h_alert(void *u, const char *m) { (void)u; fprintf(stderr, "[alert] %s\n", m); }
static void h_log(void *u, int lvl, const char *m) { (void)u; fprintf(stderr, "[log %d] %s\n", lvl, m); }
static uint32_t h_now(void *u) { (void)u; struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint32_t)(t.tv_sec * 1000u + t.tv_nsec / 1000000u); }
static uint32_t *h_img(void *u, const char *url, int *w, int *h) { (void)u; (void)w; (void)h; fprintf(stderr, "[image] %s -> (пропущено)\n", url); return 0; }

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s page.html [width] [seconds]\n", argv[0]); return 2; }
    int width = argc > 2 ? atoi(argv[2]) : 1000;
    int secs  = argc > 3 ? atoi(argv[3]) : 10;
    FILE *f = fopen(argv[1], "rb"); if (!f) { perror("open"); return 2; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *buf = malloc(n + 1); if (fread(buf, 1, n, f) != (size_t)n) return 2; buf[n] = 0; fclose(f);

    signal(SIGALRM, on_alarm); alarm(secs);
    webhost_t host = { h_fetch, h_alert, h_log, h_now, 0, h_img };
    stage = "wpage_new";  wpage *pg = wpage_new(&host);
    stage = "wpage_load (HTML + CSS + JS + layout)";
    uint32_t t0 = h_now(0);
    wpage_load(pg, buf, (int)n, "https://demerden.cc/");
    fprintf(stderr, "wpage_load: %u ms\n", h_now(0) - t0);
    stage = "wpage_layout"; t0 = h_now(0);
    wpage_layout(pg, width);
    fprintf(stderr, "wpage_layout: %u ms, doc_h=%d\n", h_now(0) - t0, pg->doc_h);
    stage = "wpage_tick"; for (int i = 0; i < 50; i++) wpage_tick(pg);
    fprintf(stderr, "OK: без зависання\n");
    return 0;
}