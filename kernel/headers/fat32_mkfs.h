#ifndef FAT32_MKFS_H
#define FAT32_MKFS_H

#include <stdint.h>
#include "blockdev.h"

/*
 * Форматування FAT32 ("mkfs.fat -F 32").
 *
 *   bd              — пристрій, ПОЧИНАЮЧИ З ЙОГО LBA 0 лежить новий том (для розділу передавайте
 *                     "вікно" із зсувом, див. installer.c: part_bd_t);
 *   hidden_sectors  — де том лежить на справжньому диску (поле BPB "hidden sectors"; 0 для
 *                     "суперфлопі");
 *   total_sectors   — розмір тому в блоках bd->block_size;
 *   label           — мітка (до 11 символів ASCII) або NULL;
 *   serial          — серійний номер тому.
 *
 * Розмір кластера обирається за таблицею Microsoft, але так, щоб кластерів було >= 65525:
 * інакше Windows/UEFI вважатимуть том FAT16 і не змонтують. Тому мінімальний том ~32 МіБ.
 * Дані й FAT вирівняні на 4 КіБ. Створюються: BPB + резервна копія (сектор 6), FSInfo,
 * дві копії FAT, порожній корінь (+ запис мітки тому).
 *
 * Повертає FAT_OK, FAT_E_IO, FAT_E_INVAL (малий/завеликий том, дивний розмір блока), FAT_E_RO.
 */
int fat_format(blockdev_t *bd, uint32_t hidden_sectors, uint32_t total_sectors,
               const char *label, uint32_t serial);

#endif
