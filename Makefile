# Monis build system. Run from WSL/Linux:
#   make               build build/monis.iso (bootable hybrid ISO: QEMU, CD or USB stick)
#   make run           boot the ISO in a QEMU window (serial log on this terminal)
#   make run-headless  boot without a window, console mirrored to this terminal
#   make test          headless self-test run, prints PASS/FAIL
#   make clean
.RECIPEPREFIX := >
.DEFAULT_GOAL := all
.SECONDARY:

CC    := gcc
LD    := ld
AR    := ar
NASM  := nasm
QEMU  := qemu-system-x86_64
B     := build

GCC_INC     := $(shell $(CC) -print-file-name=include)
WARN        := -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare
BASE_CFLAGS := -std=gnu11 -O2 $(WARN) -ffreestanding -nostdinc -isystem $(GCC_INC) \
               -fno-stack-protector -fno-stack-clash-protection -fno-pic -fno-pie \
               -fno-asynchronous-unwind-tables -fno-unwind-tables \
               -fcf-protection=none -fno-strict-aliasing \
               -fno-tree-loop-distribute-patterns -MMD -MP -Iinclude
KCFLAGS := $(BASE_CFLAGS) -Ikernel/include/kcompat -g -mno-red-zone -mcmodel=kernel -mno-mmx -mno-sse \
           -mno-sse2 -mno-80387 -fno-omit-frame-pointer -Ikernel/include
UCFLAGS := $(BASE_CFLAGS) -ffunction-sections -fdata-sections -Iuser/libc/include
LDFLAGS := -nostdlib -static -z max-page-size=0x1000 -z noexecstack --build-id=none \
           --no-warn-rwx-segments

KERNEL_SRC := $(sort $(shell find kernel -name '*.c' -o -name '*.asm'))
KERNEL_OBJ := $(KERNEL_SRC:%=$(B)/%.o)

IWL_FILES  :=
IWL_SRC    := $(IWL_FILES:%=third_party/linux-iwlwifi/%)
IWL_OBJ    := $(IWL_SRC:%=$(B)/%.o)
IWL_CFLAGS := $(BASE_CFLAGS) -g -mno-red-zone -mcmodel=kernel -mno-mmx -mno-sse -mno-sse2 -mno-80387 \
              -fno-omit-frame-pointer -D__KERNEL__ -DLINUXKPI \
              -include kernel/linuxkpi/include/linux/kconfig.h \
              -Ikernel/linuxkpi/include -Ithird_party/linux-iwlwifi \
              -Wno-unused-function -Wno-unused-variable -Wno-implicit-fallthrough \
              -Wno-address-of-packed-member -Wno-missing-field-initializers \
              -Wno-pointer-sign -Wno-override-init -Wno-address
