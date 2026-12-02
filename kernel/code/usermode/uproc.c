/* Процес, ELF32-завантажувач і шар сумісності з Linux i386 (int 0x80).
 *
 * Підтримується: статичні ELF32 (ET_EXEC, i386) - напр. `gcc -m32 -static`. Динамічні (PT_INTERP) - поки ні.
 * Syscall'и - підмножина, якої вистачає статичному glibc/musl + власні 0x1001..0x1004 (фреймбуфер, клавіатура).
 * Один процес одночасно, без планувальника: exec блокує шел до exit().
 */
#include <stdint.h>
#include <stddef.h>
#include "../../headers/usermode.h"
#include "../../headers/um_internal.h"
#include "../../headers/memory.h"
#include "../../headers/bootmod.h"
#include "../../headers/ram_files.h"
#include "../../headers/framebuffer.h"
#include "../../../system/shell/graphic/console.h"

/* вбудовані тестові ELF (uembed.c, згенеровано з tests/hello.c і tests/fault.c) */
extern const uint8_t  um_hello_elf[];
extern const uint32_t um_hello_elf_size;
extern const uint8_t  um_fault_elf[];
extern const uint32_t um_fault_elf_size;

#define E_PERM     1
#define E_NOENT    2
#define E_BADF     9
#define E_AGAIN   11
#define E_NOMEM   12
#define E_ACCES   13
#define E_FAULT   14
#define E_NODEV   19
#define E_INVAL   22
#define E_NOTTY   25
#define E_SPIPE   29
#define E_NOSYS   38

#define FD_NONE 0
#define FD_CON  1
#define FD_MEM  2
#define UM_MAXFD 32

typedef struct {
    uint8_t         type;
    const uint8_t  *data;
    uint32_t        size, pos;
} um_fd_t;

typedef struct {
    um_as_t  *as;
    uint32_t  brk_base, brk_cur, brk_mapped, mmap_next;
    um_fd_t   fd[UM_MAXFD];
    int       fb_used;
} um_proc_t;

static um_proc_t *cur;

#define ERR(e) ((uint32_t)(-(int32_t)(e)))

/* ------------------------------------------------------------------ дрібниці */

