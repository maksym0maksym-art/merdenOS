#ifndef MERDEN_DEB_H
#define MERDEN_DEB_H

#include <stdint.h>

/* Розпаковка .deb у памʼяті: ar -> data.tar.{gz,xz,(без стиснення)} -> записи tar.
 * Не підтримується: zstd і bzip2 (для них зберіть образ на ПК: tools/debroot/debroot.py).
 * Помилки - від'ємні DEB_E_*. */

#define DEB_E_FORMAT   (-1)    /* не .deb або пошкоджений ar/tar */
#define DEB_E_UNSUP    (-2)    /* стиснення data.tar не підтримується (zstd/bzip2) */
#define DEB_E_DATA     (-3)    /* пошкоджені стиснуті дані */
#define DEB_E_NOMEM    (-4)
#define DEB_E_SINK     (-5)    /* приймач відмовив */

typedef struct {
    /* path - відносний, без початкового "./" чи "/", без хвостового "/". Повертають 0 або < 0 (зупинити розпаковку). */
    int (*dir)(void *ctx, const char *path, uint32_t mode);
    int (*file)(void *ctx, const char *path, const uint8_t *data, uint32_t size, uint32_t mode);
    int (*link)(void *ctx, const char *path, const char *target);     /* символічне посилання; може бути NULL */
} deb_sink_t;

typedef struct {
    uint32_t files, dirs, links;
    uint32_t bytes;              /* сумарний розмір файлів */
    char     compression[8];     /* "gz", "xz", "tar" */
} deb_stats_t;

int deb_unpack(const uint8_t *deb, uint32_t size, const deb_sink_t *sink, void *ctx, deb_stats_t *st);
const char *deb_strerror(int rc);

/* нижчий рівень (для тестів) */
int deb_inflate(const uint8_t *src, uint32_t n, uint8_t *dst, uint32_t cap);   /* сирий deflate -> розмір або < 0 */
int deb_gunzip(const uint8_t *src, uint32_t n, uint8_t *dst, uint32_t cap);
int deb_unxz(const uint8_t *src, uint32_t n, uint8_t *dst, uint32_t cap);
int deb_xz_size(const uint8_t *src, uint32_t n, uint32_t *out_size);            /* розмір після розпаковки з індексу xz */
int deb_gz_size(const uint8_t *src, uint32_t n, uint32_t *out_size);

#endif
