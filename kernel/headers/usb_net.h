#ifndef USB_NET_H
#define USB_NET_H
#include <stdint.h>
#include "xhci.h"

/* USB tethering (phone as a network adapter): RNDIS (Android default) and CDC-ECM.
 * Add usb_net_probe to the probe chain used with xhci_scan() and call usb_net_forget_all() before every re-scan. */
int         usb_net_probe(xhci_dev_t *d, void *arg);   /* 1 = claimed */
void        usb_net_forget_all(void);
int         usb_net_present(void);                     /* adapter attached and alive */
int         usb_net_link_up(void);
const char *usb_net_name(void);                        /* "RNDIS" / "CDC-ECM" / "" */
const char *usb_net_status(void);                      /* one human readable line */
uint16_t    usb_net_vid(void);
uint16_t    usb_net_pid(void);
uint32_t    usb_net_rx_frames(void);
uint32_t    usb_net_tx_frames(void);
uint32_t    usb_net_errors(void);
#endif