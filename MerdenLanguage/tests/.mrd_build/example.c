#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#ifndef CP_UTF8
#define CP_UTF8 65001
#endif
#endif

int main(void) {
    #ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    #endif
    long long md_value_0 = 3;
    while (((md_value_0) > (0))) {
        if (((md_value_0) == (2))) {
            printf("%s\n", "два!");
        }
        else {
            if (((md_value_0) == (1))) {
                printf("%s\n", "один!");
            }
            else {
                printf("count = %lld\n", md_value_0);
            }
        }
        md_value_0 = ((md_value_0) - (1));
    }
    printf("%lld\n", (long long)(md_value_0));
    return 0;
}
