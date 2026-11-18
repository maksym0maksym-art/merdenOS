#ifndef MERDEN_INSTALLER_H
#define MERDEN_INSTALLER_H

#include <stdint.h>
#include "../../kernel/headers/blockdev.h"

/*
 * Рушій встановлення MerdenOS на ДОВІЛЬНИЙ blockdev_t: IDE-диск, USB-флешку (а згодом AHCI/NVMe).
 * Нічого не знає про UI та конкретні драйвери — тому тестується на хості з файлом-образом
 * (test/run_installer_tests.sh).
 *
 * Що лежить на диску після встановлення:
 *
 *   LBA 0          MBR: boot-код GRUB (440 Б) + підпис диска + таблиця розділів + 55AA
 *   LBA 1..N       core.img GRUB (BIOS/MBR-gap), N <= 2047
 *   LBA 2048..     єдиний розділ FAT32 (тип 0x0C для флешки, 0xEF для фіксованого диска), активний
 *       /boot/kernel.bin
 *       /boot/grub/grub.cfg
 *       /EFI/BOOT/BOOTX64.EFI          (GRUB для UEFI; якщо збірка його має)
 *   останні 34 сектори — занулені (старий резервний GPT не має воскреснути)
 *
 * Тобто той самий диск стартує і в BIOS/CSM, і в UEFI.
 */

#define INST_OK          0
#define INST_E_IO       (-1)   /* помилка читання/запису диска */
#define INST_E_SIZE     (-2)   /* диск замалий (< INST_MIN_MB) або ядро не влізло */
#define INST_E_SECTOR   (-3)   /* поки підтримуємо лише 512-байтні сектори */
#define INST_E_FS       (-4)   /* помилка FAT; код — у installer_fat_error() */
#define INST_E_PAYLOAD  (-5)   /* нема ядра/GRUB у цій збірці */
#define INST_E_VERIFY   (-6)   /* прочитане назад не збіглось із записаним */
#define INST_E_RO       (-7)   /* пристрій тільки для читання (перемичка на флешці) */

#define INST_MIN_MB      128
#define INST_PART_START  2048  /* перший розділ з 1 МіБ: у проміжку живе core.img GRUB */
#define INST_TAIL_WIPE   34

/* Що записувати. Усе, крім efi, обов'язкове. Вказівники мають жити до кінця виклику. */
typedef struct {
    const uint8_t *kernel;     uint32_t kernel_size;     /* kernel.bin (multiboot2 ELF) */
    const uint8_t *grub_cfg;   uint32_t grub_cfg_size;   /* grub.cfg для встановленої системи */
    const uint8_t *bios_boot;  uint32_t bios_boot_size;  /* >= 440 Б: boot.img GRUB, вже з патчем */
    const uint8_t *bios_core;  uint32_t bios_core_size;  /* core.img GRUB з патчем blocklist */
    const uint8_t *efi;        uint32_t efi_size;        /* BOOTX64.EFI або NULL/0 */
    uint32_t       disk_sig;   /* 32-бітний підпис диска для MBR (кожен виклик — новий) */
    const char    *label;      /* мітка тому, наприклад "MERDENOS" */
} install_payload_t;

typedef void (*install_progress_fn)(void *arg, const char *step, int percent);

/*
 * removable: 1 — USB-флешка (розділ 0x0C, лишається "звичайною" флешкою для Windows/Linux),
 *            0 — фіксований диск (розділ 0xEF: UEFI-прошивки так охочіше знаходять ESP).
 * progress може бути NULL. Повертає INST_OK або INST_E_*.
 */
int  installer_run(blockdev_t *bd, int removable, const install_payload_t *p,
                   install_progress_fn progress, void *arg);

const char *installer_strerror(int code);
int         installer_fat_error(void);     /* FAT_E_*, якщо останній збій був INST_E_FS */

/* Чи схожий диск на носій, з якого ми завантажилися (гібридний ISO: "CD001" на LBA 64).
 * Встановлювати на нього не можна — це знищило б живу систему. */
int  installer_is_live_medium(blockdev_t *bd);

#endif
