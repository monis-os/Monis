#pragma once
#include "types.h"

struct ehci;
struct xhci;
struct usb_ep;

/* One USB device, on either host controller type (exactly one of hc / xhc is set). */
struct usb_dev {
    struct ehci *hc;            /* EHCI controller, or NULL */
    struct xhci *xhc;           /* WP-233: xHCI controller, or NULL */
    struct usb_dev *parent;     /* the hub it hangs off (xHCI only), NULL on a root port */
    uint8_t addr;               /* EHCI: the USB address */
    uint8_t depth;              /* 0 = on a root port */
    uint8_t slot;               /* xHCI slot id */
    uint8_t speed;              /* xHCI speed id: 1 full, 2 low, 3 high, 4 super, 5 super+ */
    uint8_t rootport;           /* xHCI root port number (1-based) */
    uint8_t parent_port;        /* port on the parent hub (1-based) */
    uint8_t nports;             /* hub: number of downstream ports */
    uint16_t mps0;
    struct usb_ep *ep0;
    uint16_t vendor, product;
    uint8_t dev_class;
    uint32_t route;             /* xHCI route string */
    bool present;               /* slot of the device table is in use */
    bool gone;                  /* unplugged: every transfer fails at once */
    bool is_hub;
    bool dma64;                 /* the controller can DMA above 4 GiB */
    char driver[16];
    char name[40];
    char ctl[16];               /* "xhci 00:14.0" */
    char path[24];              /* "3" or "3.2" (root port . hub ports) */
    uint8_t config;             /* WP-252: SET_CONFIGURATION value, replayed after an EHCI recovery */
};

#define USB_OK       0
#define USB_ERROR   (-1)
#define USB_STALL   (-2)
#define USB_TIMEOUT (-3)

#define USB_EP_BULK 2
#define USB_EP_INT  3

/* ehci.c: USB 2.0 host controllers (polling, asynchronous schedule only) */
void ehci_init_all(void);
struct usb_ep *ehci_ep_open(struct ehci *h, uint8_t addr, uint8_t num, uint16_t mps, bool control);
struct usb_ep *ehci_default_ep(struct ehci *h);
uint8_t ehci_next_address(struct ehci *h);
void ehci_ep_reset_toggle(struct usb_ep *ep);
int ehci_control(struct usb_dev *d, uint8_t reqtype, uint8_t req, uint16_t value, uint16_t index,
                 void *data, uint16_t len);
int ehci_bulk(struct usb_ep *ep, bool in, const uint64_t *pages, size_t offset, size_t len);   /* WP-226: chained qTDs, up to ~1 MiB */
const char *ehci_name(struct ehci *h);
int ehci_dump_text(char *buf, size_t cap);          /* WP-270: the first three failure dumps */
extern char usb_last_error[100];
extern uint32_t usb_fail_total;
/* WP-270: the SCSI command and BOT phase in flight, for the failure dumps */
struct usb_cmdctx { uint8_t op; uint64_t lba; uint32_t len; const char *phase; };
extern struct usb_cmdctx usb_cmdctx;
void usb_stat_publish(void);                        /* native /proc/usbstat */
bool ehci_reset_port(struct ehci *h, int i);
bool ehci_recover(struct ehci *h);                  /* WP-252: reset the controller and replay the enumeration */
bool ehci_need_recover(struct ehci *h);
void ehci_inject_next(void);                        /* WP-252: the next bulk transfer never starts (self-test) */
void ehci_stats(uint64_t *timeouts, uint64_t *halts, uint64_t *recoveries, int *dead);
bool usb_hc_failed(struct usb_dev *d);              /* the controller of d timed out and wants a recovery */
bool usb_hc_recover(struct usb_dev *d);

/* xhci.c: USB 3 host controllers (WP-233). Polled event ring, one sync transfer at a time. */
void xhci_init_all(void);
void xhci_poll(void);                   /* from the timer tick: drain the event ring */
void xhci_deferred(void);               /* from the idle loop / return to user: hot plug, recovery */
bool xhci_work_pending(void);
int xhci_control(struct usb_dev *d, uint8_t reqtype, uint8_t req, uint16_t value, uint16_t index,
                 void *data, uint16_t len);
