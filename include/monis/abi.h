/* Monis user/kernel ABI, shared by the kernel and libc.
 *
 * System calls: `int 0x80`, rax = number, arguments in rdi, rsi, rdx, r10, r8.
 * The result comes back in rax; values in [-4095, -1] are -errno.
 */
#ifndef MONIS_ABI_H
#define MONIS_ABI_H

#include <stdint.h>

#define SYS_EXIT      0   /* exit(code)                                   */
#define SYS_READ      1   /* read(fd, buf, n)                             */
#define SYS_WRITE     2   /* write(fd, buf, n)                            */
#define SYS_OPEN      3   /* open(path, flags)                            */
#define SYS_CLOSE     4   /* close(fd)                                    */
#define SYS_FORK      5   /* fork()                                       */
#define SYS_EXEC      6   /* exec(path, argv)                             */
#define SYS_WAITPID   7   /* waitpid(pid, int *status, options)           */
#define SYS_GETPID    8
#define SYS_GETPPID   9
#define SYS_SBRK      10  /* sbrk(increment) -> old break                 */
#define SYS_STAT      11  /* stat(path, struct stat *)                    */
#define SYS_FSTAT     12  /* fstat(fd, struct stat *)                     */
#define SYS_READDIR   13  /* readdir(fd, struct dirent *) -> 1, 0 at end  */
#define SYS_CHDIR     14
#define SYS_GETCWD    15  /* getcwd(buf, size) -> length                  */
#define SYS_MKDIR     16
#define SYS_UNLINK    17  /* removes files and empty directories          */
#define SYS_SLEEP     18  /* sleep(milliseconds)                          */
#define SYS_UPTIME    19  /* -> milliseconds since boot                   */
#define SYS_PIPE      20  /* pipe(int fds[2])                             */
#define SYS_DUP2      21
#define SYS_KILL      22  /* kill(pid, sig) -> target exits with 128+sig  */
#define SYS_YIELD     23
#define SYS_SYSINFO   24  /* sysinfo(struct sysinfo *)                    */
#define SYS_POWER     25  /* power(POWER_REBOOT | POWER_OFF)              */
#define SYS_PROCLIST  26  /* proclist(struct procinfo *, max) -> count    */
#define SYS_GETTIME   27  /* gettime(struct rtc_time * or 0) -> UTC epoch s; the struct gets LOCAL time */
#define SYS_LSEEK     28
#define SYS_IOCTL     29  /* ioctl(fd, request, arg)                      */
#define SYS_DUP       30
#define SYS_UNAME     31  /* uname(struct utsname *)                      */
#define SYS_RENAME    32
#define SYS_KLOG      33  /* klog(buf, offset, n) -> bytes (kernel log)   */
#define SYS_SETPGID   34  /* setpgid(pid, pgid); 0 means "self"           */
#define SYS_SYNC      35  /* save /home to the USB stick now           */
#define SYS_STORAGE   36  /* storage(struct storage_info *)            */
#define SYS_WIN_CREATE  37  /* win_create(const struct win_desc *) -> window id */
#define SYS_WIN_PRESENT 38  /* win_present(id, const struct win_blit *)         */
#define SYS_WIN_EVENT   39  /* win_event(id, struct win_event *, timeout_ms)    */
#define SYS_WIN_CTL     40  /* win_ctl(id, op, arg)                             */
#define SYS_SOCKET      41  /* socket(domain, type, protocol) -> fd                  */
#define SYS_CONNECT     42  /* connect(fd, const struct sockaddr_in *, len)           */
#define SYS_BIND        43  /* bind(fd, const struct sockaddr_in *, len)              */
#define SYS_SENDTO      44  /* sendto(fd, buf, n, flags, const struct sockaddr_in *)  */
#define SYS_RECVFROM    45  /* recvfrom(fd, buf, n, flags, struct sockaddr_in *)      */
#define SYS_NETINFO     46  /* netinfo(struct netinfo *)                              */
#define SYS_SOCKOPT     47  /* sockopt(fd, SO_*, value)                               */
#define SYS_WIFI        48  /* wifi(op, arg, count)                                */
#define SYS_AUDIO       49  /* audio(op, arg, count): PCM output, see AUDIO_* below   */
#define SYS_SETTIME     50  /* settime(epoch_utc, ntp_server_ip or 0): set the wall clock and the CMOS RTC */
#define SYS_TZ          51  /* tz(op, arg, n): TZ_GET copies the zone name to (buf, n); TZ_SET takes a zone NAME ("Europe/Berlin"); TZ_LAST_SYNC (UTC epoch, 0 never) */
#define TZ_GET          0
#define TZ_SET          1
#define TZ_LAST_SYNC    2
#define TZ_NOTE         3   /* tz(TZ_NOTE, "text"): a line in the kernel log (time zone detection progress) */
/* TZ_SET third argument: who chose the zone (only for the kernel log) */
#define TZ_BY_USER      0
#define TZ_BY_BOOT      1
#define TZ_BY_DHCP      2
#define TZ_BY_IPAPI     3
#define TZ_BY_WORLDTIME 4
#define TZ_BY_IPWHO     5
#define TZ_BY_IPAPICOM  6
#define SYS_BT          52  /* bt(op, arg, count): Bluetooth HCI control              */
#define NR_SYSCALLS   53

