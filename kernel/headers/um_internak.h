#ifndef MERDEN_UM_INTERNAL_H
#define MERDEN_UM_INTERNAL_H

#include <stdint.h>
#include <stddef.h>

/* Розкладка користувацького адресного простору (одного процесу):
 *   0x08000000 .. 0x40000000   ELF-сегменти, далі brk (росте вгору)
 *   0x40000000 .. 0x60000000   mmap (росте вгору)
 *   0x70000000 - UM_STACK_SIZE .. 0x70000000   стек
 * Ядро працює на власному page directory (identity 0..4 ГБ, 4-МБ сторінки), а користувацький
 * PD містить лише копію низьких PDE (образ ядра - потрібен для входу в int 0x80) + користувацькі
 * 4-КБ сторінки. На кожному вході в ядро CR3 перемикається на ядерний, тож ядро бачить усю
 * фізичну пам'ять, а до користувацьких даних іде через copy_in/copy_out. */
#define UM_PAGE_SIZE   4096u
#define UM_USER_MIN    0x08000000u
#define UM_MMAP_BASE   0x40000000u
#define UM_MMAP_LIMIT  0x60000000u
#define UM_STACK_TOP   0x70000000u
#define UM_STACK_SIZE  (512u * 1024u)
#define UM_USER_MAX    UM_STACK_TOP

typedef struct um_as um_as_t;

/* порядок полів = порядок, у якому їх кладе um_isr_common */
struct um_regs {
    uint32_t gs, fs, es, ds;
    uint32_t edi, esi, ebp, esp_dummy, ebx, edx, ecx, eax;
    uint32_t int_no, err_code;
    uint32_t eip, cs, eflags, useresp, ss;
};

/* upaging.c */
extern uint32_t um_kernel_cr3;
extern uint32_t um_resume_cr3;
int       um_paging_enable(void);
um_as_t  *um_as_new(void);
void      um_as_free(um_as_t *as);
uint32_t  um_as_cr3(const um_as_t *as);
int       um_as_alloc(um_as_t *as, uint32_t va, uint32_t len);     /* 0 ok; нульові кадри, вже змаплене пропускає */
void      um_as_release(um_as_t *as, uint32_t va, uint32_t len);
int       um_copy_in(um_as_t *as, void *dst, uint32_t uva, uint32_t n);        /* user -> kernel, 0 ok */
int       um_copy_out(um_as_t *as, uint32_t uva, const void *src, uint32_t n); /* kernel -> user, 0 ok */
int       um_strncpy_in(um_as_t *as, char *dst, uint32_t uva, uint32_t max);   /* довжина або -1 */

/* usermode.c */
extern uint32_t um_cur_cr3;
void um_gdt_set_tls(int idx, uint32_t base, uint32_t limit, uint8_t gran);     /* idx 0..2 */
void um_gdt_clear_tls(void);
int  um_run(um_as_t *as, uint32_t entry, uint32_t user_esp);                   /* iret у ring 3, повертає код */
extern void um_return(int code) __attribute__((noreturn));
void um_puts(const char *s);
void um_put_dec(uint32_t v);
void um_put_hex(uint32_t v);

/* uproc.c */
uint32_t um_syscall(struct um_regs *r);

#endif
