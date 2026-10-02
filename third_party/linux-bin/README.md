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

`glibc-hello`, `threads`, `forkexec`: static **glibc** (not musl) test binaries
for WP-195 (Stage 3: threads + futex). Built on the WSL host with
`gcc -static -O2 [-pthread] -o <name> <name>.c` from the `.c` files next to
them in this directory, then checked in prebuilt like `busybox`/`vmtest-linux`
above (the Monis build has no glibc toolchain of its own).

- `glibc-hello.c`: printf + argv/environ, the simplest static-glibc startup
  exercise.
- `threads.c`: 8 `pthread_create`/`pthread_join` workers incrementing a
  shared counter under a `pthread_mutex_t` (100000 increments each), a
  `pthread_cond_t` ping-pong between 2 threads (1000 round trips), and
  `__thread` TLS with a distinct value per thread.
- `forkexec.c`: `posix_spawn()` of `/linux/bin/busybox echo ...` + `waitpid()`.

Installed at `/linux/bin/{glibc-hello,threads,forkexec}` by the Makefile.

`sigtest.c`: static glibc, built the same way, for WP-200 (Stage 4: signals).
Exercises raise/kill/sigprocmask, a SIGSEGV handler that `siglongjmp`s out,
alarm(1) interrupting `pause()`/`read()` and SA_RESTART resuming `read()`,
SIGCHLD + waitpid WIFEXITED/WIFSIGNALED, a handler running on a sigaltstack,
tgkill targeting a specific thread, SIGPIPE ignored -> EPIPE, and an FPU
value surviving a round trip through a handler. Prints "sigtest ok" and
exits 0 iff every case passed. Installed at `/linux/bin/sigtest`.
Static glibc's startup/pthread/posix_spawn path needs several syscalls musl
BusyBox never touched; the list actually required, found by `strace`-ing
these binaries on the WSL host and cross-checking against
`kernel/linux/linux_syscall.c`, and everything Stage 3 had to add because of
it:
- `rseq`, `getrandom`, `set_robust_list`, `set_tid_address`, `prlimit64`,
  `readlinkat` (`AT_EMPTY_PATH` on `/proc/self/exe`) were already handled by
  earlier work packages (WP-187/193) or needed no kernel support (`rseq`
  falls through to the existing default `-ENOSYS` path, which is exactly
  what a kernel without rseq support is expected to return - static glibc
  handles that failure internally at startup).
- `clone3`: not implemented, falls through to `-ENOSYS` (the existing
  default case) - glibc's `pthread_create()` and `posix_spawn()` both
  detect that and fall back to the legacy `clone(2)`, which Stage 3 does
  implement (`proc_clone()` in `kernel/proc/proc.c`).
- `futex`, `sched_getaffinity`, `sched_setaffinity`, `getcpu`, `membarrier`:
  added in Stage 3 for pthread's mutex/cond/join and glibc's CPU-count
  probing at startup.
- `clone(2)` itself needed two new accepted flag combinations: the
  `pthread_create` set (`CLONE_VM|FS|FILES|SIGHAND|THREAD|SYSVSEM[|SETTLS|
  PARENT_SETTID|CHILD_CLEARTID]`) and, found only by tracing `forkexec`'s
  `posix_spawn()` with `clone3` forced to fail (`strace -e inject=clone3:
  error=ENOSYS`), a *second* combo used by its legacy-`clone(2)` fallback:
  `CLONE_VM|CLONE_VFORK` with a `SIGCHLD` exit signal and an explicit child
  stack pointer - distinct from both the thread combo and the plain
  `fork()`-like case (no sharing flags at all).

## WP-201: dynamic glibc (M3)

`dyn-hello.c` (printf + dlopen("libm.so.6") + dlsym cos) is built on the WSL
host WITHOUT -static. Programs with PT_INTERP are loaded by
`load_image()` (kernel/proc/proc.c): the interpreter is mapped just below
LINUX_MMAP_TOP (0x7F0000000000), AT_BASE/AT_ENTRY/AT_PHDR/AT_EXECFN/
AT_HWCAP2/AT_MINSIGSTKSZ are set, no AT_SYSINFO_EHDR (no vDSO).

`third_party/linux-sysroot/` is copied into `/linux` in the image; Linux
tasks see it at the normal paths through the "/linux"+path overlay
(`linux_overlay_path`, not applied to /proc, /dev, /home, /tmp).
Runtime files are copied from the WSL Debian 13 host (glibc 2.41-12+deb13u3,
libstdc++ 14.2.0-19; LGPL-2.1+ / GPL-3 with GCC runtime exception),
dereferenced to their SONAME names since MonisFS has no symlinks:
ld-linux-x86-64.so.2, libc, libm, libpthread, libdl, librt, libgcc_s,
libstdc++, libresolv, libnss_files, plus libtinfo/libselinux/libpcre2-8/libcap
for bash/ls. `etc/ld.so.cache` generated with
`ldconfig -r third_party/linux-sysroot -C /etc/ld.so.cache`; etc/passwd,
group, nsswitch.conf are hand-written (root only). Image grew 28M -> 35M.