/* errno values (Linux numbering) */
#define EPERM         1
#define ENOENT        2
#define ESRCH         3
#define EINTR         4
#define EIO           5
#define E2BIG         7
#define ENOEXEC       8
#define EBADF         9
#define ECHILD        10
#define EAGAIN        11
#define ENOMEM        12
#define EACCES        13
#define EFAULT        14
#define EBUSY         16
#define EEXIST        17
#define EXDEV         18
#define ENODEV        19
#define ENOTSOCK        88
#define EDESTADDRREQ    89
#define EMSGSIZE        90
#define EPROTONOSUPPORT 93
#define EAFNOSUPPORT    97
#define EADDRINUSE      98
#define ENETDOWN        100
#define ENETUNREACH     101
#define ECONNRESET      104
#define EISCONN         106
#define ENOTCONN        107
#define ETIMEDOUT       110
#define ECONNREFUSED    111
#define EHOSTUNREACH    113
#define EALREADY        114
#define EINPROGRESS     115
#define ENOTDIR       20
#define EISDIR        21
#define EINVAL        22
#define EMFILE        24
#define ENOTTY        25
#define EFBIG         27
#define ENOSPC        28
#define ESPIPE        29
#define EPIPE         32
#define ERANGE        34
#define ENAMETOOLONG  36
#define ENOSYS        38
#define ENOTEMPTY     39
#define EILSEQ        84

/* open() flags */
#define O_RDONLY      0x0
#define O_WRONLY      0x1
#define O_RDWR        0x2
#define O_ACCMODE     0x3
#define O_CREAT       0x40
#define O_EXCL        0x80
#define O_TRUNC       0x200
#define O_APPEND      0x400
#define O_NONBLOCK    0x800
#define O_DIRECTORY   0x10000

#define SEEK_SET      0
#define SEEK_CUR      1
#define SEEK_END      2

/* file types (st_mode) */
#define S_IFMT        0xF000
#define S_IFREG       0x8000
#define S_IFDIR       0x4000
#define S_IFCHR       0x2000
#define S_IFIFO       0x1000
#define S_IFSOCK      0140000
#define S_ISREG(m)    (((m) & S_IFMT) == S_IFREG)
#define S_ISDIR(m)    (((m) & S_IFMT) == S_IFDIR)
#define S_ISCHR(m)    (((m) & S_IFMT) == S_IFCHR)
#define S_ISFIFO(m)   (((m) & S_IFMT) == S_IFIFO)

#define NAME_MAX      255
#define PATH_MAX      512

struct stat {
    uint64_t st_ino;
    uint32_t st_mode;
    uint32_t st_nlink;
    uint64_t st_size;
    uint64_t st_mtime;      /* seconds since 1970-01-01 */
};

#define DT_UNKNOWN    0
#define DT_FIFO       1
#define DT_CHR        2
#define DT_DIR        4
#define DT_REG        8

struct dirent {
    uint64_t d_ino;
    uint32_t d_type;
    char     d_name[NAME_MAX + 1];
};

