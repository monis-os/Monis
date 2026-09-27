Welcome to Monis!

Monis is a small Unix-like operating system written from scratch in C and
assembly: a 64-bit higher-half kernel with paging, preemptive multitasking,
processes (fork/exec/wait), pipes, an in-memory file system and a shell.

Things to try:
  help                 shell builtins and syntax
  ls -l /bin           the programs
  fetch                system information
  ps ; free ; uptime   what the system is doing
  edit notes.txt       a small full-screen text editor (Ctrl+S saves, Ctrl+Q quits)
  snake                a game (arrow keys, q to quit)
  cat /proc/cpuinfo    what the kernel knows about your CPU
  dmesg | tail -n 5    the kernel log
  sh demo.sh           run a shell script
  keymap tr            switch to the Turkish Q keyboard layout (keymap us to go back)

Files live in memory: anything you create is gone after a reboot.
Shift+PgUp / Shift+PgDn scroll the screen back.
