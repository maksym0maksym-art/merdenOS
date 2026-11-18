/*
 * Мінімальні mem*-функції для ядра. gcc має право сам вставити виклик
 * memcpy/memset (копіювання структур, ініціалізація масивів), а libc у ядра немає.
 * Символи weak: якщо в проєкті з'явиться інша реалізація (наприклад AHCI.c), конфлікту не буде.
 *
 * Раніше це були побайтові цикли — а memcpy/memset викликають PNG-декодер, браузер, kmalloc,
 * копіювання структур тощо, тож усе ядро ішло повільно. Тепер: rep movsl/stosl (по 4 байти за такт,
 * на сучасних CPU — "fast strings"), а хвіст — побайтово. Через inline asm gcc не може перетворити
 * тіло на виклик самої себе.
 */
#include <stddef.h>
#include <stdint.h>

__attribute__((weak)) void *memset(void *dest, int value, size_t n) {
    void *ret = dest;
    uint32_t v = (uint8_t)value;
    v |= v << 8;
    v |= v << 16;
    size_t words = n >> 2, tail = n & 3;
    if (words) __asm__ volatile ("cld; rep stosl" : "+D"(dest), "+c"(words) : "a"(v) : "memory");
    if (tail)  __asm__ volatile ("cld; rep stosb" : "+D"(dest), "+c"(tail)  : "a"(v) : "memory");
    return ret;
}

__attribute__((weak)) void *memcpy(void *dest, const void *src, size_t n) {
    void *ret = dest;
    size_t words = n >> 2, tail = n & 3;
    if (words) __asm__ volatile ("cld; rep movsl" : "+D"(dest), "+S"(src), "+c"(words) :: "memory");
    if (tail)  __asm__ volatile ("cld; rep movsb" : "+D"(dest), "+S"(src), "+c"(tail)  :: "memory");
    return ret;
}

__attribute__((weak)) void *memmove(void *dest, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dest;
    const unsigned char *s = (const unsigned char *)src;
    if (d == s || n == 0) return dest;
    if (d < s || d >= s + n) return memcpy(dest, src, n);      /* без небезпечного перекриття — вперед */

    /* перекриття, dest вище за src: копіюємо з кінця (std; rep movs йде назад) */
    d += n - 1; s += n - 1;
    size_t bytes = n & 3, words;
    if (bytes) {
        __asm__ volatile ("std; rep movsb; cld" : "+D"(d), "+S"(s), "+c"(bytes) :: "memory");
    }
    words = n >> 2;
    if (words) {
        d -= 3; s -= 3;
        __asm__ volatile ("std; rep movsl; cld" : "+D"(d), "+S"(s), "+c"(words) :: "memory");
    }
    return dest;
}

__attribute__((weak)) int memcmp(const void *a, const void *b, size_t n) {
    const unsigned char *x = (const unsigned char *)a;
    const unsigned char *y = (const unsigned char *)b;
    for (size_t i = 0; i < n; i++)
        if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}