struct sysinfo {
    uint64_t uptime_ms;
    uint64_t total_ram;     /* bytes of usable RAM          */
    uint64_t free_ram;      /* bytes currently free         */
    uint64_t kernel_heap;   /* bytes used by kmalloc        */
    uint32_t nprocs;
    uint32_t cpu_mhz;
    char     cpu_vendor[16];
    char     cpu_brand[48];
    char     cmdline[128];
    char     keymap[8];
    uint32_t flags;         /* SYSINFO_GUI while the desktop runs */
    uint32_t screen_w, screen_h;
    uint32_t ncpus;         /* CPUs online (WP-244) */
    char     lang[8];       /* UI language code, "tr" or "en" (WP-291) */
};

#define SYSINFO_GUI   0x1

struct storage_info {
    uint32_t state;         /* 1 when a Monis data partition is in use */
    uint32_t files;         /* files in the last snapshot              */
    uint64_t partition_bytes;
    uint64_t capacity_bytes; /* room for one snapshot                  */
    uint64_t used_bytes;    /* size of the last snapshot               */
    uint64_t generation;
    uint64_t saved_at;      /* seconds since 1970                      */
    uint32_t dirty;         /* changes not saved yet                   */
    uint16_t save_state;    /* WP-292: 0 saved, 1 saving, 2 failed and retrying */
    uint16_t save_fails;    /* consecutive failed save attempts        */
    char     device[48];
};

#define PROC_RUNNING  0
#define PROC_READY    1
#define PROC_SLEEPING 2
#define PROC_ZOMBIE   3

struct procinfo {
    int32_t  pid;
    int32_t  ppid;
    int32_t  pgid;
    uint32_t state;
    uint64_t mem;           /* bytes of user memory mapped  */
    uint64_t cpu_ms;        /* CPU time consumed            */
    char     name[32];
};

struct rtc_time {
    uint16_t year;
    uint8_t  month;         /* 1-12 */
    uint8_t  day;           /* 1-31 */
    uint8_t  hour;
    uint8_t  minute;
    uint8_t  second;
    uint8_t  weekday;       /* 0 = Sunday */
};

struct utsname {
    char sysname[32];
    char nodename[32];
    char release[32];
    char version[64];
    char machine[16];
};

struct winsize {
    uint16_t ws_row;
    uint16_t ws_col;
};

#define POWER_REBOOT  1
#define POWER_OFF     2

/* terminal ioctls (fd must refer to /dev/tty) */
#define TIOCGMODE     0x5401  /* -> current mode bits                   */
#define TIOCSMODE     0x5402  /* arg = new mode bits (keeps full lines) */
#define TIOCSPGRP     0x5410  /* arg = foreground process group         */
#define TIOCGPGRP     0x540F  /* -> foreground process group            */
#define FIONREAD      0x541B  /* arg = int *: bytes readable now (pipes) */
#define TIOCGWINSZ    0x5413  /* arg = struct winsize *                 */
#define TIOCSKEYMAP   0x5480  /* arg = KEYMAP_*                         */
#define TIOCGKEYMAP   0x5481

#define TTY_ECHO      0x1     /* echo typed characters                  */
#define TTY_CANON     0x2     /* line editing; read returns whole lines */
#define TTY_ISIG      0x4     /* Ctrl+C kills the foreground group      */
#define TTY_NONBLOCK  0x8     /* raw reads return -EAGAIN when empty    */
#define TTY_MODE_DEFAULT (TTY_ECHO | TTY_CANON | TTY_ISIG)

#define KEYMAP_US     0
#define KEYMAP_TR     1          /* Turkish Q */
#define KEYMAP_TRF    2          /* Turkish F */
#define KEYMAP_SAVED  0x100      /* TIOCSKEYMAP flag: the saved setting at boot; ignored when the boot option forced a layout */

/* networking */
#define AF_INET        2
#define SOCK_STREAM    1
#define SOCK_DGRAM     2
#define SOCK_RAW       3
#define IPPROTO_ICMP   1
#define IPPROTO_TCP    6
#define IPPROTO_UDP    17
#define SO_RCVTIMEO_MS 1   /* receive/connect timeout in ms, 0 = wait forever */
#define SO_NONBLOCK    2   /* 1 = calls return -EAGAIN / -EINPROGRESS instead of waiting */

