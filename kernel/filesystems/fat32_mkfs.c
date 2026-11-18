/*
 * FAT32 mkfs для MerdenOS. Без libc, без malloc: один статичний буфер нулів (32 КіБ).
 * Хост-тест: test/run_installer_tests.sh (результат перевіряє незалежний fatcheck.py).
 */
#include <stdint.h>
#include "../headers/fat32.h"
#include "../headers/fat32_mkfs.h"

#define MKFS_RESERVED_MIN  32u
#define MKFS_NFATS         2u
#define MKFS_MIN_CLUSTERS  65525u           /* нижче цього "FAT32" — уже FAT16 за правилами Microsoft */
#define MKFS_ZBUF          32768u

static uint8_t zbuf[MKFS_ZBUF];

static void z_set(void *d, uint8_t c, uint32_t n) {
    uint8_t *a = (uint8_t *)d;
    while (n--) *a++ = c;
}
static void z_cpy(void *d, const void *s, uint32_t n) {
    uint8_t *a = (uint8_t *)d; const uint8_t *b = (const uint8_t *)s;
    while (n--) *a++ = *b++;
}
static void p16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void p32(uint8_t *p, uint32_t v) { p16(p, v); p16(p + 2, v >> 16); }

/* записати count секторів нулів починаючи з lba (відносно початку bd) */
static int write_zeros(blockdev_t *bd, uint32_t lba, uint32_t count) {
    uint32_t chunk = MKFS_ZBUF / bd->block_size;
    z_set(zbuf, 0, MKFS_ZBUF);
    while (count) {
        uint32_t n = count < chunk ? count : chunk;
        if (bd->write(bd->ctx, lba, n, zbuf)) return FAT_E_IO;
        lba += n; count -= n;
    }
    return FAT_OK;
}

/* кластер у байтах за таблицею Microsoft для FAT32 */
static uint32_t pick_cluster_bytes(uint64_t vol_bytes) {
    if (vol_bytes <= (260ull << 20)) return 512;
    if (vol_bytes <= (8ull << 30))   return 4096;
    if (vol_bytes <= (16ull << 30))  return 8192;
    if (vol_bytes <= (32ull << 30))  return 16384;
    return 32768;
}

static void fix_label(const char *label, uint8_t out[11]) {
    z_set(out, ' ', 11);
    if (!label) return;
    for (int i = 0; i < 11 && label[i]; i++) {
        uint8_t c = (uint8_t)label[i];
        if (c >= 'a' && c <= 'z') c = (uint8_t)(c - 32);
        if (c < 0x20 || c > 0x7E) c = '_';
        switch (c) {                       /* заборонені в короткому імені */
        case '"': case '*': case '+': case ',': case '.': case '/': case ':': case ';':
        case '<': case '=': case '>': case '?': case '[': case '\\': case ']': case '|':
            c = '_';
        }
        out[i] = c;
    }
}

