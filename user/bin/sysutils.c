/* Monis multi-call system utility binary.
 *
 * Implements: ps, kill, free, uptime, date, uname, clear, sleep,
 *             dmesg, reboot, poweroff, keymap, whoami.
 */

#include <stdio.h>
#include <monis/i18n.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <ctype.h>
#include <signal.h>
#include <monis.h>

/* ps: proclist() into array of 64 struct procinfo; bold header; aligned rows */
static int cmd_ps(int argc, char **argv) {
    (void)argc;
    (void)argv;
    struct procinfo procs[64];
    int count = proclist(procs, 64);
    if (count < 0) {
        perror("ps");
        return 1;
    }
    printf("\033[1mPID  PPID  PGID STATE    MEM(K)  CPU(ms) NAME\033[0m\n");
    for (int i = 0; i < count; i++) {
        const char *st;
        switch (procs[i].state) {
            case PROC_RUNNING:  st = T("running"); break;
            case PROC_READY:    st = T("ready"); break;
            case PROC_SLEEPING: st = T("sleeping"); break;
            case PROC_ZOMBIE:   st = T("zombie"); break;
            default:            st = T("unknown"); break;
        }
        uint64_t mem_k = procs[i].mem / 1024;
        char name[33];
        memcpy(name, procs[i].name, 32);
        name[32] = '\0';
        printf("%3d  %4d  %4d %-8s %6llu  %7llu %s\n",
               (int)procs[i].pid,
               (int)procs[i].ppid,
               (int)procs[i].pgid,
               st,
               (unsigned long long)mem_k,
               (unsigned long long)procs[i].cpu_ms,
               name);
    }
    return 0;
}

/* Helper to parse signal number or name */
static int parse_signal(const char *str) {
    if (str[0] == '-') str++;
    if (isdigit((unsigned char)*str)) {
        return atoi(str);
    }
    if (strcasecmp(str, "KILL") == 0) return SIGKILL;
    if (strcasecmp(str, "TERM") == 0) return SIGTERM;
    if (strcasecmp(str, "INT") == 0)  return SIGINT;
    if (strcasecmp(str, "HUP") == 0)  return SIGHUP;
    if (strcasecmp(str, "QUIT") == 0) return SIGQUIT;
    return -1;
}

/* kill [-N|-KILL|-TERM|-INT] pid... (default SIGTERM 15) */
static int cmd_kill(int argc, char **argv) {
    int sig = SIGTERM;
    int i = 1;
    for (; i < argc; i++) {
        if (argv[i][0] != '-') {
            break;
        }
        if (strcmp(argv[i], "--") == 0) {
            i++;
            break;
        }
        if (strcmp(argv[i], "-s") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, T("kill: option requires an argument -- 's'\n"));
                return 1;
            }
            i++;
            sig = parse_signal(argv[i]);
            if (sig < 0) {
                fprintf(stderr, T("kill: invalid signal '%s'\n"), argv[i]);
                return 1;
            }
            continue;
        }
        int parsed = parse_signal(argv[i]);
        if (parsed >= 0) {
            sig = parsed;
        } else {
            fprintf(stderr, T("kill: invalid signal '%s'\n"), argv[i]);
            return 1;
        }
    }
    if (i >= argc) {
        fprintf(stderr, T("usage: kill [-N|-KILL|-TERM|-INT] pid...\n"));
        return 1;
    }
    int status = 0;
    for (; i < argc; i++) {
        pid_t pid = (pid_t)atoi(argv[i]);
        if (kill(pid, sig) < 0) {
            perror("kill");
            status = 1;
        }
    }
    return status;
}

/* free [-k|-m] (default human MiB): rows Mem: total used free, plus 'Kernel heap: N KiB' */
static int cmd_free(int argc, char **argv) {
    uint64_t unit = 1024 * 1024; /* default human MiB */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-k") == 0) {
            unit = 1024;
        } else if (strcmp(argv[i], "-m") == 0 || strcmp(argv[i], "-h") == 0) {
            unit = 1024 * 1024;
        }
    }
    struct sysinfo info;
    if (sysinfo(&info) < 0) {
        perror("free: sysinfo");
        return 1;
    }
    uint64_t total = info.total_ram / unit;
    uint64_t free_mem = info.free_ram / unit;
    uint64_t used = (info.total_ram >= info.free_ram) ? ((info.total_ram - info.free_ram) / unit) : 0;

    printf("              total        used        free\n");
    printf("Mem:     %10llu  %10llu  %10llu\n",
           (unsigned long long)total,
           (unsigned long long)used,
           (unsigned long long)free_mem);
    printf(T("Kernel heap: %llu KiB\n"),
           (unsigned long long)(info.kernel_heap / 1024));
    return 0;
}

