/* Terminals: a per-tty input queue and line discipline (canonical and raw
 * modes, echo, Ctrl+C) with output to a term. tty 0 is the boot console;
 * each GUI window gets its own. A process talks to the tty it was started on. */
#include "tty.h"
#include "term.h"
#include "gui.h"
#include "drivers.h"
#include <monis/keymap.h>
#include "fs.h"
#include "sched.h"
#include "mm.h"
#include "lib.h"
#include "arch.h"
#include "smp.h"

#define NTTY 16

static struct tty ttys[NTTY];

static void ring_put(struct tty *t, char c)
{
    if (t->icount < TTY_IBUF) {
        t->ibuf[t->ihead] = c;
        t->ihead = (t->ihead + 1) % TTY_IBUF;
        t->icount++;
    }
}

static char ring_get(struct tty *t)
{
    char c = t->ibuf[t->itail];
    t->itail = (t->itail + 1) % TTY_IBUF;
    t->icount--;
    return c;
}

static uint32_t count_lines(struct tty *t)
{
    uint32_t n = 0;
    for (uint32_t i = 0, p = t->itail; i < t->icount; i++, p = (p + 1) % TTY_IBUF)
        if (t->ibuf[p] == '\n')
            n++;
    return n;
}

static void echo(struct tty *t, const char *s, size_t n)
{
    if ((t->mode & TTY_ECHO) && t->term)
        term_write(t->term, s, n);
}

void tty_init(void)
{
    struct tty *t = &ttys[0];
    memset(t, 0, sizeof *t);
    t->used = true;
    t->term = console_term();
    t->mode = TTY_MODE_DEFAULT;
    tty_status_tick();
}

struct tty *tty_console(void)
{
    return &ttys[0];
}

struct tty *tty_focus(void)
{
    if (gui_active())
        return gui_focus_tty();
    return &ttys[0];
}

static bool referenced(struct tty *t)
{
    for (struct task *k = task_list; k; k = k->next)
        if (k->tty == t && k->state != TASK_ZOMBIE)
            return true;
    return false;
}

struct tty *tty_alloc(struct term *term, void *owner)
{
    for (int i = 1; i < NTTY; i++) {
        struct tty *t = &ttys[i];
        if (t->used && !(t->orphan && !referenced(t)))
            continue;
        memset(t, 0, sizeof *t);
        t->used = true;
        t->term = term;
        t->owner = owner;
        t->mode = TTY_MODE_DEFAULT;
        return t;
    }
    return NULL;
}

void tty_detach(struct tty *t)
{
    t->term = NULL;
    t->owner = NULL;
    t->orphan = true;
    wakeup(t);
}

/* The main program of a window exited: stop the rest of its processes and close the window. */
void tty_task_exit(struct task *k)
{
    struct tty *t = k->tty;
    if (!t || !t->owner || t->owner_pid != k->pid)
        return;
    for (struct task *o = task_list; o; o = o->next)
        if (o != k && o->tty == t && o->state != TASK_ZOMBIE && o->pid > 1)
            proc_kill(o->pid, 1);      /* SIGHUP (proc_kill takes a raw signal, WP-200) */
    gui_owner_exited(t->owner);
}