static uint32_t um_strlen(const char *s) { uint32_t n = 0; while (s[n]) n++; return n; }
static int um_streq(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static inline uint8_t um_inb(uint16_t p)
{
    uint8_t v;
    __asm__ volatile ("inb %1, %0" : "=a"(v) : "Nd"(p));
    return v;
}

static inline void um_outb(uint16_t p, uint8_t v)
{
    __asm__ volatile ("outb %0, %1" : : "a"(v), "Nd"(p));
}

/* ------------------------------------------------------------------ час (TSC, калібрується по PIT ch.2) */

static uint32_t tsc_per_ms;
static uint64_t tsc_start;

static inline uint64_t um_rdtsc(void)
{
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

static void um_time_init(void)
{
    if (tsc_per_ms)
        return;

    uint8_t p = um_inb(0x61);
    um_outb(0x61, (uint8_t)((p & ~0x02) | 0x01));      /* gate ch.2 увімкнено, динамік вимкнено */
    um_outb(0x43, 0xB0);                               /* ch.2, lo/hi, mode 0 */
    um_outb(0x42, 0x9C);                               /* 11932 тіків = 10 мс */
    um_outb(0x42, 0x2E);

    uint64_t t0 = um_rdtsc();
    uint32_t guard = 0;
    while (!(um_inb(0x61) & 0x20) && ++guard < 100000000u)
        ;
    uint64_t t1 = um_rdtsc();
    um_outb(0x61, p);

    uint64_t per_ms = (t1 - t0) / 10;
    if (per_ms < 100000u || per_ms > 10000000u)
        per_ms = 2000000u;                             /* калібрування не вдалось - вважаємо 2 ГГц */
    tsc_per_ms = (uint32_t)per_ms;
    tsc_start = um_rdtsc();
}

static uint64_t um_time_us(void)
{
    return ((um_rdtsc() - tsc_start) * 1000u) / tsc_per_ms;
}

static uint32_t um_time_ms(void)
{
    return (uint32_t)(um_time_us() / 1000u);
}

static void um_sleep_ms(uint32_t ms)
{
    uint32_t t0 = um_time_ms();
    while ((uint32_t)(um_time_ms() - t0) < ms)
        __asm__ volatile ("pause");
}

#define UM_EPOCH_BASE 1767225600u        /* 2026-01-01: годинник процесу = цей момент + uptime */

/* ------------------------------------------------------------------ файли */

static const uint8_t *file_lookup(const char *path, uint32_t *size)
{
    const char *b = path;
    for (const char *p = path; *p; p++)
        if (*p == '/')
            b = p + 1;
    if (!*b)
        return NULL;

    const uint8_t *d = bootmod_find(b, size);
    if (d)
        return d;

    FS_FILE *f = fs_find(b);
    if (f) {
        *size = f->size;
        return (const uint8_t *)f->data;
    }
    return NULL;
}

static int fd_alloc(void)
{
    for (int i = 3; i < UM_MAXFD; i++)
        if (cur->fd[i].type == FD_NONE)
            return i;
    return -1;
}

static int fd_ok(int fd)
{
    return fd >= 0 && fd < UM_MAXFD && cur->fd[fd].type != FD_NONE;
}

static int32_t sys_open(uint32_t upath, uint32_t flags)
{
    char path[256];
    if (um_strncpy_in(cur->as, path, upath, sizeof(path)) < 0)
        return -E_FAULT;
    if (flags & 0x43)                    /* O_WRONLY | O_RDWR | O_CREAT: файлова система для процесів - лише читання */
        return -E_ACCES;

    uint32_t size = 0;
    const uint8_t *d = file_lookup(path, &size);
    if (!d)
        return -E_NOENT;

    int fd = fd_alloc();
    if (fd < 0)
        return -E_NOMEM;
    cur->fd[fd].type = FD_MEM;
    cur->fd[fd].data = d;
    cur->fd[fd].size = size;
    cur->fd[fd].pos = 0;
    return fd;
}

static int32_t sys_write_fd(int fd, uint32_t buf, uint32_t len)
{
    if (!fd_ok(fd) || cur->fd[fd].type != FD_CON)
        return -E_BADF;
    char tmp[128];
    uint32_t done = 0;
    while (done < len) {
        uint32_t n = len - done;
        if (n > sizeof(tmp))
            n = sizeof(tmp);
        if (um_copy_in(cur->as, tmp, buf + done, n))
            return done ? (int32_t)done : -E_FAULT;
        for (uint32_t i = 0; i < n; i++)
            console_putc(tmp[i]);
        done += n;
    }
    return (int32_t)done;
}

static int32_t read_at(um_fd_t *f, uint32_t buf, uint32_t len, uint32_t off)
{
    if (off >= f->size)
        return 0;
    uint32_t n = f->size - off;
    if (n > len)
        n = len;
    if (um_copy_out(cur->as, buf, f->data + off, n))
        return -E_FAULT;
    return (int32_t)n;
}

static int32_t sys_read_fd(int fd, uint32_t buf, uint32_t len)
{
    if (!fd_ok(fd))
        return -E_BADF;
    um_fd_t *f = &cur->fd[fd];
    if (f->type == FD_CON)
        return 0;                        /* stdin поки порожній (EOF) */
    int32_t n = read_at(f, buf, len, f->pos);
    if (n > 0)
        f->pos += (uint32_t)n;
    return n;
}

static int32_t sys_seek(int fd, int32_t off, int whence, uint32_t *out_pos)
{
    if (!fd_ok(fd))
        return -E_BADF;
    um_fd_t *f = &cur->fd[fd];
    if (f->type != FD_MEM)
        return -E_SPIPE;
    int64_t base = whence == 0 ? 0 : whence == 1 ? (int64_t)f->pos : whence == 2 ? (int64_t)f->size : -1;
    if (base < 0)
        return -E_INVAL;
    int64_t np = base + off;
    if (np < 0)
        return -E_INVAL;
    f->pos = (uint32_t)np;
    *out_pos = f->pos;
    return 0;
}

static int32_t fill_stat(uint32_t ubuf, uint32_t mode, uint32_t size)
{
    uint32_t st[24];                     /* struct stat64 (i386) = 96 байт */
    for (int i = 0; i < 24; i++)
        st[i] = 0;
    st[4]  = mode;                       /* st_mode   @16 */
    st[5]  = 1;                          /* st_nlink  @20 */
    st[11] = size;                       /* st_size   @44 (молодші 32 біти) */
    st[13] = 4096;                       /* st_blksize@52 */
    st[14] = (size + 511u) / 512u;       /* st_blocks @56 */
    return um_copy_out(cur->as, ubuf, st, sizeof(st)) ? -E_FAULT : 0;
}

/* ------------------------------------------------------------------ Merden-специфічні виклики: екран і клавіатура */

struct um_blit { uint32_t src, w, h, dx, dy, stride, scale; };

static void fb_enter(void)
{
    if (!cur->fb_used) {
        cur->fb_used = 1;
        console_enter_alt();             /* чистий екран; шел повернеться на виході */
    }
}

static int32_t sys_fb_info(uint32_t uptr)
{
    uint32_t info[4] = { framebuffer_width, framebuffer_height, framebuffer_pitch, framebuffer_bpp };
    fb_enter();
    return um_copy_out(cur->as, uptr, info, sizeof(info)) ? -E_FAULT : 0;
}

static int32_t sys_fb_blit(uint32_t uptr)
{
    static uint32_t row[1024];
    static uint32_t rowx[4096];

    if (framebuffer_bpp != 32)
        return -E_NODEV;
    struct um_blit b;
    if (um_copy_in(cur->as, &b, uptr, sizeof(b)))
        return -E_FAULT;
    uint32_t scale = b.scale ? b.scale : 1;
    if (b.w == 0 || b.w > 1024 || scale > 4 || b.w * scale > 4096)
        return -E_INVAL;
    fb_enter();

    uint32_t fbw = framebuffer_width, fbh = framebuffer_height;
    uint32_t outw = b.w * scale;
    if (b.dx >= fbw)
        return 0;
    if (b.dx + outw > fbw)
        outw = fbw - b.dx;

    for (uint32_t y = 0; y < b.h; y++) {
        uint32_t dy0 = b.dy + y * scale;
        if (dy0 >= fbh)
            break;
        if (um_copy_in(cur->as, row, b.src + y * b.stride, b.w * 4))
            return -E_FAULT;
        const uint32_t *line = row;
        if (scale > 1) {
            for (uint32_t x = 0; x < b.w; x++)
                for (uint32_t k = 0; k < scale; k++)
                    rowx[x * scale + k] = row[x];
            line = rowx;
        }
        for (uint32_t sy = 0; sy < scale && dy0 + sy < fbh; sy++) {
            uint32_t *dst = (uint32_t *)((uint32_t)framebuffer_addr + (dy0 + sy) * framebuffer_pitch + b.dx * 4);
            for (uint32_t x = 0; x < outw; x++)
                dst[x] = line[x];
        }
    }
    return 0;
}

static int32_t sys_key(void)
{
    uint8_t st = um_inb(0x64);
    if (!(st & 0x01))
        return -E_AGAIN;
    uint8_t d = um_inb(0x60);
    if (st & 0x20)
        return -E_AGAIN;                 /* байт від миші */
    return d;                            /* сирий scancode set 1 (з префіксом 0xE0; break = код | 0x80) */
}

/* ------------------------------------------------------------------ syscall'и */

static uint32_t rng_state;

static uint32_t um_rand(void)
{
    if (!rng_state)
        rng_state = (uint32_t)um_rdtsc() | 1u;
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

static void put_cstr(char *dst, const char *s)
{
    while ((*dst++ = *s++))
        ;
}

uint32_t um_syscall(struct um_regs *r)
{
    uint32_t a = r->ebx, b = r->ecx, c = r->edx, d = r->esi, e = r->edi;

    if (!cur)
        return ERR(E_NOSYS);

    switch (r->eax) {
    case 1:     /* exit */
    case 252:   /* exit_group */
        um_return((int)(a & 0xFF));

    case 3:   return (uint32_t)sys_read_fd((int)a, b, c);
    case 4:   return (uint32_t)sys_write_fd((int)a, b, c);
    case 5:   return (uint32_t)sys_open(a, b);
    case 295: return (uint32_t)sys_open(b, c);                           /* openat: dirfd ігноруємо */
    case 6:
        if (!fd_ok((int)a) || a < 3)
            return ERR(E_BADF);
        cur->fd[a].type = FD_NONE;
        return 0;

    case 146: {                                                          /* writev */
        int32_t total = 0;
        for (uint32_t i = 0; i < c; i++) {
            uint32_t iov[2];
            if (um_copy_in(cur->as, iov, b + i * 8, 8))
                return total ? (uint32_t)total : ERR(E_FAULT);
            int32_t n = sys_write_fd((int)a, iov[0], iov[1]);
            if (n < 0)
                return total ? (uint32_t)total : (uint32_t)n;
            total += n;
        }
        return (uint32_t)total;
    }

    case 19: {                                                           /* lseek */
        uint32_t pos;
        int32_t rc = sys_seek((int)a, (int32_t)b, (int)c, &pos);
        return rc < 0 ? (uint32_t)rc : pos;
    }
    case 140: {                                                          /* _llseek(fd, hi, lo, *result, whence) */
        uint32_t pos;
        if (b != 0)
            return ERR(E_INVAL);
        int32_t rc = sys_seek((int)a, (int32_t)c, (int)e, &pos);
        if (rc < 0)
            return (uint32_t)rc;
        uint32_t res[2] = { pos, 0 };
        return um_copy_out(cur->as, d, res, 8) ? ERR(E_FAULT) : 0;
    }
    case 180: {                                                          /* pread64(fd, buf, count, pos_lo, pos_hi) */
        if (!fd_ok((int)a) || cur->fd[a].type != FD_MEM)
            return ERR(E_BADF);
        return (uint32_t)read_at(&cur->fd[a], b, c, d);
    }

    case 195: case 196: {                                                /* stat64 / lstat64 */
        char path[256];
        if (um_strncpy_in(cur->as, path, a, sizeof(path)) < 0)
            return ERR(E_FAULT);
        uint32_t size;
        if (!file_lookup(path, &size))
            return ERR(E_NOENT);
        return (uint32_t)fill_stat(b, 0100444u, size);
    }
    case 300: {                                                          /* fstatat64(dirfd, path, buf, flags): glibc >= 2.33 робить так fstat */
        char path[256];
        if (um_strncpy_in(cur->as, path, b, sizeof(path)) < 0)
            return ERR(E_FAULT);
        if (path[0] == 0 && (d & 0x1000)) {                              /* AT_EMPTY_PATH -> fstat(dirfd) */
            if (!fd_ok((int)a))
                return ERR(E_BADF);
            if (cur->fd[a].type == FD_CON)
                return (uint32_t)fill_stat(c, 0020620u, 0);
            return (uint32_t)fill_stat(c, 0100444u, cur->fd[a].size);
        }
        uint32_t size;
        if (!file_lookup(path, &size))
            return ERR(E_NOENT);
        return (uint32_t)fill_stat(c, 0100444u, size);
    }
    case 197:                                                            /* fstat64 */
        if (!fd_ok((int)a))
            return ERR(E_BADF);
        if (cur->fd[a].type == FD_CON)
            return (uint32_t)fill_stat(b, 0020620u, 0);
        return (uint32_t)fill_stat(b, 0100444u, cur->fd[a].size);

    case 20: case 224: return 1;                                         /* getpid / gettid */
    case 64: return 0;                                                   /* getppid */
    case 24: case 47: case 49: case 50:                                  /* getuid/getgid/geteuid/getegid */
    case 199: case 200: case 201: case 202:
        return 0;

    case 45: {                                                           /* brk */
        uint32_t nb = a;
        if (nb < cur->brk_base || nb >= UM_MMAP_BASE)
            return cur->brk_cur;
        if (nb > cur->brk_mapped) {
            uint32_t to = (nb + UM_PAGE_SIZE - 1) & ~(UM_PAGE_SIZE - 1);
            if (um_as_alloc(cur->as, cur->brk_mapped, to - cur->brk_mapped))
                return cur->brk_cur;
            cur->brk_mapped = to;
        }
        cur->brk_cur = nb;
        return nb;
    }

    case 192: {                                                          /* mmap2(addr, len, prot, flags, fd, pgoff) */
        uint32_t len = b, flags = d, pgoff = r->ebp;
        int fd = (int)e;
        if (len == 0)
            return ERR(E_INVAL);
        len = (len + UM_PAGE_SIZE - 1) & ~(UM_PAGE_SIZE - 1);
        uint32_t va;
        if ((flags & 0x10) && a >= UM_USER_MIN && !(a & (UM_PAGE_SIZE - 1)) && a + len <= UM_USER_MAX && a + len > a) {
            va = a;                                                      /* MAP_FIXED */
            um_as_release(cur->as, va, len);
        } else {
            if (cur->mmap_next + len > UM_MMAP_LIMIT || cur->mmap_next + len < cur->mmap_next)
                return ERR(E_NOMEM);
            va = cur->mmap_next;
            cur->mmap_next += len;
        }
        if (um_as_alloc(cur->as, va, len))
            return ERR(E_NOMEM);
        if (!(flags & 0x20)) {                                           /* не MAP_ANONYMOUS: копіюємо вміст файлу */
            if (!fd_ok(fd) || cur->fd[fd].type != FD_MEM)
                return ERR(E_BADF);
            read_at(&cur->fd[fd], va, len, pgoff * UM_PAGE_SIZE);
        }
        return va;
    }
    case 91:                                                             /* munmap */
        if (a & (UM_PAGE_SIZE - 1))
            return ERR(E_INVAL);
        um_as_release(cur->as, a, b);
        return 0;
    case 125: case 219: return 0;                                        /* mprotect / madvise: усе rw */

    case 54:  return ERR(E_NOTTY);                                       /* ioctl */
    case 55: case 221: return 0;                                         /* fcntl / fcntl64 */
    case 33: case 85: case 305: return ERR(E_NOENT);                     /* access / readlink / readlinkat */

    case 122: {                                                          /* uname */
        char u[6 * 65];
        for (uint32_t i = 0; i < sizeof(u); i++)
            u[i] = 0;
        put_cstr(u + 0 * 65, "Linux");
        put_cstr(u + 1 * 65, "merden");
        put_cstr(u + 2 * 65, "6.1.0-merden");
        put_cstr(u + 3 * 65, "#1 MerdenOS");
        put_cstr(u + 4 * 65, "i686");
        put_cstr(u + 5 * 65, "(none)");
        return um_copy_out(cur->as, a, u, sizeof(u)) ? ERR(E_FAULT) : 0;
    }

    case 243: {                                                          /* set_thread_area: glibc кладе TLS у %gs */
        uint32_t ud[4];
        if (um_copy_in(cur->as, ud, a, sizeof(ud)))
            return ERR(E_FAULT);
        int idx = (int)ud[0];
        if (idx == -1)
            idx = 6;                                                     /* єдиний потік: завжди перший TLS-слот */
        if (idx < 6 || idx > 8)
            return ERR(E_INVAL);
        uint8_t gran = (uint8_t)(0x40 | ((ud[3] & 0x10) ? 0x80 : 0));    /* 32-bit, limit_in_pages */
        um_gdt_set_tls(idx - 6, ud[1], ud[2], gran);
        ud[0] = (uint32_t)idx;
        return um_copy_out(cur->as, a, ud, 4) ? ERR(E_FAULT) : 0;
    }
    case 258: return 1;                                                  /* set_tid_address */
    case 311: return 0;                                                  /* set_robust_list */
    case 174: case 175: case 186: return 0;                              /* rt_sigaction / rt_sigprocmask / sigaltstack */
    case 37: case 238: case 270: {                                       /* kill / tkill / tgkill (abort()) */
        um_puts("[um] process killed by signal\n");
        um_return(128 + 6);
    }
    case 191: {                                                          /* ugetrlimit: стек 8 МіБ, решта необмежено */
        uint32_t lim[2] = { a == 3 ? 8u * 1024u * 1024u : 0xFFFFFFFFu, 0xFFFFFFFFu };
        return um_copy_out(cur->as, b, lim, 8) ? ERR(E_FAULT) : 0;
    }
    case 183: {                                                          /* getcwd */
        if (b < 2)
            return ERR(E_INVAL);
        return um_copy_out(cur->as, a, "/", 2) ? ERR(E_FAULT) : 2;
    }
    case 158: return 0;                                                  /* sched_yield */

    case 355: {                                                          /* getrandom(buf, len, flags) */
        uint32_t done = 0;
        while (done < b) {
            uint32_t v = um_rand();
            uint32_t n = b - done < 4 ? b - done : 4;
            if (um_copy_out(cur->as, a + done, &v, n))
                return ERR(E_FAULT);
            done += n;
        }
        return b;
    }

    case 13: {                                                           /* time */
        uint32_t t = UM_EPOCH_BASE + um_time_ms() / 1000u;
        if (a && um_copy_out(cur->as, a, &t, 4))
            return ERR(E_FAULT);
        return t;
    }
    case 78: {                                                           /* gettimeofday */
        uint64_t us = um_time_us();
        uint32_t tv[2] = { UM_EPOCH_BASE + (uint32_t)(us / 1000000u), (uint32_t)(us % 1000000u) };
        return a && um_copy_out(cur->as, a, tv, 8) ? ERR(E_FAULT) : 0;
    }
    case 265: {                                                          /* clock_gettime */
        uint64_t us = um_time_us();
        uint32_t ts[2] = { UM_EPOCH_BASE + (uint32_t)(us / 1000000u), (uint32_t)(us % 1000000u) * 1000u };
        return um_copy_out(cur->as, b, ts, 8) ? ERR(E_FAULT) : 0;
    }
    case 403: {                                                          /* clock_gettime64 */
        uint64_t us = um_time_us();
        uint32_t ts[4] = { UM_EPOCH_BASE + (uint32_t)(us / 1000000u), 0, (uint32_t)(us % 1000000u) * 1000u, 0 };
        return um_copy_out(cur->as, b, ts, 16) ? ERR(E_FAULT) : 0;
    }
    case 162: case 267: case 407: {                                      /* nanosleep / clock_nanosleep(_time64) */
        uint32_t req = r->eax == 162 ? a : c;                            /* nanosleep(req, rem); clock_nanosleep(clk, flags, req, rem) */
        uint32_t ts[4];
        uint32_t words = r->eax == 407 ? 4 : 2;
        if (um_copy_in(cur->as, ts, req, words * 4))
            return ERR(E_FAULT);
        uint32_t sec = ts[0], nsec = words == 4 ? ts[2] : ts[1];
        um_sleep_ms(sec * 1000u + nsec / 1000000u);
        return 0;
    }

    /* --- Merden-специфічні --- */
    case 0x1001: return (uint32_t)sys_fb_info(a);
    case 0x1002: return (uint32_t)sys_fb_blit(a);
    case 0x1003: return (uint32_t)sys_key();
    case 0x1004: return um_time_ms();

    default:
        um_puts("[um] unimplemented syscall ");
        um_put_dec(r->eax);
        um_puts("\n");
        return ERR(E_NOSYS);
    }
    (void)c; (void)e;
}

/* ------------------------------------------------------------------ ELF32 */

typedef struct {
    uint8_t  e_ident[16];
    uint16_t e_type, e_machine;
    uint32_t e_version, e_entry, e_phoff, e_shoff, e_flags;
    uint16_t e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx;
} __attribute__((packed)) um_ehdr;

typedef struct {
    uint32_t p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align;
} __attribute__((packed)) um_phdr;

#define PT_LOAD   1
#define PT_INTERP 3

static int elf_fail(const char *why)
{
    um_puts("[um] exec: ");
    um_puts(why);
    um_puts("\n");
    return -1;
}

static int elf_load(um_proc_t *p, const uint8_t *img, uint32_t size,
                    uint32_t *entry, uint32_t *phdr_va, uint32_t *phnum)
{
    if (size < sizeof(um_ehdr))
        return elf_fail("file too small");
    const um_ehdr *eh = (const um_ehdr *)img;
    if (eh->e_ident[0] != 0x7F || eh->e_ident[1] != 'E' || eh->e_ident[2] != 'L' || eh->e_ident[3] != 'F')
        return elf_fail("not an ELF file");
    if (eh->e_ident[4] != 1 || eh->e_ident[5] != 1)
        return elf_fail("need 32-bit little-endian ELF (build with -m32)");
    if (eh->e_machine != 3)
        return elf_fail("not an i386 binary");
    if (eh->e_type != 2)
        return elf_fail("only static non-PIE executables (ET_EXEC): link with -static -no-pie");
    if (eh->e_phentsize != sizeof(um_phdr) || eh->e_phnum == 0 || eh->e_phnum > 32)
        return elf_fail("bad program header table");
    if (eh->e_phoff > size || (uint32_t)eh->e_phnum * sizeof(um_phdr) > size - eh->e_phoff)
        return elf_fail("program headers outside the file");

    uint32_t top = 0;
    *phdr_va = 0;
    *phnum = eh->e_phnum;

    for (uint32_t i = 0; i < eh->e_phnum; i++) {
        const um_phdr *ph = (const um_phdr *)(img + eh->e_phoff + i * sizeof(um_phdr));
        if (ph->p_type == PT_INTERP)
            return elf_fail("dynamic executable (PT_INTERP) - not supported yet, link with -static");
        if (ph->p_type != PT_LOAD || ph->p_memsz == 0)
            continue;
        if (ph->p_filesz > ph->p_memsz || ph->p_offset > size || ph->p_filesz > size - ph->p_offset)
            return elf_fail("segment outside the file");
        if (ph->p_vaddr < UM_USER_MIN || ph->p_vaddr + ph->p_memsz < ph->p_vaddr ||
            ph->p_vaddr + ph->p_memsz > UM_MMAP_BASE)
            return elf_fail("segment address out of range (link at 0x08048000)");
        if (um_as_alloc(p->as, ph->p_vaddr, ph->p_memsz))
            return elf_fail("out of memory");
        if (ph->p_filesz && um_copy_out(p->as, ph->p_vaddr, img + ph->p_offset, ph->p_filesz))
            return elf_fail("cannot copy segment");
        if (ph->p_vaddr + ph->p_memsz > top)
            top = ph->p_vaddr + ph->p_memsz;
        if (eh->e_phoff >= ph->p_offset &&
            eh->e_phoff + eh->e_phnum * sizeof(um_phdr) <= ph->p_offset + ph->p_filesz)
            *phdr_va = ph->p_vaddr + (eh->e_phoff - ph->p_offset);
    }
    if (!top)
        return elf_fail("no loadable segments");
    if (eh->e_entry < UM_USER_MIN || eh->e_entry >= top)
        return elf_fail("entry point outside the image");

    *entry = eh->e_entry;
    p->brk_base = (top + UM_PAGE_SIZE - 1) & ~(UM_PAGE_SIZE - 1);
    return 0;
}

static int push_str(um_proc_t *p, uint32_t *sp, const char *s, uint32_t *where)
{
    uint32_t n = um_strlen(s) + 1;
    *sp -= n;
    if (um_copy_out(p->as, *sp, s, n))
        return -1;
    *where = *sp;
    return 0;
}

/* Початковий стек як у ядрі Linux: argc, argv[], NULL, envp[], NULL, auxv[] (AT_RANDOM обовʼязковий для glibc). */
static int build_stack(um_proc_t *p, const char *name, int argc, char **argv,
                       uint32_t phdr_va, uint32_t phnum, uint32_t entry, uint32_t *out_sp)
{
    static const char *envs[] = { "HOME=/", "PATH=/bin" };
    const int nenv = 2;

    if (um_as_alloc(p->as, UM_STACK_TOP - UM_STACK_SIZE, UM_STACK_SIZE))
        return elf_fail("out of memory (stack)");

    uint32_t sp = UM_STACK_TOP;
    uint32_t argv_u[16], env_u[2], execfn_u, platform_u, rnd_u;

    if (argc > 16)
        argc = 16;
    if (push_str(p, &sp, name, &execfn_u))
        return elf_fail("stack setup failed");
    for (int i = argc - 1; i >= 0; i--)
        if (push_str(p, &sp, argv[i], &argv_u[i]))
            return elf_fail("stack setup failed");
    for (int i = nenv - 1; i >= 0; i--)
        if (push_str(p, &sp, envs[i], &env_u[i]))
            return elf_fail("stack setup failed");
    if (push_str(p, &sp, "i686", &platform_u))
        return elf_fail("stack setup failed");

    uint32_t rnd[4] = { um_rand(), um_rand(), um_rand(), um_rand() };
    sp -= 16;
    rnd_u = sp;
    if (um_copy_out(p->as, sp, rnd, 16))
        return elf_fail("stack setup failed");

    const uint32_t aux[][2] = {
        { 3, phdr_va }, { 4, sizeof(um_phdr) }, { 5, phnum }, { 6, UM_PAGE_SIZE },
        { 7, 0 }, { 8, 0 }, { 9, entry },
        { 11, 0 }, { 12, 0 }, { 13, 0 }, { 14, 0 },
        { 15, platform_u }, { 17, 100 }, { 23, 0 }, { 25, rnd_u }, { 31, execfn_u },
        { 0, 0 },
    };
    const int naux = (int)(sizeof(aux) / sizeof(aux[0]));

    uint32_t words[64];
    int n = 0;
    words[n++] = (uint32_t)argc;
    for (int i = 0; i < argc; i++)
        words[n++] = argv_u[i];
    words[n++] = 0;
    for (int i = 0; i < nenv; i++)
        words[n++] = env_u[i];
    words[n++] = 0;
    for (int i = 0; i < naux; i++) {
        words[n++] = aux[i][0];
        words[n++] = aux[i][1];
    }

    sp = (sp - (uint32_t)n * 4u) & ~15u;
    if (um_copy_out(p->as, sp, words, (uint32_t)n * 4u))
        return elf_fail("stack setup failed");

    *out_sp = sp;
    return 0;
}

/* ------------------------------------------------------------------ запуск */

static int um_exec(const uint8_t *img, uint32_t size, const char *name, int argc, char **argv)
{
    if (um_init() != 0)
        return -1;
    um_time_init();

    um_proc_t *p = (um_proc_t *)kmalloc(sizeof(*p));
    if (!p)
        return elf_fail("out of kernel memory");
    char *pp = (char *)p;
    for (uint32_t i = 0; i < sizeof(*p); i++)
        pp[i] = 0;

    p->as = um_as_new();
    if (!p->as) {
        kfree(p);
        return elf_fail("cannot create address space");
    }
    for (int i = 0; i < 3; i++)
        p->fd[i].type = FD_CON;

    uint32_t entry, phdr_va, phnum, sp;
    if (elf_load(p, img, size, &entry, &phdr_va, &phnum) != 0 ||
        build_stack(p, name, argc, argv, phdr_va, phnum, entry, &sp) != 0) {
        um_as_free(p->as);
        kfree(p);
        return -1;
    }
    p->brk_cur = p->brk_mapped = p->brk_base;
    p->mmap_next = UM_MMAP_BASE;

    cur = p;
    int code = um_run(p->as, entry, sp);
    cur = NULL;

    um_gdt_clear_tls();
    if (p->fb_used)
        console_exit_alt();
    um_as_free(p->as);
    kfree(p);
    return code;
}

static const uint8_t *find_image(const char *name, uint32_t *size)
{
    if (um_streq(name, "hello")) { *size = um_hello_elf_size; return um_hello_elf; }
    if (um_streq(name, "fault")) { *size = um_fault_elf_size; return um_fault_elf; }
    return bootmod_find(name, size);
}

int um_exec_cmdline(const char *cmdline)
{
    static char buf[256];
    char *argv[16];
    int argc = 0;

    uint32_t n = um_strlen(cmdline);
    if (n >= sizeof(buf))
        n = sizeof(buf) - 1;
    for (uint32_t i = 0; i < n; i++)
        buf[i] = cmdline[i];
    buf[n] = 0;

    char *s = buf;
    while (*s && argc < 16) {
        while (*s == ' ')
            *s++ = 0;
        if (!*s)
            break;
        argv[argc++] = s;
        while (*s && *s != ' ')
            s++;
    }
    if (argc == 0) {
        um_puts("usage: exec <name> [args]   (module2 /boot/<file> <name> in GRUB; built-in: hello, fault)\n");
        return -1;
    }

    uint32_t size = 0;
    const uint8_t *img = find_image(argv[0], &size);
    if (!img) {
        um_puts("exec: not found: ");
        um_puts(argv[0]);
        um_puts("\n");
        return -1;
    }
    return um_exec(img, size, argv[0], argc, argv);
}

int um_run_test(int mode)
{
    return um_exec_cmdline(mode == 1 ? "fault" : "hello");
}
