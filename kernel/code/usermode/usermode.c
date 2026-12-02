/* MerdenOS - ring 3: GDT/TSS/IDT, перехід у користувацький режим, int 0x80.
 *
 * GDT:  0x08 kcode, 0x10 kdata, 0x1B ucode (DPL3), 0x23 udata (DPL3), 0x28 TSS,
 *       0x33/0x3B/0x43 - TLS-дескриптори для set_thread_area (glibc кладе туди %gs).
 * IDT:  0..31 винятки CPU, 0x80 - системні виклики (DPL3, Linux i386 ABI).
 *
 * На кожному вході в ядро (um_isr_common) CR3 перемикається на ядерний PD, на виході - на um_resume_cr3.
 * Переривання (IF) у користувацькому коді вимкнені - ядро зараз працює на опитуванні.
 */
#include <stdint.h>
#include <stddef.h>
#include "../../headers/usermode.h"
#include "../../headers/um_internal.h"
#include "../../../system/shell/graphic/console.h"

#define UM_KCODE   0x08
#define UM_KDATA   0x10
#define UM_UCODE   0x1B
#define UM_UDATA   0x23
#define UM_TSS_SEL 0x28
#define UM_GDT_TLS0 6

struct um_gdt_entry {
    uint16_t limit_low, base_low;
    uint8_t  base_mid, access, gran, base_high;
} __attribute__((packed));

struct um_gdt_ptr { uint16_t limit; uint32_t base; } __attribute__((packed));

struct um_tss {
    uint32_t prev, esp0, ss0, esp1, ss1, esp2, ss2, cr3, eip, eflags;
    uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi;
    uint32_t es, cs, ss, ds, fs, gs, ldt;
    uint16_t trap, iomap_base;
} __attribute__((packed));

struct um_idt_entry {
    uint16_t off_low, sel;
    uint8_t  zero, type_attr;
    uint16_t off_high;
} __attribute__((packed));

struct um_idt_ptr { uint16_t limit; uint32_t base; } __attribute__((packed));

static struct um_gdt_entry um_gdt[9];
static struct um_gdt_ptr   um_gdtp;
static struct um_tss       um_tss;
static struct um_idt_entry um_idt[256];
static struct um_idt_ptr   um_idtp;
static uint8_t um_kstack[16384] __attribute__((aligned(16)));
static int um_ready;

uint32_t um_saved_esp;     /* asm: um_enter / um_return */
uint32_t um_kstack_top;    /* asm: um_enter */
uint32_t um_cur_cr3;       /* CR3 поточного користувацького процесу */

extern uint32_t um_isr_table[32];
extern void um_isr128(void);
extern int  um_enter(uint32_t entry, uint32_t user_esp, uint32_t cr3);

/* Вивід іде в консоль шела (console_putc), а не в сирий вивід на фреймбуфер з власним курсором. */
void um_puts(const char *s)
{
    while (*s)
        console_putc(*s++);
}

void um_put_hex(uint32_t v)
{
    static const char d[] = "0123456789ABCDEF";
    console_putc('0'); console_putc('x');
    for (int i = 28; i >= 0; i -= 4)
        console_putc(d[(v >> i) & 0xF]);
}

void um_put_dec(uint32_t v)
{
    char b[12];
    int n = 0;
    do { b[n++] = '0' + (v % 10); v /= 10; } while (v);
    while (n)
        console_putc(b[--n]);
}

