# Code Review: kernel/drivers/mouse.c

## Summary
Review of the PS/2 mouse driver (`kernel/drivers/mouse.c`) focusing on 8042 command sequencing, packet sync/overflow handling, sign extension of dx/dy, and keyboard/mouse byte mix-ups. The dx/dy 9-bit two's complement sign extension and packet overflow checks are mathematically correct, but 5 real bugs were identified in IRQ buffer draining, initialization error handling, post-streaming flushing, and command/data race handling.

---

### Bug 1: Missing buffer drain loop in `mouse_irq` hangs edge-triggered IRQ 12
- **Line**: 85–88
- **Quoted code**:
  ```c
  uint8_t status = inb(0x64);
  if (!(status & 1))
      return;
  uint8_t b = inb(0x60);
  ```
- **Failure scenario**: Monis OS periodically runs with interrupts disabled, allowing multi-byte bursts to accumulate in the 8042 output buffer. `mouse_irq` processes only a single byte and exits. On PC-AT hardware, PIC IRQ 12 is edge-triggered; leaving pending bytes in the 8042 keeps the IRQ line asserted high, preventing subsequent rising-edge triggers and permanently freezing mouse input.
- **One-line fix**: Replace the single-read check with `while ((status = inb(0x64)) & 1)` to drain all available bytes.

---

### Bug 2: Unconditional driver activation and IRQ unmasking when mouse probe fails
- **Line**: 112–114
- **Quoted code**:
  ```c
  idx = 0;
  enabled = true;
  irq_register(12, mouse_irq);
  pic_unmask(12);
  ```
- **Failure scenario**: If no PS/2 pointing device is connected or if `aux_cmd` fails, `mouse_init` warns but still unconditionally marks `enabled = true`, registers `mouse_irq`, and unmasks IRQ 12. Spurious interrupts or floating lines will trigger the ISR and dispatch corrupted mouse/keyboard events.
- **One-line fix**: Wrap `enabled = true; irq_register(12, mouse_irq); pic_unmask(12);` inside `if (ok)`.

---

### Bug 3: Flushing 0x60 after enabling streaming desynchronizes packets and drops keystrokes
- **Line**: 109–110
- **Quoted code**:
  ```c
  for (int i = 0; i < 16 && (inb(0x64) & 1); i++)
      (void)inb(0x60);
  ```
- **Failure scenario**: `aux_cmd(0xF4)` puts the mouse into streaming mode. If the device moves during boot, it immediately starts sending 3-byte packets. Draining up to 16 bytes immediately after 0xF4 discards partial packets (e.g. 1 or 2 bytes), permanently desynchronizing packet framing. It also consumes and drops any concurrent keyboard keypresses.
- **One-line fix**: Remove the post-streaming flush loop or flush before sending `aux_cmd(0xF4)`.

---

### Bug 4: `aux_cmd` drops keyboard scancodes and fails mouse initialization on keypress
- **Line**: 45–51
- **Quoted code**:
  ```c
  if (!wait_read(200000))
      return false;
  uint8_t r = inb(0x60);
  if (r == 0xFA)
      return true;
  if (r != 0xFE)
      return false;                          /* 0xFE = resend */
  ```
- **Failure scenario**: `wait_read` only tests for output buffer full (`status & 1`) without checking if the data came from the auxiliary port (`status & 0x20`). If a user presses a key while `aux_cmd` is waiting for mouse ACK (0xFA), `inb(0x60)` reads the keyboard scancode. Because the scancode is neither 0xFA nor 0xFE, `aux_cmd` fails mouse initialization and the keystroke is lost.
- **One-line fix**: Poll until `(inb(0x64) & 0x21) == 0x21` so `aux_cmd` only consumes aux responses while leaving or routing keyboard bytes.

---

### Bug 5: IRQ 12 enabled in 8042 configuration before probe commands finish
- **Line**: 102–106
- **Quoted code**:
  ```c
  cfg |= 0x02;                                   /* IRQ 12 on */
  cfg &= (uint8_t)~0x20;                         /* aux clock on */
  ctrl_cmd(0x60);
  wait_write();
  outb(0x60, cfg);
  ```
- **Failure scenario**: Enabling bit 1 (`cfg |= 0x02`) in the 8042 configuration byte prior to issuing `aux_cmd(0xF6)` and `aux_cmd(0xF4)` causes the 8042 to assert the IRQ 12 line when the mouse returns 0xFA ACKs, before `irq_register` has been executed, latching premature/spurious interrupts in the PIC.
- **One-line fix**: Enable IRQ 12 in the 8042 configuration byte only after `aux_cmd` probing succeeds and immediately before registering `mouse_irq`.