struct sockaddr_in {
    uint16_t sin_family;
    uint16_t sin_port;       /* network byte order */
    uint32_t sin_addr;       /* network byte order */
    uint8_t  sin_zero[8];
};

#define NET_PRESENT    0x1  /* a supported network card was found */
#define NET_LINK       0x2  /* cable plugged in / link up */
#define NET_CONFIGURED 0x4  /* has an IPv4 address from DHCP */

struct netinfo {
    uint32_t flags;
    uint8_t  mac[6];
    uint16_t mtu;
    uint32_t ip, mask, gateway, dns;     /* network byte order */
    uint64_t rx_packets, tx_packets, rx_bytes, tx_bytes;
    uint32_t lease_s;
    char     driver[28];
    char     tzname[48];                 /* DHCP option 101 (TZ database name), "" if none (WP-224) */
};

/* Audio (SYS_AUDIO, WP-215).  One output device, fixed format: PCM s16le,
 * 48000 Hz, stereo (4-byte frames).  There is no open(): the first write starts
 * playback, the device stops itself after ~0.5 s without data.
 *   audio(AUDIO_INFO, struct audio_info *, 0)   describe the device
 *   audio(AUDIO_WRITE, buf, nbytes)             queue frames; blocks while the ring is
 *                                               full; nbytes must be a multiple of 4
 *   audio(AUDIO_VOLUME, v, 0)                   set 0..100, v>100 only queries; returns it
 *   audio(AUDIO_DRAIN, 0, 0)                    wait until queued frames were played
 *   audio(AUDIO_STOP, 0, 0)                     drop queued frames, stop the stream
 * Errors: ENODEV (no HDA output found), EINVAL, EINTR, EIO (hardware stalled). */
#define AUDIO_INFO      1
#define AUDIO_WRITE     2
#define AUDIO_VOLUME    3
#define AUDIO_DRAIN     4
#define AUDIO_STOP      5
#define AUDIO_STREAM    6   /* arg = struct audio_sreq *: explicit mixer streams (WP-228) */
#define AUDIO_MUTE      7   /* arg 0/1 set, 2 toggle, else query; returns the mute state */
#define AUDIO_SYSSND    8   /* arg 0/1 set the "system sounds" switch, else query; returns it */
#define AUDIO_PLAY      9   /* arg = SND_*: play a Rail system sound (honours AUDIO_SYSSND) */
#define AUDIO_CFGDONE   10  /* saved settings were applied: the startup sound may play now */
#define AUDIO_CFGTAKE   11  /* 1 (once) if volume/mute/system-sounds changed since the last call: persist them */
#define AUDIO_SNDSCHEME 12  /* WP-293: arg 0 Standard, 1 Quiet, 2 Off set the sound scheme, else query; returns it */
#define AUDIO_SNDVOL    13  /* WP-293: arg 0..100 sets the system sound volume (relative to the master), else query; returns it */
#define SNDSCHEME_STANDARD 0
#define SNDSCHEME_QUIET    1
#define SNDSCHEME_OFF      2
#define SND_MAX         32  /* size of the per-sound counters in struct audio_info */
#define AUDIO_S_NONE    0   /* no device */
#define AUDIO_S_IDLE    1
#define AUDIO_S_PLAYING 2
struct audio_info {
    char     name[48];
    char     codec[64];      /* codec vendor/name and the output path chosen */
    uint32_t rate, channels, bits;
    uint32_t volume;         /* 0..100 */
    uint32_t state;          /* AUDIO_S_* */
    uint32_t buffered;       /* bytes queued but not yet played */
    uint64_t played;         /* total bytes played since the stream started */
    uint32_t muted;          /* WP-228: master mute */
    uint32_t syssnd;         /* WP-228: system sounds switch */
    uint32_t nstreams;       /* mixer streams in use */
    uint32_t nslots;         /* mixer stream slots (AUDIO_NSTREAMS) */
    uint32_t scheme;         /* WP-293: SNDSCHEME_* */
    uint32_t sysvol;         /* WP-293: system sound volume 0..100 */
    uint16_t snd_req[SND_MAX];      /* WP-293: per SND_* id, requests that reached the mixer gate since boot */
    uint16_t snd_played[SND_MAX];   /* ... and how many of them actually started (the rest were rate limited / filtered) */
    char     detail[560];    /* WP-234: controller/codec ids, fixups, pins, pin configs, jack, EAPD, GPIO (several lines) */
};

