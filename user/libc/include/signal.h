#ifndef _SIGNAL_H
#define _SIGNAL_H

#include <sys/types.h>

#define SIGHUP   1
#define SIGINT   2
#define SIGQUIT  3
#define SIGKILL  9
#define SIGSEGV  11
#define SIGPIPE  13
#define SIGTERM  15

typedef void (*sighandler_t)(int);

#define SIG_DFL ((sighandler_t)0)
#define SIG_IGN ((sighandler_t)1)
#define SIG_ERR ((sighandler_t)-1)

/* Monis has no signal handlers: the target process exits with status 128+sig.
 * signal() is a stub that always reports success and returns SIG_DFL. */
int kill(pid_t pid, int sig);
sighandler_t signal(int signum, sighandler_t handler);

#endif
