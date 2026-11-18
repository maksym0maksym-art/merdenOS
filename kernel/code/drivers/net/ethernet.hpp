#pragma  once 

#include <stdint.h>

extern "C" {
#include "netdev.h"
}

#define ETHERNET_HEADER_LEN     14
#define ETHERNET_MIN_FRAME_LEN  60
#define ETHERNET_MAX_PAYLOAD    1500

#define ETHERTYPE_IPV4  0x0800
#define ETHERTYPE_ARP   0x0806

#define ETHERNET_MAX_HANDLERS 8

typedef void (*ethernet_receive_fn)(
    struct net_device *dev,
    const uint8_t *src_mac,
    const uint8_t *payload,
    uint32_t payload_len
);

struct ethernet_handler {
    uint16_t ethertype;
    ethernet_receive_fn callback;
};

#ifdef __cplusplus
extern "C" {
#endif

int ethernet_init(void);

int ethernet_register_handler(
    uint16_t ethertype,
    ethernet_receive_fn callback
);

int ethernet_send(
    struct net_device *dev,
    const uint8_t *dest_mac,
    uint16_t ethertype,
    const uint8_t *payload,
    uint32_t payload_len
);

void ethernet_receive_frame(
    struct net_device *dev,
    const uint8_t *frame,
    uint32_t frame_len
);

#ifdef __cplusplus
}
#endif