#include "merden_cfg.h"
#include "../../kernel/headers/bootmod.h"

merden_cfg_t g_cfg = { "rose", "rose", PROMPT_KALI };

void cfg_defaults(void)
{
    const char *u = "rose"; int i;
    for (i = 0; u[i]; i++) { g_cfg.user[i] = u[i]; g_cfg.host[i] = u[i]; }
    g_cfg.user[i] = g_cfg.host[i] = 0;
    g_cfg.prompt = PROMPT_KALI;
}

static int valid(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_'; }

static void put(char *dst, const char *s, int n)
{
    int k = 0;
    for (int i = 0; i < n && k < 15; i++) if (valid(s[i])) dst[k++] = s[i];
    if (k) dst[k] = 0;                      /* порожнє значення не приймаємо */
}

static int key_is(const char *s, int n, const char *key)
{
    int i = 0;
    for (; key[i]; i++) if (i >= n || s[i] != key[i]) return 0;
    return i == n;
}

void cfg_from_cmdline(void)
{
    const char *c = bootmod_cmdline();
    if (!c) return;
    while (*c) {
        while (*c == ' ') c++;
        const char *s = c;
        while (*c && *c != ' ') c++;
        const char *eq = s;
        while (eq < c && *eq != '=') eq++;
        if (eq == c) continue;
        int kl = (int)(eq - s), vl = (int)(c - eq - 1);
        const char *v = eq + 1;
        if      (key_is(s, kl, "user"))   put(g_cfg.user, v, vl);
        else if (key_is(s, kl, "host"))   put(g_cfg.host, v, vl);
        else if (key_is(s, kl, "prompt") && vl == 1 && v[0] >= '0' && v[0] < '0' + PROMPT_COUNT)
            g_cfg.prompt = v[0] - '0';
    }
}