__asm__(
".text\n"
".macro UM_ISR_NOERR num\n"
".globl um_isr\\num\n"
"um_isr\\num:\n"
"    pushl $0\n"
"    pushl $\\num\n"
"    jmp um_isr_common\n"
".endm\n"
".macro UM_ISR_ERR num\n"
".globl um_isr\\num\n"
"um_isr\\num:\n"
"    pushl $\\num\n"
"    jmp um_isr_common\n"
".endm\n"
"UM_ISR_NOERR 0\n"
"UM_ISR_NOERR 1\n"
"UM_ISR_NOERR 2\n"
"UM_ISR_NOERR 3\n"
"UM_ISR_NOERR 4\n"
"UM_ISR_NOERR 5\n"
"UM_ISR_NOERR 6\n"
"UM_ISR_NOERR 7\n"
"UM_ISR_ERR 8\n"
"UM_ISR_NOERR 9\n"
"UM_ISR_ERR 10\n"
"UM_ISR_ERR 11\n"
"UM_ISR_ERR 12\n"
"UM_ISR_ERR 13\n"
"UM_ISR_ERR 14\n"
"UM_ISR_NOERR 15\n"
"UM_ISR_NOERR 16\n"
"UM_ISR_ERR 17\n"
"UM_ISR_NOERR 18\n"
"UM_ISR_NOERR 19\n"
"UM_ISR_NOERR 20\n"
"UM_ISR_ERR 21\n"
"UM_ISR_NOERR 22\n"
"UM_ISR_NOERR 23\n"
"UM_ISR_NOERR 24\n"
"UM_ISR_NOERR 25\n"
"UM_ISR_NOERR 26\n"
"UM_ISR_NOERR 27\n"
"UM_ISR_NOERR 28\n"
"UM_ISR_ERR 29\n"
"UM_ISR_ERR 30\n"
"UM_ISR_NOERR 31\n"
"UM_ISR_NOERR 128\n"
"um_isr_common:\n"
"    pushal\n"
"    pushl %ds\n"
"    pushl %es\n"
"    pushl %fs\n"
"    pushl %gs\n"
"    movw $0x10, %ax\n"
"    movw %ax, %ds\n"
"    movw %ax, %es\n"
"    movw %ax, %fs\n"
"    movw %ax, %gs\n"
"    movl um_kernel_cr3, %eax\n"
"    movl %eax, %cr3\n"
"    cld\n"
"    pushl %esp\n"
"    call um_isr_dispatch\n"
"    addl $4, %esp\n"
"    movl um_resume_cr3, %eax\n"
"    movl %eax, %cr3\n"
"    popl %gs\n"
"    popl %fs\n"
"    popl %es\n"
"    popl %ds\n"
"    popal\n"
"    addl $8, %esp\n"
"    iret\n"
"\n"
/* int um_enter(entry, user_esp, cr3): iret у ring 3 з обнуленими регістрами (edx=0 важливо для glibc _start) */
".globl um_enter\n"
"um_enter:\n"
"    pushl %ebp\n"
"    pushl %ebx\n"
"    pushl %esi\n"
"    pushl %edi\n"
"    movl %esp, um_saved_esp\n"
"    movl 20(%esp), %eax\n"
"    movl 24(%esp), %ecx\n"
"    movl 28(%esp), %edx\n"
"    movl %edx, um_cur_cr3\n"
"    movl um_kstack_top, %esp\n"
"    pushl $0x23\n"
"    pushl %ecx\n"
"    pushl $0x002\n"
"    pushl $0x1B\n"
"    pushl %eax\n"
"    xorl %eax, %eax\n"
"    movw $0x23, %ax\n"
"    movw %ax, %ds\n"
"    movw %ax, %es\n"
"    xorl %eax, %eax\n"
"    movw %ax, %fs\n"
"    movw %ax, %gs\n"
"    movl %edx, %cr3\n"
"    xorl %eax, %eax\n"
"    xorl %ebx, %ebx\n"
"    xorl %ecx, %ecx\n"
"    xorl %edx, %edx\n"
"    xorl %esi, %esi\n"
"    xorl %edi, %edi\n"
"    xorl %ebp, %ebp\n"
"    iret\n"
"\n"
/* void um_return(int code): назад у ядро, ніби um_enter повернув code (викликати на ядерному CR3) */
".globl um_return\n"
"um_return:\n"
"    movl 4(%esp), %eax\n"
"    movl um_saved_esp, %esp\n"
"    popl %edi\n"
"    popl %esi\n"
"    popl %ebx\n"
"    popl %ebp\n"
"    ret\n"
"\n"
".section .data\n"
".align 4\n"
".globl um_isr_table\n"
"um_isr_table:\n"
"    .long um_isr0, um_isr1, um_isr2, um_isr3, um_isr4, um_isr5, um_isr6, um_isr7, um_isr8, um_isr9, um_isr10, um_isr11, um_isr12, um_isr13, um_isr14, um_isr15, um_isr16, um_isr17, um_isr18, um_isr19, um_isr20, um_isr21, um_isr22, um_isr23, um_isr24, um_isr25, um_isr26, um_isr27, um_isr28, um_isr29, um_isr30, um_isr31\n"
".text\n"
);

static void um_gdt_set(int i, uint32_t base, uint32_t limit, uint8_t access, uint8_t gran)
{
    um_gdt[i].limit_low = limit & 0xFFFF;
    um_gdt[i].base_low  = base & 0xFFFF;
    um_gdt[i].base_mid  = (base >> 16) & 0xFF;
    um_gdt[i].access    = access;
    um_gdt[i].gran      = ((limit >> 16) & 0x0F) | (gran & 0xF0);
    um_gdt[i].base_high = (base >> 24) & 0xFF;
}

void um_gdt_set_tls(int idx, uint32_t base, uint32_t limit, uint8_t gran)
{
    if (idx < 0 || idx > 2)
        return;
    um_gdt_set(UM_GDT_TLS0 + idx, base, limit, 0xF2, gran);   /* user data, DPL3, present, writable */
}

void um_gdt_clear_tls(void)
{
    for (int i = 0; i < 3; i++)
        um_gdt_set(UM_GDT_TLS0 + i, 0, 0, 0, 0);
}

static void um_idt_set(int n, uint32_t handler, uint8_t type_attr)
{
    um_idt[n].off_low   = handler & 0xFFFF;
    um_idt[n].sel       = UM_KCODE;
    um_idt[n].zero      = 0;
    um_idt[n].type_attr = type_attr;
    um_idt[n].off_high  = (handler >> 16) & 0xFFFF;
}