int fat_format(blockdev_t *bd, uint32_t hidden_sectors, uint32_t total_sectors,
               const char *label, uint32_t serial)
{
    if (!bd || !bd->write) return FAT_E_INVAL;
    if (bd->read_only) return FAT_E_RO;
    uint32_t bps = bd->block_size;
    if (bps < 512 || bps > 4096 || (bps & (bps - 1))) return FAT_E_INVAL;
    if (total_sectors < 64 || total_sectors > bd->block_count) return FAT_E_INVAL;

    /* --- геометрія --- */
    uint32_t spc = pick_cluster_bytes((uint64_t)total_sectors * bps) / bps;
    if (spc == 0) spc = 1;
    uint32_t reserved = MKFS_RESERVED_MIN;

    uint32_t fat_sz = 0, clusters = 0;
    for (;;) {
        /* формула з специфікації Microsoft (FAT32): (256*spc + nfats)/2 для сектора 512 Б, тобто
         * (bps/2*spc + nfats)/2 в загальному випадку. Трохи завищує FAT, але ніколи не занижує. */
        uint32_t t1 = total_sectors - reserved;
        uint32_t t2 = ((bps / 2u) * spc + MKFS_NFATS) / 2u;
        fat_sz = (t1 + t2 - 1u) / t2;
        clusters = (total_sectors - reserved - MKFS_NFATS * fat_sz) / spc;
        if (clusters >= MKFS_MIN_CLUSTERS || spc == 1) break;
        spc >>= 1;                          /* том малий — беремо менший кластер */
    }
    if (clusters < MKFS_MIN_CLUSTERS || clusters > 0x0FFFFFF0u) return FAT_E_INVAL;

    /* початок даних — на межі 4 КіБ (флешкам і 4Kn-дискам це важливо) */
    uint32_t align = 4096u / bps; if (align == 0) align = 1;
    while ((reserved + MKFS_NFATS * fat_sz) % align) reserved++;
    clusters = (total_sectors - reserved - MKFS_NFATS * fat_sz) / spc;
    if (clusters < MKFS_MIN_CLUSTERS) return FAT_E_INVAL;

    uint32_t data_start = reserved + MKFS_NFATS * fat_sz;
    uint32_t root_cluster = 2;

    /* --- boot sector --- */
    static uint8_t sec[4096], fsi[4096], sig[4096];
    z_set(sec, 0, bps); z_set(fsi, 0, bps); z_set(sig, 0, bps);

    sec[0] = 0xEB; sec[1] = 0x58; sec[2] = 0x90;
    z_cpy(sec + 3, "MERDENOS", 8);
    p16(sec + 11, bps);
    sec[13] = (uint8_t)spc;
    p16(sec + 14, reserved);
    sec[16] = (uint8_t)MKFS_NFATS;
    p16(sec + 17, 0);                       /* root entries: у FAT32 нема */
    p16(sec + 19, 0);                       /* total16 */
    sec[21] = 0xF8;                         /* media: fixed disk */
    p16(sec + 22, 0);                       /* fat16 size */
    p16(sec + 24, 63);                      /* sectors/track */
    p16(sec + 26, 255);                     /* heads */
    p32(sec + 28, hidden_sectors);
    p32(sec + 32, total_sectors);
    p32(sec + 36, fat_sz);
    p16(sec + 40, 0);                       /* flags: дзеркалення FAT увімкнено */
    p16(sec + 42, 0);                       /* версія 0.0 */
    p32(sec + 44, root_cluster);
    p16(sec + 48, 1);                       /* FSInfo */
    p16(sec + 50, 6);                       /* резервна копія boot sector */
    sec[64] = 0x80;
    sec[66] = 0x29;
    p32(sec + 67, serial);
    fix_label(label, sec + 71);
    z_cpy(sec + 82, "FAT32   ", 8);
    sec[510] = 0x55; sec[511] = 0xAA;
    if (bps > 512) { sec[bps - 2] = 0x55; sec[bps - 1] = 0xAA; }

    /* --- FSInfo --- */
    p32(fsi + 0, 0x41615252u);
    p32(fsi + 484, 0x61417272u);
    p32(fsi + 488, clusters - 1u);          /* кластер 2 — корінь */
    p32(fsi + 492, 3);
    p32(fsi + 508, 0xAA550000u);

    /* --- сектор-"підпис" (2 і резервний 8) --- */
    sig[510] = 0x55; sig[511] = 0xAA;
    if (bps > 512) { sig[bps - 2] = 0x55; sig[bps - 1] = 0xAA; }

    /* --- зарезервована область: нулі, потім метадані --- */
    int rc = write_zeros(bd, 0, reserved);
    if (rc) return rc;
    if (bd->write(bd->ctx, 0, 1, sec) || bd->write(bd->ctx, 1, 1, fsi) || bd->write(bd->ctx, 2, 1, sig) ||
        bd->write(bd->ctx, 6, 1, sec) || bd->write(bd->ctx, 7, 1, fsi) || bd->write(bd->ctx, 8, 1, sig))
        return FAT_E_IO;

    /* --- FAT'и --- */
    for (uint32_t k = 0; k < MKFS_NFATS; k++) {
        uint32_t base = reserved + k * fat_sz;
        rc = write_zeros(bd, base, fat_sz);
        if (rc) return rc;
        z_set(sec, 0, bps);
        p32(sec + 0, 0x0FFFFFF8u);          /* FAT[0] = media */
        p32(sec + 4, 0x0FFFFFFFu);          /* FAT[1] = EOC */
        p32(sec + 8, 0x0FFFFFFFu);          /* FAT[2] = корінь, один кластер */
        if (bd->write(bd->ctx, base, 1, sec)) return FAT_E_IO;
    }

    /* --- корінь: порожній кластер + запис мітки тому --- */
    rc = write_zeros(bd, data_start, spc);
    if (rc) return rc;
    if (label && label[0]) {
        z_set(sec, 0, bps);
        fix_label(label, sec);
        sec[11] = 0x08;                     /* ATTR_VOLUME_ID */
        if (bd->write(bd->ctx, data_start, 1, sec)) return FAT_E_IO;
    }

    if (bd->flush && bd->flush(bd->ctx)) return FAT_E_IO;
    return FAT_OK;
}