/* WP-228 mixer.  Up to AUDIO_NSTREAMS clients play at once; the kernel mixes them (with
 * per-stream and master volume, clipping) into the single DMA ring.  AUDIO_WRITE without an
 * explicit stream keeps working: it uses one implicit 48 kHz stereo stream per process.
 * Explicit streams take any rate 4000..96000 (linear resampling) and 1 or 2 channels:
 *   audio(AUDIO_STREAM, &req, 0) with req.op =
 *     ASTREAM_OPEN   req.rate, req.channels      -> handle (> 0)
 *     ASTREAM_WRITE  req.handle, req.buf, req.len (bytes, whole frames), blocks while full
 *     ASTREAM_CLOSE  req.handle                  (queued frames still play out)
 *     ASTREAM_VOLUME req.handle, req.value 0..100
 *     ASTREAM_DRAIN  req.handle                  wait until its queued frames were played
 *     ASTREAM_FREE   req.handle                  bytes of free ring space (poll/non-blocking use)
 *     ASTREAM_DELAY  req.handle                  bytes queued and not yet played, incl. the mixer lead */
#define AUDIO_NSTREAMS  8
#define ASTREAM_OPEN    1
#define ASTREAM_WRITE   2
#define ASTREAM_CLOSE   3
#define ASTREAM_VOLUME  4
#define ASTREAM_DRAIN   5
#define ASTREAM_FREE    6
#define ASTREAM_DELAY   7
struct audio_sreq {
    uint32_t op, handle, rate, channels;
    uint64_t buf;
    uint32_t len, value;
};
/* system sound ids (AUDIO_PLAY) */
enum { SND_STARTUP, SND_UNLOCK, SND_LOCK, SND_NOTIFY, SND_ERROR, SND_TICK, SND_TRASH, SND_USB_IN,
       SND_USB_OUT, SND_WIFI, SND_SHOT, SND_LOWBAT,
       SND_BOOT_CHIME, SND_BOOT_WHOOSH,       /* WP-232: the LumOS boot sequence (replaces SND_STARTUP at boot) */
       /* WP-293: the rest of the system sound scheme.  SND_ERROR is the critical error, SND_WIFI the Wi-Fi
        * connect, SND_TICK the volume tick, SND_TRASH "Trash emptied", SND_LOWBAT the low battery warning */
       SND_SHUTDOWN, SND_WIN_OPEN, SND_WIN_CLOSE, SND_WIN_MIN, SND_WIN_RESTORE, SND_MENU_OPEN, SND_MENU_SELECT,
       SND_CLICK, SND_WARNING, SND_QUESTION, SND_INFO, SND_WIFI_OFF, SND_COMPLETE,
       SND_COUNT };

/* Wi-Fi (SYS_WIFI) */
#define WIFI_STATUS     1   /* arg: struct wifi_status *                         */
#define WIFI_SCAN       2   /* start scanning; poll WIFI_STATUS until not scanning */
#define WIFI_RESULTS    3   /* arg: struct wifi_bss[count]; returns how many       */
#define WIFI_CONNECT    4   /* arg: struct wifi_connect *                         */
#define WIFI_DISCONNECT 5
#define WIFI_LOG        6   /* arg: char buffer, count = its size; returns bytes (the Intel driver's last 64 log lines) */
#define WIFI_RECONNECT  7   /* reconnect to the network of the last WIFI_CONNECT (status sheet Wi-Fi tile); -ENOENT if none */
#define WIFI_RADIO      8   /* arg: int *on (0 = radio off: disconnect and refuse scans/connects, 1 = on); WP-273 airplane mode */