int xhci_bulk(struct usb_dev *d, struct usb_ep *ep, bool in, const uint64_t *pages, size_t offset, size_t len);
struct usb_ep *xhci_ep_open(struct usb_dev *d, uint8_t epaddr, uint8_t type, uint16_t mps, uint8_t interval,
                            uint8_t burst);
void xhci_ep_reset(struct usb_dev *d, struct usb_ep *ep);
int xhci_int_start(struct usb_dev *d, struct usb_ep *ep, void *ctx, uint8_t len);
int xhci_int_start_cb(struct usb_dev *d, struct usb_ep *ep, void *ctx, uint8_t len,
                      void (*cb)(void *ctx, const uint8_t *data, int len));
int xhci_update_hub(struct usb_dev *d, int nports, int ttt, bool mtt);
int xhci_enumerate_port(struct xhci *x, int port);
int xhci_alloc_device(struct usb_dev *d);       /* Enable Slot + Address Device for a prepared d */
int xhci_fix_ep0(struct usb_dev *d, uint16_t mps);
void xhci_free_device(struct usb_dev *d);

/* usb.c: enumeration, hubs, the table behind /proc/usb */
int usb_enumerate(struct ehci *h, int depth, struct usb_dev *parent, uint8_t port);   /* port: root port or hub port, 1-based */
int usb_enumerate_xhci(struct xhci *x, struct usb_dev *parent, uint8_t port, uint8_t speed, uint8_t rootport);
int usb_device_count(void);
int usb_dev_capacity(void);
struct usb_dev *usb_dev_at(int idx);
void usb_publish(void);                         /* rewrite /proc/usb */
void usb_remove_port(struct xhci *x, int rootport);
void usb_deferred(void);                        /* hot plug work; call from a context that may spin */
void usb_poll(void);                            /* timer tick: events, then HID reports */
struct usb_dev *usb_dev_new(void);
const char *usb_speed_name(uint8_t speed);
void xhci_name_to(struct xhci *x, char *buf, size_t n);

/* Host controller abstraction used by the class drivers */
int usb_control(struct usb_dev *d, uint8_t reqtype, uint8_t req, uint16_t value, uint16_t index,
                void *data, uint16_t len);
int usb_bulk(struct usb_dev *d, struct usb_ep *ep, bool in, const uint64_t *pages, size_t offset, size_t len);
struct usb_ep *usb_ep_open(struct usb_dev *d, uint8_t epaddr, uint8_t type, uint16_t mps, uint8_t interval,
                           uint8_t burst);
void usb_ep_clear_halt(struct usb_dev *d, struct usb_ep *ep, uint8_t epaddr);   /* CLEAR_FEATURE + host-side reset */

/* msd.c: USB mass storage (bulk-only transport, SCSI) */
int msd_attach(struct usb_dev *d, uint8_t iface, struct usb_ep *ep_in, uint8_t ep_in_addr,
               struct usb_ep *ep_out, uint8_t ep_out_addr);
void msd_detach(struct usb_dev *d);
extern bool usb_legacy_path;               /* WP-226: `usbslow` boot option = the old 16 KiB bounce-copy behaviour, for comparison */
int usb_stat_text(char *buf, size_t cap);      /* WP-226: /proc/usbstat */
void usb_stat_log(const char *when);

/* hid.c: boot keyboards, mice and report-protocol pointers (xHCI) */
int hid_attach(struct usb_dev *d, uint8_t iface, uint8_t sub, uint8_t proto, struct usb_ep *ep, uint8_t ep_addr,
               uint8_t mps, const uint8_t *hid_desc, bool *used_ep);
void hid_detach(struct usb_dev *d);
void hid_input(void *ctx, const uint8_t *data, int len);       /* from the xHCI event handler */
int hid_panic_poll(void);                                      /* panic screen: poll, returns r / d / 0 */
void hid_drain(void);                                          /* timer tick */

/* bt.c: USB Bluetooth HCI transport (WP-304) */
bool bt_is_device(struct usb_dev *d, uint8_t if_cls, uint8_t if_sub, uint8_t if_proto);
int bt_attach(struct usb_dev *d, uint8_t iface, struct usb_ep *ep_evt, uint8_t ep_evt_addr, uint8_t ep_evt_mps,
              struct usb_ep *ep_acl_in, struct usb_ep *ep_acl_out);
void bt_detach(struct usb_dev *d);
void bt_drain(void);
void bt_publish(void);
void bt_init(void);
int bt_ctl(int op, void *arg, size_t count);
