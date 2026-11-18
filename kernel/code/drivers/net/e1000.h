#ifndef MERDEN_E1000_H
#define MERDEN_E1000_H

#include <stdint.h>

struct net_device;

int e1000_init(void);

struct net_device *e1000_dev(void);

int e1000_link_up(void);

#endif