#pragma once
#include "types.h"

#define MB2_BOOTLOADER_MAGIC 0x36D76289

enum {
    MB2_TAG_END         = 0,
    MB2_TAG_CMDLINE     = 1,
    MB2_TAG_BOOTLOADER  = 2,
    MB2_TAG_MODULE      = 3,
    MB2_TAG_MEMINFO     = 4,
    MB2_TAG_MMAP        = 6,
    MB2_TAG_FRAMEBUFFER = 8,
    MB2_TAG_ACPI_OLD    = 14,
    MB2_TAG_ACPI_NEW    = 15,
    MB2_TAG_EFI32       = 11,
    MB2_TAG_EFI64       = 12,
};

struct mb2_tag         { uint32_t type, size; };
struct mb2_tag_string  { uint32_t type, size; char str[]; };
struct mb2_tag_module  { uint32_t type, size, mod_start, mod_end; char cmdline[]; };
struct mb2_tag_meminfo { uint32_t type, size, mem_lower, mem_upper; };
struct mb2_tag_mmap    { uint32_t type, size, entry_size, entry_version; uint8_t entries[]; };
struct mb2_tag_acpi    { uint32_t type, size; uint8_t rsdp[]; };
struct mb2_mmap_entry  { uint64_t addr, len; uint32_t type, reserved; } PACKED;
struct mb2_tag_framebuffer {
    uint32_t type, size;
    uint64_t addr;
    uint32_t pitch, width, height;
    uint8_t bpp, fb_type;
    uint16_t reserved;
    uint8_t red_pos, red_size, green_pos, green_size, blue_pos, blue_size;   /* fb_type 1 */
} PACKED;

#define MB2_MMAP_AVAILABLE 1
#define MB2_FB_RGB         1
#define MB2_FB_EGA_TEXT    2
#define BOOT_MAX_MMAP      128
#define BOOT_MAX_MODS      8

struct boot_module {
    uint64_t start, end;
    char cmdline[64];
};

struct boot_fb {
    bool present;
    uint64_t addr;
    uint32_t pitch, width, height;
    uint8_t bpp, type;
    uint8_t red_pos, red_size, green_pos, green_size, blue_pos, blue_size;
};

/* Everything we need from the Multiboot2 info, copied early so the original can be discarded. */
struct bootinfo {
    char cmdline[256];
    char loader[64];
    uint32_t mmap_count;
    struct mb2_mmap_entry mmap[BOOT_MAX_MMAP];
    uint32_t mod_count;
    struct boot_module mods[BOOT_MAX_MODS];
    uint64_t mbi_start, mbi_end;
    uint8_t rsdp[40];
    bool has_rsdp;
    uint32_t mem_lower_kb, mem_upper_kb;
    struct boot_fb fb;
    bool boot_efi;  /* true if GRUB reported an EFI system table (booted via UEFI) */
};

extern struct bootinfo bootinfo;
bool cmdline_has(const char *word);
bool cmdline_get(const char *key, char *out, size_t n);
