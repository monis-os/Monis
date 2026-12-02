/* kmain: bring the machine up, start init and the desktop, then become the idle task. */
#include "types.h"
#include "arch.h"
#include "lib.h"
#include "pci.h"
#include "mm.h"
#include "sched.h"
#include "prof.h"
#include "fs.h"
#include "drivers.h"
#include "multiboot2.h"
#include "acpi.h"
#include "gfx.h"
#include "gui.h"
#include "tty.h"
#include "usb.h"
#include "persist.h"
#include "net.h"
#include "hda.h"
#include "hw.h"
#include "wcl.h"
#include "edid.h"
#include "cast.h"
#include <monis/keymap.h>

struct bootinfo bootinfo;

static void parse_multiboot(uint64_t mbi_phys)
{
    uint8_t *mbi = P2V(mbi_phys);
    uint32_t total = *(uint32_t *)mbi;
    bootinfo.mbi_start = mbi_phys;
    bootinfo.mbi_end = mbi_phys + total;

    for (uint8_t *p = mbi + 8; p + sizeof(struct mb2_tag) <= mbi + total;) {
        struct mb2_tag *tag = (struct mb2_tag *)p;
        if (tag->type == MB2_TAG_END || tag->size < 8)
            break;
        switch (tag->type) {
        case MB2_TAG_CMDLINE:
            strlcpy(bootinfo.cmdline, ((struct mb2_tag_string *)tag)->str, sizeof bootinfo.cmdline);
            break;
        case MB2_TAG_BOOTLOADER:
            strlcpy(bootinfo.loader, ((struct mb2_tag_string *)tag)->str, sizeof bootinfo.loader);
            break;
        case MB2_TAG_MODULE:
            if (bootinfo.mod_count < BOOT_MAX_MODS) {
                struct mb2_tag_module *m = (struct mb2_tag_module *)tag;
                struct boot_module *bm = &bootinfo.mods[bootinfo.mod_count++];
                bm->start = m->mod_start;
                bm->end = m->mod_end;
                strlcpy(bm->cmdline, m->cmdline, sizeof bm->cmdline);
            }
            break;
        case MB2_TAG_MEMINFO: {
            struct mb2_tag_meminfo *m = (struct mb2_tag_meminfo *)tag;
            bootinfo.mem_lower_kb = m->mem_lower;
            bootinfo.mem_upper_kb = m->mem_upper;
            break;
        }
        case MB2_TAG_MMAP: {
            struct mb2_tag_mmap *m = (struct mb2_tag_mmap *)tag;
            if (m->entry_size < sizeof(struct mb2_mmap_entry))
                break;
            for (uint8_t *e = m->entries; e + m->entry_size <= p + tag->size &&
                 bootinfo.mmap_count < BOOT_MAX_MMAP; e += m->entry_size)
                memcpy(&bootinfo.mmap[bootinfo.mmap_count++], e, sizeof(struct mb2_mmap_entry));
            break;
        }
        case MB2_TAG_FRAMEBUFFER: {
            struct mb2_tag_framebuffer *f = (struct mb2_tag_framebuffer *)tag;
            struct boot_fb *fb = &bootinfo.fb;
            fb->present = true;
            fb->addr = f->addr;
            fb->pitch = f->pitch;
            fb->width = f->width;
            fb->height = f->height;
            fb->bpp = f->bpp;
            fb->type = f->fb_type;
            if (f->fb_type == MB2_FB_RGB && tag->size >= 38) {
                fb->red_pos = f->red_pos;
                fb->red_size = f->red_size;
                fb->green_pos = f->green_pos;
                fb->green_size = f->green_size;
                fb->blue_pos = f->blue_pos;
                fb->blue_size = f->blue_size;
            }
            break;
        }
        case MB2_TAG_EFI32:
        case MB2_TAG_EFI64:
            bootinfo.boot_efi = true;
            break;
        case MB2_TAG_ACPI_NEW:
        case MB2_TAG_ACPI_OLD:
            if (tag->type == MB2_TAG_ACPI_NEW || !bootinfo.has_rsdp) {
                size_t n = MIN(tag->size - 8, sizeof bootinfo.rsdp);
                memset(bootinfo.rsdp, 0, sizeof bootinfo.rsdp);
                memcpy(bootinfo.rsdp, ((struct mb2_tag_acpi *)tag)->rsdp, n);
                bootinfo.has_rsdp = true;
            }
            break;
        }
        p += ALIGN_UP(tag->size, 8);
    }
}

static const char *cmdline_find(const char *key, size_t klen)
{
    const char *s = bootinfo.cmdline;
    while (*s) {
        while (*s == ' ')
            s++;
        const char *tok = s;
        while (*s && *s != ' ')
            s++;
        if ((size_t)(s - tok) >= klen && !strncmp(tok, key, klen) &&
            (tok[klen] == ' ' || tok[klen] == 0 || tok[klen] == '='))
            return tok;
    }
    return NULL;
}

bool cmdline_has(const char *word)
{
    return cmdline_find(word, strlen(word)) != NULL;
}

