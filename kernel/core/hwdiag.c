/* WP-295: the PCI / Wi-Fi diagnostic. One report that answers "why is the Wi-Fi card not working" from a
 * single photograph: the Intel Wi-Fi driver steps with their results first, then every PCI function with
 * vendor:device, subsystem, class, revision and BARs.
 *
 *  - always: the lines go to the kernel log (serial, and the console scroll-back) as "hwdiag: ..." and into
 *    /proc/pcidiag (cat it from a shell);
 *  - boot option `pcidiag` (GRUB entry "Monis (PCI + Wi-Fi diagnostic, text mode)"): the text console is
 *    cleared and the report is shown page by page, 20 s a page, three rounds, so there is time to photograph
 *    every page; then the boot goes on. */
#include "pci.h"
#include "lib.h"
#include "fs.h"
#include "arch.h"
#include "hw.h"
#include "drivers.h"
#include "multiboot2.h"
#include "../net/iwlwifi/iwl.h"

#define MAXL 160
#define LW   200
static char lines[MAXL][LW];
static int nl;
static char text[MAXL * (LW + 1)];

static void add(const char *s)
{
    if (nl < MAXL) {
        strlcpy(lines[nl], s, LW);
        nl++;
    }
}

static void collect(void)
{
    nl = 0;
    add("Monis PCI and Wi-Fi diagnostic (WP-295)");
    if (iwl_seen()) {
        iwl_diag_lines(add);
    } else {
        int intel_net = 0;
        for (int i = 0; i < pci_count(); i++) {
            const struct pci_info *e = pci_info_at(i);
            if (e->dev.vendor == 0x8086 && e->dev.class_code == 0x02)
                intel_net++;
        }
        char l[LW];
        ksnprintf(l, sizeof l, "IWL: the Intel Wi-Fi driver was never started: no matching function (%d Intel network functions)",
                  intel_net);
        add(l);
        add("IWL: cause: id/class not found by the scan, or another vendor's card (see the list below)");
    }
    pci_diag_print(add);
}

void hwdiag_run(void)
{
    if (cmdline_has("pcidiag")) {                       /* the diagnostic entry also cross-checks through the ECAM window */
        int added = pci_scan_ecam();
        kprintf("hwdiag: ECAM cross-check added %d function(s) the port scan did not see\n", added);
    }
    collect();
    size_t len = 0;
    for (int i = 0; i < nl; i++) {
        kprintf("hwdiag: %s\n", lines[i]);
        len += (size_t)ksnprintf(text + len, sizeof text - len, "%s\n", lines[i]);
    }
    vfs_write_file("/proc/pcidiag", text, len);
    if (!cmdline_has("pcidiag"))
        return;

    /* wrap every report line to the console width so nothing is cut off in the photograph */
    int rows = console_rows(), cols = console_cols();
    int w = cols > 20 ? cols - 1 : 79;
    static char disp[MAXL * 4][LW];
    int nd = 0;
    for (int i = 0; i < nl; i++) {
        size_t slen = strlen(lines[i]), pos = 0;
        int first = 1;
        while (pos < slen && nd < MAXL * 4) {
            int room = first ? w : w - 2;
            if (room > LW - 4)
                room = LW - 4;
            size_t take = slen - pos < (size_t)room ? slen - pos : (size_t)room;
            ksnprintf(disp[nd++], LW, "%s%.*s", first ? "" : "  ", (int)take, lines[i] + pos);
            pos += take;
            first = 0;
        }
    }
    int per = rows > 8 ? rows - 3 : 20;
    int pages = (nd + per - 1) / per;
    for (int round = 1; round <= 3; round++) {
        for (int p = 0; p < pages; p++) {
            char buf[LW + 8];
            console_write("\x1b[2J\x1b[H", 7);
            int n = ksnprintf(buf, sizeof buf, "PCI/Wi-Fi diagnostic page %d of %d (round %d of 3, 20 s a page)\n", p + 1, pages, round);
            console_write(buf, (size_t)n);
            for (int i = p * per; i < nd && i < (p + 1) * per; i++) {
                n = ksnprintf(buf, sizeof buf, "%s\n", disp[i]);
                console_write(buf, (size_t)n);
            }
            for (int s = 0; s < 20; s++)
                mdelay(1000);
        }
    }
    console_write("\x1b[2J\x1b[H", 7);
}
