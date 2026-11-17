/* wclctl — Monis Windows Compatibility Layer (WCL) control & PE32+ runner (WP-307). */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/stat.h>

static int show_status(void)
{
    int fd = open("/proc/wcl", O_RDONLY);
    if (fd < 0) {
        printf("wclctl: /proc/wcl unavailable\n");
        return 1;
    }
    char buf[1024];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n > 0) {
        buf[n] = '\0';
        printf("%s", buf);
    }
    return 0;
}

/* Build and run a Stage 2 PE32+ executable that imports both KERNEL32.dll
 * (CreateFileA, WriteFile, CloseHandle, TlsAlloc, TlsSetValue, TlsGetValue,
 * QueryPerformanceCounter, ExitProcess) and USER32.dll (MessageBoxA), creates
 * C:\tmp\wcl_stage2.txt -> /tmp/wcl_stage2.txt, writes "STAGE2_OK\n", tests TLS
 * and MessageBoxA, and exits with status 77. */
static int run_stage2_demo(void)
{
    uint8_t pe[1536];
    memset(pe, 0, sizeof(pe));

    /* DOS Header */
    pe[0] = 'M';
    pe[1] = 'Z';
    *(uint32_t *)(pe + 0x3C) = 0x40;

    /* NT Headers64 */
    *(uint32_t *)(pe + 0x40) = 0x00004550U;
    *(uint16_t *)(pe + 0x44) = 0x8664U;
    *(uint16_t *)(pe + 0x46) = 1;
    *(uint16_t *)(pe + 0x54) = 240;
    *(uint16_t *)(pe + 0x56) = 0x0022U;

    uint8_t *opt = pe + 0x58;
    *(uint16_t *)(opt + 0x00) = 0x020BU;
    *(uint32_t *)(opt + 0x10) = 0x1000U;
    *(uint32_t *)(opt + 0x14) = 0x1000U;
    *(uint64_t *)(opt + 0x18) = 0x0000000140000000ULL;
    *(uint32_t *)(opt + 0x20) = 0x1000U;
    *(uint32_t *)(opt + 0x24) = 0x0200U;
    *(uint32_t *)(opt + 0x38) = 0x2000U;
    *(uint32_t *)(opt + 0x3C) = 0x0200U;
    *(uint16_t *)(opt + 0x44) = 3;
    *(uint32_t *)(opt + 0x6C) = 16;
    *(uint32_t *)(opt + 0x78) = 0x1100U;
    *(uint32_t *)(opt + 0x7C) = 60U;

    uint8_t *sh = pe + 0x148;
    memcpy(sh, ".text\0\0\0", 8);
    *(uint32_t *)(sh + 0x08) = 0x0400U;
    *(uint32_t *)(sh + 0x0C) = 0x1000U;
    *(uint32_t *)(sh + 0x10) = 0x0400U;
    *(uint32_t *)(sh + 0x14) = 0x0200U;
    *(uint32_t *)(sh + 0x24) = 0xE0000020U;

    /* IAT layout at RVA 0x1180 (file offset 0x380):
     *   0x1180: CreateFileA
     *   0x1188: WriteFile
     *   0x1190: CloseHandle
     *   0x1198: TlsAlloc
     *   0x11A0: TlsSetValue
     *   0x11A8: TlsGetValue
     *   0x11B0: ExitProcess
     *   0x11B8: 0 (end of KERNEL32 IAT)
     *   0x11C0: MessageBoxA (USER32 IAT)
     *   0x11C8: 0 (end of USER32 IAT)
     *
     * Data strings at RVA 0x1300 (file offset 0x500):
     *   0x1300: "C:\\tmp\\wcl_stage2.txt\0"
     *   0x1320: "STAGE2_OK\n" (10 bytes)
     *   0x1330: "WCL Stage 2 Ready\0"
     *   0x1350: "Monis WCL\0"
     */
    static const uint8_t code[] = {
        /* 0x1000: sub rsp, 0x38 (shadow space + arg5/arg6/arg7) */
        0x48, 0x83, 0xEC, 0x38,
        /* 0x1004: call [IAT_TlsAlloc] (0x1198; next RIP 0x100A -> disp 0x018E) */
        0xFF, 0x15, 0x8E, 0x01, 0x00, 0x00,
        /* 0x100A: mov ebx, eax (save TLS slot index) */
        0x89, 0xC3,
        /* 0x100C: mov ecx, ebx; mov edx, 0x12345678; call [IAT_TlsSetValue] (0x11A0; next RIP 0x1019 -> disp 0x0187) */
        0x89, 0xD9,
        0xBA, 0x78, 0x56, 0x34, 0x12,
        0xFF, 0x15, 0x87, 0x01, 0x00, 0x00,
        /* 0x1019: mov ecx, ebx; call [IAT_TlsGetValue] (0x11A8; next RIP 0x1021 -> disp 0x0187) */
        0x89, 0xD9,
        0xFF, 0x15, 0x87, 0x01, 0x00, 0x00,
        /* 0x1021: cmp eax, 0x12345678; je +7 (0x102F) */
        0x3D, 0x78, 0x56, 0x34, 0x12,
        0x74, 0x07,
        /* 0x1028: mov ecx, 91; jmp ExitProcess */
        0xB9, 0x5B, 0x00, 0x00, 0x00,
        0xEB, 0x4E,
        /* 0x102F: CreateFileA("C:\\tmp\\wcl_stage2.txt", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS=2, 0, NULL) */
        /* lea rcx, [0x1300] (next RIP 0x1036 -> disp 0x02CA) */
        0x48, 0x8D, 0x0D, 0xCA, 0x02, 0x00, 0x00,
        /* 0x1036: mov edx, 0x40000000 (GENERIC_WRITE) */
        0xBA, 0x00, 0x00, 0x00, 0x40,
        /* 0x103B: xor r8d, r8d; xor r9d, r9d */
        0x45, 0x31, 0xC0,
        0x45, 0x31, 0xC9,
        /* 0x1041: mov dword ptr [rsp + 0x20], 2 (CREATE_ALWAYS) */
        0xC7, 0x44, 0x24, 0x20, 0x02, 0x00, 0x00, 0x00,
        /* 0x1049: call [IAT_CreateFileA] (0x1180; next RIP 0x104F -> disp 0x0131) */
        0xFF, 0x15, 0x31, 0x01, 0x00, 0x00,
        /* 0x104F: mov rbx, rax (save hFile) */
        0x48, 0x89, 0xC3,
        /* 0x1052: mov rcx, rbx; lea rdx, [0x1320] (next RIP 0x105C -> disp 0x02C4) */
        0x48, 0x89, 0xD9,
        0x48, 0x8D, 0x15, 0xC4, 0x02, 0x00, 0x00,
        /* 0x105C: mov r8d, 10; xor r9d, r9d */
        0x41, 0xB8, 0x0A, 0x00, 0x00, 0x00,
        0x45, 0x31, 0xC9,
        /* 0x1065: call [IAT_WriteFile] (0x1188; next RIP 0x106B -> disp 0x011D) */
        0xFF, 0x15, 0x1D, 0x01, 0x00, 0x00,
        /* 0x106B: mov rcx, rbx; call [IAT_CloseHandle] (0x1190; next RIP 0x1074 -> disp 0x011C) */
        0x48, 0x89, 0xD9,
        0xFF, 0x15, 0x1C, 0x01, 0x00, 0x00,
        /* 0x1074: xor ecx, ecx; lea rdx, [0x1330] (next RIP 0x107D -> disp 0x02B3) */
        0x31, 0xC9,
        0x48, 0x8D, 0x15, 0xB3, 0x02, 0x00, 0x00,
        /* 0x107D: lea r8, [0x1350] (next RIP 0x1084 -> disp 0x02CC); xor r9d, r9d */
        0x4C, 0x8D, 0x05, 0xCC, 0x02, 0x00, 0x00,
        0x45, 0x31, 0xC9,
        /* 0x1087: call [IAT_MessageBoxA] (0x11C0; next RIP 0x108D -> disp 0x0133) */
        0xFF, 0x15, 0x33, 0x01, 0x00, 0x00,
        /* 0x108D: mov ecx, 77 */
        0xB9, 0x4D, 0x00, 0x00, 0x00,
        /* 0x1092: call [IAT_ExitProcess] (0x11B0; next RIP 0x1098 -> disp 0x0118) */
        0xFF, 0x15, 0x18, 0x01, 0x00, 0x00,
        0xCC
    };
    memcpy(pe + 0x200, code, sizeof(code));

    /* Import Descriptor [0]: KERNEL32.dll at RVA 0x1100 (file 0x300) */
    uint8_t *imp0 = pe + 0x300;
    *(uint32_t *)(imp0 + 0x00) = 0x1140U;   /* OriginalFirstThunk */
    *(uint32_t *)(imp0 + 0x0C) = 0x1200U;   /* Name: "KERNEL32.dll" */
    *(uint32_t *)(imp0 + 0x10) = 0x1180U;   /* FirstThunk */

    /* Import Descriptor [1]: USER32.dll at RVA 0x1114 (file 0x314) */
    uint8_t *imp1 = pe + 0x314;
    *(uint32_t *)(imp1 + 0x00) = 0x11C0U;   /* OriginalFirstThunk */
    *(uint32_t *)(imp1 + 0x0C) = 0x1210U;   /* Name: "USER32.dll" */
    *(uint32_t *)(imp1 + 0x10) = 0x11C0U;   /* FirstThunk */

    /* ILT & IAT for KERNEL32.dll */
    uint32_t k32_hints[7] = { 0x1220U, 0x1230U, 0x1240U, 0x1250U, 0x1260U, 0x1270U, 0x1280U };
    for (int i = 0; i < 7; i++) {
        *(uint64_t *)(pe + 0x340 + i * 8) = k32_hints[i];
        *(uint64_t *)(pe + 0x380 + i * 8) = k32_hints[i];
    }
    /* IAT for USER32.dll */
    *(uint64_t *)(pe + 0x3C0) = 0x1290ULL;

    /* DLL and symbol names (RVA 0x1200 -> file 0x400) */
    memcpy(pe + 0x400, "KERNEL32.dll", 13);
    memcpy(pe + 0x410, "USER32.dll", 11);
    memcpy(pe + 0x422, "CreateFileA", 12);
    memcpy(pe + 0x432, "WriteFile", 10);
    memcpy(pe + 0x442, "CloseHandle", 12);
    memcpy(pe + 0x452, "TlsAlloc", 9);
    memcpy(pe + 0x462, "TlsSetValue", 12);
    memcpy(pe + 0x472, "TlsGetValue", 12);
    memcpy(pe + 0x482, "ExitProcess", 12);
    memcpy(pe + 0x492, "MessageBoxA", 12);

    /* Data strings (RVA 0x1300 -> file 0x500) */
    memcpy(pe + 0x500, "C:\\tmp\\wcl_stage2.txt", 22);
    memcpy(pe + 0x520, "STAGE2_OK\n", 10);
    memcpy(pe + 0x530, "WCL Stage 2 Ready", 18);
    memcpy(pe + 0x550, "Monis WCL", 10);

    const char *exe = "/tmp/wcl_stage2.exe";
    const char *out_txt = "/tmp/wcl_stage2.txt";
    unlink(out_txt);
    int fd = open(exe, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (fd < 0 || write(fd, pe, sizeof(pe)) != (ssize_t)sizeof(pe)) {
        if (fd >= 0) close(fd);
        return 1;
    }
    close(fd);

    int pid = fork();
    if (pid == 0) {
        char *argv[] = { (char *)exe, NULL };
        execv(exe, argv);
        _exit(127);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    unlink(exe);
    int code_out = (status > 255) ? WEXITSTATUS(status) : status;
    if (code_out != 77) {
        unlink(out_txt);
        return 2;
    }

    char fbuf[32];
    memset(fbuf, 0, sizeof(fbuf));
    int tfd = open(out_txt, O_RDONLY);
    if (tfd < 0)
        return 3;
    ssize_t rn = read(tfd, fbuf, sizeof(fbuf) - 1);
    close(tfd);
    unlink(out_txt);
    if (rn != 10 || memcmp(fbuf, "STAGE2_OK\n", 10) != 0)
        return 4;
    return 0;
}

/* Build and run a Stage 3 PE32+ executable that exercises ADVAPI32.dll
 * (RegOpenKeyExA, RegQueryValueExA for "CurrentVersion" -> "10.0") and
 * USER32.dll / GDI32.dll (CreateWindowExA, GetDC, FillRect, DestroyWindow). */
static int run_stage3_demo(void)
{
    uint8_t pe[1536];
    memset(pe, 0, sizeof(pe));

    pe[0] = 'M';
    pe[1] = 'Z';
    *(uint32_t *)(pe + 0x3C) = 0x40;

    *(uint32_t *)(pe + 0x40) = 0x00004550U;
    *(uint16_t *)(pe + 0x44) = 0x8664U;
    *(uint16_t *)(pe + 0x46) = 1;
    *(uint16_t *)(pe + 0x54) = 240;
    *(uint16_t *)(pe + 0x56) = 0x0022U;

    uint8_t *opt = pe + 0x58;
    *(uint16_t *)(opt + 0x00) = 0x020BU;
    *(uint32_t *)(opt + 0x10) = 0x1000U;
    *(uint32_t *)(opt + 0x14) = 0x1000U;
    *(uint64_t *)(opt + 0x18) = 0x0000000140000000ULL;
    *(uint32_t *)(opt + 0x20) = 0x1000U;
    *(uint32_t *)(opt + 0x24) = 0x0200U;
    *(uint32_t *)(opt + 0x38) = 0x2000U;
    *(uint32_t *)(opt + 0x3C) = 0x0200U;
    *(uint16_t *)(opt + 0x44) = 2;          /* IMAGE_SUBSYSTEM_WINDOWS_GUI */
    *(uint32_t *)(opt + 0x6C) = 16;
    *(uint32_t *)(opt + 0x78) = 0x1100U;
    *(uint32_t *)(opt + 0x7C) = 40U;

    uint8_t *sh = pe + 0x148;
    memcpy(sh, ".text\0\0\0", 8);
    *(uint32_t *)(sh + 0x08) = 0x0400U;
    *(uint32_t *)(sh + 0x0C) = 0x1000U;
    *(uint32_t *)(sh + 0x10) = 0x0400U;
    *(uint32_t *)(sh + 0x14) = 0x0200U;
    *(uint32_t *)(sh + 0x24) = 0xE0000020U;

    static const uint8_t code[] = {
        0x48, 0x83, 0xEC, 0x48,                                 /* sub rsp, 0x48 */
        0xB9, 0x02, 0x00, 0x00, 0x80,                           /* mov ecx, HKEY_LOCAL_MACHINE */
        0x48, 0x8D, 0x15, 0xF0, 0x02, 0x00, 0x00,               /* lea rdx, [0x1300] */
        0x45, 0x31, 0xC0,                                       /* xor r8d, r8d */
        0x45, 0x31, 0xC9,                                       /* xor r9d, r9d */
        0x48, 0x8D, 0x05, 0x73, 0x03, 0x00, 0x00,               /* lea rax, [0x1390] (&hKey) */
        0x48, 0x89, 0x44, 0x24, 0x20,                           /* mov [rsp+0x20], rax */
        0xFF, 0x15, 0x58, 0x01, 0x00, 0x00,                     /* call [RegOpenKeyExA] (0x1180) */
        0xB9, 0x01, 0x50, 0x00, 0x00,                           /* mov ecx, 0x5001 */
        0x48, 0x8D, 0x15, 0x0C, 0x03, 0x00, 0x00,               /* lea rdx, [0x1340] ("CurrentVersion") */
        0x45, 0x31, 0xC0,                                       /* xor r8d, r8d */
        0x45, 0x31, 0xC9,                                       /* xor r9d, r9d */
        0x48, 0x8D, 0x05, 0x5F, 0x03, 0x00, 0x00,               /* lea rax, [0x13A0] (valBuf) */
        0x48, 0x89, 0x44, 0x24, 0x20,                           /* mov [rsp+0x20], rax */
        0x48, 0x8D, 0x05, 0x4B, 0x03, 0x00, 0x00,               /* lea rax, [0x1398] (&cbData) */
        0x48, 0x89, 0x44, 0x24, 0x28,                           /* mov [rsp+0x28], rax */
        0xFF, 0x15, 0x30, 0x01, 0x00, 0x00,                     /* call [RegQueryValueExA] (0x1188) */
        0x80, 0x3D, 0x41, 0x03, 0x00, 0x00, 0x31,               /* cmp byte ptr [0x13A0], '1' */
        0x74, 0x07,                                             /* je +7 (0x1068) */
        0xB9, 0x5C, 0x00, 0x00, 0x00,                           /* mov ecx, 92 */
        0xEB, 0x51,                                             /* jmp 0x10B9 */
        0x31, 0xC9,                                             /* xor ecx, ecx */
        0x31, 0xD2,                                             /* xor edx, edx */
        0x4C, 0x8D, 0x05, 0xED, 0x02, 0x00, 0x00,               /* lea r8, [0x1360] ("WCL Win32 Window") */
        0x45, 0x31, 0xC9,                                       /* xor r9d, r9d */
        0xC7, 0x44, 0x24, 0x30, 0x80, 0x00, 0x00, 0x00,         /* mov dword ptr [rsp+0x30], 128 */
        0xC7, 0x44, 0x24, 0x38, 0x80, 0x00, 0x00, 0x00,         /* mov dword ptr [rsp+0x38], 128 */
        0xFF, 0x15, 0x0C, 0x01, 0x00, 0x00,                     /* call [CreateWindowExA] (0x1198) */
        0x48, 0x89, 0xC3,                                       /* mov rbx, rax */
        0x48, 0x89, 0xD9,                                       /* mov rcx, rbx */
        0xFF, 0x15, 0x08, 0x01, 0x00, 0x00,                     /* call [GetDC] (0x11A0) */
        0x48, 0x89, 0xC1,                                       /* mov rcx, rax */
        0x48, 0x8D, 0x15, 0xDE, 0x02, 0x00, 0x00,               /* lea rdx, [0x1380] (&RECT) */
        0x45, 0x31, 0xC0,                                       /* xor r8d, r8d */
        0xFF, 0x15, 0xFD, 0x00, 0x00, 0x00,                     /* call [FillRect] (0x11A8) */
        0x48, 0x89, 0xD9,                                       /* mov rcx, rbx */
        0xFF, 0x15, 0xFC, 0x00, 0x00, 0x00,                     /* call [DestroyWindow] (0x11B0) */
        0xB9, 0x58, 0x00, 0x00, 0x00,                           /* mov ecx, 88 */
        0xFF, 0x15, 0x09, 0x01, 0x00, 0x00,                     /* call [ExitProcess] (0x11C8) */
        0xCC
    };
    memcpy(pe + 0x200, code, sizeof(code));

    uint8_t *imp0 = pe + 0x300;
    *(uint32_t *)(imp0 + 0x00) = 0x1128U;
    *(uint32_t *)(imp0 + 0x0C) = 0x1200U;
    *(uint32_t *)(imp0 + 0x10) = 0x1180U;

    uint32_t hints[10] = {
        0x1210U, 0x1222U, 0x1238U, 0x1248U, 0x125AU,
        0x1264U, 0x1270U, 0x1280U, 0x1294U, 0x12A0U
    };
    for (int i = 0; i < 10; i++) {
        *(uint64_t *)(pe + 0x328 + i * 8) = hints[i];
        *(uint64_t *)(pe + 0x380 + i * 8) = hints[i];
    }

    memcpy(pe + 0x400, "ADVAPI32.dll", 13);
    memcpy(pe + 0x412, "RegOpenKeyExA", 14);
    memcpy(pe + 0x424, "RegQueryValueExA", 17);
    memcpy(pe + 0x43A, "RegCloseKey", 12);
    memcpy(pe + 0x44A, "CreateWindowExA", 16);
    memcpy(pe + 0x45C, "GetDC", 6);
    memcpy(pe + 0x466, "FillRect", 9);
    memcpy(pe + 0x472, "DestroyWindow", 14);
    memcpy(pe + 0x482, "CreateSolidBrush", 17);
    memcpy(pe + 0x496, "SetPixel", 9);
    memcpy(pe + 0x4A2, "ExitProcess", 12);

    memcpy(pe + 0x500, "Software\\Microsoft\\Windows NT\\CurrentVersion", 45);
    memcpy(pe + 0x540, "CurrentVersion", 15);
    memcpy(pe + 0x560, "WCL Win32 Window", 17);
    int32_t rc[4] = { 0, 0, 64, 64 };
    memcpy(pe + 0x580, rc, sizeof(rc));
    *(uint32_t *)(pe + 0x598) = 32U;

    const char *exe = "/tmp/wcl_stage3.exe";
    int fd = open(exe, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (fd < 0 || write(fd, pe, sizeof(pe)) != (ssize_t)sizeof(pe)) {
        if (fd >= 0) close(fd);
        return 1;
    }
    close(fd);

    int pid = fork();
    if (pid == 0) {
        char *argv[] = { (char *)exe, NULL };
        execv(exe, argv);
        _exit(127);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    unlink(exe);
    int code_out = (status > 255) ? WEXITSTATUS(status) : status;
    return (code_out == 88) ? 0 : 5;
}

static int exec_exe_seamless(const char *path, char *const extra_argv[])
{
    const char *wine_bin = NULL;
    if (access("/linux/usr/bin/wine64", 0) == 0)
        wine_bin = "/linux/usr/bin/wine64";
    else if (access("/linux/usr/bin/wine", 0) == 0)
        wine_bin = "/linux/usr/bin/wine";

    int pid = fork();
    if (pid == 0) {
        if (wine_bin) {
            mkdir("/home/.wine", 0755);
            char *wargv[16];
            int n = 0;
            wargv[n++] = (char *)wine_bin;
            wargv[n++] = (char *)path;
            for (int i = 0; extra_argv && extra_argv[i] && n < 15; i++)
                wargv[n++] = extra_argv[i];
            wargv[n] = NULL;
            execv(wine_bin, wargv);
        }
        char *rargv[16];
        int n = 0;
        rargv[n++] = (char *)path;
        for (int i = 0; extra_argv && extra_argv[i] && n < 15; i++)
            rargv[n++] = extra_argv[i];
        rargv[n] = NULL;
        execv(path, rargv);
        printf("wclctl: cannot execute %s\n", path);
        _exit(127);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    return (status > 255) ? WEXITSTATUS(status) : status;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "--selftest") == 0) {
        int r = run_stage2_demo();
        if (r == 0)
            r = run_stage3_demo();
        if (r == 0)
            show_status();
        return r;
    }
    if (argc >= 3 && strcmp(argv[1], "install") == 0) {
        const char *src = argv[2];
        const char *base = strrchr(src, '/');
        base = base ? base + 1 : src;
        mkdir("/home/.wcl", 0755);
        mkdir("/home/.wcl/Program Files", 0755);
        mkdir("/home/.wcl/AppData", 0755);
        mkdir("/home/Desktop", 0755);
        char dst[512];
        snprintf(dst, sizeof(dst), "/home/.wcl/Program Files/%s", base);
        int in_fd = open(src, O_RDONLY);
        if (in_fd < 0) {
            printf("wclctl: cannot open %s\n", src);
            return 1;
        }
        int out_fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0755);
        if (out_fd < 0) {
            close(in_fd);
            printf("wclctl: cannot create %s\n", dst);
            return 1;
        }
        char buf[4096];
        ssize_t n;
        while ((n = read(in_fd, buf, sizeof(buf))) > 0)
            write(out_fd, buf, (size_t)n);
        close(in_fd);
        close(out_fd);
        char desk[512];
        snprintf(desk, sizeof(desk), "/home/Desktop/%s", base);
        int dfd = open(desk, O_WRONLY | O_CREAT | O_TRUNC, 0755);
        if (dfd >= 0) {
            in_fd = open(dst, O_RDONLY);
            while (in_fd >= 0 && (n = read(in_fd, buf, sizeof(buf))) > 0)
                write(dfd, buf, (size_t)n);
            if (in_fd >= 0) close(in_fd);
            close(dfd);
        }
        printf("wclctl: installed %s -> %s (and Desktop)\n", src, dst);
        return exec_exe_seamless(dst, NULL);
    }
    if (argc >= 2 && argv[1][0] != '-') {
        return exec_exe_seamless(argv[1], argc > 2 ? &argv[2] : NULL);
    }
    return show_status();
}
