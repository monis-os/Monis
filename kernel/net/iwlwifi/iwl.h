/* Intel AX201 (and family) Wi-Fi driver, stage A: firmware boot and a first host command
 * exchange. No scanning, no association. See docs/design/ax201.md. */
#pragma once
#include "types.h"
#include "pci.h"

/* true if this PCI function is an Intel Wi-Fi chip this driver knows (stage A only drives the
 * "Qu/QuZ" CNVi family, 8086:06F0 among them; the others are recognised and left alone) */
bool iwl_match(uint16_t vendor, uint16_t device);
/* WP-295: Intel function in the id table (any class), or an unlisted Intel class-0280 function (diagnostic only) */
bool iwl_candidate(const struct pci_info *e);
/* WP-295: the step-by-step report (PCI id, table match, every driver step with its result), line by line */
void iwl_diag_lines(void (*out)(const char *line));
/* bring the chip up as far as possible; never panics, never blocks longer than the bounded waits */
void iwl_probe(const struct pci_info *e);
/* a card of this family was found (even if it failed to start) */
bool iwl_seen(void);
bool iwl_running(void);
/* timer tick: drain firmware notifications */
void iwl_poll(void);
/* SYS_WIFI back end; same contract as wifi_ctl() */
int iwl_ctl(int op, void *arg, size_t count);
/* one line: why there is no working Wi-Fi (for `wifi status` when the state is NONE) */
const char *iwl_diag(void);
/* the last 64 log lines, oldest first, newline separated; returns bytes written */
size_t iwl_log_dump(char *buf, size_t cap);
size_t iwl_first_fail_dump(char *buf, size_t cap);   /* the first firmware failure, kept apart from the ring */
/* Stage B hardware primitives used by wifi.c */
const uint8_t *iwl_mac(void);
int iwl_start_scan(void);
bool iwl_scan_done(void);
int iwl_tune_channel(uint8_t ch, const uint8_t *bssid);
int iwl_set_assoc(const uint8_t *bssid, uint16_t aid);
int iwl_tx_frame(const void *mpdu, size_t len);
void wifi_rx_mpdu(const uint8_t *mpdu, size_t len, int rssi, uint8_t channel);