/* uptime: 'up H:MM:SS, N processes' */
static int cmd_uptime(int argc, char **argv) {
    (void)argc;
    (void)argv;
    struct sysinfo info;
    if (sysinfo(&info) < 0) {
        perror("uptime: sysinfo");
        return 1;
    }
    uint64_t sec = info.uptime_ms / 1000;
    uint64_t h = sec / 3600;
    uint64_t m = (sec % 3600) / 60;
    uint64_t s = sec % 60;
    printf(T("up %llu:%02llu:%02llu, %u processes\n"),
           (unsigned long long)h,
           (unsigned long long)m,
           (unsigned long long)s,
           (unsigned int)info.nprocs);
    return 0;
}

static const char *const weekdays[] = {
    N_("Sun"), N_("Mon"), N_("Tue"), N_("Wed"), N_("Thu"), N_("Fri"), N_("Sat")
};

static const char *const months[] = {
    "", N_("Jan"), N_("Feb"), N_("Mar"), N_("Apr"), N_("May"), N_("Jun"),
    N_("Jul"), N_("Aug"), N_("Sep"), N_("Oct"), N_("Nov"), N_("Dec")
};

/* date: 'Thu Sep 24 20:44:56 2026' from gettime(&rtc_time); 'date +%s' prints epoch seconds */
static int cmd_date(int argc, char **argv) {
    struct rtc_time tm;
    int64_t epoch = gettime(&tm);
    if (epoch < 0) {
        perror("date: gettime");
        return 1;
    }
    if (argc > 1 && strcmp(argv[1], "+%s") == 0) {
        printf("%lld\n", (long long)epoch);
        return 0;
    }
    const char *w = (tm.weekday < 7) ? T(weekdays[tm.weekday]) : "???";
    const char *m = (tm.month >= 1 && tm.month <= 12) ? T(months[tm.month]) : "???";
    printf("%s %s %2d %02d:%02d:%02d %u\n",
           w, m, (int)tm.day,
           (int)tm.hour, (int)tm.minute, (int)tm.second,
           (unsigned int)tm.year);
    return 0;
}

/* uname [-a -s -n -r -v -m] (default -s) */
static int cmd_uname(int argc, char **argv) {
    struct utsname u;
    if (uname(&u) < 0) {
        perror("uname");
        return 1;
    }
    int opt_s = 0, opt_n = 0, opt_r = 0, opt_v = 0, opt_m = 0;
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (arg[0] == '-') {
            if (arg[1] == '\0') {
                fprintf(stderr, "uname: invalid option -- '-'\n");
                return 1;
            }
            for (int j = 1; arg[j]; j++) {
                switch (arg[j]) {
                    case 'a':
                        opt_s = opt_n = opt_r = opt_v = opt_m = 1;
                        break;
                    case 's': opt_s = 1; break;
                    case 'n': opt_n = 1; break;
                    case 'r': opt_r = 1; break;
                    case 'v': opt_v = 1; break;
                    case 'm': opt_m = 1; break;
                    default:
                        fprintf(stderr, "uname: invalid option -- '%c'\n", arg[j]);
                        return 1;
                }
            }
        }
    }
    if (!(opt_s || opt_n || opt_r || opt_v || opt_m)) {
        opt_s = 1;
    }
    int first = 1;
    if (opt_s) { if (!first) putchar(' '); fputs(u.sysname, stdout); first = 0; }
    if (opt_n) { if (!first) putchar(' '); fputs(u.nodename, stdout); first = 0; }
    if (opt_r) { if (!first) putchar(' '); fputs(u.release, stdout); first = 0; }
    if (opt_v) { if (!first) putchar(' '); fputs(u.version, stdout); first = 0; }
    if (opt_m) { if (!first) putchar(' '); fputs(u.machine, stdout); first = 0; }
    putchar('\n');
    return 0;
}

/* clear: print ESC[2J ESC[H */
static int cmd_clear(int argc, char **argv) {
    (void)argc;
    (void)argv;
    fputs("\033[2J\033[H", stdout);
    fflush(stdout);
    return 0;
}

