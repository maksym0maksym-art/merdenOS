/* Падає на запису в NULL: ядро має вбити процес з #PF, а не перезавантажитись. */
static void say(const char *s)
{
    int n = 0;
    while (s[n]) n++;
    __asm__ volatile ("int $0x80" : : "a"(4), "b"(1), "c"(s), "d"(n) : "memory");
}

void _start(void)
{
    say("About to write to NULL (must be a page fault)...\n");
    *(volatile int *)0 = 1;
    say("BUG: survived\n");
    __asm__ volatile ("int $0x80" : : "a"(1), "b"(0));
    for (;;) ;
}