int um_init(void)
{
    if (um_ready)
        return 0;

    if (um_paging_enable() != 0) {
        um_puts("[um] cannot enable paging\n");
        return -1;
    }

    for (int i = 0; i < 256; i++) {
        um_idt[i].off_low = um_idt[i].off_high = 0;
        um_idt[i].sel = 0; um_idt[i].zero = 0; um_idt[i].type_attr = 0;
    }

    um_gdt_set(0, 0, 0, 0, 0);
    um_gdt_set(1, 0, 0xFFFFF, 0x9A, 0xC0);   /* kernel code */
    um_gdt_set(2, 0, 0xFFFFF, 0x92, 0xC0);   /* kernel data */
    um_gdt_set(3, 0, 0xFFFFF, 0xFA, 0xC0);   /* user code, DPL 3 */
    um_gdt_set(4, 0, 0xFFFFF, 0xF2, 0xC0);   /* user data, DPL 3 */
    um_gdt_clear_tls();

    for (size_t i = 0; i < sizeof(um_tss); i++)
        ((uint8_t *)&um_tss)[i] = 0;
    um_kstack_top = (uint32_t)(um_kstack + sizeof(um_kstack));
    um_tss.ss0 = UM_KDATA;
    um_tss.esp0 = um_kstack_top;
    um_tss.iomap_base = sizeof(um_tss);      /* без bitmap: порти з ring 3 заборонені */
    um_gdt_set(5, (uint32_t)&um_tss, sizeof(um_tss) - 1, 0x89, 0x00);

    um_gdtp.limit = sizeof(um_gdt) - 1;
    um_gdtp.base  = (uint32_t)&um_gdt;

    for (int i = 0; i < 32; i++)
        um_idt_set(i, um_isr_table[i], 0x8E);        /* present, DPL0, 32-bit interrupt gate */
    um_idt_set(0x80, (uint32_t)um_isr128, 0xEE);     /* DPL3: доступний із ring 3 */

    um_idtp.limit = sizeof(um_idt) - 1;
    um_idtp.base  = (uint32_t)&um_idt;

    __asm__ volatile ("cli");
    __asm__ volatile ("lgdt %0" : : "m"(um_gdtp));
    __asm__ volatile (
        "ljmp $0x08, $1f\n"
        "1:\n"
        "movw $0x10, %%ax\n"
        "movw %%ax, %%ds\n"
        "movw %%ax, %%es\n"
        "movw %%ax, %%fs\n"
        "movw %%ax, %%gs\n"
        "movw %%ax, %%ss\n"
        : : : "ax", "memory");
    __asm__ volatile ("ltr %%ax" : : "a"((uint16_t)UM_TSS_SEL));
    __asm__ volatile ("lidt %0" : : "m"(um_idtp));

    um_cur_cr3 = um_kernel_cr3;
    um_ready = 1;
    return 0;
}

static const char *um_exc_name(uint32_t n)
{
    static const char *names[32] = {
        "divide error", "debug", "NMI", "breakpoint", "overflow", "bound range",
        "invalid opcode", "device not available", "double fault", "coprocessor overrun",
        "invalid TSS", "segment not present", "stack fault", "general protection",
        "page fault", "reserved", "x87 FPU", "alignment check", "machine check",
        "SIMD FPU", "virtualization", "control protection", "reserved", "reserved",
        "reserved", "reserved", "reserved", "reserved", "hypervisor injection",
        "VMM communication", "security", "reserved"
    };
    return n < 32 ? names[n] : "?";
}

void um_isr_dispatch(struct um_regs *r)
{
    int from_user = (r->cs & 3) == 3;

    if (r->int_no == 0x80) {
        r->eax = um_syscall(r);
        um_resume_cr3 = from_user ? um_cur_cr3 : um_kernel_cr3;
        return;
    }

    um_puts(from_user ? "[um] process crashed: " : "[um] KERNEL EXCEPTION: ");
    um_puts(um_exc_name(r->int_no));
    um_puts("  eip=");  um_put_hex(r->eip);
    um_puts("  err=");  um_put_hex(r->err_code);
    if (r->int_no == 14) {
        uint32_t cr2;
        __asm__ volatile ("mov %%cr2, %0" : "=r"(cr2));
        um_puts("  cr2="); um_put_hex(cr2);
    }
    um_puts("\n");

    if (from_user) {
        int code = 128 + 11;                              /* SIGSEGV */
        if (r->int_no == 6)  code = 128 + 4;              /* SIGILL  */
        if (r->int_no == 0 || r->int_no == 16 || r->int_no == 19) code = 128 + 8;   /* SIGFPE */
        um_return(code);
    }

    for (;;)
        __asm__ volatile ("cli; hlt");
}

int um_run(um_as_t *as, uint32_t entry, uint32_t user_esp)
{
    __asm__ volatile ("fninit");
    int code = um_enter(entry, user_esp, um_as_cr3(as));
    um_cur_cr3 = um_kernel_cr3;
    um_resume_cr3 = um_kernel_cr3;
    return code;
}