/* sleep N (accepts decimals like 0.5, uses msleep) */
static int cmd_sleep(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, T("usage: sleep <seconds>\n"));
        return 1;
    }
    const char *s = argv[1];
    while (isspace((unsigned char)*s)) s++;
    unsigned long sec = 0;
    while (isdigit((unsigned char)*s)) {
        sec = sec * 10 + (unsigned long)(*s - '0');
        s++;
    }
    unsigned long ms = sec * 1000;
    if (*s == '.') {
        s++;
        unsigned long frac = 0;
        int digits = 0;
        while (isdigit((unsigned char)*s)) {
            if (digits < 3) {
                frac = frac * 10 + (unsigned long)(*s - '0');
                digits++;
            }
            s++;
        }
        while (digits < 3) {
            frac *= 10;
            digits++;
        }
        ms += frac;
    }
    msleep((unsigned int)ms);
    return 0;
}

/* dmesg: loop klog_read(buf, off, sizeof buf) and write to stdout until it returns 0 */
static int cmd_dmesg(int argc, char **argv) {
    (void)argc;
    (void)argv;
    char buf[1024];
    uint64_t off = 0;
    for (;;) {
        int64_t n = klog_read(buf, off, sizeof(buf));
        if (n <= 0) break;
        fwrite(buf, 1, (size_t)n, stdout);
        off += (uint64_t)n;
    }
    fflush(stdout);
    return 0;
}

/* reboot: print a message, fflush, call power(POWER_REBOOT) */
static int cmd_reboot(int argc, char **argv) {
    (void)argc;
    (void)argv;
    printf(T("Rebooting system...\n"));
    fflush(stdout);
    power(POWER_REBOOT);
    return 0;
}

/* poweroff: print a message, fflush, call power(POWER_OFF) */
static int cmd_poweroff(int argc, char **argv) {
    (void)argc;
    (void)argv;
    printf(T("Powering off system...\n"));
    fflush(stdout);
    power(POWER_OFF);
    return 0;
}

/* keymap [us|tr]: without args print current layout via ioctl(0, TIOCGKEYMAP, 0);
 *                 with an arg set it via ioctl(0, TIOCSKEYMAP, KEYMAP_US/KEYMAP_TR) */
static int cmd_keymap(int argc, char **argv) {
    if (argc < 2) {
        int cur = ioctl(0, TIOCGKEYMAP, 0);
        if (cur < 0) {
            perror("keymap: ioctl TIOCGKEYMAP");
            return 1;
        }
        if (cur == KEYMAP_US) {
            puts("us");
        } else if (cur == KEYMAP_TR) {
            puts("trq");
        } else if (cur == KEYMAP_TRF) {
            puts("trf");
        } else {
            printf("unknown (%d)\n", cur);
        }
        return 0;
    }
    unsigned long map;
    if (strcmp(argv[1], "us") == 0 || strcmp(argv[1], "US") == 0) {
        map = KEYMAP_US;
    } else if (strcmp(argv[1], "tr") == 0 || strcmp(argv[1], "TR") == 0 || strcmp(argv[1], "trq") == 0) {
        map = KEYMAP_TR;
    } else if (strcmp(argv[1], "trf") == 0) {
        map = KEYMAP_TRF;
    } else {
        fprintf(stderr, T("keymap: unknown layout '%s' (expected us, trq or trf)\n"), argv[1]);
        return 1;
    }
    if (ioctl(0, TIOCSKEYMAP, map) < 0) {
        perror("keymap: ioctl TIOCSKEYMAP");
        return 1;
    }
    return 0;
}

/* whoami: print root */
static int cmd_whoami(int argc, char **argv) {
    (void)argc;
    (void)argv;
    puts("root");
    return 0;
}

