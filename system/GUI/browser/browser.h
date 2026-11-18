#ifndef BROWSER_H
#define BROWSER_H

#include "../gui.h"

/* Браузер MerdenOS: HTML + CSS + мінімальний JS (див. web.h).
 * url: "about:home", "usb0:/index.html", "hd0:/a/b.html", ім'я файлу з RAM-диска, або http(s):// (потрібна мережа). */
gui_window_t *gui_browser_open(const char *url);

/* Вбудовані сторінки about:xxx (NULL, якщо нема). Файл browser_pages.c генерується з pages/*.html. */
const char *browser_builtin_page(const char *name);

/*
 * Підключення мережі: реалізуйте цю функцію (у браузері вона слабка — повертає -1).
 * Має завантажити ресурс за http:// або https:// у buf (до cap байт) і повернути довжину, або <0 при помилці.
 */
int net_http_get(const char *url, char *buf, int cap);

#endif
