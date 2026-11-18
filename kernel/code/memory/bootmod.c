#include <stdint.h>
#include "../../headers/bootmod.h"

#define MB2_TAG_END     0u
#define MB2_TAG_MODULE  3u

static uint32_t mbi;

void bootmod_init(uint32_t mbi_addr) { mbi = mbi_addr; }

/* чи містить рядок cmd (довжиною не більше max) слово, що дорівнює name або закінчується на "/name" */
static int cmd_has_name(const char *cmd, uint32_t max, const char *name) {
    uint32_t nl = 0; while (name[nl]) nl++;
    uint32_t i = 0;
    while (i < max && cmd[i]) {
        while (i < max && cmd[i] == ' ') i++;
        uint32_t s = i;
        while (i < max && cmd[i] && cmd[i] != ' ') i++;
        uint32_t wl = i - s;
        if (wl >= nl) {
            uint32_t k = 0;
            while (k < nl && cmd[s + wl - nl + k] == name[k]) k++;
            if (k == nl && (wl == nl || cmd[s + wl - nl - 1] == '/')) return 1;
        }
    }
    return 0;
}

const uint8_t *bootmod_find(const char *name, uint32_t *size) {
    if (!mbi) return 0;
    uint32_t total = *(const uint32_t *)(uintptr_t)mbi;
    uint32_t off = 8;
    while (off + 8 <= total) {
        const uint32_t *t = (const uint32_t *)(uintptr_t)(mbi + off);
        uint32_t type = t[0], sz = t[1];
        if (type == MB2_TAG_END || sz < 8 || sz > total - off) break;
        if (type == MB2_TAG_MODULE && sz >= 16) {
            uint32_t start = t[2], end = t[3];
            if (end >= start && cmd_has_name((const char *)&t[4], sz - 16, name)) {
                if (size) *size = end - start;
                return (const uint8_t *)(uintptr_t)start;
            }
        }
        off += (sz + 7u) & ~7u;
    }
    return 0;
}

#define MB2_TAG_CMDLINE 1u

const char *bootmod_cmdline(void) {
    if (!mbi) return 0;
    uint32_t total = *(const uint32_t *)(uintptr_t)mbi;
    uint32_t off = 8;
    while (off + 8 <= total) {
        const uint32_t *t = (const uint32_t *)(uintptr_t)(mbi + off);
        uint32_t type = t[0], sz = t[1];
        if (type == MB2_TAG_END || sz < 8 || sz > total - off) break;
        if (type == MB2_TAG_CMDLINE) return (const char *)&t[2];
        off += (sz + 7u) & ~7u;
    }
    return 0;
}