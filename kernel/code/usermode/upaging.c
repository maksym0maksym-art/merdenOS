/* Paging для користувацьких процесів. Див. розкладку в um_internal.h. */
#include <stdint.h>
#include <stddef.h>
#include "../../headers/um_internal.h"
#include "../../headers/PMM.h"
#include "../../headers/memory.h"

extern char __kernel_end[];

uint32_t um_kernel_cr3;
uint32_t um_resume_cr3;

struct um_as { uint32_t *pd; };

static uint32_t *kpd;
static uint32_t  low_pdes;     /* скільки низьких PDE (образ ядра) копіюється в кожен користувацький PD */
static int       paging_on;

#define PDE_P   0x001u
#define PDE_RW  0x002u
#define PDE_US  0x004u
#define PDE_PS  0x080u

static uint32_t *new_table(void)
{
    uint32_t *t = (uint32_t *)pmm_alloc_page();
    if (!t)
        return NULL;
    for (int i = 0; i < 1024; i++)
        t[i] = 0;
    return t;
}

int um_paging_enable(void)
{
    if (paging_on)
        return 0;

    kpd = new_table();
    if (!kpd)
        return -1;

    /* identity 0..4 ГБ 4-МБ сторінками (supervisor): тип памʼяті для MMIO/фреймбуфера далі визначають MTRR */
    for (uint32_t i = 0; i < 1024; i++)
        kpd[i] = (i << 22) | PDE_P | PDE_RW | PDE_PS;

    low_pdes = ((uint32_t)__kernel_end + 0x3FFFFFu) >> 22;
    if (low_pdes >= (UM_USER_MIN >> 22))
        return -1;                      /* образ ядра заліз би в користувацьку область */

    um_kernel_cr3 = (uint32_t)kpd;
    um_resume_cr3 = um_kernel_cr3;

    uint32_t cr0, cr4;
    __asm__ volatile ("mov %%cr4, %0" : "=r"(cr4));
    cr4 |= (1u << 4) | (1u << 9) | (1u << 10);          /* PSE, OSFXSR, OSXMMEXCPT (glibc бере SSE2-ifunc'и) */
    __asm__ volatile ("mov %0, %%cr4" : : "r"(cr4) : "memory");

    __asm__ volatile ("mov %0, %%cr3" : : "r"(um_kernel_cr3) : "memory");

    __asm__ volatile ("mov %%cr0, %0" : "=r"(cr0));
    cr0 &= ~((1u << 2) | (1u << 3));                    /* EM=0, TS=0 */
    cr0 |= (1u << 1) | (1u << 31);                      /* MP=1, PG=1 */
    __asm__ volatile ("mov %0, %%cr0" : : "r"(cr0) : "memory");

    paging_on = 1;
    return 0;
}

um_as_t *um_as_new(void)
{
    um_as_t *as = (um_as_t *)kmalloc(sizeof(*as));
    if (!as)
        return NULL;
    as->pd = new_table();
    if (!as->pd) {
        kfree(as);
        return NULL;
    }
    for (uint32_t i = 0; i < low_pdes; i++)
        as->pd[i] = kpd[i];
    return as;
}

uint32_t um_as_cr3(const um_as_t *as)
{
    return (uint32_t)as->pd;
}

static uint32_t *get_pt(um_as_t *as, uint32_t va, int create)
{
    uint32_t pdi = va >> 22;
    if (pdi < low_pdes)
        return NULL;
    uint32_t e = as->pd[pdi];
    if (e & PDE_P) {
        if (e & PDE_PS)
            return NULL;
        return (uint32_t *)(e & ~0xFFFu);
    }
    if (!create)
        return NULL;
    uint32_t *pt = new_table();
    if (!pt)
        return NULL;
    as->pd[pdi] = (uint32_t)pt | PDE_P | PDE_RW | PDE_US;
    return pt;
}