/* lsblk: list USB boot storage + detected PCIe NVMe SSDs */
static int cmd_lsblk(int argc, char **argv) {
    (void)argc;
    (void)argv;
    printf("%-10s %-6s %-10s %s\n", "NAME", "TYPE", "SIZE", "MODEL");
    struct storage_info si;
    if (storage_info(&si) == 0 && si.capacity_bytes > 0) {
        unsigned long long mib = (unsigned long long)(si.capacity_bytes / (1024ULL * 1024ULL));
        char sz[24];
        if (mib >= 1024)
            snprintf(sz, sizeof sz, "%llu.%lluG", mib / 1024, (mib % 1024) * 10 / 1024);
        else
            snprintf(sz, sizeof sz, "%lluM", mib);
        printf("%-10s %-6s %-10s %s\n", "usb0", "usb", sz, si.device[0] ? si.device : "USB Storage");
    }
    FILE *nf = fopen("/proc/nvme", "r");
    if (nf) {
        char line[160], name[24] = "", model[64] = "", cap[32] = "";
        while (fgets(line, sizeof line, nf)) {
            line[strcspn(line, "\r\n")] = 0;
            if (strncmp(line, "nvme", 4) == 0) {
                if (name[0])
                    printf("%-10s %-6s %-10s %s\n", name, "nvme", cap[0] ? cap : "-", model[0] ? model : "NVMe SSD");
                model[0] = cap[0] = 0;
                int k = 0;
                while (line[k] && line[k] != ' ' && k < (int)sizeof(name) - 1) {
                    name[k] = line[k];
                    k++;
                }
                name[k] = 0;
            } else if (strstr(line, "Model    : ")) {
                snprintf(model, sizeof model, "%s", strstr(line, "Model    : ") + 11);
            } else if (strstr(line, "Capacity : ")) {
                snprintf(cap, sizeof cap, "%s", strstr(line, "Capacity : ") + 11);
                char *sp = strchr(cap, '(');
                if (sp) *sp = 0;
            }
        }
        if (name[0])
            printf("%-10s %-6s %-10s %s\n", name, "nvme", cap[0] ? cap : "-", model[0] ? model : "NVMe SSD");
        fclose(nf);
    }
    return 0;
}

/* sensors: print live CPU temperature, battery, Wi-Fi, and Bluetooth status */
static int cmd_sensors(int argc, char **argv) {
    (void)argc;
    (void)argv;
    FILE *tf = fopen("/proc/thermal", "r");
    if (tf) {
        char line[64];
        if (fgets(line, sizeof line, tf))
            printf("%s", line);
        fclose(tf);
    } else {
        printf("CPU Temp: N/A\n");
    }
    FILE *bf = fopen("/proc/battery", "r");
    if (bf) {
        char line[128];
        if (fgets(line, sizeof line, bf))
            printf("Battery : %s", line);
        fclose(bf);
    }
    struct wifi_status wst;
    memset(&wst, 0, sizeof wst);
    if (wifi(WIFI_STATUS, &wst, 1) == 0 && wst.state != WIFI_S_NONE) {
        printf("Wi-Fi   : %s (%s", wst.chip[0] ? wst.chip : "WLAN",
               wst.state == WIFI_S_CONNECTED ? wst.ssid : "not connected");
        if (wst.state == WIFI_S_CONNECTED)
            printf(", RSSI %d dB", (int)wst.rssi);
        printf(")\n");
    } else {
        printf("Wi-Fi   : none\n");
    }
    struct bt_status bst;
    memset(&bst, 0, sizeof bst);
    if (bt_sys(BT_STATUS, &bst, 1) == 0 && bst.active) {
        printf("BT      : %s (%s, %u peers)\n", bst.chip, bst.enabled ? "ON" : "OFF", (unsigned)bst.npeers);
    } else {
        printf("BT      : none\n");
    }
    return 0;
}

/* df: show filesystem storage summary (/home persistent partition + RAM tmpfs) */
static int cmd_df(int argc, char **argv) {
    (void)argc;
    (void)argv;
    printf("%-16s %8s %8s %8s %5s %s\n", "Filesystem", "Size", "Used", "Avail", "Use%", "Mounted on");
    struct sysinfo si;
    if (sysinfo(&si) == 0 && si.total_ram > 0) {
        unsigned long long tot = (unsigned long long)(si.total_ram >> 20);
        unsigned long long used = (unsigned long long)((si.total_ram - si.free_ram) >> 20);
        unsigned long long avail = (unsigned long long)(si.free_ram >> 20);
        unsigned pct = tot ? (unsigned)(used * 100 / tot) : 0;
        printf("%-16s %7lluM %7lluM %7lluM %4u%% %s\n", "tmpfs", tot, used, avail, pct, "/");
    }
    struct storage_info st;
    if (storage_info(&st) == 0 && st.partition_bytes > 0) {
        unsigned long long tot = (unsigned long long)(st.partition_bytes >> 20);
        unsigned long long used = (unsigned long long)(st.used_bytes >> 20);
        unsigned long long avail = tot > used ? tot - used : 0;
        unsigned pct = tot ? (unsigned)(used * 100 / tot) : 0;
        printf("%-16s %7lluM %7lluM %7lluM %4u%% %s\n",
               st.device[0] ? "usb0p2" : "persist", tot, used, avail, pct, "/home");
    }
    return 0;
}