WP-201 step 4/5: `dyn-threads` (= threads.c, dynamic), `dyn-cpp` (iostream,
std::thread, exception, string/map; dyn-cpp.cc) and the real Debian
`bash`, `ls`, `cat`, `env` (third_party/linux-sysroot/bin, seen at /linux/bin
and via the overlay at /bin) run on Monis. New syscalls: prctl
(PR_SET_NAME/GET_NAME, PR_SET_VMA ignored), fadvise64. Still logged as
unimplemented but benign (glibc falls back): rseq, clone3, statx, socket,
getsockname (libselinux probing), lgetxattr/llistxattr. readlink of
/proc/self/exe is NOT implemented (MonisFS has no symlinks; nothing tested needed it).

WP-203 (M4 prerequisites): `wp203` (wp203.c, dynamic glibc) is the kernel-plumbing
test: `wp203 poll|epoll|unix|shm|misc|all`, PASS/FAIL lines go to stdout and
/dev/kmsg (serial log). Covers poll/select/epoll/eventfd/timerfd, AF_UNIX
(SCM_RIGHTS), memfd/MAP_SHARED/shm_open/mremap, symlinks, /proc/self, statx, getdents.

## WP-204 (M4: Wayland bridge)

`monis-wayland` (installed at `/linux/usr/libexec/monis-wayland`), `wl-demo`, `gtk-hello`:
built on the WSL host (Debian 13) from `monis-wayland-src/` with `build.sh`; checked in prebuilt.
`monis-wayland` links Debian's `libwayland-server` (MIT) and `libffi`; its xkb keymap text is generated
at development time with libxkbcommon (`gen_keymap.c` -> `keymap_us.h`, MIT) so no xkb-data ships.
The WSL host already had the Debian 13 dev packages installed through apt (libwayland-dev 1.23.1-3,
libwayland-bin, wayland-protocols 1.44-1, libxkbcommon-dev 1.7.0-2, libgtk-3-dev 3.24.49-3, ...); the
runtime libraries in `third_party/linux-sysroot/lib/x86_64-linux-gnu` are stripped copies of the host's
Debian 13 libs (found with `ldd`). `ptytest.c`: pty smoke test (posix_openpt + bash -i).

Downloaded .debs (only from deb.debian.org, sha256 checked against the Debian `Packages` index,
extracted with `dpkg-deb -x`; the binary `foot` and `libfcft`/`libutf8proc` come from these):

- https://deb.debian.org/debian/pool/main/f/foot/foot_1.21.0-2_amd64.deb `8170fbd28c85e02a72af32393c2b2d420a2ff91264b12218f6d2c819419d44e2` (MIT)
- https://deb.debian.org/debian/pool/main/f/foot/foot-terminfo_1.21.0-2_all.deb `06453b790eb52ea9073153652396db1ea21efed489763706020c37e000dd70ad`
- https://deb.debian.org/debian/pool/main/f/fcft/libfcft4t64_3.3.1-1_amd64.deb `306d595314f20069ca95ebac52a1cdc39d85b209a54684a473518b5733c34104` (MIT)
- https://deb.debian.org/debian/pool/main/u/utf8proc/libutf8proc3_2.9.0-1+b2_amd64.deb `d26d6916c35a74bc6a0d51e6efef222c3c096405a8fb65a229fd33ebad3ad500` (MIT)
- https://deb.debian.org/debian/pool/main/f/fonts-dejavu/fonts-dejavu-core_2.37-8_all.deb `86635b3d25b3655fc11cb3ecc3af59f0bf19643b02b94f2de48bd10253cdba12` (DejaVu licence; DejaVuSans*.ttf)

`DejaVuSansMono*.ttf` come from the host's `fonts-dejavu-mono` package (same upstream release).

`nettest.c`, `wp208.c` (WP-208): dynamic glibc test programs (build: `gcc -O2 [-pthread]`,
installed prebuilt as `/linux/bin/{nettest,wp208}` from `third_party/linux-sysroot/bin`).
nettest = getaddrinfo + blocking/non-blocking/epoll HTTP GET, UDP, refused connect, sockopts;
wp208 = Firefox tolerances (MAP_DROPPABLE, 64 GiB PROT_NONE, seccomp/unshare/clone-newuser,
/proc + /sys cpu files, posix_spawn) and a 300-thread stress test.
Sysroot additions (copied from Debian 13 / glibc 2.41 packages libx11-xcb1 2:1.8.12-1 and libasound2t64, getent):
- libX11-xcb.so.1 sha256 c73c2e98ad556a412dd6eef44b857dbd3cc02f191db8af30968084565f60f311
- libasound.so.2  sha256 0faa79c7a37189b9efcd9bff5874cd1af1c05b0cc66831733087d84cbe87e811
- bin/getent      sha256 febaad54367a3baaba71c681bee091c6ea71232956d48cb4aa6d702c219d2b74
