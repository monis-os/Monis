#ifndef _UNISTD_H
#define _UNISTD_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <monis/abi.h>

/* Monis supports clock_gettime(CLOCK_REALTIME/CLOCK_MONOTONIC, ...); these
 * let POSIX-portable third-party code (e.g. libnsutils) pick that path
 * instead of a gettimeofday()-based fallback. */
#define _POSIX_TIMERS 200809L
#define _POSIX_MONOTONIC_CLOCK 200809L

#define STDIN_FILENO  0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2

ssize_t read(int fd, void *buf, size_t n);
ssize_t write(int fd, const void *buf, size_t n);
int close(int fd);
off_t lseek(int fd, off_t off, int whence);
ssize_t pread(int fd, void *buf, size_t n, off_t off);
ssize_t pwrite(int fd, const void *buf, size_t n, off_t off);
pid_t fork(void);
int execv(const char *path, char *const argv[]);
int execvp(const char *file, char *const argv[]);
pid_t getpid(void);
pid_t getppid(void);
int setpgid(pid_t pid, pid_t pgid);
void *sbrk(intptr_t increment);
int chdir(const char *path);
char *getcwd(char *buf, size_t size);
int unlink(const char *path);
int rmdir(const char *path);
int pipe(int fds[2]);
int dup(int fd);
int dup2(int oldfd, int newfd);
unsigned int sleep(unsigned int seconds);
int usleep(unsigned int usec);
int isatty(int fd);
__attribute__((noreturn)) void _exit(int code);
int access(const char *path, int mode);
int ftruncate(int fd, off_t length);

#define F_OK 0
#define X_OK 1
#define W_OK 2
#define R_OK 4

#endif
