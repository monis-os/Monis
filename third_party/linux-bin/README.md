# third_party/linux-bin

`busybox`: the official static BusyBox x86_64/musl build, used as the first
Linux-personality program (WP-187 step 4).

- Source: https://busybox.net/downloads/binaries/1.35.0-x86_64-linux-musl/busybox
- Version: 1.35.0-x86_64-linux-musl
- SHA-256: `6e123e7f3202a8c1e9b1f94d8941580a25135382b99e8d3e34fb858bba311348`
- ELF: EXEC (not PIE), static, no PT_INTERP, no PT_NOTE - the loader
  (kernel/proc/proc.c) treats the absence of a `.note.monis` note as
  PERS_LINUX, exactly as intended.

Installed into the image at `/linux/bin/busybox` by the Makefile (see the
`INITRD` rule); not built from source.
