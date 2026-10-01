#pragma once
#include "types.h"

struct term;
struct task;

#define TTY_IBUF 1024

/* A terminal: input queue + line discipline, output goes to a term. tty 0 is
 * the boot console; every GUI window owns one more. */
struct tty {
    bool used, orphan;
    char ibuf[TTY_IBUF];
    uint32_t ihead, itail, icount;
    char line[256];
    uint32_t line_len, lines_ready;
    bool eof_pending;
    uint32_t mode;
    int fg_pgid;
    struct term *term;           /* NULL once the window is gone */
    void *owner;                 /* GUI window, NULL for the console */
    int owner_pid;
};

struct file;
uint32_t tty_poll(struct file *f);
struct tty *tty_console(void);
struct tty *tty_focus(void);                 /* where keyboard input goes, may be NULL */
struct tty *tty_alloc(struct term *term, void *owner);
void tty_detach(struct tty *t);
void tty_task_exit(struct task *t);
void tty_input(struct tty *t, char c);
void tty_input_seq(struct tty *t, const char *seq);
void tty_scroll(struct tty *t, int lines);
