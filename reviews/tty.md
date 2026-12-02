# Code Review: kernel/drivers/tty.c

## Summary of Findings
Investigation of `kernel/drivers/tty.c` and `kernel/include/tty.h` covered ring buffer indexing/accounting, line discipline bookkeeping, slot lifecycle in `tty_alloc`, term pointer validity across `tty_detach`, and read blocking conditions. Five real bugs were identified.

---

### Bug 1: Canonical `tty_read` ignores `O_NONBLOCK` and `TTY_NONBLOCK`, blocking indefinitely
- **Line**: 204–210
- **Quoted code**:
```c
        while (t->lines_ready == 0 && !t->eof_pending) {
            if (t->orphan)
                return 0;
            if (current->killed)
                return -EINTR;
            sleep_on(t);
        }
```
- **Failure scenario**: In canonical mode (`TTY_CANON`), `tty_read` never checks `(t->mode & TTY_NONBLOCK) || (f->flags & O_NONBLOCK)` before sleeping (unlike raw mode at line 229). When no line is ready (`lines_ready == 0`), a non-blocking read calls `sleep_on(t)` and blocks indefinitely instead of returning `-EAGAIN`.
- **One-line fix**: Inside the loop before `sleep_on(t);`, add: `if ((t->mode & TTY_NONBLOCK) || (f->flags & O_NONBLOCK)) return -EAGAIN;`

---

### Bug 2: `TIOCSMODE` unconditionally flushes all buffered input on any mode or flag update
- **Line**: 257–260
- **Quoted code**:
```c
    case TIOCSMODE:
        t->mode = (uint32_t)arg & (TTY_ECHO | TTY_CANON | TTY_ISIG | TTY_NONBLOCK);
        flush_input(t);
        return 0;
```
- **Failure scenario**: Whenever a process sets any terminal attribute via `TIOCSMODE` (such as disabling `TTY_ECHO` for a password prompt or setting `TTY_NONBLOCK`), `flush_input(t)` zeroes `ihead`, `itail`, `icount`, `line_len`, `lines_ready`, and `eof_pending`. All typed-ahead input and pending canonical lines are destroyed without waking blocked readers.
- **One-line fix**: Remove `flush_input(t);` from `TIOCSMODE` so standard attribute modifications preserve pending input.

---

### Bug 3: Canonical readers sleep forever if terminal mode is switched to raw while waiting
- **Line**: 204–210
- **Quoted code**:
```c
        while (t->lines_ready == 0 && !t->eof_pending) {
            if (t->orphan)
                return 0;
            if (current->killed)
                return -EINTR;
            sleep_on(t);
        }
```
- **Failure scenario**: If a task enters `sleep_on(t)` in canonical mode waiting for a line, and another process updates `t->mode` to raw mode (`!(t->mode & TTY_CANON)`), subsequent keyboard input is processed by the raw branch of `tty_input`. Raw mode writes into `ibuf` and calls `wakeup(t)`, but never increments `lines_ready`. The sleeping reader wakes up, re-checks `lines_ready == 0`, and sleeps again indefinitely.
- **One-line fix**: Inside the canonical wait loop, check `if (!(t->mode & TTY_CANON)) break;` to re-evaluate and fall through to raw reading.

---

### Bug 4: `tty_task_exit` fails to terminate session processes if the terminal was detached first
- **Line**: 107–108
- **Quoted code**:
```c
    if (!t || !t->owner || t->owner_pid != k->pid)
        return;
```
- **Failure scenario**: When a terminal window closes, `tty_detach` sets `t->owner = NULL`. When the session owner process (`k->pid == t->owner_pid`) subsequently terminates, `tty_task_exit` checks `!t->owner` and returns immediately. Lines 109–111 are bypassed, and all remaining background processes on that tty (`o->tty == t`) are never killed with `proc_kill(o->pid, 129)`, leaking orphaned processes.
- **One-line fix**: Change the guard to `if (!t || t->owner_pid != k->pid) return;` and conditionally invoke `gui_owner_exited` only `if (t->owner)`.

---

### Bug 5: Ctrl+D on a non-empty line buffer is silently dropped, blocking readers
- **Line**: 146–151
- **Quoted code**:
```c
    case 4:                                      /* Ctrl+D: end of file */
        if (t->line_len == 0) {
            t->eof_pending = true;
            wakeup(t);
        }
        return;
```
- **Failure scenario**: In canonical mode, if the user has entered text (`t->line_len > 0`) and presses Ctrl+D, the input is ignored because `line_len == 0` is false. In standard line discipline, Ctrl+D pushes the current line buffer to the reader without a newline; ignoring it leaves the line buffer uncommitted and leaves readers blocked waiting for a newline.
- **One-line fix**: When `t->line_len > 0`, commit `t->line` into `ibuf` without a trailing newline, clear `line_len`, increment `lines_ready`, and call `wakeup(t)`.
