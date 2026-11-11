# Monis

Monis is a small Unix-like operating system for 64-bit PCs, written from scratch in C and
assembly. It boots with GRUB (Multiboot2) into a graphical desktop, runs a higher-half 64-bit
kernel with paging and preemptive multitasking, and saves your files on the USB stick it
boots from.

## What is inside

| Area | Details |
|------|---------|
| Boot | Multiboot2 header, 32-bit to 64-bit long mode switch, higher-half kernel at -2 GiB |
| CPU | GDT/TSS, 256-vector IDT, exception handling with a full panic screen, SSE state per process |
| Memory | Bitmap physical allocator from the firmware memory map, 4-level paging, direct map of all RAM, kernel heap, write-combining framebuffer |
| Processes | fork, exec (ELF64 loader), wait, exit, kill, process groups, sbrk, preemptive round-robin scheduler (10 ms slices) |
| Files | In-memory file system unpacked from a tar initrd, `/dev`, `/proc`, pipes; `/home` is saved to the USB stick |
| Desktop | Compositing window manager: terminal windows, taskbar with clock, start menu, desktop icons, drag, Alt+Tab |
| Devices | Framebuffer and VGA text consoles, PS/2 keyboard (US and Turkish Q) and mouse/touchpad, PIT, CMOS clock, ACPI power off, PCI, EHCI USB 2.0 with hubs, USB mass storage |
| System calls | 37 calls through `int 0x80` (see `include/monis/abi.h`) |
| Userland | libc (stdio, stdlib, string, printf with floats), `init`, the `msh` shell, coreutils, `top`, `calc`, a text editor, snake, `fetch`, `sync`, a self-test suite |

The shell supports pipes, redirections (`<`, `>`, `>>`, `2>`, `2>&1`), `;`, `&&`, `||`,
background jobs (`&`), quoting, `$?`, history (Up/Down), tab completion and scripts.

## Building (Windows with WSL, or any Debian/Ubuntu)

```
sh scripts/setup-toolchain.sh     # once: gcc, nasm, grub, xorriso, qemu
make                              # builds build/monis.iso and build/monis-usb.img
make run                          # boots the USB image in QEMU (as an emulated USB stick)
make test                         # boots the self-test headless, prints PASS/FAIL
```

## Putting Monis on a USB stick (ASUS K52JC or any BIOS PC)

1. Build it, then use **build/monis-usb.img** (not the .iso: the .img has the data partition
   where your files are saved).
2. On Windows, open **Rufus**, pick the stick, select `monis-usb.img` and press START.
   If Rufus asks, choose **DD image mode**. balenaEtcher also works. **This erases the stick.**
3. Windows may then say "You need to format the disk". Press **Cancel**: those partitions
   belong to Monis and formatting them would erase it.
4. Plug the stick into the laptop, power on and press **Esc** on the ASUS logo to get the boot
   menu, then pick the USB stick. (Other PCs: F12, F8 or F11. Legacy/CSM boot must be allowed.)
5. In the GRUB menu choose **Monis (desktop)**, or **Monis (desktop, Turkish Q keyboard)**.

### Using the desktop

- Click a desktop icon or open the **Monis** menu (bottom left) to start programs.
  Every program runs in its own terminal window.
- Drag windows by their title bar, close them with the red button.
- Keyboard only: **Windows key** or **Ctrl+Esc** opens the menu (arrows + Enter),
  **Alt+Tab** switches windows, **Alt+F4** closes one, **Shift+PgUp/PgDn** scrolls a terminal.
- Restart and Power off are in the menu; `reboot` and `poweroff` work in a terminal too.

### Your files

Everything in **/home** is saved on the USB stick: automatically every 30 seconds when
something changed, when you run `sync`, and when you restart or power off from Monis.
It is restored at the next boot. Files elsewhere (like /tmp) live in memory only.
Monis only ever writes inside its own data partition (type 0x7F with a MonisFS signature);
it never touches the laptop's hard disk.

### If something goes wrong

- **Black screen after choosing Monis:** pick **Monis (text mode)** in the GRUB menu.
- **Touchpad does nothing:** use the keyboard shortcuts above.
- **"Storage: no USB drive found"** in the boot log: plug the stick into another USB port
  (Monis needs a USB 2.0 port); your files then stay in memory for that session.
- **A red "KERNEL PANIC" screen:** take a photo of it, press R to reboot.

## Trying it on the ASUS K52JC

Flash **build/monis-usb.img** onto a USB stick with Rufus in **DD image mode** — see
"Putting Monis on a USB stick" above for the full steps. Boot the laptop, press **Esc** on
the ASUS logo for the boot menu, and pick the USB stick.

Things to try:

- **Firefox:** open it from the Rail or the command bar, or type "? words" in the command
  bar to search the web. It needs the payload on the boot medium (about 3 GiB RAM).
- **Wired Ethernet (JMicron):** just plug in a cable — it gets an IP address automatically.
- **Wi-Fi:** go to **Settings > Wi-Fi > Scan**, pick your network, and type the password.
  Or from a Terminal: `wifi scan` then `wifi connect "Name" password`. Only **WPA2-Personal**
  and open networks are supported, not WPA3-only or enterprise (802.1X) networks.
- **If Wi-Fi or Ethernet doesn't work:** open a Terminal and run
  `dmesg | grep -i -e wifi -e ar9285 -e net -e jmicron`, then send a photo of the screen.

## Layout

```
boot/          GRUB configuration
include/monis/ the user/kernel ABI shared by both sides
kernel/        arch, mm, proc, fs, drivers, gui, usb, core (main, syscalls, panic)
user/libc/     the C library
user/bin/      programs (each .c file is one program)
rootfs/        files copied into the initrd (/etc, /home)
scripts/       toolchain setup, USB image builder, font generator, QEMU test driver
```
