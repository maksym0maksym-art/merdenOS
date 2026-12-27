/* Тестовий користувацький ELF без libc: перевіряє write, brk, mmap2, uname, exit. */
static inline int sys3(int n, int a, int b, int c)
{
    int r;
    __asm__ volatile ("int $0x80" : "=a"(r) : "a"(n), "b"(a), "c"(b), "d"(c) : "memory");
    return r;
}

static inline int sys_mmap2(int len, int prot, int flags)
{
    int r;
    __asm__ volatile ("push %%ebp\n\txor %%ebp, %%ebp\n\tint $0x80\n\tpop %%ebp"
                      : "=a"(r)
                      : "a"(192), "b"(0), "c"(len), "d"(prot), "S"(flags), "D"(-1)
                      : "memory");
    return r;
}

static void say(const char *s)
{
    int n = 0;
    while (s[n]) n++;
    sys3(4, 1, (int)s, n);
}

void _start(void)
{
    say("Hello from a real ELF in ring 3 (paging on)!\n");

    int top = sys3(45, 0, 0, 0);
    int nb = sys3(45, top + 0x3000, 0, 0);
    if (nb == top + 0x3000) {
        *(volatile int *)(top + 0x2FFC) = 0x1234;
        say(*(volatile int *)(top + 0x2FFC) == 0x1234 ? "brk ok\n" : "brk BAD readback\n");
    } else {
        say("brk FAILED\n");
    }

    unsigned m = (unsigned)sys_mmap2(65536, 3, 0x22);          /* PROT_READ|WRITE, MAP_PRIVATE|MAP_ANONYMOUS */
    if (m < 0xFFFFF000u) {
        *(volatile int *)(m + 65532) = 0x5678;
        say(*(volatile int *)(m + 65532) == 0x5678 && *(volatile int *)m == 0 ? "mmap ok\n" : "mmap BAD\n");
    } else {
        say("mmap FAILED\n");
    }

    char u[6 * 65];
    if (sys3(122, (int)u, 0, 0) == 0) {
        say("uname: ");
        say(u);
        say(" ");
        say(u + 4 * 65);
        say("\n");
    }

    sys3(1, 42, 0, 0);
    for (;;) ;
}
