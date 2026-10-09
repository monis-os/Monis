# Laptop-shaped test profiles and the soak (WP-252)

Goal: catch SMP bugs in QEMU before they reach the two real machines. The profiles copy the CPU topology, memory,
firmware path and USB controller of each laptop as closely as QEMU allows. They are a filter, not a proof.

| | K52JC | Tulpar |
|---|---|---|
| CPU | Intel Arrandale (Westmere core), 2 cores / 4 threads | Intel i7-10750H (Comet Lake), 6 cores / 12 threads |
| Firmware | BIOS (SeaBIOS) | UEFI only (OVMF), may leave the LAPIC in x2APIC mode |
| RAM | 3 GiB | 16 GiB |
| USB | EHCI (USB 2) | xHCI (USB 3) |
| QEMU | `-machine pc -cpu Westmere -smp 4,sockets=1,cores=2,threads=2 -m 3G` | `-machine q35 -cpu Skylake-Client -smp 12,sockets=1,cores=6,threads=2 -m 8G` |

Both use `-accel tcg,thread=multi` (every vCPU is a real host thread, so the guest CPUs really race), intel-hda and
e1000. `-cpu Westmere` and `-cpu Skylake-Client` both exist in QEMU 9 here. The Tulpar profile uses 8 GiB, not 16:
the WSL host has about 7 GiB, and TCG touches guest RAM lazily, so 8 GiB is enough to exercise the high-memory paths
(over 4 GiB) without risking the host. Override with `TULPAR_MEM=16G` on a bigger machine.

## Running

Build once with `make -j8`, then (all in WSL, from the repository root):

| Command | What it does | Typical time (TCG) |
|---|---|---|
| `make test-k52jc` | BIOS self-test boot on the K52JC shape | see results below |
| `make test-tulpar` | UEFI self-test boot on the Tulpar shape, then again with the `x2apic` kernel option | see results below |
| `make test-profiles` | both of the above and a one-screen summary table | |
| `make desktop-k52jc` | boots the real desktop ISO (1366x768 entry), checks the log, takes a screenshot | |
| `make desktop-tulpar` | boots the real UEFI USB image (1920x1080 entry) from an xHCI stick, same checks | |
| `make soak-k52jc` / `make soak-tulpar` | stress loop for `SOAK_MIN` minutes (default 30) | `SOAK_MIN` plus boot |

Variables: `PROFILE_TIMEOUT` (seconds per self-test boot, default 900), `SOAK_MIN`, `TULPAR_MEM`, `QEMU_EXTRA`
(appended last to every profile command line). The runner is `scripts/smp_profile.py`; logs and screenshots land in
`build/profiles/` (`k52jc.log`, `tulpar.log`, `tulpar-x2apic.log`, `soak-*.log`, `desktop-*/`, `summary.tsv`).
The kernel option variants are built on demand: `build/monis-test-<options>.iso` and
`build/monis-efi-test-<options>.img` (join several options with `+`).

### What a test run asserts (from the serial log)

- `SELFTEST: ALL PASSED` is printed (the verdict), including the seven SMP stress and vDSO entries.
- `SMP: N of M CPUs online` with N = M = the profile's CPU count (4 or 12).
- No `BKL WATCHDOG`, no `panic` anywhere.
- No `Page fault`, `General protection fault`, `Divide error` or `Invalid opcode` from any task except `selftest`
  (its deliberate NULL-write and divide-by-zero children) and `smpstress` (the TLB-revocation check in the mmap test,
  where a thread touches a page that another thread has just revoked and must take SIGSEGV).
- The `x2apic` run additionally requires the string `x2APIC` (the kernel reports the mode it ended up in).
- No serial output for 150 s counts as a hang.

### The soak

`make soak-*` boots the same test image with the `soak` option. `init` then runs `/linux/bin/smpstress soak`
instead of the self-test: forever, it picks a random sub-test (cpu, futex, pipe, mmap/TLB, fork/exec, tls, vDSO) and a
random size (50 to 200 percent of the normal loop counts), checks the result, prints `SOAK iter N ok <test>`, and every
fifth iteration prints the BKL statistics from `/proc/perf`. A 150 s alarm inside the guest turns a stuck sub-test into
`SOAK FAIL hang`. The host harness fails the run on: a panic, a BKL watchdog line, a stress failure, an unexpected
fault, QEMU exiting early, or 60 s without a new `SOAK` line. At the end it prints the iteration count per sub-test
and the last BKL snapshot (acquisitions, contended, spin and hold totals, the hold histogram, TLB shootdowns).
A Firefox launch loop is not included: it depends on the Super-key launch script and a 400 MB Firefox payload, which
made it flaky; the soak stays a pure kernel stress.

## Desktop checks

`desktop-*` use the real desktop images, not the test images. Checks: the desktop started, the serial log has the SMP
line (right CPU count), the boot chime line and the vDSO line, the framebuffer has the profile's resolution, and one
screenshot (`desktop.ppm`) is not black. They do not drive Settings.

## Boot options (kernel command line)

| Option | Effect |
|---|---|
| `nosmp` | BSP only (GRUB entry "safe mode, 1 CPU") |
| `maxcpus=N` | start at most N CPUs |
| `bklwatch=ms` | BKL watchdog limit in milliseconds (default 2000; GRUB entry "lock watchdog 10 s" uses 10000) |
| `x2apic` | switch the LAPICs to x2APIC mode if the CPU supports it (covers firmware that hands over in x2APIC) |
| `forcetsc` | use the TSC clock in the vDSO even when the invariant-TSC / skew check would refuse it |
| `noxhci` | do not drive the xHCI controller |
| `iwl` | enable the AX201 Wi-Fi driver (opt-in since WP-260) |
| `soak` | with `text autotest`: run the SMP soak instead of the self-test (WP-252) |

## What these profiles cannot cover

- Real firmware: SeaBIOS and OVMF are not the K52JC BIOS or the Tulpar UEFI; real ACPI tables (MADT quirks, offline
  or online-capable entries, odd APIC ids) and the real x2APIC handoff state are not reproduced.
- Real TSC behaviour: QEMU TCG has one virtual TSC for all vCPUs, so cross-core TSC skew, the K52JC's missing
  invariant-TSC guarantee, and TSC drift during deep C-states cannot show up. The `forcetsc` option exercises the code
  path, not the hardware risk.
- Real USB timing: QEMU's EHCI and xHCI complete transfers instantly and never NAK, stall or reset a port; the
  interactions between a long bulk read on an AP and the compositor under real latency are untested.
- Real AP start timing: INIT/SIPI delays, an AP that starts late or not at all, and the BSP/AP race right after
  STARTUP are approximated by TCG thread scheduling, not by silicon.
- Real cache and memory ordering: TCG on an x86 host is strongly ordered, so a missing barrier that only fails on
  a real out-of-order core will not fail here.
- Real interrupt routing: IOAPIC pin routing, MSI/MSI-X delivery and level-triggered storms differ on real chipsets.
- Speed: TCG is 10 to 50 times slower than the laptops, which shifts every race window; absolute timings and
  speedups mean nothing.

## Results

(filled in below after the first runs)