LIBC_SRC   := $(sort $(wildcard user/libc/*.c))
GEN        := $(B)/gen
SHARED_SRC := $(sort $(wildcard shared/*.c))
KSHARED_OBJ := $(SHARED_SRC:shared/%.c=$(B)/kshared/%.o) $(B)/kshared/gen_fonts.o $(B)/kshared/gen_icons.o $(B)/kshared/gen_bigfonts.o $(B)/kshared/gen_i18n_tab.o
USHARED_OBJ := $(SHARED_SRC:shared/%.c=$(B)/ushared/%.o) $(B)/ushared/gen_fonts.o $(B)/ushared/gen_icons.o $(B)/ushared/gen_i18n_tab.o
LIBGUI_SRC := $(sort $(wildcard user/libgui/*.c))
# webfonts.c (extended UTF-8 fonts) is only for programs that link libgui;
# the kernel must NOT link it.
LIBGUI_OBJ := $(LIBGUI_SRC:%=$(B)/%.o) $(USHARED_OBJ) $(B)/ushared/gen_webfonts.o
LIBC_OBJ   := $(LIBC_SRC:%=$(B)/%.o)
CRT0       := $(B)/user/libc/crt0.asm.o
PROGS      := $(sort $(basename $(notdir $(wildcard user/bin/*.c))))
PROG_BIN   := $(PROGS:%=$(B)/bin/%)
ROOTFS_SRC := $(shell find rootfs -type f 2>/dev/null)

# Multi-call binaries: each applet is installed as /bin/<applet>, a copy of the binary
# (the program looks at argv[0] to decide what to do).
FILEUTILS := ls cat echo mkdir rmdir rm touch cp mv wc head tail grep hexdump yes seq true false
SYSUTILS  := ps kill free uptime date uname clear sleep dmesg reboot poweroff keymap whoami lsblk sensors df cal

ISO         := $(B)/monis.iso
TEST_ISO    := $(B)/monis-test.iso
USB_IMG     := $(B)/monis-usb.img
RUN_IMG     := $(B)/usb-run.img
AUDIODEV    ?= none,id=snd0
QEMU_AUDIO  := -audiodev $(AUDIODEV) -device intel-hda -device hda-duplex,audiodev=snd0
SMP         ?= 1
QEMU_EXTRA  ?=
TEST_CMDLINE ?=      # extra kernel command line for the self-test boot, e.g. "forcetsc" (WP-247)
QEMU_COMMON := -m 3G -machine pc -vga std -no-reboot -nic user,model=e1000 $(QEMU_AUDIO) -smp $(SMP) $(QEMU_EXTRA)
QEMU_USB    := -device usb-ehci,id=ehci -drive if=none,id=stick,format=raw,file=$(RUN_IMG) \
               -device usb-storage,bus=ehci.0,drive=stick,bootindex=0
# WP-233: the same stick on an xHCI controller, with a keyboard and a tablet on it (XHCI_DEV=nec-usb-xhci for the NEC one)
XHCI_DEV    ?= qemu-xhci
QEMU_XHCI   := -device $(XHCI_DEV),id=xhci -drive if=none,id=stick,format=raw,file=$(RUN_IMG) \
               -device usb-storage,bus=xhci.0,drive=stick,bootindex=0 -device usb-kbd,bus=xhci.0 \
               -device usb-tablet,bus=xhci.0

# ============================================================
# UEFI bring-up (WP-197, Track E / Tulpar step 1) -- KNOWN BROKEN, NOT wired
# into $(ISO)/$(TEST_ISO)/`all`/`test`. scripts/mkrescue_hybrid.sh (an
# unprivileged unshare+bind-mount of a fetched x86_64-efi GRUB module set
# over /usr/lib/grub) DOES make grub-mkrescue emit a BIOS+UEFI hybrid ISO,
# but that hybrid ISO then fails to boot at all under BIOS/SeaBIOS in QEMU
# (totally silent serial log, confirmed not just slow: a plain BIOS-only
# ISO built from the identical build/iso-test tree boots and passes
# selftest in ~20s). Root cause not yet found -- see docs/design/tulpar.md.
# `make`/`make test` therefore still build the plain BIOS-only ISO below;
# run-uefi/test-uefi and this block are left in place, unused, for whoever
# picks this back up.
# grub-mkrescue builds a hybrid BIOS+UEFI image once it can see BOTH the
# i386-pc (BIOS) and x86_64-efi (UEFI) GRUB module sets under one directory
# (-d GRUBDIR). scripts/fetch_grub_efi.sh symlinks the host's i386-pc
# modules and either symlinks the host's x86_64-efi modules (if
# grub-efi-amd64-bin is installed) or downloads+extracts the matching
# official Debian .deb (no sudo/apt required; see docs/design/tulpar.md).
# scripts/fetch_ovmf.sh does the same for the two OVMF firmware images used
# to boot-test the result under UEFI in QEMU.
# ============================================================
GRUBDIR  := $(B)/grubdir
OVMFDIR  := $(B)/ovmf
DEBCACHE := $(B)/_deb-cache
OVMF_CODE := $(OVMFDIR)/OVMF_CODE.fd
OVMF_VARS := $(OVMFDIR)/OVMF_VARS.fd
UEFI_VARS_RUN := $(B)/OVMF_VARS.run.fd
QEMU_UEFI := -drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
             -drive if=pflash,format=raw,file=$(UEFI_VARS_RUN)

$(GRUBDIR)/x86_64-efi: scripts/fetch_grub_efi.sh
> @mkdir -p $(DEBCACHE)
> @bash scripts/fetch_grub_efi.sh $(GRUBDIR) $(DEBCACHE)

$(OVMF_CODE): scripts/fetch_ovmf.sh
> @mkdir -p $(DEBCACHE)
> @bash scripts/fetch_ovmf.sh $(OVMFDIR) $(DEBCACHE)

$(UEFI_VARS_RUN): $(OVMF_CODE)
> @cp $(OVMF_VARS) $(UEFI_VARS_RUN)

# ============================================================
# NetSurf libraries (WP-151)
# Vendored sources under third_party/: libwapcaplet, libparserutils,
# libutf8proc, libnsutils, libnspsl, libhubbub, libcss, libnsgif, libnsbmp,
# libdom (DOM core/events/html + the hubbub HTML-parser binding only; the
# expat/libxml bindings are not vendored/compiled since Monis has no XML
# parser). All objects are archived into a single $(B)/libnetsurf-deps.a.
# Nothing links this archive yet (no consumer added in this package); `make`
# only needs to build it. Warnings are silenced for this third-party code
# only (-w) -- never for Monis's own code.
# ============================================================
NETSURF_LIBS   := libwapcaplet libparserutils libutf8proc libnsutils libnspsl \
                  libhubbub libcss libnsgif libnsbmp libdom expat libsvgtiny
# Public include/ dirs of every library, shared by all -- these are the
# cross-library API headers (e.g. <libcss/libcss.h>, <hubbub/hubbub.h>).
# expat (WP-169) has no include/ subdir of its own (its public expat.h and
# its hand-written expat_config.h -- see third_party/expat/README.monis --
# live in lib/ and in third_party/expat/ itself), so its two dirs are added
# explicitly instead of via the $(l)/include pattern. netsurf-shim and -I.
# are needed here (not just by NETSURF_CORE_INC below) because libsvgtiny's
# svgtiny.c itself does `#include <dom/bindings/xml/xmlparser.h>`, which
# only resolves through the netsurf-shim forwarder added for WP-169.
NETSURF_INC    := $(foreach l,$(NETSURF_LIBS),-Ithird_party/$(l)/include) \
                  -Ithird_party/libdom/bindings/hubbub \
                  -Ithird_party/libutf8proc/include/libutf8proc \
                  -Ithird_party/expat -Ithird_party/expat/lib \
                  -I. -Ithird_party/netsurf-shim
# libparserutils avoids iconv (Monis libc has no iconv.h); WITHOUT_ICONV_FILTER
# disables the iconv-backed charset filter in libparserutils/src/input/filter.c.
# _ALIGNED is normally supplied by netsurf's buildsystem/makefiles/Makefile.gcc
# (-D_ALIGNED="__attribute__((aligned))"); libcss/src/stylesheet.h relies on
# it being defined, else `_ALIGNED` parses as a global variable declarator.
# NDEBUG: release build (hubbub's tree builder prints every insertion mode otherwise; asserts off)
NETSURF_DEFS   := -DNDEBUG -DWITHOUT_ICONV_FILTER -D_ALIGNED="__attribute__((aligned))"
NETSURF_CFLAGS := $(UCFLAGS) $(NETSURF_INC) $(NETSURF_DEFS) -w
# utf8proc_data.c is #include'd textually by utf8proc.c; it must not be
# compiled as a separate translation unit. third_party/netsurf/ belongs
# solely to libnetsurf-core.a below (WP-161: without this exclusion, `find
# third_party` also picks up third_party/netsurf/**/*.c here, and since no
# per-library rule stem matches "netsurf" the NETSURF_CORE_SRC pattern
# rule ends up building the same objects a second time into this archive
# too -- linking both archives together then fails with "multiple
# definition" for everything in third_party/netsurf/utils/*.c and friends).
# Monis (WP-169): xmltok_impl.c, xmltok_ns.c and xcsinc.c are, like
# utf8proc_data.c above, textually #include'd (by xmltok.c and xmlparse.c
# respectively) rather than being their own translation units -- expat's
# own build system never compiles them standalone either. Excluded here for
# the same reason utf8proc_data.c is: without this, they'd be compiled
# twice (once as bogus standalone objects with unresolved types/macros,
# once textually inside xmltok.c/xmlparse.c) and the standalone copies
# don't even compile (they assume the including file's headers/typedefs).
NETSURF_SRC    := $(filter-out third_party/libutf8proc/src/utf8proc_data.c \
                     third_party/expat/lib/xmltok_impl.c \
                     third_party/expat/lib/xmltok_ns.c \
                     third_party/expat/lib/xcsinc.c, \
                     $(sort $(shell find third_party \
                       \( -path 'third_party/netsurf' -o -path 'third_party/netsurf-shim' -o -path 'third_party/ns311' \
                          -o -path 'third_party/linux-iwlwifi' -o -path 'third_party/linux-sysroot' -o -path 'third_party/linux-bin' \
                          -o -path 'third_party/firefox-esr' -o -path 'third_party/cjk-font' -o -path 'third_party/iwlwifi-fw' \
                          -o -path 'third_party/mesa-gl' -o -path 'third_party/openjdk-21' -o -path 'third_party/minecraft-1.18' -o -path 'third_party/prismlauncher' \) -prune \
                       -o -name '*.c' -print)))
NETSURF_OBJ    := $(NETSURF_SRC:%=$(B)/%.o)

# Each library's own src/ tree is only added to ITS OWN compile commands
# (as the first -I, ahead of the shared include dirs). Several libraries
# have identically-named internal headers at the same relative path (e.g.
# both libcss/src/utils/parserutilserror.h and
# libhubbub/src/utils/parserutilserror.h), so a single global -I list for
# all src/ dirs would let one library's private header silently shadow
# another's; per-library rules keep each #include "..." resolving within
# its own library first.
define NETSURF_LIB_RULE
$(B)/third_party/$(1)/%.c.o: third_party/$(1)/%.c
> @mkdir -p $$(@D)
> @echo "  CC      $$< (netsurf-deps)"
> @$$(CC) $(UCFLAGS) -Ithird_party/$(1)/src $(NETSURF_INC) $(NETSURF_DEFS) -w -c $$< -o $$@
endef
$(foreach l,$(NETSURF_LIBS),$(eval $(call NETSURF_LIB_RULE,$(l))))

$(B)/libnetsurf-deps.a: $(NETSURF_OBJ)
> @echo "  AR      $@"
> @rm -f $@
> @$(AR) rcs $@ $^
# ============================================================
# end NetSurf libraries
# ============================================================

# ============================================================
# NetSurf core (WP-158)
# Vendored NetSurf 3.9 core under third_party/netsurf/: content/ (minus the
# curl fetcher and fs_backing_store.c -- no_backing_store.c is used
# instead), content/handlers/{html,css,image(bmp/gif/ico/image/image_cache)},
# desktop/ and utils/ (minus save_complete.c/save_pdf.c/font_haru.c -- regex
# and libharu are not vendored), include/, and javascript/none. Built into
# a single $(B)/libnetsurf-core.a. Nothing links it yet (no consumer added
# in this package); `make` only needs to build it. Warnings are silenced
# for this third-party code only (-w), same as the NetSurf libraries above.
# third_party/netsurf-shim/ holds real forwarding headers (not probe
# scratch shims): dom/bindings/hubbub/{parser,errors}.h forward to the
# vendored libdom install location, and testament.h stands in for the
# build-generated git-testament.pl output.
# ============================================================
# -I. lets the netsurf-shim forwarders' own quoted
# #include "third_party/libdom/..." resolve from the project root.
NETSURF_CORE_INC  := -I. -Ithird_party/netsurf -Ithird_party/netsurf/include \
                     -Ithird_party/netsurf/content -Ithird_party/netsurf/content/handlers \
                     -Ithird_party/netsurf-shim \
                     $(NETSURF_INC)
# NO_IPV6 skips urldb.c's IPv6-literal-host detection (struct in6_addr /
# AF_INET6 are not in Monis's libc; the vendored source already guards this
# code path behind #ifndef NO_IPV6). NETSURF_BUILTIN_LOG_FILTER/
# VERBOSE_FILTER are normally supplied by netsurf's own buildsystem.
# _GNU_SOURCE: utils/config.h auto-detects HAVE_STRNDUP/HAVE_SCANDIR/
# HAVE_MMAP/etc from feature-test macros, unconditionally #undef'ing (and
# then locally implementing) any of them that isn't detected -- a plain
# command-line -DHAVE_STRNDUP gets clobbered by that #undef. Defining
# _GNU_SOURCE takes the same "glibc-like" detection path Monis's libc
# actually matches (Monis provides strndup and scandir), so utils/utils.c
# does not compile its own copies that would conflict with libc.a's at
# link time (duplicate symbol). Functions this still detects as available
# that Monis's libc does NOT provide (e.g. strcasestr) surface as
# link-time undefined symbols instead -- see CORE_UNDEF.txt.
NETSURF_CORE_DEFS := $(NETSURF_DEFS) -DNO_IPV6 -D_GNU_SOURCE \
                     -DNETSURF_BUILTIN_LOG_FILTER=\"\" \
                     -DNETSURF_BUILTIN_VERBOSE_FILTER=\"\" \
                     -DWITH_NS_SVG -DWITH_BMP -DWITH_GIF
NETSURF_CORE_SRC  := $(sort $(shell find third_party/netsurf -name '*.c'))
NETSURF_CORE_OBJ  := $(NETSURF_CORE_SRC:%=$(B)/%.o)

# Flags stamp: make does not track command-line flag changes across runs, so
# a NETSURF_CORE_DEFS edit (e.g. adding -DWITH_BMP) silently leaves stale
# .o files in place. Every netsurf core/frontend object depends on this
# stamp file, which is only rewritten (touching its mtime) when the flag
# string actually changes, forcing exactly the objects that need it to
# rebuild.
$(B)/netsurf.flags: FORCE
> @mkdir -p $(@D)
> @echo '$(NETSURF_CORE_DEFS)' | cmp -s - $@ 2>/dev/null || echo '$(NETSURF_CORE_DEFS)' > $@

.PHONY: FORCE
FORCE:

$(B)/third_party/netsurf/%.c.o: third_party/netsurf/%.c $(B)/netsurf.flags
> @mkdir -p $(@D)
> @echo "  CC      $< (netsurf-core)"
> @$(CC) $(UCFLAGS) $(NETSURF_CORE_INC) $(NETSURF_CORE_DEFS) -w -c $< -o $@

$(B)/libnetsurf-core.a: $(NETSURF_CORE_OBJ)
> @echo "  AR      $@"
> @rm -f $@
> @$(AR) rcs $@ $^
# utils/utf8.c's utf8_next(s, l, o) (byte-offset based) and Monis's own
# utf8_next(s, n, cp) (monis/gfx.h, used throughout libgui/libc) share a
# name by coincidence but have incompatible signatures -- a hard link
# error once anything links both libnetsurf-core.a and libgui.a (our
# frontend is the only thing that does, so far; nothing else links
# libnetsurf-core.a). Renamed here, inside the archive only, right after
# it is built, so no vendored source needs editing and no other program's
# link is affected.
> @objcopy --redefine-sym utf8_next=nscore_utf8_next $@
# ============================================================
# end NetSurf core
# ============================================================

# ============================================================
# NetSurf frontend (WP-161)
# The Monis GUI frontend for NetSurf: user/nsbrowser/*.c -> /bin/browser,
# linked against libnetsurf-core.a, libnetsurf-deps.a, libgui.a and libc.a.
# Not a PROGS entry (those are one .c file -> one binary); this frontend has
# several source files that must be compiled and linked together.
# ============================================================
NSBROWSER_SRC := $(sort $(wildcard user/nsbrowser/*.c))
NSBROWSER_OBJ := $(NSBROWSER_SRC:%=$(B)/%.o)
# WP-182 stage 2: built against the NetSurf 3.11 archives/headers, not the
# 3.9 ones. Recursively expanded (=, not :=): NS311_CORE_INC/NS311_CORE_DEFS
# are only defined later, in the "NetSurf 3.11" section below.
NSBROWSER_CFLAGS = $(UCFLAGS) $(NS311_CORE_INC) $(NS311_CORE_DEFS)

$(B)/user/nsbrowser/%.c.o: user/nsbrowser/%.c $(B)/ns311/netsurf.flags
> @mkdir -p $(@D)
> @echo "  CC      $< (nsbrowser)"
> @$(CC) $(NSBROWSER_CFLAGS) -c $< -o $@

$(B)/bin/browser: $(NSBROWSER_OBJ) $(CRT0) $(B)/ns311/libnetsurf-core.a $(B)/ns311/libnetsurf-deps.a $(B)/libgui.a $(B)/libc.a user/linker.ld
> @mkdir -p $(@D)
> @echo "  LD      $@"
> @$(LD) $(LDFLAGS) -T user/linker.ld -o $@ $(CRT0) $(NSBROWSER_OBJ) \
>     $(B)/ns311/libnetsurf-core.a $(B)/ns311/libnetsurf-deps.a $(B)/libgui.a $(B)/libc.a \
>     $(B)/ns311/libnetsurf-core.a $(B)/ns311/libnetsurf-deps.a
> @strip --strip-all $@

# NetSurf 3.11's own resources (default.css, quirks.css, adblock.css,
# welcome.html) plus our own custom pages (test.html, newtab.html, svgimg.html,
# test-*.svg) that 3.11's resources/ doesn't ship, installed at
# /usr/share/netsurf/. resources/en is the Messages file gzip-compressed in
# the repo to save space; it is decompressed once here. Prefer 3.11's own
# resources/%, falling back to our WP-161 third_party/netsurf/resources/% copy
# for the files that only we ship (a plain prerequisite list, since both
# candidate directories are checked in and neither is a build product).
$(B)/rootfs-netsurf/usr/share/netsurf/Messages: third_party/ns311/netsurf/resources/en
> @mkdir -p $(@D)
> @gunzip -c $< > $@

$(B)/rootfs-netsurf/usr/share/netsurf/%: third_party/ns311/netsurf/resources/%
> @mkdir -p $(@D)
> @cp $< $@

$(B)/rootfs-netsurf/usr/share/netsurf/%: third_party/netsurf/resources/%
> @mkdir -p $(@D)
> @cp $< $@

NETSURF_RES_FILES := default.css quirks.css adblock.css welcome.html test.html newtab.html \
                     test-logo.svg test-wordmark.svg test-w3c.svg svgimg.html
NETSURF_RES_OUT := $(B)/rootfs-netsurf/usr/share/netsurf/Messages \
                   $(NETSURF_RES_FILES:%=$(B)/rootfs-netsurf/usr/share/netsurf/%)

# DejaVu TTF files for user/libgui/ttf.c's scalable-text engine, installed
# at /usr/share/fonts/ (font.c's face_path()/ TTF_FALLBACK_PATH expect them
# there).
$(B)/rootfs-netsurf/usr/share/fonts/%: third_party/fonts/dejavu/%
> @mkdir -p $(@D)
> @cp $< $@

NETSURF_FONT_FILES := DejaVuSans.ttf DejaVuSans-Bold.ttf DejaVuSans-Oblique.ttf DejaVuSans-BoldOblique.ttf \
                      DejaVuSerif.ttf DejaVuSerif-Bold.ttf DejaVuSerif-Italic.ttf DejaVuSerif-BoldItalic.ttf \
                      DejaVuSansMono.ttf DejaVuSansMono-Bold.ttf
NETSURF_FONT_OUT := $(NETSURF_FONT_FILES:%=$(B)/rootfs-netsurf/usr/share/fonts/%)
# ============================================================
# end NetSurf frontend
# ============================================================

# ============================================================
# svgtest (WP-172 bisection tool): user/bin/svgtest.c linked like
# /bin/browser against the NetSurf deps (libsvgtiny/libdom/expat via
# libnetsurf-deps.a), so it exercises the exact same svgtiny_parse() path
# as the browser's svg handler, but standalone and diagnosable. Explicit
# rules here override the generic $(B)/bin/%% / $(B)/user/%%.c.o pattern
# rules (which lack the NetSurf include/-D flags svgtiny.h etc need).
# ============================================================
$(B)/user/bin/svgtest.c.o: user/nsbrowser/legacy/svgtest.c $(B)/ns311/netsurf.flags
> @mkdir -p $(@D)
> @echo "  CC      $< (svgtest)"
> @$(CC) $(UCFLAGS) $(NS311_CORE_INC) $(NS311_CORE_DEFS) -c $< -o $@

$(B)/bin/svgtest: $(B)/user/bin/svgtest.c.o $(CRT0) $(B)/ns311/libnetsurf-core.a $(B)/ns311/libnetsurf-deps.a $(B)/libgui.a $(B)/libc.a user/linker.ld
> @mkdir -p $(@D)
> @echo "  LD      $@"
> @$(LD) $(LDFLAGS) -T user/linker.ld -o $@ $(CRT0) $(B)/user/bin/svgtest.c.o \
>     $(B)/ns311/libnetsurf-core.a $(B)/ns311/libnetsurf-deps.a $(B)/libgui.a $(B)/libc.a \
>     $(B)/ns311/libnetsurf-core.a $(B)/ns311/libnetsurf-deps.a
> @strip --strip-all $@
# ============================================================
# end svgtest
# ============================================================

# ============================================================
# NetSurf 3.11 (WP-181, stage 1) -- side-by-side upgrade vendoring.
# Vendored under third_party/ns311/: the same library/core selection as the
# 3.9 tree above (see third_party/ns311/netsurf/MONIS_CHANGES.md), built into
# SEPARATE archives $(B)/ns311/libnetsurf-deps.a and
# $(B)/ns311/libnetsurf-core.a. expat and netsurf-shim are reused unmodified
# from their existing 3.9 locations (version-independent). Nothing in this
# section links against the 3.9 archives or vice versa, and nothing here is
# linked into /bin/browser yet -- stage 2 does that. This is intentionally
# NOT part of `all` (compiling ~600 extra third-party translation units would
# noticeably slow every normal build); use `make ns311` to build it.
# ============================================================
NS311_LIBS   := libwapcaplet libparserutils libutf8proc libnsutils libnspsl \
                libhubbub libcss libnsgif libnsbmp libdom libsvgtiny
NS311_INC    := $(foreach l,$(NS311_LIBS),-Ithird_party/ns311/$(l)/include) \
                -Ithird_party/ns311/libdom/bindings/hubbub \
                -Ithird_party/ns311/libutf8proc/include/libutf8proc \
                -Ithird_party/ns311/expat -Ithird_party/ns311/expat/lib \
                -I. -Ithird_party/netsurf-shim
NS311_DEFS   := -DNDEBUG -DWITHOUT_ICONV_FILTER -D_ALIGNED="__attribute__((aligned))"

# expat is duplicated read-only under third_party/ns311/expat/ (copied
# verbatim from third_party/expat, itself version-independent) rather than
# shared object-for-object with the 3.9 build, so this section never depends
# on 3.9 build output. Same textual-#include exclusions as the 3.9 section's
# NETSURF_SRC (utf8proc_data.c, expat's xmltok_impl.c/xmltok_ns.c/xcsinc.c).
NS311_SRC    := $(filter-out third_party/ns311/libutf8proc/src/utf8proc_data.c \
                   third_party/ns311/expat/lib/xmltok_impl.c \
                   third_party/ns311/expat/lib/xmltok_ns.c \
                   third_party/ns311/expat/lib/xcsinc.c \
                   third_party/ns311/libhubbub/src/treebuilder/autogenerated-element-type.c, \
                   $(sort $(shell find third_party/ns311 -name '*.c' -not -path 'third_party/ns311/netsurf/*')))
NS311_OBJ    := $(NS311_SRC:%=$(B)/ns311/%.o)

define NS311_LIB_RULE
$(B)/ns311/third_party/ns311/$(1)/%.c.o: third_party/ns311/$(1)/%.c
> @mkdir -p $$(@D)
> @echo "  CC      $$< (ns311-deps)"
> @$$(CC) $(UCFLAGS) -Ithird_party/ns311/$(1)/src $(NS311_INC) $(NS311_DEFS) -w -c $$< -o $$@
endef
$(foreach l,$(NS311_LIBS) expat,$(eval $(call NS311_LIB_RULE,$(l))))

$(B)/ns311/libnetsurf-deps.a: $(NS311_OBJ)
> @mkdir -p $(@D)
> @echo "  AR      $@"
> @rm -f $@
> @$(AR) rcs $@ $^

NS311_CORE_INC  := -I. -Ithird_party/ns311/netsurf -Ithird_party/ns311/netsurf/include \
                    -Ithird_party/ns311/netsurf/content -Ithird_party/ns311/netsurf/content/handlers \
                    -Ithird_party/netsurf-shim \
                    $(NS311_INC)
NS311_CORE_DEFS := $(NS311_DEFS) -DNO_IPV6 -D_GNU_SOURCE \
                    -DNETSURF_BUILTIN_LOG_FILTER=\"\" \
                    -DNETSURF_BUILTIN_VERBOSE_FILTER=\"\" \
                    -DWITH_NS_SVG -DWITH_BMP -DWITH_GIF
NS311_CORE_SRC  := $(sort $(shell find third_party/ns311/netsurf -name '*.c'))
NS311_CORE_OBJ  := $(NS311_CORE_SRC:%=$(B)/ns311/%.o)

# Same flags-stamp mechanism as the 3.9 core section (netsurf.flags), kept
# as a separate stamp file so a 3.9-only or 3.11-only flag change doesn't
# force the other tree's objects to rebuild.
$(B)/ns311/netsurf.flags: FORCE
> @mkdir -p $(@D)
> @echo '$(NS311_CORE_DEFS)' | cmp -s - $@ 2>/dev/null || echo '$(NS311_CORE_DEFS)' > $@

$(B)/ns311/third_party/ns311/netsurf/%.c.o: third_party/ns311/netsurf/%.c $(B)/ns311/netsurf.flags
> @mkdir -p $(@D)
> @echo "  CC      $< (ns311-core)"
> @$(CC) $(UCFLAGS) $(NS311_CORE_INC) $(NS311_CORE_DEFS) -w -c $< -o $@

$(B)/ns311/libnetsurf-core.a: $(NS311_CORE_OBJ)
> @mkdir -p $(@D)
> @echo "  AR      $@"
> @rm -f $@
> @$(AR) rcs $@ $^
> @objcopy --redefine-sym utf8_next=nscore_utf8_next $@

.PHONY: ns311 legacy-browser
legacy-browser: $(B)/bin/browser
ns311: $(B)/ns311/libnetsurf-deps.a $(B)/ns311/libnetsurf-core.a
# ============================================================
# end NetSurf 3.11
# ============================================================

.PHONY: all run run-cd run-headless test run-uefi test-uefi test-usb-uefi clean
# WP-227: the old NetSurf browser (/bin/browser, browser-lite, nsfetchd) is no
# longer built or shipped (Firefox replaced it). Its sources stay in git under
# user/nsbrowser/ (frontend) and user/nsbrowser/legacy/; `make legacy-browser`
# still builds /bin/browser and `make ns311` the 3.11 archives. (Formerly
# WP-182 stage 2: `all` built the 3.11 archives; browser/svgtest link
# against them, via $(B)/bin/browser's and $(B)/bin/svgtest's own
# prerequisites, pulled in through $(ISO)/$(USB_IMG)); the 3.9 archives are
# no longer part of the default build (still buildable directly, e.g.
# `make build/libnetsurf-core.a`, or via their own rules above).
all: $(ISO) $(USB_IMG)

$(B)/kernel/linuxkpi/%.c.o: kernel/linuxkpi/%.c
> @mkdir -p $(@D)
> @echo "  CC      $<"
> @$(CC) $(IWL_CFLAGS) -c $< -o $@

$(B)/third_party/linux-iwlwifi/%.c.o: third_party/linux-iwlwifi/%.c
> @mkdir -p $(@D)
> @echo "  CC      $<"
> @$(CC) $(IWL_CFLAGS) -c $< -o $@

$(B)/kernel/%.c.o: kernel/%.c
> @mkdir -p $(@D)
> @echo "  CC      $<"
> @$(CC) $(KCFLAGS) -c $< -o $@

$(B)/kernel/%.asm.o: kernel/%.asm
> @mkdir -p $(@D)
> @echo "  AS      $<"
> @$(NASM) -f elf64 -g -F dwarf $< -o $@

$(GEN)/fonts.c: scripts/gen_fonts.py
> @mkdir -p $(@D)
> @echo "  GEN     $@"
> @python3 $< ui $@ > /dev/null

$(GEN)/bigfonts.c: scripts/gen_fonts.py
> @mkdir -p $(@D)
> @echo "  GEN     $@"
> @python3 $< big $@ > /dev/null

# WP-291: the Turkish string table (T("...") in kernel and apps)
$(GEN)/i18n_tab.c: scripts/gen_i18n.py $(wildcard scripts/i18n/*.tsv)
> @mkdir -p $(@D)
> @echo "  GEN     $@"
> @python3 scripts/gen_i18n.py gen scripts/i18n/tr.tsv $@

$(GEN)/webfonts.c: scripts/gen_fonts.py
> @mkdir -p $(@D)
> @echo "  GEN     $@"
> @python3 $< web $@ > /dev/null

$(GEN)/icons.c: scripts/gen_icons.py $(wildcard third_party/firefox-esr/browser/chrome/icons/default/default128.png scripts/prism_icon.png)
> @mkdir -p $(@D)
> @echo "  GEN     $@"
> @python3 $< $@ $(GEN)/icons_preview.png > /dev/null

$(B)/kshared/gen_%.o: $(GEN)/%.c
> @mkdir -p $(@D)
> @echo "  CC      $<"
> @$(CC) $(KCFLAGS) -DMONIS_KERNEL -c $< -o $@

$(B)/kshared/%.o: shared/%.c
> @mkdir -p $(@D)
> @echo "  CC      $<"
> @$(CC) $(KCFLAGS) -DMONIS_KERNEL -c $< -o $@

$(B)/ushared/gen_%.o: $(GEN)/%.c
> @mkdir -p $(@D)
> @echo "  CC      $< (user)"
> @$(CC) $(UCFLAGS) -c $< -o $@

$(B)/ushared/%.o: shared/%.c
> @mkdir -p $(@D)
> @echo "  CC      $< (user)"
> @$(CC) $(UCFLAGS) -c $< -o $@

# the WPA2 cryptography is shared with libc and also built into the kernel
KCRYPTO_OBJ := $(B)/kcrypto/crypto_wpa.o $(B)/kcrypto/crypto_aesgcm.o $(B)/kcrypto/crypto_sha256.o
$(B)/kcrypto/%.o: user/libc/%.c
> @mkdir -p $(dir $@)
> @echo "  CC      $< (kernel)"
> @$(CC) $(KCFLAGS) -c $< -o $@

# WP-247: the vDSO image (standalone shared object, embedded into the kernel by kernel/arch/vdso_blob.asm)
$(B)/vdso.so: user/vdso/vdso.c user/vdso/vdso.lds user/vdso/vdso.ver kernel/include/vvar.h
> @echo "  VDSO    $@"
> @mkdir -p $(B)
> @$(CC) -std=gnu11 -O2 -fPIC -ffreestanding -nostdlib -fno-stack-protector -fcf-protection=none -fno-asynchronous-unwind-tables \
>     -Ikernel/include -shared -Wl,--hash-style=both -Wl,-z,max-page-size=4096 -Wl,-z,norelro -Wl,--no-undefined \
>     -Wl,-soname=linux-vdso.so.1 -Wl,--version-script=user/vdso/vdso.ver -Wl,-T,user/vdso/vdso.lds -Wl,--build-id=none \
>     -o $@ user/vdso/vdso.c

$(B)/kernel/arch/vdso_blob.asm.o: $(B)/vdso.so

$(B)/monis.elf: $(KERNEL_OBJ) $(IWL_OBJ) $(KSHARED_OBJ) $(KCRYPTO_OBJ) kernel/linker.ld
> @echo "  LD      $@"
> @$(LD) $(LDFLAGS) -T kernel/linker.ld -o $@ $(KERNEL_OBJ) $(IWL_OBJ) $(KSHARED_OBJ) $(KCRYPTO_OBJ)

$(B)/user/%.c.o: user/%.c
> @mkdir -p $(@D)
> @echo "  CC      $<"
> @$(CC) $(UCFLAGS) -c $< -o $@

$(B)/user/%.asm.o: user/%.asm
> @mkdir -p $(@D)
> @echo "  AS      $<"
> @$(NASM) -f elf64 $< -o $@

$(B)/libc.a: $(LIBC_OBJ)
> @echo "  AR      $@"
> @rm -f $@
> @$(AR) rcs $@ $^

$(B)/libgui.a: $(LIBGUI_OBJ)
> @echo "  AR      $@"
> @rm -f $@
> @$(AR) rcs $@ $^

$(B)/bin/%: $(B)/user/bin/%.c.o $(CRT0) $(B)/libgui.a $(B)/libc.a user/linker.ld
> @mkdir -p $(@D)
> @echo "  LD      $@"
> @$(LD) $(LDFLAGS) --gc-sections -T user/linker.ld -o $@ $(CRT0) $< $(B)/libgui.a $(B)/libc.a
> @strip --strip-all $@

third_party/linux-bin/smpstress: third_party/linux-bin/smpstress.c
> @echo "  CC      $@"
> @$(CC) -static -O2 -pthread -o $@ $<

$(B)/initrd.tar: $(B)/monis.elf $(PROG_BIN) $(ROOTFS_SRC) $(NETSURF_FONT_OUT) third_party/linux-bin/busybox third_party/linux-bin/monis-dbus third_party/linux-bin/vmtest-linux third_party/linux-bin/glibc-hello third_party/linux-bin/threads third_party/linux-bin/forkexec third_party/linux-bin/sigtest third_party/linux-bin/dyn-hello third_party/linux-bin/dyn-threads third_party/linux-bin/dyn-cpp third_party/linux-bin/wp203 third_party/linux-bin/monis-wayland third_party/linux-bin/wl-demo third_party/linux-bin/gtk-hello third_party/linux-bin/ptytest third_party/linux-bin/ptytest2 third_party/linux-bin/gstest third_party/linux-bin/smpstress third_party/linux-bin/drmtest third_party/linux-bin/egltest $(wildcard third_party/linux-sysroot/bin/bash third_party/linux-sysroot/usr/bin/firefox third_party/linux-sysroot/usr/bin/prism third_party/linux-sysroot/usr/lib/x86_64-linux-gnu/libavcodec.so.61) $(wildcard third_party/iwlwifi-fw/LICENCE*) $(IWL_FW)
> @echo "  INITRD  $@"
> @rm -rf $(B)/rootfs
> @mkdir -p $(B)/rootfs/bin $(B)/rootfs/usr/share/fonts $(B)/rootfs/linux/bin $(B)/rootfs/lib/firmware
> @cp -r rootfs/. $(B)/rootfs/
> @mkdir -p $(B)/rootfs/etc && nm -n $(B)/monis.elf | awk '$$2 ~ /^[Tt]$$/ { print $$1, $$3 }' > $(B)/rootfs/etc/ksyms
> @cp $(PROG_BIN) $(B)/rootfs/bin/
> @cp -r $(B)/rootfs-netsurf/usr/share/fonts/. $(B)/rootfs/usr/share/fonts/
> @# Intel Wi-Fi firmware files copied into /lib/firmware so Wi-Fi works from rootfs memory without payload
> @if [ -d third_party/iwlwifi-fw ]; then cp third_party/iwlwifi-fw/*.ucode $(B)/rootfs/lib/firmware/ 2>/dev/null || true; fi
> @if [ -d third_party/iwlwifi-fw/intel ]; then mkdir -p $(B)/rootfs/lib/firmware/intel && cp third_party/iwlwifi-fw/intel/*.sfi third_party/iwlwifi-fw/intel/*.ddc $(B)/rootfs/lib/firmware/intel/ 2>/dev/null || true; fi
> @if [ -f third_party/iwlwifi-fw/LICENCE.iwlwifi_firmware ]; then mkdir -p $(B)/rootfs/usr/share/doc/iwlwifi; cp third_party/iwlwifi-fw/LICENCE.iwlwifi_firmware $(B)/rootfs/usr/share/doc/iwlwifi/; fi
> @if [ -f $(B)/bin/fileutils ]; then for a in $(FILEUTILS); do cp $(B)/bin/fileutils $(B)/rootfs/bin/$$a; done; rm -f $(B)/rootfs/bin/fileutils; fi
> @if [ -f $(B)/bin/sysutils ]; then for a in $(SYSUTILS); do cp $(B)/bin/sysutils $(B)/rootfs/bin/$$a; done; rm -f $(B)/rootfs/bin/sysutils; fi
> @cp third_party/linux-bin/busybox $(B)/rootfs/linux/bin/busybox
> @cp third_party/linux-bin/vmtest-linux $(B)/rootfs/linux/bin/vmtest-linux
> @cp third_party/linux-bin/glibc-hello $(B)/rootfs/linux/bin/glibc-hello
> @cp third_party/linux-bin/threads $(B)/rootfs/linux/bin/threads
> @cp third_party/linux-bin/forkexec $(B)/rootfs/linux/bin/forkexec
> @cp third_party/linux-bin/sigtest $(B)/rootfs/linux/bin/sigtest
> @cp third_party/linux-bin/gstest $(B)/rootfs/linux/bin/gstest
> @cp third_party/linux-bin/smpstress $(B)/rootfs/linux/bin/smpstress
> @cp third_party/linux-bin/drmtest $(B)/rootfs/linux/bin/drmtest
> @cp third_party/linux-bin/egltest $(B)/rootfs/linux/bin/egltest
> @cp third_party/linux-bin/dyn-hello $(B)/rootfs/linux/bin/dyn-hello
> @cp third_party/linux-bin/dyn-threads third_party/linux-bin/dyn-cpp third_party/linux-bin/wp203 $(B)/rootfs/linux/bin/
> @if [ -d third_party/linux-sysroot ]; then cp -r third_party/linux-sysroot/. $(B)/rootfs/linux/; fi
> @mkdir -p $(B)/rootfs/linux/usr/libexec && cp third_party/linux-bin/monis-wayland $(B)/rootfs/linux/usr/libexec/monis-wayland && cp third_party/linux-bin/monis-dbus $(B)/rootfs/linux/usr/libexec/monis-dbus && cp third_party/linux-bin/wl-demo third_party/linux-bin/gtk-hello third_party/linux-bin/ptytest third_party/linux-bin/ptytest2 $(B)/rootfs/linux/bin/
> @chmod 755 $(B)/rootfs/bin/* $(B)/rootfs/linux/bin/*
> @bash scripts/tar_rootfs.sh $(B)/initrd-test.tar $(B)/rootfs
> @python3 scripts/mkpayload.py prune --rootfs-linux $(B)/rootfs/linux --sysroot third_party/linux-sysroot --keep $(PAYLOAD_KEEP)
> @bash scripts/tar_rootfs.sh $@ $(B)/rootfs
> @echo "  ==> $@ ($$(du -h $@ | cut -f1))"

# WP-216: the payload image (Firefox, CJK font, big sysroot libraries). Not unpacked at boot.
PAYLOAD      := $(B)/payload.img
PAYLOAD_KEEP := third_party/linux-bin/monis-wayland third_party/linux-sysroot/bin/bash
LANGPACK     := $(if $(filter 0,$(PUBLIC_BETA)),$(wildcard third_party/firefox-langpack/langpack-tr@firefox.mozilla.org.xpi))
IWL_FW       := $(wildcard third_party/iwlwifi-fw/*.ucode)   # WP-260: Intel Wi-Fi firmware, read lazily from /linux/lib/firmware
NV_FW        := $(wildcard third_party/nvidia-fw/*/gsp/*.bin third_party/nvidia-fw/*/acr/*.bin) # NVIDIA Turing/Ampere/Ada GSP-RM 535.113.01 + ACR firmware
PUBLIC_BETA  ?= 0
ifeq ($(PUBLIC_BETA),1)
KCFLAGS      += -DMONIS_PUBLIC_BETA=1
endif
NVSIM        ?= 0
ifeq ($(NVSIM),1)
KCFLAGS      += -DNV_SIM_DEFAULT=1
IWL_CFLAGS   += -DNV_SIM_DEFAULT=1
endif
PAYLOAD_SRC  := $(wildcard third_party/firefox-esr/firefox third_party/firefox-esr/distribution/policies.json third_party/cjk-font/NotoSansCJK-Regular.ttc third_party/linux-sysroot/usr/lib/x86_64-linux-gnu/libavcodec.so.61 third_party/mesa-gl/libEGL.so.1 third_party/openjdk-21/java-21-openjdk-amd64/release third_party/prismlauncher/tree/PrismLauncher third_party/linux-sysroot/etc/ssl/certs/ca-certificates.crt $(if $(filter 0,$(PUBLIC_BETA)),third_party/minecraft-1.18/classpath.txt third_party/minecraft-1.18/fabric_classpath.txt third_party/minecraft-1.18/fabric_cache/remappedJars/minecraft-1.18-0.20.1/client-intermediary.jar)) $(IWL_FW) $(NV_FW) $(LANGPACK)
$(PAYLOAD): scripts/mkpayload.py $(PAYLOAD_KEEP) $(PAYLOAD_SRC)
> @python3 scripts/mkpayload.py build --out $@ --sysroot third_party/linux-sysroot --keep $(PAYLOAD_KEEP) \
>   --tree /linux/opt/firefox=third_party/firefox-esr \
>   $(if $(wildcard third_party/prismlauncher/tree),--tree /linux/opt/prism=third_party/prismlauncher/tree) \
>   $(if $(wildcard third_party/prismlauncher/tree/share/PrismLauncher),--tree /linux/opt/prism/shared/share/PrismLauncher=third_party/prismlauncher/tree/share/PrismLauncher) \
>   $(if $(wildcard third_party/mesa-gl),--tree /linux/usr/lib/x86_64-linux-gnu=third_party/mesa-gl) \
>   $(if $(wildcard third_party/openjdk-21),--tree /linux/usr/lib/jvm=third_party/openjdk-21) \
>   $(if $(and $(filter 0,$(PUBLIC_BETA)),$(wildcard third_party/minecraft-1.18)),--tree /linux/opt/minecraft=third_party/minecraft-1.18,$(if $(wildcard third_party/minecraft-1.18/natives),--tree /linux/opt/minecraft/natives=third_party/minecraft-1.18/natives)) \
>   $(foreach f,$(IWL_FW),--file /linux/lib/firmware/$(notdir $(f))=$(f)) \
>   $(if $(wildcard third_party/nvidia-fw),--tree /linux/lib/firmware/nvidia=third_party/nvidia-fw) \
>   $(foreach f,$(LANGPACK),--file /linux/opt/firefox/distribution/extensions/$(notdir $(f))=$(f)) \
>   --file /linux/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc=third_party/cjk-font/NotoSansCJK-Regular.ttc

$(ISO): $(B)/monis.elf $(B)/initrd.tar $(PAYLOAD) boot/grub.cfg
> @echo "  ISO     $@"
> @rm -rf $(B)/iso && mkdir -p $(B)/iso/boot/grub
> @objcopy --strip-debug $(B)/monis.elf $(B)/iso/boot/monis.elf
> @cp $(B)/initrd.tar $(B)/iso/boot/initrd.tar
> @cp $(PAYLOAD) $(B)/iso/boot/payload.img
> @cp boot/grub.cfg $(B)/iso/boot/grub/grub.cfg
> @grub-mkrescue -o $@ $(B)/iso > $(B)/grub-mkrescue.log 2>&1 || (cat $(B)/grub-mkrescue.log; exit 1)
> @echo "  ==> $@ ($$(du -h $@ | cut -f1))"

# BIOS USB boot ISO (feeds $(USB_IMG)): no payload file and no payload module line. GRUB would read
# it through slow int13 USB; the kernel finds it in its own 0x7E partition instead (mkusbimg.py).
BIOS_ISO := $(B)/monis-bios.iso
$(BIOS_ISO): $(B)/monis.elf $(B)/initrd.tar boot/grub.cfg
> @echo "  ISO     $@"
> @rm -rf $(B)/iso-bios && mkdir -p $(B)/iso-bios/boot/grub
> @objcopy --strip-debug $(B)/monis.elf $(B)/iso-bios/boot/monis.elf
> @cp $(B)/initrd.tar $(B)/iso-bios/boot/initrd.tar
> @sed -e '/payload/d' boot/grub.cfg > $(B)/iso-bios/boot/grub/grub.cfg
> @grub-mkrescue -o $@ $(B)/iso-bios > $(B)/grub-mkrescue-bios.log 2>&1 || (cat $(B)/grub-mkrescue-bios.log; exit 1)

# WP-226: BIOS USB image that boots straight into the USB read benchmark (grub.cfg entry 8).
BENCH_ISO := $(B)/monis-bench.iso
BENCH_IMG := $(B)/monis-bench.img
BENCH_ENTRY ?= set default=8
$(BENCH_ISO): $(B)/monis.elf $(B)/initrd.tar boot/grub.cfg
> @echo "  ISO     $@"
> @rm -rf $(B)/iso-bench && mkdir -p $(B)/iso-bench/boot/grub
> @objcopy --strip-debug $(B)/monis.elf $(B)/iso-bench/boot/monis.elf
> @cp $(B)/initrd.tar $(B)/iso-bench/boot/initrd.tar
> @sed -e '/payload/d' -e 's/^set timeout=.*/set timeout=0/' -e 's/^set default=.*/$(BENCH_ENTRY)/' boot/grub.cfg > $(B)/iso-bench/boot/grub/grub.cfg
> @grub-mkrescue -o $@ $(B)/iso-bench > $(B)/grub-mkrescue-bench.log 2>&1 || (cat $(B)/grub-mkrescue-bench.log; exit 1)

$(BENCH_IMG): $(BENCH_ISO) $(B)/BOOTX64.EFI $(PAYLOAD) scripts/mkusbimg.py
> @echo "  USBIMG  $@"
> @python3 scripts/mkusbimg.py $(BENCH_ISO) $@ --efi $(B)/BOOTX64.EFI --payload $(PAYLOAD)

$(TEST_ISO): $(B)/monis.elf $(B)/initrd.tar boot/grub.cfg
> @echo "  ISO     $@"
> @rm -rf $(B)/iso-test && mkdir -p $(B)/iso-test/boot/grub
> @objcopy --strip-debug $(B)/monis.elf $(B)/iso-test/boot/monis.elf
> @cp $(B)/initrd-test.tar $(B)/iso-test/boot/initrd.tar
> @sed -e '/payload/d' -e 's/^set timeout=.*/set timeout=0/' -e 's/^set default=.*/set default=6/' -e 's|^\(    multiboot2 /boot/monis.elf text autotest.*\)$$|\1 $(TEST_CMDLINE)|' boot/grub.cfg > $(B)/iso-test/boot/grub/grub.cfg
> @grub-mkrescue -o $@ $(B)/iso-test > $(B)/grub-mkrescue-test.log 2>&1 || (cat $(B)/grub-mkrescue-test.log; exit 1)

$(USB_IMG): $(B)/BOOTX64.EFI $(PAYLOAD) scripts/mkespimg.py
> @echo "  USBIMG  $@"
> @python3 scripts/mkespimg.py $(B)/BOOTX64.EFI $@ --data-mb 64 --payload $(PAYLOAD)

# The emulated USB stick keeps its saved files until the image is rebuilt.
$(RUN_IMG): $(USB_IMG)
> @cp $(USB_IMG) $(RUN_IMG)

run: $(RUN_IMG)
> $(QEMU) $(QEMU_COMMON) $(QEMU_USB) -serial stdio

run-xhci: $(RUN_IMG)
> $(QEMU) $(QEMU_COMMON) $(QEMU_XHCI) -serial stdio

run-headless-xhci: $(RUN_IMG)
> $(QEMU) $(QEMU_COMMON) $(QEMU_XHCI) -display none -serial stdio

run-cd: $(ISO)
> $(QEMU) $(QEMU_COMMON) -cdrom $(ISO) -serial stdio

run-headless: $(RUN_IMG)
> $(QEMU) $(QEMU_COMMON) $(QEMU_USB) -display none -serial stdio

test: $(TEST_ISO)
> @echo "  TEST    self-test boot in QEMU (headless, up to 180s)"
> @rm -f $(B)/test.log
> @timeout 180 $(QEMU) $(subst -m 3G,-m 512M,$(QEMU_COMMON)) -cdrom $(TEST_ISO) -display none -serial file:$(B)/test.log || true
> @sed 's/\x1b\[[0-9;?]*[A-Za-z]//g' $(B)/test.log | tail -n 60
> @grep -q "SELFTEST: ALL PASSED" $(B)/test.log && echo "  ==> PASS" || (echo "  ==> FAIL"; exit 1)

# UEFI boot (WP-199): NOT via a hybrid BIOS+UEFI ISO (scripts/mkrescue_hybrid.sh
# and the GRUBDIR/OVMFDIR fetch scripts above stay from WP-197's groundwork,
# but that hybrid ISO failed to boot at all under SeaBIOS -- see
# docs/design/tulpar.md). Instead: a single self-contained standalone GRUB
# EFI image (scripts/mkstandalone_efi.sh, grub-mkstandalone -O x86_64-efi)
# with the kernel, initrd and grub.cfg all embedded in its own memdisk, on a
# small raw disk with one FAT32 ESP partition (scripts/mkespimg.py, via
# mtools -- no loopback mount needed). -machine pc is kept (not q35) so
# PS/2, PIC and PIT still behave exactly as under BIOS boot -- OVMF supports
# UEFI on the "pc" machine too.
EFI_IMG      := $(B)/monis-efi.img
EFI_TEST_IMG := $(B)/monis-efi-test.img
EFI_TEST_CFG := $(B)/boot-grub-efi-test.cfg

$(B)/BOOTX64.EFI: $(B)/monis.elf $(B)/initrd.tar boot/grub-efi.cfg scripts/mkstandalone_efi.sh $(GRUBDIR)/x86_64-efi
> @echo "  EFI     $@"
> @bash scripts/mkstandalone_efi.sh $@ boot/grub-efi.cfg $(B)/monis.elf $(B)/initrd.tar $(GRUBDIR)

$(EFI_TEST_CFG): boot/grub-efi.cfg
> @sed -e 's/^set timeout=.*/set timeout=0/' -e 's/^set default=.*/set default=7/' $< > $@

$(B)/BOOTX64-test.EFI: $(B)/monis.elf $(B)/initrd.tar $(EFI_TEST_CFG) scripts/mkstandalone_efi.sh $(GRUBDIR)/x86_64-efi
> @echo "  EFI     $@"
> @bash scripts/mkstandalone_efi.sh $@ $(EFI_TEST_CFG) $(B)/monis.elf $(B)/initrd.tar $(GRUBDIR)

$(EFI_IMG): $(B)/BOOTX64.EFI scripts/mkespimg.py
> @echo "  ESPIMG  $@"
> @python3 scripts/mkespimg.py $(B)/BOOTX64.EFI $@

$(EFI_TEST_IMG): $(B)/BOOTX64-test.EFI scripts/mkespimg.py
> @echo "  ESPIMG  $@"
> @python3 scripts/mkespimg.py $(B)/BOOTX64-test.EFI $@

run-uefi: $(EFI_IMG) $(UEFI_VARS_RUN)
> $(QEMU) $(QEMU_COMMON) -drive file=$(EFI_IMG),format=raw $(QEMU_UEFI) -serial stdio

test-uefi: $(EFI_TEST_IMG) $(UEFI_VARS_RUN)
> @echo "  TEST    UEFI self-test boot in QEMU+OVMF (headless, up to 180s)"
> @rm -f $(B)/test-uefi.log
> @cp $(OVMF_VARS) $(UEFI_VARS_RUN)
> @timeout 180 $(QEMU) $(QEMU_COMMON) -drive file=$(EFI_TEST_IMG),format=raw $(QEMU_UEFI) -display none -serial file:$(B)/test-uefi.log || true
> @sed 's/\x1b\[[0-9;?]*[A-Za-z]//g' $(B)/test-uefi.log | tail -n 60
> @grep -q "SELFTEST: ALL PASSED" $(B)/test-uefi.log && echo "  ==> PASS" || (echo "  ==> FAIL"; exit 1)

# USB image UEFI boot-test (WP-199 step 5): the same monis-usb.img now
# carries both the BIOS El Torito boot and an ESP (see scripts/mkusbimg.py);
# boot it under OVMF as a raw drive to prove UEFI works from that image too.
# Plain `format=raw` (default if=ide) is used, NOT if=virtio: OVMF's BDS only
# auto-creates a boot entry that scans the partition table for an ATA/IDE
# disk here (matching monis-efi.img's successful run-uefi/test-uefi config)
# -- a virtio-blk disk showed up as an unrecognized "UEFI Misc Device" and
# fell through to the EFI shell instead (confirmed against this exact image).
test-usb-uefi: $(USB_IMG) $(UEFI_VARS_RUN)
> @echo "  TEST    USB image UEFI self-test boot in QEMU+OVMF (headless, up to 180s)"
> @rm -f $(B)/test-usb-uefi.log
> @cp $(OVMF_VARS) $(UEFI_VARS_RUN)
> @timeout 180 $(QEMU) $(QEMU_COMMON) -drive file=$(USB_IMG),format=raw $(QEMU_UEFI) -display none -serial file:$(B)/test-usb-uefi.log || true
> @sed 's/\x1b\[[0-9;?]*[A-Za-z]//g' $(B)/test-usb-uefi.log | tail -n 60

# ============================================================
# WP-252: laptop-shaped SMP test profiles and the soak (docs/design/test-profiles.md)
#   make test-k52jc / test-tulpar / test-profiles    full selftest + serial-log assertions
#   make desktop-k52jc / desktop-tulpar              boot the real desktop, check the log, one screenshot
#   make soak-k52jc / soak-tulpar [SOAK_MIN=30]      stress binary in a random loop, harness watches for panic/hang
# All of them compose with SMP-independent QEMU_EXTRA (appended last) and PROFILE_TIMEOUT / SOAK_MIN.
# ============================================================
PROFDIR         := $(B)/profiles
PROFILE_TIMEOUT ?= 900
SOAK_MIN        ?= 30
TULPAR_MEM      ?= 8G
PROF            := python3 scripts/smp_profile.py
comma           := ,
K52JC_QEMU      := -machine pc -cpu Westmere -smp 4,sockets=1,cores=2,threads=2 -m 3G -accel tcg,thread=multi -vga none -device VGA,edid=on,xres=1366,yres=768 \
                   -no-reboot -nic user,model=e1000 $(QEMU_AUDIO) -device usb-ehci,id=ehci \
                   -drive if=none,id=stick,format=raw,file=$(PROFDIR)/stick.img -device usb-storage,bus=ehci.0,drive=stick
TULPAR_QEMU     := -machine q35 -cpu Skylake-Client -smp 12,sockets=1,cores=6,threads=2 -m $(TULPAR_MEM) -accel tcg,thread=multi \
                   -vga std -no-reboot -nic user,model=e1000 $(QEMU_AUDIO) -device qemu-xhci,id=xhci $(QEMU_UEFI)
TULPAR_BOOT      = -drive if=none,id=boot,format=raw,file=$(1) -device usb-storage,bus=xhci.0,drive=boot,bootindex=0

$(PROFDIR)/stick.img:
> @mkdir -p $(PROFDIR) && truncate -s 64M $@

# kernel command line variants: build/monis-test-<words joined by +>.iso (BIOS) and monis-efi-test-<words>.img (UEFI)
$(B)/monis-test-%.iso: $(TEST_ISO)
> @echo "  ISO     $@ (cmdline: $(subst +, ,$*))"
> @rm -rf $(B)/iso-test-$* && cp -r $(B)/iso-test $(B)/iso-test-$*
> @sed -i 's|^\(    multiboot2 /boot/monis.elf text autotest.*\)$$|\1 $(subst +, ,$*)|' $(B)/iso-test-$*/boot/grub/grub.cfg
> @grub-mkrescue -o $@ $(B)/iso-test-$* > $(B)/grub-mkrescue-test-$*.log 2>&1 || (cat $(B)/grub-mkrescue-test-$*.log; exit 1)

$(B)/boot-grub-efi-test-%.cfg: $(EFI_TEST_CFG)
> @sed 's|^\(    multiboot2 /boot/monis.elf text autotest.*\)$$|\1 $(subst +, ,$*)|' $< > $@

$(B)/BOOTX64-test-%.EFI: $(B)/boot-grub-efi-test-%.cfg $(B)/BOOTX64-test.EFI
> @echo "  EFI     $@ (cmdline: $(subst +, ,$*))"
> @bash scripts/mkstandalone_efi.sh $@ $< $(B)/monis.elf $(B)/initrd.tar $(GRUBDIR)

$(B)/monis-efi-test-%.img: $(B)/BOOTX64-test-%.EFI scripts/mkespimg.py
> @echo "  ESPIMG  $@"
> @python3 scripts/mkespimg.py $< $@

# desktop images: the full ISO with a different default entry (7 = 1366x768 entry for the K52JC)
$(B)/monis-desk-%.iso: $(ISO) boot/grub.cfg
> @echo "  ISO     $@ (default entry $*)"
> @rm -rf $(B)/iso-desk-$* && cp -r $(B)/iso $(B)/iso-desk-$*
> @sed -e 's/^set default=.*/set default=$*/' boot/grub.cfg > $(B)/iso-desk-$*/boot/grub/grub.cfg
> @grub-mkrescue -o $@ $(B)/iso-desk-$* > $(B)/grub-mkrescue-desk-$*.log 2>&1 || (cat $(B)/grub-mkrescue-desk-$*.log; exit 1)

test-k52jc: $(TEST_ISO) $(PROFDIR)/stick.img
> @mkdir -p $(PROFDIR)
> @$(PROF) test --name "K52JC" --cpus 4 --log $(PROFDIR)/k52jc.log --timeout $(PROFILE_TIMEOUT) --summary $(PROFDIR)/summary.tsv -- \
>   $(QEMU) $(K52JC_QEMU) -cdrom $(TEST_ISO) $(QEMU_EXTRA) -display none -serial file:$(PROFDIR)/k52jc.log

test-tulpar: $(EFI_TEST_IMG) $(B)/monis-efi-test-x2apic.img $(UEFI_VARS_RUN)
> @mkdir -p $(PROFDIR)
> @rc=0; \
>  cp $(OVMF_VARS) $(UEFI_VARS_RUN); \
>  $(PROF) test --name "Tulpar" --cpus 12 --log $(PROFDIR)/tulpar.log --timeout $(PROFILE_TIMEOUT) --summary $(PROFDIR)/summary.tsv -- \
>   $(QEMU) $(TULPAR_QEMU) $(call TULPAR_BOOT,$(EFI_TEST_IMG)) $(QEMU_EXTRA) -display none -serial file:$(PROFDIR)/tulpar.log || rc=1; \
>  cp $(OVMF_VARS) $(UEFI_VARS_RUN); \
>  $(PROF) test --name "Tulpar x2apic" --cpus 12 --expect "x2APIC" --log $(PROFDIR)/tulpar-x2apic.log --timeout $(PROFILE_TIMEOUT) --summary $(PROFDIR)/summary.tsv -- \
>   $(QEMU) $(TULPAR_QEMU) $(call TULPAR_BOOT,$(B)/monis-efi-test-x2apic.img) $(QEMU_EXTRA) -display none -serial file:$(PROFDIR)/tulpar-x2apic.log || rc=1; \
>  exit $$rc

test-profiles:
> @rm -f $(PROFDIR)/summary.tsv
> @rc=0; $(MAKE) --no-print-directory test-k52jc || rc=1; $(MAKE) --no-print-directory test-tulpar || rc=1; \
>  $(PROF) summary --summary $(PROFDIR)/summary.tsv || rc=1; exit $$rc

desktop-k52jc: $(B)/monis-desk-7.iso $(PROFDIR)/stick.img
> @mkdir -p $(PROFDIR)
> @$(PROF) desktop --name "K52JC desktop" --cpus 4 --width 1366 --height 768 --outdir $(PROFDIR)/desktop-k52jc --summary $(PROFDIR)/summary.tsv -- \
>   $(QEMU) $(K52JC_QEMU) -cdrom $(B)/monis-desk-7.iso $(QEMU_EXTRA)

desktop-tulpar: $(USB_IMG) $(UEFI_VARS_RUN)
> @mkdir -p $(PROFDIR)
> @cp $(OVMF_VARS) $(UEFI_VARS_RUN) && cp $(USB_IMG) $(PROFDIR)/tulpar-desktop.img
> @$(PROF) desktop --name "Tulpar desktop" --cpus 12 --width 1920 --height 1080 --outdir $(PROFDIR)/desktop-tulpar --summary $(PROFDIR)/summary.tsv -- \
>   $(QEMU) $(TULPAR_QEMU) $(call TULPAR_BOOT,$(PROFDIR)/tulpar-desktop.img) $(QEMU_EXTRA)

soak-k52jc: $(B)/monis-test-soak.iso $(PROFDIR)/stick.img
> @mkdir -p $(PROFDIR)
> @$(PROF) soak --name "K52JC soak" --cpus 4 --minutes $(SOAK_MIN) --log $(PROFDIR)/soak-k52jc.log --summary $(PROFDIR)/summary.tsv -- \
>   $(QEMU) $(K52JC_QEMU) -cdrom $(B)/monis-test-soak.iso $(QEMU_EXTRA) -display none -serial file:$(PROFDIR)/soak-k52jc.log

soak-tulpar: $(B)/monis-efi-test-soak.img $(UEFI_VARS_RUN)
> @mkdir -p $(PROFDIR)
> @cp $(OVMF_VARS) $(UEFI_VARS_RUN)
> @$(PROF) soak --name "Tulpar soak" --cpus 12 --minutes $(SOAK_MIN) --log $(PROFDIR)/soak-tulpar.log --summary $(PROFDIR)/summary.tsv -- \
>   $(QEMU) $(TULPAR_QEMU) $(call TULPAR_BOOT,$(B)/monis-efi-test-soak.img) $(QEMU_EXTRA) -display none -serial file:$(PROFDIR)/soak-tulpar.log


# WP-252: Firefox launch loop on the K52JC shape. The BIOS USB image (payload on the stick) sits on the EHCI controller,
# optionally throttled to USB 2.0 speed; kernel options come from FF_OPTS (words joined by +, e.g. ffcold+usbfault=every:40).
FF_RUNS     ?= 10
FF_THROTTLE ?= 25000000
FF_OPTS     ?= ffcold
$(B)/monis-bios-%.iso: $(B)/monis.elf $(B)/initrd.tar boot/grub.cfg
> @echo "  ISO     $@ (cmdline: $(subst +, ,$*))"
> @rm -rf $(B)/iso-bios-$* && mkdir -p $(B)/iso-bios-$*/boot/grub
> @objcopy --strip-debug $(B)/monis.elf $(B)/iso-bios-$*/boot/monis.elf
> @cp $(B)/initrd.tar $(B)/iso-bios-$*/boot/initrd.tar
> @sed -e '/payload/d' -e '0,/multiboot2 \/boot\/monis.elf$$/s//& $(subst +, ,$*)/' boot/grub.cfg > $(B)/iso-bios-$*/boot/grub/grub.cfg
> @grub-mkrescue -o $@ $(B)/iso-bios-$* > $(B)/grub-mkrescue-bios-$*.log 2>&1 || (cat $(B)/grub-mkrescue-bios-$*.log; exit 1)

$(B)/monis-usb-%.img: $(B)/monis-bios-%.iso $(B)/BOOTX64.EFI $(PAYLOAD) scripts/mkusbimg.py
> @echo "  USBIMG  $@"
> @python3 scripts/mkusbimg.py $< $@ --efi $(B)/BOOTX64.EFI --payload $(PAYLOAD)

ff-k52jc: $(B)/monis-usb-$(FF_OPTS).img
> @mkdir -p $(PROFDIR)
> @cp $(B)/monis-usb-$(FF_OPTS).img $(PROFDIR)/ff-stick.img
> @$(PROF) ffloop --name "K52JC Firefox x$(FF_RUNS) ($(FF_OPTS))" --cpus 4 --runs $(FF_RUNS) --outdir $(PROFDIR)/ff-k52jc --summary $(PROFDIR)/summary.tsv -- \
>   $(QEMU) -machine pc -cpu Westmere -smp $(if $(FF_SMP),$(FF_SMP),4$(comma)sockets=1$(comma)cores=2$(comma)threads=2) -m 3G -accel tcg,thread=multi -vga none -device VGA,edid=on,xres=1366,yres=768 \
>   -no-reboot -nic user,model=e1000 $(QEMU_AUDIO) -device usb-ehci,id=ehci \
>   -drive if=none,id=stick,format=raw,file=$(PROFDIR)/ff-stick.img$(if $(FF_THROTTLE),$(comma)throttling.bps-read=$(FF_THROTTLE)) \
>   -device usb-storage,bus=ehci.0,drive=stick,bootindex=0 $(QEMU_EXTRA)


clean:
> rm -rf $(B)

-include $(KERNEL_OBJ:.o=.d) $(IWL_OBJ:.o=.d) $(LIBC_OBJ:.o=.d) $(PROGS:%=$(B)/user/bin/%.c.d) $(KSHARED_OBJ:.o=.d) $(LIBGUI_OBJ:.o=.d) $(NETSURF_OBJ:.o=.d) $(NETSURF_CORE_OBJ:.o=.d) $(NSBROWSER_OBJ:.o=.d) $(NS311_OBJ:.o=.d) $(NS311_CORE_OBJ:.o=.d)

# WP-292: host test of the autosave scheduling policy
test-psched:
> @gcc -Wall -Werror -o $(B)/psched_test scripts/psched_test.c && $(B)/psched_test
.PHONY: test-psched
