#ifndef MERDEN_CFG_H
#define MERDEN_CFG_H
#include <stdint.h>

enum { PROMPT_KALI = 0, PROMPT_CLASSIC, PROMPT_MINIMAL, PROMPT_BRACKET, PROMPT_COUNT };

typedef struct { char user[16]; char host[16]; int prompt; } merden_cfg_t;
extern merden_cfg_t g_cfg;

void cfg_defaults(void);
void cfg_from_cmdline(void);   /* викликати після bootmod_init() */
#endif