void tty_input(struct tty *t, char c)
{
    if ((t->mode & TTY_ISIG) && c == 3) {
        t->line_len = 0;
        if (t->term)
            term_write(t->term, "^C\n", 3);
        if (t->fg_pgid > 0)
            proc_kill_group(t->fg_pgid, 2);   /* SIGINT (proc_kill takes a raw signal, WP-200) */
        wakeup(t);
        return;
    }
    if ((t->mode & TTY_ISIG) && c == 0x1C) {              /* Ctrl+\: SIGQUIT */
        t->line_len = 0;
        if (t->term)
            term_write(t->term, "^\\\n", 3);
        if (t->fg_pgid > 0)
            proc_kill_group(t->fg_pgid, 3);
        wakeup(t);
        return;
    }
    if ((t->mode & TTY_ISIG) && c == 26) {                /* Ctrl+Z: SIGTSTP */
        t->line_len = 0;
        if (t->term)
            term_write(t->term, "^Z\n", 3);
        if (t->fg_pgid > 0)
            proc_kill_group(t->fg_pgid, 20);
        wakeup(t);
        return;
    }
    if (!(t->mode & TTY_CANON)) {
        ring_put(t, c);
        echo(t, &c, 1);
        wakeup(t);
        return;
    }
    switch (c) {
    case '\b':
    case 0x7F:
        if (t->line_len) {
            /* WP-290: one character (a whole UTF-8 sequence) per Backspace */
            while (t->line_len > 1 && ((uint8_t)t->line[t->line_len - 1] & 0xC0) == 0x80)
                t->line_len--;
            t->line_len--;
            echo(t, "\b \b", 3);
        }
        return;
    case 0x15:                                   /* Ctrl+U: erase the line */
        while (t->line_len) {
            while (t->line_len > 1 && ((uint8_t)t->line[t->line_len - 1] & 0xC0) == 0x80)
                t->line_len--;
            t->line_len--;
            echo(t, "\b \b", 3);
        }
        return;
    case 4:                                      /* Ctrl+D: end of file */
        if (t->line_len == 0) {
            t->eof_pending = true;
            wakeup(t);
        }
        return;
    case '\r':
    case '\n':
        echo(t, "\n", 1);
        if (t->icount + t->line_len + 1 <= TTY_IBUF) {
            for (uint32_t i = 0; i < t->line_len; i++)
                ring_put(t, t->line[i]);
            ring_put(t, '\n');
            t->lines_ready++;
        }
        t->line_len = 0;
        wakeup(t);
        return;
    }
    if ((uint8_t)c < 0x20 && c != '\t')
        return;
    if (t->line_len < sizeof t->line - 1) {
        t->line[t->line_len++] = c;
        echo(t, &c, 1);
    }
}

/* Escape sequences from special keys; only raw-mode readers see them. */
void tty_input_seq(struct tty *t, const char *seq)
{
    if (t->mode & TTY_CANON)
        return;
    for (; *seq; seq++)
        ring_put(t, *seq);
    wakeup(t);
}

void tty_scroll(struct tty *t, int lines)
{
    if (t && t->term)
        term_scroll_view(t->term, lines);
    if (t == &ttys[0])
        tty_status_tick();
}

static struct tty *cur_tty(void)
{
    struct tty *t = current ? current->tty : NULL;
    return t ? t : &ttys[0];
}

ssize_t tty_read(struct file *f, void *buf, size_t n)
{
    struct tty *t = cur_tty();
    char *out = buf;
    if (n == 0)
        return 0;
    for (;;) {
        /* The mode is re-checked after every wake-up: another process may change it. */
        if (t->mode & TTY_CANON) {
            if (t->lines_ready) {
                size_t i = 0;
                while (i < n && t->icount) {
                    char c = ring_get(t);
                    out[i++] = c;
                    if (c == '\n') {
                        t->lines_ready--;
                        break;
                    }
                }
                return (ssize_t)i;
            }
            if (t->eof_pending) {
                t->eof_pending = false;
                return 0;
            }
        } else if (t->icount) {
            size_t i = 0;
            while (i < n && t->icount) {
                char c = ring_get(t);
                if (c == '\n' && t->lines_ready)
                    t->lines_ready--;
                out[i++] = c;
            }
            return (ssize_t)i;
        }
        if (t->orphan)
            return 0;
        if ((t->mode & TTY_NONBLOCK) || (f->flags & O_NONBLOCK))
            return -EAGAIN;
        if (current->killed)
            return -EINTR;
        if (signal_check_interrupt())
            return -EINTR;
        sleep_on(t);
    }
}

uint32_t tty_poll(struct file *f)
{
    struct tty *t = cur_tty();
    uint32_t m = K_POLLOUT;
    if (t->orphan)
        m |= K_POLLIN | K_POLLHUP;
    else if ((t->mode & TTY_CANON) ? (t->lines_ready || t->eof_pending) : t->icount)
        m |= K_POLLIN;
    return m;
}

ssize_t tty_write(struct file *f, const void *buf, size_t n)
{
    struct tty *t = cur_tty();
    if (t->term)
        term_write(t->term, buf, n);
    /* Drop the BKL across COM1 UART polling in bounded chunks so large stdout
     * writes (e.g. JVM stack traces) never starve other CPUs or trip BKL watchdog. */
    const char *src = (const char *)buf;
    size_t off = 0;
    while (off < n) {
        char kbuf[256];
        size_t chunk = n - off;
        if (chunk > sizeof kbuf)
            chunk = sizeof kbuf;
        memcpy(kbuf, src + off, chunk);
        uint32_t d = bkl_drop();
        serial_write(kbuf, chunk);
        bkl_retake(d);
        off += chunk;
    }
    return (ssize_t)n;
}

