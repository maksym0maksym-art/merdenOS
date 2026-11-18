#include "ethernet.hpp"
#include "netdev.h"

static ethernet_handler handlers[ETHERNET_MAX_HANDLERS];
static uint32_t handler_count = 0;

static void ethernet_copy
(
    uint8_t *dest, 
    const uint8_t *src, 
    uint32_t len
)
{
    for (uint32_t i = 0; i < len; i++)
    {
        dest[i] = src[i];
    }
}

static void ethetnet_zero(uint8_t *dest, uint32_t len)
{   
    for (uint32_t i = 0; i < len; i++)
    {
        dest[i] = 0;
    }
}

static void ethernet_zero(uint8_t *dest, uint32_t len)
{
    for(uint32_t i = 0; i < len; i++)
    {
        dest[i] = 0;
    }
}

extern "C" int ethernet_register_handler(uint16_t ethertype, ethernet_receive_fn callback)
{
    if (callback == nullptr)
    {
        return NETDEV_ERR_INVALID;
    }

    for (uint32_t i = 0; i < handler_count; i++)
    {
        if (handlers[i].ethertype == ethertype)
        {
            handlers[i].callback = callback;
            return NETDEV_OK;
        }
    }

    if (handler_count >= ETHERNET_MAX_HANDLERS)
    {
        return NETDEV_ERR_FULL;
    }

    handlers[handler_count].ethertype = ethertype;
    handlers[handler_count].callback  = callback;
    handler_count++;

    return NETDEV_OK;
}

extern "C" void ethernet_receive_frame(struct net_device *dev, const uint8_t *frame, uint32_t frame_len)
{
    if (dev == nullptr || frame == nullptr)
    {
        return;
    }

    if(!dev->registered || frame_len < ETHERNET_HEADER_LEN)
    {
        return;
    }

    uint16_t ethertype = ((uint16_t)frame[12] << 8) | (uint16_t)frame[13];

    const uint8_t *src_mac = &frame[6];
    const uint8_t *payload = &frame[ETHERNET_HEADER_LEN];

    uint32_t payload_len = frame_len - ETHERNET_HEADER_LEN;

      for (uint32_t i = 0; i < handler_count; i++)
    {
        if (handlers[i].ethertype == ethertype)
        {
            handlers[i].callback(
                dev,
                src_mac,
                payload,
                payload_len
            );

            return;
        }
    }
}

extern "C" int ethernet_init(void)
{
    netdev_set_receive_handler(ethernet_receive_frame);
    return NETDEV_OK;
}

extern "C" int ethernet_send(
    net_device *dev,
    const uint8_t *dest_mac,
    uint16_t ethertype,
    const uint8_t *payload,
    uint32_t payload_len
)
{
    if (dev == nullptr || dest_mac == nullptr)
    {
        return NETDEV_ERR_INVALID;
    }

    if (!dev->registered || dev->transmit == nullptr)
    {
        return NETDEV_ERR_INVALID;
    }

    if (payload_len != 0 && payload == nullptr)
    {
        return NETDEV_ERR_INVALID;
    }

    if (payload_len > ETHERNET_MAX_PAYLOAD ||
        payload_len > dev->mtu)
    {
        return NETDEV_ERR_NOSPACE;
    }

    uint32_t frame_len =
        ETHERNET_HEADER_LEN + payload_len;

    if (frame_len < ETHERNET_MIN_FRAME_LEN)
    {
        frame_len = ETHERNET_MIN_FRAME_LEN;
    }

    uint8_t frame[
        ETHERNET_HEADER_LEN + ETHERNET_MAX_PAYLOAD
    ];

    ethernet_copy(&frame[0], dest_mac, NETDEV_MAC_LEN);
    ethernet_copy(&frame[6], dev->mac, NETDEV_MAC_LEN);

    frame[12] = (uint8_t)(ethertype >> 8);
    frame[13] = (uint8_t)(ethertype & 0xFF);

    if (payload_len != 0)
    {
        ethernet_copy(
            &frame[ETHERNET_HEADER_LEN],
            payload,
            payload_len
        );
    }

    if (frame_len > ETHERNET_HEADER_LEN + payload_len)
    {
        ethernet_zero(
            &frame[ETHERNET_HEADER_LEN + payload_len],
            frame_len - ETHERNET_HEADER_LEN - payload_len
        );
    }

    return netdev_send(dev, frame, frame_len);
}