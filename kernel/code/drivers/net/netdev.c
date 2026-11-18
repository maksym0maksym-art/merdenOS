#include "netdev.h"
#include <stdint.h>

#define NETDEV_ETH_HEADER_LEN 14

static struct net_device *devices[NETDEV_MAX_DEVICES];
static uint32_t devices_count = 0;

static netdev_receive_fn receive_handler = 0;

int netdev_register(struct net_device *dev)
{
    if(dev == 0 ||
        dev->name[0] == '\0' ||
        dev->mtu == 0 ||
        dev->transmit == 0)
    {
        return NETDEV_ERR_INVALID;
    }

    if(dev->registered)
    {
        return NETDEV_ERR_INVALID;
    }

    for(uint32_t i = 0; i < devices_count; i++)
    {
        if(devices[i] == dev)
        {
            return NETDEV_ERR_INVALID; 
        }
    }

    if(devices_count >= NETDEV_MAX_DEVICES)
    {
        return NETDEV_ERR_FULL;
    }

    devices[devices_count] = dev;
    devices_count++;

    dev->registered = 1;

    return NETDEV_OK; 
}

uint32_t netdev_count(void)
{
    return devices_count;
}

struct net_device *netdev_get(uint32_t index)
{
    if(index >= devices_count)
    {
        return 0;
    }

    return devices[index];
}

int netdev_send(
    struct net_device *dev,
    const uint8_t *data,
    uint32_t length
)
{
    if (dev == 0 || data == 0 || length == 0)
    {
        return NETDEV_ERR_INVALID;
    }

    if(!dev->registered || dev->transmit == 0)
    {
        return NETDEV_ERR_INVALID; 
    }

    if (length > (uint32_t)dev->mtu + NETDEV_ETH_HEADER_LEN)
    {
        return NETDEV_ERR_NOSPACE;
    }

    return dev->transmit(dev, data, length);
}

void netdev_set_receive_handler(netdev_receive_fn handler)
{
    receive_handler = handler;
}

void netdev_receive(
    struct net_device *dev, 
    const uint8_t *data,
    uint32_t length
)
{
    if (dev == 0 || data == 0 || length == 0)
    {
        return;
    }
    
    if (!dev->registered || receive_handler == 0)
    {
        return;
    }

    if(length > (uint32_t)dev->mtu + NETDEV_ETH_HEADER_LEN)
    {
        return;
    }

    receive_handler(dev, data, length);

}

void netdev_poll_all(void)
{
    for (uint32_t i = 0; i < devices_count; i++)
    {
        struct net_device *dev = devices[i];

        if(dev != 0  && dev->registered && dev->poll != 0)
        {
            dev->poll(dev);
        }
    }
}