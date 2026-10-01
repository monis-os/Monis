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
