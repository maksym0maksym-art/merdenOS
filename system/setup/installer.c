/*
 * Рушій встановлення MerdenOS (див. installer.h). Працює поверх blockdev_t, тому однаково
 * ставить систему на IDE-диск, USB-флешку, а згодом — на AHCI/NVMe, коли з'являться драйвери.
 *
 * Порядок кроків свідомо такий, щоб обірване встановлення (витягнули флешку, зникло живлення)
 * не залишало диск, який ПРИТВОРЮЄТЬСЯ завантажувальним: boot-код у MBR пишеться ОСТАННІМ.
 */
#include <stdint.h>
#include "installer.h"
#include "../../kernel/headers/fat32.h"
#include "../../kernel/headers/fat32_mkfs.h"

#define SECT            512u
#define COPY_CHUNK      (128u * 1024u)
#define PART_TYPE_FAT32_LBA  0x0C
#define PART_TYPE_ESP        0xEF

static int g_fat_err;

static void m_set(void *d, uint8_t c, uint32_t n) { uint8_t *a = d; while (n--) *a++ = c; }
static void m_cpy(void *d, const void *s, uint32_t n) { uint8_t *a = d; const uint8_t *b = s; while (n--) *a++ = *b++; }
static void le32w(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

const char *installer_strerror(int c) {
    switch (c) {
    case INST_OK:        return "ok";
    case INST_E_IO:      return "disk I/O error";
    case INST_E_SIZE:    return "disk is too small";
    case INST_E_SECTOR:  return "only 512-byte sectors are supported";
    case INST_E_FS:      return "file system error";
    case INST_E_PAYLOAD: return "this build has no kernel image or GRUB";
    case INST_E_VERIFY:  return "verification failed (data read back differs)";
    case INST_E_RO:      return "disk is write-protected";
    }
    return "unknown error";
}

int installer_fat_error(void) { return g_fat_err; }

/* ---------- "вікно" на розділ: FAT-драйвер бачить том з LBA 0 ---------- */
typedef struct { blockdev_t *base; uint32_t off; } part_ctx_t;
static part_ctx_t pctx;

static int part_read(void *c, uint32_t lba, uint32_t n, void *b) {
    part_ctx_t *p = c; return p->base->read(p->base->ctx, p->off + lba, n, b);
}
static int part_write(void *c, uint32_t lba, uint32_t n, const void *b) {
    part_ctx_t *p = c; return p->base->write(p->base->ctx, p->off + lba, n, b);
}
static int part_flush(void *c) {
    part_ctx_t *p = c; return p->base->flush ? p->base->flush(p->base->ctx) : 0;
}

/* ---------- службові ---------- */
static uint8_t zbuf[32768];

static int write_zeros(blockdev_t *bd, uint32_t lba, uint32_t count) {
    m_set(zbuf, 0, sizeof zbuf);
    uint32_t chunk = sizeof zbuf / SECT;
    while (count) {
        uint32_t n = count < chunk ? count : chunk;
        if (bd->write(bd->ctx, lba, n, zbuf)) return INST_E_IO;
        lba += n; count -= n;
    }
    return INST_OK;
}

static void chs(uint32_t lba, uint8_t out[3]) {
    uint32_t c = lba / (255u * 63u);
    if (c > 1023u) { out[0] = 0xFE; out[1] = 0xFF; out[2] = 0xFF; return; }
    uint32_t h = (lba / 63u) % 255u, s = lba % 63u + 1u;
    out[0] = (uint8_t)h;
    out[1] = (uint8_t)(s | ((c >> 2) & 0xC0u));
    out[2] = (uint8_t)c;
}

/* boot_code може бути NULL — тоді в MBR лише таблиця розділів (проміжний стан під час встановлення) */
static void mbr_build(uint8_t *s, const uint8_t *boot_code, uint32_t sig,
                      uint32_t pstart, uint32_t psize, uint8_t ptype)
{
    m_set(s, 0, SECT);
    if (boot_code) m_cpy(s, boot_code, 440);
    le32w(s + 440, sig);
    uint8_t *e = s + 446;
    e[0] = 0x80;                                  /* active: старі BIOS без цього не завантажують із USB-HDD */
    chs(pstart, e + 1);
    e[4] = ptype;
    chs(pstart + psize - 1u, e + 5);
    le32w(e + 8, pstart);
    le32w(e + 12, psize);
    s[510] = 0x55; s[511] = 0xAA;
}

static void report(install_progress_fn pr, void *arg, const char *step, int pct) {
    if (pr) pr(arg, step, pct);
}

/* ---------- файли ---------- */
static int put_file(fat_vol_t *v, const char *path, const uint8_t *data, uint32_t size,
                    install_progress_fn pr, void *arg, const char *step, int p0, int p1)
{
    fat_file_t f;
    int rc = fat_open(v, path, 1, &f);
    if (rc) return rc;
    uint32_t off = 0;
    while (off < size) {
        uint32_t n = size - off;
        if (n > COPY_CHUNK) n = COPY_CHUNK;
        int w = fat_fwrite(&f, off, data + off, n);
        if (w < 0) { fat_fclose(&f); return w; }
        if ((uint32_t)w != n) { fat_fclose(&f); return FAT_E_NOSPC; }
        off += n;
        report(pr, arg, step, p0 + (int)((((off >> 10) * (uint32_t)(p1 - p0)) / ((size >> 10) + 1u))));   /* 32-біт: у ядрі нема __udivdi3 */
    }
    return fat_fclose(&f);
}

static uint8_t vbuf[32768];

/* внутрішній маркер розбіжності: додатний, щоб не збігатися з жодним FAT_E_* (вони від'ємні) */
#define VERIFY_MISMATCH  0x7001

static int verify_file(fat_vol_t *v, const char *path, const uint8_t *data, uint32_t size) {
    fat_file_t f;
    int rc = fat_open(v, path, 0, &f);
    if (rc) return rc;
    uint32_t off = 0;
    while (off < size) {
        uint32_t n = size - off;
        if (n > sizeof vbuf) n = sizeof vbuf;
        int r = fat_fread(&f, off, vbuf, n);
        if (r < 0) { fat_fclose(&f); return r; }
        if ((uint32_t)r != n) { fat_fclose(&f); return FAT_E_IO; }
        for (uint32_t i = 0; i < n; i++)
            if (vbuf[i] != data[off + i]) { fat_fclose(&f); return VERIFY_MISMATCH; }
        off += n;
    }
    fat_fclose(&f);
    return 0;
}

#define FSTEP(expr) do { int _r = (expr); if (_r) { g_fat_err = _r; return (_r == VERIFY_MISMATCH) ? INST_E_VERIFY : INST_E_FS; } } while (0)

static fat_vol_t vol;      /* ~32 КіБ кешу — в .bss, не на стеку */

int installer_run(blockdev_t *bd, int removable, const install_payload_t *p,
                  install_progress_fn pr, void *arg)
{
    g_fat_err = 0;
    if (!bd || !bd->read || !bd->write || !p) return INST_E_IO;
    if (bd->block_size != SECT) return INST_E_SECTOR;
    if (bd->read_only) return INST_E_RO;
    if (!p->kernel || !p->kernel_size || !p->grub_cfg || !p->grub_cfg_size ||
        !p->bios_boot || p->bios_boot_size < 440 || !p->bios_core || p->bios_core_size < SECT)
        return INST_E_PAYLOAD;

    uint32_t core_secs = (p->bios_core_size + SECT - 1u) / SECT;
    if (core_secs > INST_PART_START - 1u) return INST_E_SIZE;          /* не влізе в проміжок до розділу */
    if (bd->block_count < (uint32_t)INST_MIN_MB * 2048u) return INST_E_SIZE;

    /* розділ: від 1 МіБ до кінця диска мінус хвіст, кратний 1 МіБ */
    uint32_t pstart = INST_PART_START;
    uint32_t avail  = bd->block_count - pstart - INST_TAIL_WIPE;
    uint32_t psize  = avail & ~(2048u - 1u);
    uint8_t  ptype  = removable ? PART_TYPE_FAT32_LBA : PART_TYPE_ESP;
    uint8_t  mbr[SECT];

    /* ---- 1. підготовка: чистимо проміжок під core.img і хвіст диска, пишемо MBR БЕЗ boot-коду ---- */
    report(pr, arg, "Preparing disk", 1);
    if (write_zeros(bd, 1, pstart - 1u)) return INST_E_IO;
    if (write_zeros(bd, bd->block_count - INST_TAIL_WIPE, INST_TAIL_WIPE)) return INST_E_IO;
    mbr_build(mbr, 0, p->disk_sig, pstart, psize, ptype);
    if (bd->write(bd->ctx, 0, 1, mbr)) return INST_E_IO;

    /* ---- 2. FAT32 на розділі ---- */
    report(pr, arg, "Formatting FAT32", 5);
    pctx.base = bd; pctx.off = pstart;
    blockdev_t win;
    win.ctx = &pctx; win.block_size = SECT; win.block_count = psize;
    win.read = part_read; win.write = part_write; win.flush = part_flush; win.read_only = 0;

    int rc = fat_format(&win, pstart, psize, p->label ? p->label : "MERDENOS", p->disk_sig ^ 0x4D455244u);
    if (rc == FAT_E_IO) return INST_E_IO;
    if (rc == FAT_E_INVAL) return INST_E_SIZE;
    if (rc) { g_fat_err = rc; return INST_E_FS; }

    FSTEP(fat_mount(&vol, &win, -1, 0));

    /* ---- 3. файли ---- */
    report(pr, arg, "Creating directories", 10);
    FSTEP(fat_mkdir(&vol, "/boot"));
    FSTEP(fat_mkdir(&vol, "/boot/grub"));

    FSTEP(put_file(&vol, "/boot/kernel.bin", p->kernel, p->kernel_size, pr, arg, "Copying kernel", 10, 85));
    FSTEP(put_file(&vol, "/boot/grub/grub.cfg", p->grub_cfg, p->grub_cfg_size, pr, arg, "Writing grub.cfg", 85, 86));

    if (p->efi && p->efi_size) {
        report(pr, arg, "Installing UEFI loader", 86);
        FSTEP(fat_mkdir(&vol, "/EFI"));
        FSTEP(fat_mkdir(&vol, "/EFI/BOOT"));
        FSTEP(put_file(&vol, "/EFI/BOOT/BOOTX64.EFI", p->efi, p->efi_size, pr, arg, "Installing UEFI loader", 86, 88));
    }
    FSTEP(fat_flush(&vol));

    /* ---- 4. перечитуємо і порівнюємо ---- */
    report(pr, arg, "Verifying", 88);
    FSTEP(verify_file(&vol, "/boot/kernel.bin", p->kernel, p->kernel_size));
    FSTEP(verify_file(&vol, "/boot/grub/grub.cfg", p->grub_cfg, p->grub_cfg_size));
    if (p->efi && p->efi_size)
        FSTEP(verify_file(&vol, "/EFI/BOOT/BOOTX64.EFI", p->efi, p->efi_size));

    /* ---- 5. завантажувач: спочатку core.img, потім MBR з boot-кодом — диск стає завантажувальним ---- */
    report(pr, arg, "Writing bootloader", 94);
    {
        static uint8_t last[SECT];
        uint32_t full = p->bios_core_size / SECT;
        if (full && bd->write(bd->ctx, 1, full, p->bios_core)) return INST_E_IO;
        if (p->bios_core_size % SECT) {
            m_set(last, 0, SECT);
            m_cpy(last, p->bios_core + (uint64_t)full * SECT, p->bios_core_size % SECT);
            if (bd->write(bd->ctx, 1 + full, 1, last)) return INST_E_IO;
        }
    }
    mbr_build(mbr, p->bios_boot, p->disk_sig, pstart, psize, ptype);
    if (bd->write(bd->ctx, 0, 1, mbr)) return INST_E_IO;
    if (bd->flush && bd->flush(bd->ctx)) return INST_E_IO;

    report(pr, arg, "Done", 100);
    return INST_OK;
}

int installer_is_live_medium(blockdev_t *bd) {
    static uint8_t b[4096];
    if (!bd || !bd->read || bd->block_size == 0 || bd->block_size > sizeof b) return 0;
    if (32768u % bd->block_size) return 0;
    if (bd->read(bd->ctx, 32768u / bd->block_size, 1, b)) return 0;
    /* ISO9660 Primary Volume Descriptor: тип 1, "CD001", версія 1 */
    return b[0] == 0x01 && b[1] == 'C' && b[2] == 'D' && b[3] == '0' && b[4] == '0' && b[5] == '1';
}
