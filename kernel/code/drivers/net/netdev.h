#ifndef MERDEN_NETDEV_H
#define MERDEN_NETDEV_H

#include <stdint.h>

#define NETDEV_MAX_DEVICES 8
#define NETDEV_NAME_LEN    16
#define NETDEV_MAC_LEN     6

#define NETDEV_OK          0
#define NETDEV_ERR         (-1)
#define NETDEV_ERR_FULL    (-2)
#define NETDEV_ERR_INVALID (-3)
#define NETDEV_ERR_NOSPACE (-4)

struct net_device;

typedef int (*netdev_transmit_fn)(
    struct net_device *dev,
    const uint8_t *data,
    uint32_t length
);

typedef void (*netdev_poll_fn)(
    struct net_device *dev
);

typedef void (*netdev_receive_fn)(
    struct net_device *dev,
    const uint8_t *data,
    uint32_t length
);

struct net_device {
    char name[NETDEV_NAME_LEN];
    uint8_t mac[NETDEV_MAC_LEN];

    uint16_t mtu;
    uint8_t registered;

    void *driver_data;

    netdev_transmit_fn transmit;
    netdev_poll_fn poll;
};

int netdev_register(struct net_device *dev);
uint32_t netdev_count(void);
struct net_device *netdev_get(uint32_t index);

int netdev_send(
    struct net_device *dev,
    const uint8_t *data,
    uint32_t length
);

void netdev_set_receive_handler(netdev_receive_fn handler);

void netdev_receive(
    struct net_device *dev,
    const uint8_t *data,
    uint32_t length
);

void netdev_poll_all(void);

#endif