#define WIFI_OPEN        0
#define WIFI_WPA2        1
#define WIFI_UNSUPPORTED 2  /* WEP, WPA1, WPA3-only, enterprise */

#define WIFI_S_NONE       0 /* no supported Wi-Fi card */
#define WIFI_S_IDLE       1
#define WIFI_S_SCANNING   2
#define WIFI_S_CONNECTING 3
#define WIFI_S_CONNECTED  4

struct wifi_bss {
    char     ssid[33];
    uint8_t  bssid[6];
    uint8_t  channel;
    int8_t   rssi;           /* dB above the noise floor */
    uint8_t  security;       /* WIFI_OPEN / WIFI_WPA2 / WIFI_UNSUPPORTED */
};

struct wifi_status {
    uint32_t state;          /* WIFI_S_* */
    char     ssid[33];
    uint8_t  bssid[6];
    uint8_t  channel;
    int8_t   rssi;
    uint32_t rate_kbps;
    char     message[80];    /* what happened last, for people */
    char     chip[32];
    char     counters[640];  /* data path counters, newline separated lines, for `wifi status` */
};

/* Bluetooth (SYS_BT) */
#define BT_STATUS       1   /* arg: struct bt_status *                   */
#define BT_SCAN         2   /* start HCI Inquiry scan                    */
#define BT_RESULTS      3   /* arg: struct bt_peer_info[count]           */
#define BT_CONNECT      4   /* arg: uint8_t bdaddr[6]                    */
#define BT_DISCONNECT   5   /* arg: uint8_t bdaddr[6] or NULL            */
#define BT_RADIO        6   /* arg: int *on (0 = radio off, 1 = on)      */

struct bt_status {
    uint8_t  active;
    uint8_t  scanning;
    uint8_t  enabled;
    uint8_t  bdaddr[6];
    char     name[32];
    char     chip[48];
    uint32_t npeers;
};

struct bt_peer_info {
    uint8_t  bdaddr[6];
    int8_t   rssi;
    uint8_t  connected;
    uint32_t cod;
    char     name[48];
};

struct wifi_connect {
    char ssid[33];
    char passphrase[64];     /* "" for open networks */
};

/* windows of GUI programs */
#define WIN_RESIZABLE 0x1
#define WIN_BORDERLESS 0x2   /* no Rail title bar: the client draws its own (WP-227, client-side decorations) */

struct win_desc {
    int32_t  w, h;           /* client area size */
    uint32_t flags;
    int32_t  icon;           /* ICON_* from monis/gfx.h */
    char     title[48];
};

struct win_blit {
    const uint32_t *pixels;   /* 0x00RRGGBB, origin of the program's surface */
    int32_t  stride;         /* in pixels */
    int32_t  x, y, w, h;     /* rectangle to copy */
};

struct win_event {
    uint32_t type;
    int32_t  x, y;           /* mouse position in the client area */
    uint32_t buttons;
    int32_t  key;
    uint32_t mods;
    int32_t  w, h;           /* WEV_RESIZE: new client size */
    uint32_t cp;             /* WEV_KEY: Unicode code point of the typed character (0 for navigation keys) */
    uint32_t layout;         /* WEV_KEY: keyboard layout (KEYMAP_*) that produced it */
};

#define WEV_KEY        1
#define WEV_MOUSE_MOVE 2
#define WEV_MOUSE_DOWN 3
#define WEV_MOUSE_UP   4
#define WEV_WHEEL      5
#define WEV_RESIZE     6
#define WEV_CLOSE      7
#define WEV_FOCUS      8
#define WEV_CONTEXT    9   /* right button pressed: x, y in the client area */
#define WEV_MIDDLE     10  /* middle button pressed: x, y in the client area */
#define WEV_MOUSE_REL  11  /* pointer-locked raw mouse delta: x=dx, y=dy */
#define WEV_RAW_KEY    12  /* hardware evdev key press/release: key=evdev, buttons=1/0 */

#define WK_UP        0x101
#define WK_DOWN      0x102
#define WK_LEFT      0x103
#define WK_RIGHT     0x104
#define WK_HOME      0x105
#define WK_END       0x106
#define WK_PGUP      0x107
#define WK_PGDN      0x108
#define WK_DELETE    0x109
#define WK_INSERT    0x10A
#define WK_F2        0x10B
#define WK_F5        0x10C