bool cmdline_get(const char *key, char *out, size_t n)
{
    size_t klen = strlen(key);
    const char *tok = cmdline_find(key, klen);
    if (!tok || tok[klen] != '=')
        return false;
    const char *v = tok + klen + 1;
    size_t len = 0;
    while (v[len] && v[len] != ' ')
        len++;
    if (n) {
        size_t c = MIN(len, n - 1);
        memcpy(out, v, c);
        out[c] = 0;
    }
    return true;
}

static void print_logo(void)
{
    kputs("\x1b[1;36m"
          "   __  __             _\n"
          "  |  \\/  | ___  _ __ (_)___\n"
          "  | |\\/| |/ _ \\| '_ \\| / __|\n"
          "  | |  | | (_) | | | | \\__ \\\n"
          "  |_|  |_|\\___/|_| |_|_|___/\x1b[0m\n");
    kprintf("  \x1b[1;37mMonis %s\x1b[0m - a small Unix-like operating system for x86_64\n\n",
            MONIS_VERSION);
}

static void make_proc_files(void)
{
    char buf[512];
    vfs_mkdir_p("/proc");
    vfs_write_file("/proc/cmdline", buf, (size_t)ksnprintf(buf, sizeof buf, "%s\n", bootinfo.cmdline));
    vfs_write_file("/proc/version", buf, (size_t)ksnprintf(buf, sizeof buf,
                   "Monis %s (gcc, built " __DATE__ " " __TIME__ ")\n", MONIS_VERSION));
    vfs_write_file("/proc/cpuinfo", buf, (size_t)ksnprintf(buf, sizeof buf,
                   "vendor     : %s\nmodel name : %s\nfamily     : %u\nmodel      : %u\n"
                   "stepping   : %u\nnx         : %s\ntsc MHz    : %u\n",
                   cpu.vendor, cpu.brand, cpu.family, cpu.model, cpu.stepping,
                   cpu.nx ? "yes" : "no", cpu.tsc_mhz));
    vfs_write_file("/proc/meminfo", "placeholder\n", 12);   /* Linux programs get generated text (linux_fs.c) */
    vfs_mkdir_p("/tmp");
    vfs_mkdir_p("/home");
}

/* WP-313: background kernel worker thread */
static int kworker_fn(void *arg)
{
    (void)arg;
    for (;;) {
        sleep_ms(250);
    }
    return 0;
}

