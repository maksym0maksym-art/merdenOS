#ifndef MERDEN_BOOTMOD_H
#define MERDEN_BOOTMOD_H

#include <stdint.h>

/*
 * Multiboot2-модулі, які GRUB поклав у пам'ять разом із ядром (команда `module2`).
 * Для встановлення на диск ядру потрібен власний kernel.bin як ФАЙЛ — а в пам'яті лежить лише
 * розкладений за секціями образ. Тому live-носій вантажить kernel.bin ще й модулем:
 *
 *     multiboot2 /boot/kernel.bin
 *     module2    /boot/kernel.bin kernel.bin
 *
 * Пам'ять модуля резервує PMM (див. PMM.c, MB2_TAG_MODULE), купа її не зачепить.
 * Якщо модуля нема (це вже встановлена система) — bootmod_find повертає NULL, і екран Setup
 * не показується.
 */
void bootmod_init(uint32_t mbi_addr);

/* name збігається з одним зі слів командного рядка модуля або з іменем файлу після '/'.
 * Повертає вказівник на дані й розмір, або NULL. */
const uint8_t *bootmod_find(const char *name, uint32_t *size);

const char *bootmod_cmdline(void);

#endif
