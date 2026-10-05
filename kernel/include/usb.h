#pragma once
#include "types.h"

struct ehci;
struct usb_ep;

struct usb_dev {
    struct ehci *hc;
    uint8_t addr;
    uint8_t depth;              /* 0 = on a root port */
    uint16_t mps0;
    struct usb_ep *ep0;
    uint16_t vendor, product;
    uint8_t dev_class;
};

#define USB_OK       0
#define USB_ERROR   (-1)
#define USB_STALL   (-2)
#define USB_TIMEOUT (-3)

/* ehci.c: USB 2.0 host controllers (polling, asynchronous schedule only) */
void ehci_init_all(void);
struct usb_ep *ehci_ep_open(struct ehci *h, uint8_t addr, uint8_t num, uint16_t mps, bool control);
struct usb_ep *ehci_default_ep(struct ehci *h);
uint8_t ehci_next_address(struct ehci *h);
void ehci_ep_reset_toggle(struct usb_ep *ep);
int ehci_control(struct usb_dev *d, uint8_t reqtype, uint8_t req, uint16_t value, uint16_t index,
                 void *data, uint16_t len);
int ehci_bulk(struct usb_ep *ep, bool in, const uint64_t *pages, size_t offset, size_t len);   /* WP-226: chained qTDs, up to ~1 MiB */

/* usb.c: enumeration and hubs */
int usb_enumerate(struct ehci *h, int depth);
int usb_device_count(void);

/* msd.c: USB mass storage (bulk-only transport, SCSI) */
int msd_attach(struct usb_dev *d, uint8_t iface, uint8_t ep_in, uint16_t mps_in,
               uint8_t ep_out, uint16_t mps_out);
extern bool usb_legacy_path;               /* WP-226: `usbslow` boot option = the old 16 KiB bounce-copy behaviour, for comparison */
int usb_stat_text(char *buf, size_t cap);      /* WP-226: /proc/usbstat */
void usb_stat_log(const char *when);