void kmain(uint32_t magic, uint64_t mbi_phys)
{
    smp_early_init();                   /* WP-244: GS base = cpus[0] before anything reads `current` */
    boot_stamp("kernel entry");
    serial_init();
    if (magic == MB2_BOOTLOADER_MAGIC)
        parse_multiboot(mbi_phys);
    console_init();
    print_logo();
    if (magic != MB2_BOOTLOADER_MAGIC)
        panic("Monis must be started by a Multiboot2 boot loader (magic %#x)", magic);
    boot_ok("Booted by %s%s%s", bootinfo.loader[0] ? bootinfo.loader : "an unknown loader",
            bootinfo.cmdline[0] ? ", options: " : "", bootinfo.cmdline);
    if (fb_present())
        boot_ok("Display: %dx%d, %d-bit framebuffer", fb_width(), fb_height(), fb_bpp());
    else
        boot_ok("Display: VGA text mode, 80x25");

    gdt_init();
    idt_init();
    boot_ok("GDT, TSS and IDT loaded");

    cpu_init();
    boot_ok("CPU: %s, NX %s, %s enabled", cpu.brand, cpu.nx ? "on" : "off",
            cpu.avx2 ? "AVX2+XSAVE" : cpu.avx ? "AVX+XSAVE" : "SSE");

    pmm_init();
    boot_ok("Memory: %lu MiB usable, %lu MiB free",
            (unsigned long)((pmm_total_pages() * PAGE_SIZE) >> 20),
            (unsigned long)((pmm_free_pages() * PAGE_SIZE) >> 20));

    vmm_init();
    boot_ok("Paging: higher-half kernel, %lu MiB direct map",
            (unsigned long)(vmm_hhdm_size() >> 20));
    fb_init();
    if (fb_backbuffer() && !cmdline_has("text"))
        gui_bootscreen(40);

    pic_init();
    pit_init(1000);
    boot_ok("Interrupts: 8259 PIC remapped, PIT at 1000 Hz");

    rtc_init();
    struct rtc_time tm;
    rtc_to_time(rtc_now(), &tm);
    boot_ok("Clock: %04u-%02u-%02u %02u:%02u:%02u", tm.year, tm.month, tm.day,
            tm.hour, tm.minute, tm.second);

    char km[8] = "";
    cmdline_get("keymap", km, sizeof km);
    int keymap = KEYMAP_US;                           /* default: US English */
    bool forced = false;
    if (km[0]) {
        int l = kbd_layout_parse(km);
        if (l >= 0) {
            keymap = l;
            forced = true;
        }
    }
    keyboard_init(keymap, forced);
    boot_ok("Keyboard: PS/2, %s layout", keymap == KEYMAP_TR ? "Turkish Q" : keymap == KEYMAP_TRF ? "Turkish F" : "US");

    acpi_init(bootinfo.has_rsdp ? bootinfo.rsdp : NULL);

    vfs_init();
    dev_init();
    boot_stamp("initrd unpack start");
    if (bootinfo.mod_count) {
        uint32_t nf, nd;
        uint64_t before = pmm_free_pages();
        initrd_load(P2V(bootinfo.mods[0].start), bootinfo.mods[0].end - bootinfo.mods[0].start,
                    bootinfo.mods[0].start, &nf, &nd);
        kprintf("initrd: %lu MiB module; free RAM %lu MiB before unpack, %lu MiB after (of %lu MiB)\n",             (unsigned long)((bootinfo.mods[0].end - bootinfo.mods[0].start) >> 20),
                (unsigned long)(before >> 8), (unsigned long)(pmm_free_pages() >> 8),
                (unsigned long)(pmm_total_pages() >> 8));
        boot_ok("Root file system: %u files, %u directories unpacked from the initrd", nf, nd);
    } else {
        boot_fail("No initrd was loaded: the system has no programs");
    }
    boot_stamp("initrd unpack done");
    gui_bootscreen(400);
    make_proc_files();

    sched_init();
    tty_init();
    sti();
    cpu_calibrate_tsc();
    prof_init();
    cli();
    boot_ok("Scheduler: preemptive, %d ms time slices, TSC at %u MHz", TIME_SLICE_MS, cpu.tsc_mhz);
    smp_init();                         /* WP-244: MADT, LAPIC, start the other CPUs (idle only) */
    vdso_init();                        /* WP-247: vDSO + vvar page, TSC clock decision (needs the AP skew) */

    pci_scan();
    hda_init();                         /* WP-322: early audio init to wake Realtek ALC274 before payload mount */
    usb_legacy_path = cmdline_has("usbslow");
    ehci_init_all();
    if (cmdline_has("noxhci"))          /* WP-233: escape hatch for debugging a real controller */
        boot_warn("USB: xHCI driver disabled by the noxhci boot option");
    else
        xhci_init_all();                /* WP-233 */
    bt_init();                          /* WP-304: USB Bluetooth HCI subsystem (/proc/bluetooth) */
    extern void drm_init(void);
    drm_init();                         /* LinuxKPI DRM/KMS/GEM (/dev/dri/card0, /proc/dri) */
    usb_publish();
    persist_init();
    gui_bootscreen(650);
    if (payload_mount()) {
        boot_stamp("payload mounted");
        usb_stat_log("after payload mount");
        if (cmdline_has("usbbench"))
            payload_bench(64);
    } else
        boot_warn("Payload: not found on the boot medium (Firefox files unavailable)");
    net_init();
    nvme_init();                        /* PCIe NVMe 1.4 SSD storage driver (/proc/nvme) */
    i2c_hid_init();
    pci_report();
    hwdiag_run();                       /* WP-295: PCI / Wi-Fi diagnostic report, /proc/pcidiag, `pcidiag` boot option */
    hwcompat_init();                    /* WP-302: Universal hardware compatibility database (/proc/hwcompat, /proc/gpu) */
    struct battery_info bat_init;
    power_battery_info(&bat_init);       /* WP-315: Battery and power state (/proc/battery) */
    wcl_init();                         /* WP-306: Windows PE32+ x64 compatibility layer (/proc/wcl) */
    display_manager_init();             /* Universal Display Engine & EDID 1.3/1.4 Parser (/proc/displays) */
    cast_init();                        /* Wireless Display Streaming over Wi-Fi (/proc/cast) */
    boot_stamp("drivers up (USB, net, audio)");
    gui_bootscreen(850);

    kthread_create(kworker_fn, NULL, "kworker");
    extern int nvidia_turing_kthread(void *arg);
    kthread_create(nvidia_turing_kthread, NULL, "nvgsp");

    char *init_argv[] = { "/bin/init", NULL };
    int pid = proc_spawn("/bin/init", init_argv, 1, tty_console(), 0);
    if (pid < 0)
        panic("Cannot start /bin/init (error %d)", pid);
    boot_ok("Started /bin/init (pid %d)", pid);

    if (fb_backbuffer() && !cmdline_has("text")) {
        mouse_init();
        boot_ok("Starting the desktop...");
        gui_init();
        boot_stamp("lock screen up");
        boot_stamp_report();
        kprintf("BOOTMEM: %lu MiB free of %lu MiB at the lock screen\n",
                (unsigned long)(pmm_free_pages() >> 8), (unsigned long)(pmm_total_pages() >> 8));
        {
            char *argv[3] = { "/bin/settings", "--apply", NULL };   /* saved wallpaper + keyboard */
            proc_spawn("/bin/settings", argv, 2, tty_console(), 1);
        }
        /* No app auto-launches at boot any more: gui_init() shows a plain
         * lock/sign-in screen first (kernel/gui/gui.c), which fades away
         * on Enter or a click. */
    } else {
        kputs("\n");
    }
    __atomic_store_n(&smp_go, 1, __ATOMIC_RELEASE);   /* WP-246: the other CPUs may start scheduling now */
    idle_loop();
}