void um_as_free(um_as_t *as)
{
    if (!as)
        return;
    for (uint32_t pdi = low_pdes; pdi < 1024; pdi++) {
        uint32_t e = as->pd[pdi];
        if (!(e & PDE_P) || (e & PDE_PS))
            continue;
        uint32_t *pt = (uint32_t *)(e & ~0xFFFu);
        for (int i = 0; i < 1024; i++)
            if (pt[i] & PDE_P)
                pmm_free_page((void *)(pt[i] & ~0xFFFu));
        pmm_free_page(pt);
    }
    pmm_free_page(as->pd);
    kfree(as);
}

int um_as_alloc(um_as_t *as, uint32_t va, uint32_t len)
{
    if (len == 0)
        return 0;
    uint32_t start = va & ~0xFFFu;
    uint32_t end = (va + len + 0xFFFu) & ~0xFFFu;
    if (end < start || start < UM_USER_MIN || end > UM_USER_MAX)
        return -1;

    for (uint32_t p = start; p < end; p += UM_PAGE_SIZE) {
        uint32_t *pt = get_pt(as, p, 1);
        if (!pt)
            return -1;
        uint32_t idx = (p >> 12) & 1023;
        if (pt[idx] & PDE_P)
            continue;
        uint32_t *frame = (uint32_t *)pmm_alloc_page();
        if (!frame)
            return -1;
        for (int i = 0; i < 1024; i++)
            frame[i] = 0;
        pt[idx] = (uint32_t)frame | PDE_P | PDE_RW | PDE_US;
    }
    return 0;
}

void um_as_release(um_as_t *as, uint32_t va, uint32_t len)
{
    uint32_t start = va & ~0xFFFu;
    uint32_t end = (va + len + 0xFFFu) & ~0xFFFu;
    if (end < start || start < UM_USER_MIN || end > UM_USER_MAX)
        return;
    for (uint32_t p = start; p < end; p += UM_PAGE_SIZE) {
        uint32_t *pt = get_pt(as, p, 0);
        if (!pt)
            continue;
        uint32_t idx = (p >> 12) & 1023;
        if (pt[idx] & PDE_P) {
            pmm_free_page((void *)(pt[idx] & ~0xFFFu));
            pt[idx] = 0;
        }
    }
}

/* фізична адреса байта uva (тобто адреса в identity-мапінгу ядра) або 0 */
static uint8_t *user_ptr(um_as_t *as, uint32_t uva)
{
    uint32_t *pt = get_pt(as, uva, 0);
    if (!pt)
        return NULL;
    uint32_t e = pt[(uva >> 12) & 1023];
    if (!(e & PDE_P))
        return NULL;
    return (uint8_t *)((e & ~0xFFFu) | (uva & 0xFFFu));
}

int um_copy_in(um_as_t *as, void *dst, uint32_t uva, uint32_t n)
{
    uint8_t *d = (uint8_t *)dst;
    while (n) {
        uint8_t *s = user_ptr(as, uva);
        if (!s)
            return -1;
        uint32_t chunk = UM_PAGE_SIZE - (uva & 0xFFFu);
        if (chunk > n)
            chunk = n;
        for (uint32_t i = 0; i < chunk; i++)
            d[i] = s[i];
        d += chunk; uva += chunk; n -= chunk;
    }
    return 0;
}

int um_copy_out(um_as_t *as, uint32_t uva, const void *src, uint32_t n)
{
    const uint8_t *s = (const uint8_t *)src;
    while (n) {
        uint8_t *d = user_ptr(as, uva);
        if (!d)
            return -1;
        uint32_t chunk = UM_PAGE_SIZE - (uva & 0xFFFu);
        if (chunk > n)
            chunk = n;
        for (uint32_t i = 0; i < chunk; i++)
            d[i] = s[i];
        s += chunk; uva += chunk; n -= chunk;
    }
    return 0;
}

int um_strncpy_in(um_as_t *as, char *dst, uint32_t uva, uint32_t max)
{
    for (uint32_t i = 0; i < max; i++) {
        uint8_t *s = user_ptr(as, uva + i);
        if (!s)
            return -1;
        dst[i] = (char)*s;
        if (*s == 0)
            return (int)i;
    }
    return -1;
}