/* cal: print current month calendar with today's date highlighted */
static int cmd_cal(int argc, char **argv) {
    (void)argc;
    (void)argv;
    struct rtc_time tm;
    if (gettime(&tm) < 0 || tm.month < 1 || tm.month > 12)
        return 1;
    int yr = tm.year;
    unsigned mon = tm.month;
    unsigned day = tm.day;
    static const char *const mnames[12] = {
        "January","February","March","April","May","June",
        "July","August","September","October","November","December"
    };
    static const unsigned mdays[12] = { 31,28,31,30,31,30,31,31,30,31,30,31 };
    unsigned dim = mdays[mon - 1];
    if (mon == 2 && ((yr % 4 == 0 && yr % 100 != 0) || yr % 400 == 0))
        dim = 29;
    int dow1 = ((int)tm.weekday - (int)(day - 1)) % 7;
    if (dow1 < 0) dow1 += 7;

    printf("    %s %d\n", mnames[mon - 1], yr);
    printf("Su Mo Tu We Th Fr Sa\n");
    for (int i = 0; i < dow1; i++)
        printf("   ");
    for (unsigned d = 1; d <= dim; d++) {
        if (d == day)
            printf("\033[7m%2u\033[0m", d);
        else
            printf("%2u", d);
        if ((dow1 + (int)d) % 7 == 0 || d == dim)
            printf("\n");
        else
            printf(" ");
    }
    return 0;
}

/* Helper to extract basename from path */
static const char *get_basename(const char *path) {
    if (!path || !*path) return "sysutils";
    const char *p = strrchr(path, '/');
#ifdef _WIN32
    const char *p2 = strrchr(path, '\\');
    if (p2 && (!p || p2 > p)) p = p2;
#endif
    return p ? p + 1 : path;
}

int main(int argc, char **argv) {
    if (argc < 1 || !argv || !argv[0]) {
        return 1;
    }
    const char *applet = get_basename(argv[0]);
    if (strcmp(applet, "sysutils") == 0) {
        if (argc < 2) {
            fprintf(stderr, T("usage: sysutils <applet> [args...]\n"));
            fprintf(stderr, T("Available applets: ps kill free uptime date uname clear sleep dmesg reboot poweroff keymap whoami\n"));
            return 1;
        }
        applet = argv[1];
        argv++;
        argc--;
    }

    if (strcmp(applet, "ps") == 0) return cmd_ps(argc, argv);
    if (strcmp(applet, "kill") == 0) return cmd_kill(argc, argv);
    if (strcmp(applet, "free") == 0) return cmd_free(argc, argv);
    if (strcmp(applet, "uptime") == 0) return cmd_uptime(argc, argv);
    if (strcmp(applet, "date") == 0) return cmd_date(argc, argv);
    if (strcmp(applet, "uname") == 0) return cmd_uname(argc, argv);
    if (strcmp(applet, "clear") == 0) return cmd_clear(argc, argv);
    if (strcmp(applet, "sleep") == 0) return cmd_sleep(argc, argv);
    if (strcmp(applet, "dmesg") == 0) return cmd_dmesg(argc, argv);
    if (strcmp(applet, "reboot") == 0) return cmd_reboot(argc, argv);
    if (strcmp(applet, "poweroff") == 0) return cmd_poweroff(argc, argv);
    if (strcmp(applet, "keymap") == 0) return cmd_keymap(argc, argv);
    if (strcmp(applet, "whoami") == 0) return cmd_whoami(argc, argv);
    if (strcmp(applet, "lsblk") == 0) return cmd_lsblk(argc, argv);
    if (strcmp(applet, "sensors") == 0) return cmd_sensors(argc, argv);
    if (strcmp(applet, "df") == 0) return cmd_df(argc, argv);
    if (strcmp(applet, "cal") == 0) return cmd_cal(argc, argv);

    fprintf(stderr, T("%s: applet not found\n"), applet);
    return 1;
}