#define MOD_SHIFT     0x1
#define MOD_CTRL      0x2
#define MOD_ALT       0x4
#define MOD_ALTGR     0x8   /* right Alt: not counted as MOD_ALT in key events */

#define WINCTL_SET_TITLE 1   /* arg = const char *                      */
#define WINCTL_CLOSE     2
#define WINCTL_SCREEN    3   /* -> (width << 16) | height               */
#define WINCTL_WALLPAPER 4   /* id 0, arg = preset 0..5                 */
#define WINCTL_SHOW_ICONS 5  /* id 0, arg = 0/1: show desktop icons     */
#define WINCTL_CURSOR    7   /* arg = CURSOR_* shape while the pointer is over this window */
#define WINCTL_SHOW_CLOCK 8  /* id 0, arg = 0/1: desktop clock widget  */
#define WINCTL_SET_MIN   9   /* arg = (min_w << 16) | min_h (client size) */
/* WP-227: Wayland bridge (monis-wayland) window management ops */
#define WINCTL_SET_APP_ID 10 /* arg = const char *: the app id (rail grouping, "firefox", "foot", ...) */
#define WINCTL_BORDERLESS 11 /* arg = 0/1: drop/restore the Rail title bar (client-side decorations)   */
#define WINCTL_MOVE      12  /* start an interactive move now (the left button is down)               */
#define WINCTL_RESIZE    13  /* arg = edges (1 left, 2 right, 4 top, 8 bottom): interactive resize    */
#define WINCTL_MAXIMIZE  14  /* arg = 1 maximize, 0 restore                                           */
#define WINCTL_MINIMIZE  15
#define WINCTL_LANG      16  /* id 0, arg = 0 English, 1 Turkish (WP-291): switches the whole UI now */
#define WINCTL_SET_RESOLUTION 17 /* id 0, arg = (width << 16) | height (WP-305) */
#define WINCTL_DATE_FORMAT 18 /* id 0, arg = DATE_FMT_* (WP-315) */
#define WINCTL_BRIGHTNESS  19 /* id 0, arg = 200..1000 (0 = query current) */
#define WINCTL_POINTER_LOCK 20 /* arg = 1 lock & hide cursor (raw WEV_MOUSE_REL), 0 unlock */
#define WINCTL_RAW_KEYS    21 /* arg = 1 deliver WEV_RAW_KEY press/release, 0 legacy WEV_KEY */
#define WINCTL_FULLSCREEN  22 /* arg = 1 borderless fullscreen (0,0,W,H), 0 restore */
#define WINCTL_MOUSE_SENS  23 /* id 0, arg = 20..200 percent (0 = query current) */
#define WINCTL_NIGHT_LIGHT 24 /* id 0, arg = 0 off, 1 on, 2 query current */
#define WINCTL_SCALE2X     25 /* 1 = 2x integer upscale on present (e.g. 960x540 -> 1920x1080) */

#define DATE_FMT_MDY 0   /* MM/DD/YYYY */
#define DATE_FMT_DMY 1   /* DD/MM/YYYY */
#define DATE_FMT_YMD 2   /* YYYY-MM-DD */
/* WEV_RESIZE carries the window state in win_event.buttons */
#define WSTATE_MAXIMIZED 1
#define WSTATE_TILED_L   2
#define WSTATE_TILED_R   4
#define WINCTL_NOTIFY    6   /* arg = const struct win_notify *: a toast
                               * (docs/design/rail.md #5), tinted with the
                               * calling app's own accent.                */

struct win_notify {
    char title[48];
    char body[80];
    uint8_t level;      /* WP-293: sound of the toast: 0 notification, 1 info, 2 warning, 3 error, 4 task complete */
};
#define NOTIFY_PLAIN    0
#define NOTIFY_INFO     1
#define NOTIFY_WARNING  2
#define NOTIFY_ERROR    3
#define NOTIFY_COMPLETE 4

#define WNOHANG       1
#define WEXITSTATUS(s) (((s) >> 8) & 0xff)
#define WIFEXITED(s)   1

#endif
