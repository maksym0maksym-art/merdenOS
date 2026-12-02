#ifndef MERDEN_USERMODE_H
#define MERDEN_USERMODE_H

#include <stdint.h>

/* Linux-сумісність (i386): paging, ring 3, ELF32-завантажувач, syscall через int 0x80.
 * Усе ставиться ліниво при першому запуску процесу - завантаження системи не чіпається. */

int um_init(void);

/* usertest: 0 - hello.elf (exit 42), 1 - fault.elf (пише в NULL -> #PF). Повертає код завершення. */
int um_run_test(int mode);

/* exec <ім'я> [аргументи]: образ береться з GRUB-модуля (module2) або вбудованих hello/fault.
 * Повертає код завершення процесу або -1, якщо запустити не вдалось (причина вже надрукована). */
int um_exec_cmdline(const char *cmdline);

#endif