int tty_ioctl(struct file *f, uint64_t req, uint64_t arg)
{
    struct tty *t = cur_tty();
    switch (req) {
    case TIOCGMODE:
        return (int)t->mode;
    case TIOCSMODE: {
        uint32_t mode = (uint32_t)arg & (TTY_ECHO | TTY_CANON | TTY_ISIG | TTY_NONBLOCK);
        if ((t->mode & TTY_CANON) && !(mode & TTY_CANON)) {
            /* hand a half-typed line to the raw reader (e.g. the shell's editor) */
            for (uint32_t i = 0; i < t->line_len; i++)
                ring_put(t, t->line[i]);
            t->line_len = 0;
        }
        t->mode = mode;
        t->lines_ready = count_lines(t);    /* complete lines survive (type-ahead) */
        t->eof_pending = false;
        wakeup(t);
        return 0;
    }
    case TIOCSPGRP:
        t->fg_pgid = (int)arg;
        return 0;
    case TIOCGPGRP:
        if (!vmm_user_ok(current->mm->pml4, arg, sizeof(int), true))
            return -EFAULT;
        *(int *)arg = t->fg_pgid > 0 ? t->fg_pgid : current->pgid;
        return 0;
    case TIOCGWINSZ: {
        if (!vmm_user_ok(current->mm->pml4, arg, sizeof(struct winsize), true))
            return -EFAULT;
        struct winsize *ws = (struct winsize *)arg;
        ws->ws_row = (uint16_t)(t->term ? t->term->rows : 24);
        ws->ws_col = (uint16_t)(t->term ? t->term->cols : 80);
        return 0;
    }
    case TIOCSKEYMAP:
        if ((arg & 0xFF) > KEYMAP_TRF)
            return -EINVAL;
        if ((arg & KEYMAP_SAVED) && keyboard_keymap_forced())
            return 0;                                  /* the boot option wins over the saved setting */
        keyboard_set_keymap((int)(arg & 0xFF));
        tty_status_tick();
        return 0;
    case TIOCGKEYMAP:
        return keyboard_get_keymap();
    }
    return -ENOTTY;
}

/* The status bar of the boot console (the desktop has its own taskbar). */
void tty_status_tick(void)
{
    if (gui_active())
        return;
    char left[128], clock[32], bar[161];
    struct rtc_time tm;
    rtc_to_time(rtc_local_now(), &tm);
    uint64_t up = timer_ticks() / 1000;
    uint64_t free_mb = (pmm_free_pages() * PAGE_SIZE) >> 20;
    uint64_t total_mb = (pmm_total_pages() * PAGE_SIZE) >> 20;
    int width = MIN(console_cols(), 160);

    int n = ksnprintf(left, sizeof left,
                      " Monis %s \xb3 %d tasks \xb3 %lu/%lu MiB free \xb3 up %lu:%02lu:%02lu \xb3 %s%s",
                      MONIS_VERSION, task_count(), (unsigned long)free_mb, (unsigned long)total_mb,
                      (unsigned long)(up / 3600), (unsigned long)(up / 60 % 60), (unsigned long)(up % 60),
                      keyboard_get_keymap() == KEYMAP_TR ? "TR-Q" : keyboard_get_keymap() == KEYMAP_TRF ? "TR-F" : "US",
                      keyboard_caps_lock() ? " CAPS" : "");
    int cl = ksnprintf(clock, sizeof clock, "%04u-%02u-%02u %02u:%02u:%02u ",
                       tm.year, tm.month, tm.day, tm.hour, tm.minute, tm.second);

    memset(bar, ' ', (size_t)width);
    bar[width] = 0;
    memcpy(bar, left, (size_t)MIN(n, width));
    if (console_scrolled_back() && width - cl - 14 > n)
        memcpy(bar + width - cl - 14, " [SCROLLBACK] ", 14);
    if (width - cl > 0)
        memcpy(bar + width - cl, clock, (size_t)cl);
    console_set_status(bar, 0x1F);
}
