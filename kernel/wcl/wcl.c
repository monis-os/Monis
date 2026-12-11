/* Windows Compatibility Layer (WCL) — PE32+ x64 loader & Win32/NT ABI (WP-306).
 *
 * Loads 64-bit Windows PE32+ (.exe) executables into a PERS_WINDOWS task:
 *   - Parses MZ/PE\0\0 headers, OptionalHeader64 (Magic 0x020B), and sections.
 *   - Maps sections into user space at ImageBase (or 0x140000000 with base
 *     relocations if ImageBase < 0x10000) and records VMAs on the task mm.
 *   - Synthesizes the WCL IAT Thunk Page at WCL_THUNK_BASE (0x7FFFE0000000)
 *     where each 16-byte slot contains:
 *       B8 <imm32>   mov eax, <wcl_api_id>
 *       CD 80        int 0x80
 *       C3           ret
 *     and resolves IMAGE_DIRECTORY_ENTRY_IMPORT (KERNEL32.dll, ntdll.dll,
 *     msvcrt.dll, ucrtbase.dll, USER32.dll, GDI32.dll) IAT entries to those
 *     user-mode thunks.
 *   - Allocates and populates the Windows x64 TEB + PEB page at WCL_TEB_BASE
 *     (0x7FFFD0000000) and sets the task's user GS base to WCL_TEB_BASE so
 *     %gs:0x30 (TEB->Self), %gs:0x60 (PEB), and %gs:0x68 (LastErrorValue)
 *     work directly in hardware without trapping.
 *   - Dispatches int 0x80 from PERS_WINDOWS tasks to wcl_syscall(), reading
 *     Microsoft x64 calling convention arguments (rcx, rdx, r8, r9, and
 *     stack arg5 at [rsp + 40]).
 */
#include "wcl.h"
#include "sched.h"
#include "mm.h"
#include "fs.h"
#include "lib.h"
#include "drivers.h"
#include "gui.h"

/* ---- PE32+ (64-bit) format structures ---- */

#define IMAGE_DOS_SIGNATURE             0x5A4D      /* "MZ" */
#define IMAGE_NT_SIGNATURE              0x00004550  /* "PE\0\0" */
#define IMAGE_FILE_MACHINE_AMD64        0x8664
#define IMAGE_NT_OPTIONAL_HDR64_MAGIC   0x020B

#define IMAGE_DIRECTORY_ENTRY_EXPORT    0
#define IMAGE_DIRECTORY_ENTRY_IMPORT    1
#define IMAGE_DIRECTORY_ENTRY_BASERELOC 5
#define IMAGE_NUMBEROF_DIRECTORY_ENTRIES 16

#define IMAGE_SCN_MEM_EXECUTE           0x20000000U
#define IMAGE_SCN_MEM_READ              0x40000000U
#define IMAGE_SCN_MEM_WRITE             0x80000000U

#define IMAGE_REL_BASED_ABSOLUTE        0
#define IMAGE_REL_BASED_DIR64           10

struct pe_dos_header {
    uint16_t e_magic;
    uint16_t e_pad[29];
    uint32_t e_lfanew;
} __attribute__((packed));

struct pe_file_header {
    uint16_t Machine;
    uint16_t NumberOfSections;
    uint32_t TimeDateStamp;
    uint32_t PointerToSymbolTable;
    uint32_t NumberOfSymbols;
    uint16_t SizeOfOptionalHeader;
    uint16_t Characteristics;
} __attribute__((packed));

struct pe_data_directory {
    uint32_t VirtualAddress;
    uint32_t Size;
} __attribute__((packed));

struct pe_optional_header64 {
    uint16_t Magic;
    uint8_t  MajorLinkerVersion;
    uint8_t  MinorLinkerVersion;
    uint32_t SizeOfCode;
    uint32_t SizeOfInitializedData;
    uint32_t SizeOfUninitializedData;
    uint32_t AddressOfEntryPoint;
    uint32_t BaseOfCode;
    uint64_t ImageBase;
    uint32_t SectionAlignment;
    uint32_t FileAlignment;
    uint16_t MajorOperatingSystemVersion;
    uint16_t MinorOperatingSystemVersion;
    uint16_t MajorImageVersion;
    uint16_t MinorImageVersion;
    uint16_t MajorSubsystemVersion;
    uint16_t MinorSubsystemVersion;
    uint32_t Win32VersionValue;
    uint32_t SizeOfImage;
    uint32_t SizeOfHeaders;
    uint32_t CheckSum;
    uint16_t Subsystem;
    uint16_t DllCharacteristics;
    uint64_t SizeOfStackReserve;
    uint64_t SizeOfStackCommit;
    uint64_t SizeOfHeapReserve;
    uint64_t SizeOfHeapCommit;
    uint32_t LoaderFlags;
    uint32_t NumberOfRvaAndSizes;
    struct pe_data_directory DataDirectory[IMAGE_NUMBEROF_DIRECTORY_ENTRIES];
} __attribute__((packed));

struct pe_nt_headers64 {
    uint32_t Signature;
    struct pe_file_header FileHeader;
    struct pe_optional_header64 OptionalHeader;
} __attribute__((packed));

struct pe_section_header {
    char     Name[8];
    uint32_t VirtualSize;
    uint32_t VirtualAddress;
    uint32_t SizeOfRawData;
    uint32_t PointerToRawData;
    uint32_t PointerToRelocations;
    uint32_t PointerToLinenumbers;
    uint16_t NumberOfRelocations;
    uint16_t NumberOfLinenumbers;
    uint32_t Characteristics;
} __attribute__((packed));

struct pe_import_descriptor {
    uint32_t OriginalFirstThunk;    /* RVA to INT ( or 0 ) */
    uint32_t TimeDateStamp;
    uint32_t ForwarderChain;
    uint32_t Name;                  /* RVA to ASCII DLL name */
    uint32_t FirstThunk;            /* RVA to IAT */
} __attribute__((packed));

struct pe_base_reloc_block {
    uint32_t PageRVA;
    uint32_t BlockSize;
} __attribute__((packed));

/* Telemetry counters for /proc/wcl */
static uint64_t wcl_exec_count;
static uint64_t wcl_syscall_count;
static char     wcl_last_image[64] = "(none)";

/* Case-insensitive ASCII comparison for DLL / symbol matching */
static int wcl_strcasecmp(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
        if (ca != cb)
            return (unsigned char)ca - (unsigned char)cb;
        a++;
        b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

static const struct {
    const char *name;
    uint32_t api_id;
} wcl_export_table[] = {
    /* KERNEL32.dll / ntdll.dll process & console I/O */
    { "ExitProcess",            WCL_API_EXIT_PROCESS },
    { "RtlExitUserProcess",     WCL_API_EXIT_PROCESS },
    { "_exit",                  WCL_API_EXIT_PROCESS },
    { "exit",                   WCL_API_EXIT_PROCESS },
    { "GetStdHandle",           WCL_API_GET_STD_HANDLE },
    { "WriteFile",              WCL_API_WRITE_FILE },
    { "WriteConsoleA",          WCL_API_WRITE_FILE },
    { "ReadFile",               WCL_API_READ_FILE },
    { "CloseHandle",            WCL_API_CLOSE_HANDLE },
    { "GetCurrentProcessId",    WCL_API_GET_CURRENT_PROCESS_ID },
    { "GetCurrentThreadId",     WCL_API_GET_CURRENT_THREAD_ID },
    { "GetTickCount64",         WCL_API_GET_TICK_COUNT64 },
    { "GetTickCount",           WCL_API_GET_TICK_COUNT64 },
    { "Sleep",                  WCL_API_SLEEP },
    { "GetLastError",           WCL_API_GET_LAST_ERROR },
    { "RtlGetLastWin32Error",   WCL_API_GET_LAST_ERROR },
    { "SetLastError",           WCL_API_SET_LAST_ERROR },
    { "RtlSetLastWin32Error",   WCL_API_SET_LAST_ERROR },
    { "VirtualAlloc",           WCL_API_VIRTUAL_ALLOC },
    { "VirtualFree",            WCL_API_VIRTUAL_FREE },
    { "GetCommandLineA",        WCL_API_GET_COMMAND_LINE_A },
    { "GetModuleHandleA",       WCL_API_GET_MODULE_HANDLE_A },
    { "GetModuleHandleW",       WCL_API_GET_MODULE_HANDLE_A },
    { "GetProcAddress",         WCL_API_GET_PROC_ADDRESS },
    { "GetProcessHeap",         WCL_API_GET_PROCESS_HEAP },
    { "HeapAlloc",              WCL_API_HEAP_ALLOC },
    { "RtlAllocateHeap",        WCL_API_HEAP_ALLOC },
    { "HeapFree",               WCL_API_HEAP_FREE },
    { "RtlFreeHeap",            WCL_API_HEAP_FREE },
    /* Stage 2: File I/O, Directory, Timer, System, TLS, Sync, Environment, USER32 */
    { "CreateFileA",            WCL_API_CREATE_FILE_A },
    { "DeleteFileA",            WCL_API_DELETE_FILE_A },
    { "SetFilePointer",         WCL_API_SET_FILE_POINTER },
    { "SetFilePointerEx",       WCL_API_SET_FILE_POINTER },
    { "GetFileSize",            WCL_API_GET_FILE_SIZE },
    { "GetFileSizeEx",          WCL_API_GET_FILE_SIZE },
    { "CreateDirectoryA",       WCL_API_CREATE_DIRECTORY_A },
    { "RemoveDirectoryA",       WCL_API_REMOVE_DIRECTORY_A },
    { "QueryPerformanceCounter",   WCL_API_QUERY_PERF_COUNTER },
    { "QueryPerformanceFrequency", WCL_API_QUERY_PERF_FREQ },
    { "GetSystemInfo",          WCL_API_GET_SYSTEM_INFO },
    { "GetNativeSystemInfo",    WCL_API_GET_SYSTEM_INFO },
    { "IsDebuggerPresent",      WCL_API_IS_DEBUGGER_PRESENT },
    { "TlsAlloc",               WCL_API_TLS_ALLOC },
    { "TlsGetValue",            WCL_API_TLS_GET_VALUE },
    { "TlsSetValue",            WCL_API_TLS_SET_VALUE },
    { "TlsFree",                WCL_API_TLS_FREE },
    { "InitializeCriticalSection",             WCL_API_INIT_CRIT_SECT },
    { "InitializeCriticalSectionAndSpinCount", WCL_API_INIT_CRIT_SECT },
    { "EnterCriticalSection",   WCL_API_ENTER_CRIT_SECT },
    { "LeaveCriticalSection",   WCL_API_LEAVE_CRIT_SECT },
    { "DeleteCriticalSection",  WCL_API_DELETE_CRIT_SECT },
    { "GetEnvironmentVariableA", WCL_API_GET_ENV_VAR_A },
    { "MessageBoxA",            WCL_API_MESSAGE_BOX_A },
    /* Stage 3: ADVAPI32 Registry + USER32/GDI32 Windowing & Drawing Bridge (WP-308) */
    { "RegOpenKeyExA",          WCL_API_REG_OPEN_KEY_EX_A },
    { "RegCreateKeyExA",        WCL_API_REG_CREATE_KEY_EX_A },
    { "RegQueryValueExA",       WCL_API_REG_QUERY_VALUE_EX_A },
    { "RegSetValueExA",         WCL_API_REG_SET_VALUE_EX_A },
    { "RegCloseKey",            WCL_API_REG_CLOSE_KEY },
    { "RegisterClassExA",       WCL_API_REGISTER_CLASS_EX_A },
    { "RegisterClassA",         WCL_API_REGISTER_CLASS_EX_A },
    { "CreateWindowExA",        WCL_API_CREATE_WINDOW_EX_A },
    { "ShowWindow",             WCL_API_SHOW_WINDOW },
    { "UpdateWindow",           WCL_API_UPDATE_WINDOW },
    { "DestroyWindow",          WCL_API_DESTROY_WINDOW },
    { "PeekMessageA",           WCL_API_PEEK_MESSAGE_A },
    { "GetMessageA",            WCL_API_GET_MESSAGE_A },
    { "TranslateMessage",       WCL_API_TRANSLATE_MESSAGE },
    { "DispatchMessageA",       WCL_API_DISPATCH_MESSAGE_A },
    { "PostQuitMessage",        WCL_API_POST_QUIT_MESSAGE },
    { "DefWindowProcA",         WCL_API_DEF_WINDOW_PROC_A },
    { "GetDC",                  WCL_API_GET_DC },
    { "ReleaseDC",              WCL_API_RELEASE_DC },
    { "CreateSolidBrush",       WCL_API_CREATE_SOLID_BRUSH },
    { "DeleteObject",           WCL_API_DELETE_OBJECT },
    { "FillRect",               WCL_API_FILL_RECT },
    { "SetPixel",               WCL_API_SET_PIXEL },
    { "TextOutA",               WCL_API_TEXT_OUT_A },
    /* msvcrt.dll / ucrtbase.dll */
    { "puts",                   WCL_API_PUTS },
};

/* ---- Stage 3: In-Kernel Windows Registry Store & USER32/GDI32 Surface State ---- */

#define WCL_REG_MAX 32
struct wcl_reg_kv {
    bool     used;
    char     subkey[80];
    char     name[48];
    uint32_t type;          /* REG_SZ=1, REG_DWORD=4 */
    uint8_t  data[96];
    uint32_t len;
};

static struct wcl_reg_kv wcl_reg[WCL_REG_MAX];
static char wcl_open_subkey[80] = "Software\\Microsoft\\Windows NT\\CurrentVersion";

struct wcl_win_state {
    bool      active;
    int       gui_id;       /* Monis compositor window ID (>=0 when gui_active()) */
    int32_t   w, h;
    uint32_t *pixels;       /* User-space 32-bpp ARGB surface */
    char      title[48];
    bool      quit_posted;
    int       quit_code;
    uint32_t  msg_seq;
};

static struct wcl_win_state wcl_win;
static uint64_t wcl_gdi_calls;
static uint64_t wcl_reg_ops;

static void wcl_reg_set_internal(const char *subkey, const char *name, uint32_t type,
                                 const void *data, uint32_t len)
{
    if (len > sizeof(wcl_reg[0].data))
        len = sizeof(wcl_reg[0].data);
    for (int i = 0; i < WCL_REG_MAX; i++) {
        if (wcl_reg[i].used &&
            wcl_strcasecmp(wcl_reg[i].subkey, subkey) == 0 &&
            wcl_strcasecmp(wcl_reg[i].name, name) == 0) {
            wcl_reg[i].type = type;
            memcpy(wcl_reg[i].data, data, len);
            wcl_reg[i].len = len;
            return;
        }
    }
    for (int i = 0; i < WCL_REG_MAX; i++) {
        if (!wcl_reg[i].used) {
            wcl_reg[i].used = true;
            strlcpy(wcl_reg[i].subkey, subkey, sizeof(wcl_reg[i].subkey));
            strlcpy(wcl_reg[i].name, name, sizeof(wcl_reg[i].name));
            wcl_reg[i].type = type;
            memcpy(wcl_reg[i].data, data, len);
            wcl_reg[i].len = len;
            return;
        }
    }
}

static uint32_t wcl_resolve_symbol(const char *sym)
{
    if (!sym || !*sym)
        return WCL_API_UNKNOWN;
    for (size_t i = 0; i < sizeof(wcl_export_table) / sizeof(wcl_export_table[0]); i++) {
        if (strcmp(sym, wcl_export_table[i].name) == 0 ||
            wcl_strcasecmp(sym, wcl_export_table[i].name) == 0)
            return wcl_export_table[i].api_id;
    }
    return WCL_API_UNKNOWN;
}

static void wcl_refresh_proc(void)
{
    char buf[1024];
    int len = ksnprintf(buf, sizeof buf,
        "subsystem        : Monis Windows Compatibility Layer (WCL)\n"
        "abi              : PE32+ x86_64 (PERS_WINDOWS = %d)\n"
        "teb_base         : 0x%llx (%%gs:0x30 -> TEB, %%gs:0x60 -> PEB)\n"
        "thunk_base       : 0x%llx\n"
        "dll_providers    : KERNEL32.dll ntdll.dll msvcrt.dll ucrtbase.dll USER32.dll GDI32.dll ADVAPI32.dll\n"
        "exported_apis    : %u\n"
        "pe_exec_count    : %llu\n"
        "wcl_syscalls     : %llu\n"
        "gdi_draw_ops     : %llu\n"
        "registry_ops     : %llu\n"
        "last_image       : %s\n",
        PERS_WINDOWS,
        (unsigned long long)WCL_TEB_BASE,
        (unsigned long long)WCL_THUNK_BASE,
        (unsigned)(sizeof(wcl_export_table) / sizeof(wcl_export_table[0])),
        (unsigned long long)__atomic_load_n(&wcl_exec_count, __ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&wcl_syscall_count, __ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&wcl_gdi_calls, __ATOMIC_RELAXED),
        (unsigned long long)__atomic_load_n(&wcl_reg_ops, __ATOMIC_RELAXED),
        wcl_last_image);
    if (len > 0)
        vfs_write_file("/proc/wcl", buf, (size_t)len);
}

void wcl_init(void)
{
    const char *nt_cv = "Software\\Microsoft\\Windows NT\\CurrentVersion";
    const char *prod = "Monis Windows Compatibility Layer";
    const char *ver  = "10.0";
    const char *bld  = "19045";
    wcl_reg_set_internal(nt_cv, "ProductName", 1, prod, (uint32_t)strlen(prod) + 1);
    wcl_reg_set_internal(nt_cv, "CurrentVersion", 1, ver, (uint32_t)strlen(ver) + 1);
    wcl_reg_set_internal(nt_cv, "CurrentBuildNumber", 1, bld, (uint32_t)strlen(bld) + 1);
    wcl_refresh_proc();
    boot_ok("WCL: Windows PE32+ x64 compatibility layer ready (/proc/wcl)");
}

bool wcl_is_pe32plus(const uint8_t *data, uint64_t size)
{
    if (!data || size < sizeof(struct pe_dos_header))
        return false;
    const struct pe_dos_header *dos = (const struct pe_dos_header *)data;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        return false;
    uint32_t lfanew = dos->e_lfanew;
    if (lfanew < sizeof(struct pe_dos_header) ||
        lfanew > size - sizeof(struct pe_nt_headers64))
        return false;
    const struct pe_nt_headers64 *nt = (const struct pe_nt_headers64 *)(data + lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return false;
    if (nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64)
        return false;
    if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        return false;
    return true;
}

/* Populate the 4 KiB WCL thunk page at WCL_THUNK_BASE:
 *   Slot k (0 <= k < WCL_API_MAX) at WCL_THUNK_BASE + k * 16:
 *     B8 <imm32>   mov eax, k
 *     CD 80        int 0x80
 *     C3           ret
 *   Slot WCL_API_MAX (entry return trampoline at WCL_THUNK_BASE + WCL_API_MAX * 16):
 *     89 C1        mov ecx, eax
 *     B8 01 00 00 00 mov eax, WCL_API_EXIT_PROCESS
 *     CD 80        int 0x80
 *     C3           ret
 */
static void wcl_build_thunk_page(uint8_t *page)
{
    memset(page, 0xCC, PAGE_SIZE);
    for (uint32_t id = 0; id < WCL_API_MAX; id++) {
        uint8_t *slot = page + id * 16;
        slot[0] = 0xB8;                 /* mov eax, imm32 */
        slot[1] = (uint8_t)(id & 0xFF);
        slot[2] = (uint8_t)((id >> 8) & 0xFF);
        slot[3] = (uint8_t)((id >> 16) & 0xFF);
        slot[4] = (uint8_t)((id >> 24) & 0xFF);
        slot[5] = 0xCD;                 /* int 0x80 */
        slot[6] = 0x80;
        slot[7] = 0xC3;                 /* ret */
    }
    uint8_t *ret_tramp = page + WCL_API_MAX * 16;
    ret_tramp[0] = 0x89;                /* mov ecx, eax */
    ret_tramp[1] = 0xC1;
    ret_tramp[2] = 0xB8;                /* mov eax, WCL_API_EXIT_PROCESS */
    ret_tramp[3] = WCL_API_EXIT_PROCESS;
    ret_tramp[4] = 0;
    ret_tramp[5] = 0;
    ret_tramp[6] = 0;
    ret_tramp[7] = 0xCD;                /* int 0x80 */
    ret_tramp[8] = 0x80;
    ret_tramp[9] = 0xC3;                /* ret */
}

int wcl_load_pe(const char *path, const uint8_t *data, uint64_t size,
                char *const argv[], int argc, struct wcl_image *out)
{
    if (!wcl_is_pe32plus(data, size))
        return -ENOEXEC;

    const struct pe_dos_header *dos = (const struct pe_dos_header *)data;
    uint32_t lfanew = dos->e_lfanew;
    const struct pe_nt_headers64 *nt = (const struct pe_nt_headers64 *)(data + lfanew);
    const struct pe_file_header *fh = &nt->FileHeader;
    const struct pe_optional_header64 *opt = &nt->OptionalHeader;

    uint16_t nsect = fh->NumberOfSections;
    if (nsect == 0 || nsect > 64)
        return -ENOEXEC;
    uint64_t sect_off = (uint64_t)lfanew + 4 + sizeof(struct pe_file_header) + fh->SizeOfOptionalHeader;
    if (sect_off + (uint64_t)nsect * sizeof(struct pe_section_header) > size)
        return -ENOEXEC;
    const struct pe_section_header *sects = (const struct pe_section_header *)(data + sect_off);

    uint64_t pref_base = opt->ImageBase;
    uint64_t load_base = (pref_base >= 0x10000ULL && pref_base < 0x00007FFF00000000ULL)
                         ? ALIGN_DOWN(pref_base, PAGE_SIZE)
                         : 0x0000000140000000ULL;
    uint64_t img_size = ALIGN_UP(opt->SizeOfImage, PAGE_SIZE);
    if (img_size == 0 || img_size > (256ULL << 20) ||
        load_base + img_size >= WCL_HEAP_BASE)
        return -ENOEXEC;
    if (opt->AddressOfEntryPoint >= img_size)
        return -ENOEXEC;

    struct task *sc = kzalloc(sizeof *sc);      /* ~7 KB: too big for the 16 KB kernel stack of an execve */
    if (!sc)
        return -ENOMEM;
    uint64_t pml4 = vmm_new_space();
    if (!pml4) {
        kfree(sc);
        return -ENOMEM;
    }
    uint64_t saved_cr3 = vmm_current();
    write_cr3(pml4);

    struct mm scratch_mm = {0};
    scratch_mm.pml4 = pml4;
    sc->mm = &scratch_mm;

    int err = -ENOMEM;
    uint64_t nx = vmm_nx();

    /* 1. Map the full PE image span [load_base, load_base + img_size) */
    for (uint64_t off = 0; off < img_size; off += PAGE_SIZE) {
        uint64_t pa = pmm_alloc_zero();
        if (!pa || vmm_map(pml4, load_base + off, pa, PTE_U | PTE_W) < 0) {
            if (pa)
                pmm_free(pa);
            goto fail;
        }
    }
    if (!vma_insert(sc, load_base, load_base + img_size,
                    VMA_PROT_READ | VMA_PROT_WRITE | VMA_PROT_EXEC, VMA_ANON, NULL, 0))
        goto fail;

    /* Copy PE headers */
    uint64_t hdr_copy = MIN((uint64_t)opt->SizeOfHeaders, size);
    hdr_copy = MIN(hdr_copy, img_size);
    memcpy((void *)load_base, data, hdr_copy);

    /* 2. Copy each section into its target RVA */
    for (uint16_t i = 0; i < nsect; i++) {
        const struct pe_section_header *s = &sects[i];
        if (s->VirtualAddress >= img_size) {
            err = -ENOEXEC;
            goto fail;
        }
        uint64_t raw_sz = s->SizeOfRawData;
        if (raw_sz > 0) {
            if ((uint64_t)s->PointerToRawData > size ||
                raw_sz > size - (uint64_t)s->PointerToRawData) {
                err = -ENOEXEC;
                goto fail;
            }
            uint64_t max_copy = img_size - s->VirtualAddress;
            if (raw_sz > max_copy)
                raw_sz = max_copy;
            memcpy((void *)(load_base + s->VirtualAddress),
                   data + s->PointerToRawData, raw_sz);
        }
    }

    /* 3. Apply base relocations if loaded at a different base than ImageBase */
    int64_t delta = (int64_t)(load_base - pref_base);
    if (delta != 0 && opt->NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_BASERELOC) {
        uint32_t rel_rva = opt->DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC].VirtualAddress;
        uint32_t rel_sz  = opt->DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC].Size;
        if (rel_rva && rel_sz && (uint64_t)rel_rva + rel_sz <= img_size) {
            uint32_t off = 0;
            while (off + sizeof(struct pe_base_reloc_block) <= rel_sz) {
                const struct pe_base_reloc_block *blk =
                    (const struct pe_base_reloc_block *)(load_base + rel_rva + off);
                if (blk->BlockSize < sizeof(struct pe_base_reloc_block) ||
                    off + blk->BlockSize > rel_sz)
                    break;
                uint32_t count = (blk->BlockSize - sizeof(struct pe_base_reloc_block)) / 2;
                const uint16_t *entries = (const uint16_t *)(blk + 1);
                for (uint32_t j = 0; j < count; j++) {
                    uint16_t type = entries[j] >> 12;
                    uint16_t r_off = entries[j] & 0x0FFF;
                    if (type == IMAGE_REL_BASED_DIR64) {
                        uint64_t target_rva = (uint64_t)blk->PageRVA + r_off;
                        if (target_rva + 8 <= img_size)
                            *(uint64_t *)(load_base + target_rva) += (uint64_t)delta;
                    }
                }
                off += blk->BlockSize;
            }
        }
    }

    /* 4. Map the WCL IAT Thunk Page at WCL_THUNK_BASE (executable user page) */
    {
        uint64_t thunk_pa = pmm_alloc_zero();
        if (!thunk_pa)
            goto fail;
        wcl_build_thunk_page((uint8_t *)P2V(thunk_pa));
        if (vmm_map(pml4, WCL_THUNK_BASE, thunk_pa, PTE_U) < 0) {
            pmm_free(thunk_pa);
            goto fail;
        }
        if (!vma_insert(sc, WCL_THUNK_BASE, WCL_THUNK_BASE + PAGE_SIZE,
                        VMA_PROT_READ | VMA_PROT_EXEC, VMA_ANON, NULL, 0))
            goto fail;
    }

    /* 5. Walk IMAGE_DIRECTORY_ENTRY_IMPORT and bind IAT slots to WCL thunks */
    if (opt->NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_IMPORT) {
        uint32_t imp_rva = opt->DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
        uint32_t imp_sz  = opt->DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].Size;
        if (imp_rva && imp_sz && (uint64_t)imp_rva + sizeof(struct pe_import_descriptor) <= img_size) {
            const struct pe_import_descriptor *desc =
                (const struct pe_import_descriptor *)(load_base + imp_rva);
            for (; (uint64_t)((const uint8_t *)(desc + 1) - (const uint8_t *)load_base) <= img_size; desc++) {
                if (desc->FirstThunk == 0 && desc->Name == 0)
                    break;
                uint32_t ilt_rva = desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk;
                uint32_t iat_rva = desc->FirstThunk;
                if (ilt_rva >= img_size || iat_rva >= img_size)
                    continue;
                for (uint32_t idx = 0; ; idx++) {
                    uint64_t ilt_off = (uint64_t)ilt_rva + (uint64_t)idx * 8;
                    uint64_t iat_off = (uint64_t)iat_rva + (uint64_t)idx * 8;
                    if (ilt_off + 8 > img_size || iat_off + 8 > img_size)
                        break;
                    uint64_t entry = *(uint64_t *)(load_base + ilt_off);
                    if (entry == 0)
                        break;
                    uint32_t api_id = WCL_API_UNKNOWN;
                    if (!(entry & (1ULL << 63))) {
                        /* Import by Name: RVA points to uint16_t Hint + ASCII Name */
                        uint64_t hint_rva = entry & 0x7FFFFFFFULL;
                        if (hint_rva + 3 < img_size) {
                            const char *sym_name = (const char *)(load_base + hint_rva + 2);
                            api_id = wcl_resolve_symbol(sym_name);
                        }
                    }
                    *(uint64_t *)(load_base + iat_off) = WCL_THUNK_BASE + (uint64_t)api_id * 16;
                }
            }
        }
    }

    /* 6. Map the Windows x64 TEB + PEB page at WCL_TEB_BASE (0x7FFFD0000000) */
    {
        uint64_t teb_pa = pmm_alloc_zero();
        if (!teb_pa)
            goto fail;
        if (vmm_map(pml4, WCL_TEB_BASE, teb_pa, PTE_U | PTE_W | nx) < 0) {
            pmm_free(teb_pa);
            goto fail;
        }
        if (!vma_insert(sc, WCL_TEB_BASE, WCL_TEB_BASE + PAGE_SIZE,
                        VMA_PROT_READ | VMA_PROT_WRITE, VMA_ANON, NULL, 0))
            goto fail;

        uint8_t *teb = (uint8_t *)WCL_TEB_BASE;
        uint64_t peb_va = WCL_TEB_BASE + 0x1000 - 0x400;   /* PEB at WCL_TEB_BASE + 0xC00 */
        uint64_t cmd_va = WCL_TEB_BASE + 0x800;            /* CommandLineA at +0x800 */

        /* TEB fields (Windows x64 NT_TIB / TEB layout) */
        *(uint64_t *)(teb + 0x08) = USER_STACK_TOP;                        /* StackBase */
        *(uint64_t *)(teb + 0x10) = USER_STACK_TOP - USER_STACK_VMA_SIZE;  /* StackLimit */
        *(uint64_t *)(teb + 0x30) = WCL_TEB_BASE;                          /* Self (%gs:0x30) */
        *(uint64_t *)(teb + 0x60) = peb_va;                                /* ProcessEnvironmentBlock (%gs:0x60) */
        *(uint32_t *)(teb + 0x68) = 0;                                     /* LastErrorValue (%gs:0x68) */

        /* PEB fields */
        uint8_t *peb = (uint8_t *)peb_va;
        *(uint64_t *)(peb + 0x10) = load_base;                             /* ImageBaseAddress */
        *(uint64_t *)(peb + 0x30) = WCL_HEAP_BASE;                         /* ProcessHeap */

        /* Format ASCII command line from argv[] (or path) */
        char *cmd = (char *)cmd_va;
        size_t pos = 0;
        if (argc > 0 && argv) {
            for (int i = 0; i < argc && pos + 2 < 512; i++) {
                if (i > 0)
                    cmd[pos++] = ' ';
                size_t l = strlen(argv[i]);
                if (pos + l >= 511)
                    l = 511 - pos;
                memcpy(cmd + pos, argv[i], l);
                pos += l;
            }
            cmd[pos] = '\0';
        } else {
            strlcpy(cmd, path ? path : "app.exe", 512);
        }
    }

    /* 7. Map the user stack VMA and pre-fault the top USER_STACK_SIZE bytes */
    const uint64_t stack_base = USER_STACK_TOP - USER_STACK_VMA_SIZE;
    if (!vma_insert(sc, stack_base, USER_STACK_TOP, VMA_PROT_READ | VMA_PROT_WRITE,
                    VMA_STACK, NULL, 0))
        goto fail;
    for (uint64_t va = USER_STACK_TOP - USER_STACK_SIZE; va < USER_STACK_TOP; va += PAGE_SIZE) {
        uint64_t pa = pmm_alloc_zero();
        if (!pa || vmm_map(pml4, va, pa, PTE_U | PTE_W | nx) < 0) {
            if (pa)
                pmm_free(pa);
            goto fail;
        }
    }

    /* Microsoft x64 ABI entry stack layout:
     *   - 32-byte home/shadow space above the return address
     *   - 8-byte return address at [rsp] pointing to the ExitProcess trampoline
     *     so `(rsp & 15) == 8` upon entry and `ret` cleanly exits with `eax`. */
    uint64_t sp = (USER_STACK_TOP - 64) & ~15ULL;
    sp -= 8;
    *(uint64_t *)sp = WCL_THUNK_BASE + WCL_API_MAX * 16;

    write_cr3(saved_cr3);

    out->pml4 = pml4;
    out->entry = load_base + opt->AddressOfEntryPoint;
    out->sp = sp;
    out->brk = WCL_HEAP_BASE;
    out->gs_base = WCL_TEB_BASE;
    out->personality = PERS_WINDOWS;
    out->vmas = scratch_mm.vmas;

    __atomic_fetch_add(&wcl_exec_count, 1, __ATOMIC_RELAXED);
    const char *bn = strrchr(path, '/');
    strlcpy(wcl_last_image, bn ? bn + 1 : path, sizeof wcl_last_image);
    wcl_refresh_proc();
    kfree(sc);
    return 0;

fail:
    write_cr3(saved_cr3);
    vma_free_all(sc);
    vmm_free_space(pml4);
    kfree(sc);
    return err;
}

/* ---- Win32 / NT syscall dispatcher (Microsoft x64 ABI) ---- */

static inline bool wcl_uok(uint64_t p, uint64_t n, bool write)
{
    return vmm_user_ok(current->mm->pml4, p, n, write);
}

static void wcl_set_last_error(uint32_t err)
{
    if (wcl_uok(WCL_TEB_BASE + 0x68, 4, true))
        *(uint32_t *)(WCL_TEB_BASE + 0x68) = err;
}

static uint32_t wcl_get_last_error(void)
{
    if (wcl_uok(WCL_TEB_BASE + 0x68, 4, false))
        return *(uint32_t *)(WCL_TEB_BASE + 0x68);
    return 0;
}

static struct file *wcl_handle_to_file(uint64_t h)
{
    uint32_t h32 = (uint32_t)h;
    int fd = -1;
    if (h32 == WCL_STD_INPUT_HANDLE || h == 0x100)
        fd = 0;
    else if (h32 == WCL_STD_OUTPUT_HANDLE || h == 0x101)
        fd = 1;
    else if (h32 == WCL_STD_ERROR_HANDLE || h == 0x102)
        fd = 2;
    else if (h >= 0x100 && h < 0x100 + MAX_FDS)
        fd = (int)(h - 0x100);
    else if (h < MAX_FDS)
        fd = (int)h;
    if (fd < 0 || fd >= MAX_FDS || !current->files)
        return NULL;
    return current->files->fds[fd];
}

/* Copy a user-mode Windows path string and normalize drive letters (C:\...)
 * and backslashes (\) into a Monis VFS path. */
static int wcl_copy_win_path(char *dst, uint64_t src)
{
    if (!src)
        return -EFAULT;
    char raw[PATH_MAX];
    size_t i = 0;
    for (; i < PATH_MAX - 1; i++) {
        if ((i == 0 || ((src + i) & (PAGE_SIZE - 1)) == 0) && !wcl_uok(src + i, 1, false))
            return -EFAULT;
        char c = ((const char *)src)[i];
        if (!c)
            break;
        raw[i] = (c == '\\') ? '/' : c;
    }
    raw[i] = '\0';
    const char *p = raw;
    if (p[0] == '/' && p[1] == '/' && p[2] == '?' && p[3] == '/')
        p += 4;
    if (((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) && p[1] == ':') {
        p += 2;
        if (*p == '\0') {
            strlcpy(dst, "/", PATH_MAX);
            return 0;
        }
    }
    strlcpy(dst, p, PATH_MAX);
    return 0;
}

static uint64_t wcl_alloc_mem(uint64_t size)
{
    if (size == 0)
        size = PAGE_SIZE;
    uint64_t len = ALIGN_UP(size, PAGE_SIZE);
    struct mm *mm = current->mm;
    uint64_t fl = mm_lock(mm);
    uint64_t va = ALIGN_UP(mm->brk, PAGE_SIZE);
    if (va < WCL_HEAP_BASE)
        va = WCL_HEAP_BASE;
    if (va + len > WCL_TEB_BASE) {
        mm_unlock(mm, fl);
        return 0;
    }
    uint64_t nx = vmm_nx();
    for (uint64_t p = va; p < va + len; p += PAGE_SIZE) {
        uint64_t pa = pmm_alloc_zero();
        if (!pa || vmm_map(mm->pml4, p, pa, PTE_U | PTE_W | nx) < 0) {
            if (pa)
                pmm_free(pa);
            mm_unlock(mm, fl);
            return 0;
        }
    }
    vma_insert(current, va, va + len, VMA_PROT_READ | VMA_PROT_WRITE, VMA_ANON, NULL, 0);
    mm->brk = va + len;
    mm_unlock(mm, fl);
    return va;
}

void wcl_syscall(struct regs *r)
{
    __atomic_fetch_add(&wcl_syscall_count, 1, __ATOMIC_RELAXED);
    uint32_t api = (uint32_t)r->rax;

    /* Microsoft x64 calling convention:
     *   arg1 = rcx, arg2 = rdx, arg3 = r8, arg4 = r9
     *   arg5 = *(uint64_t *)(rsp + 40) (after 8-byte return addr + 32-byte shadow space) */
    uint64_t a1 = r->rcx;
    uint64_t a2 = r->rdx;
    uint64_t a3 = r->r8;
    uint64_t a4 = r->r9;

    switch (api) {
    case WCL_API_EXIT_PROCESS:
        wcl_refresh_proc();
        task_exit((int)(a1 & 0xFF));
        return;

    case WCL_API_GET_STD_HANDLE: {
        uint32_t std_id = (uint32_t)a1;
        if (std_id == WCL_STD_INPUT_HANDLE)
            r->rax = 0x100;
        else if (std_id == WCL_STD_OUTPUT_HANDLE)
            r->rax = 0x101;
        else if (std_id == WCL_STD_ERROR_HANDLE)
            r->rax = 0x102;
        else
            r->rax = (uint64_t)-1LL;    /* INVALID_HANDLE_VALUE */
        return;
    }

    case WCL_API_WRITE_FILE: {
        /* BOOL WriteFile(HANDLE hFile, LPCVOID lpBuffer, DWORD nNumberOfBytesToWrite,
         *                LPDWORD lpNumberOfBytesWritten, LPOVERLAPPED lpOverlapped) */
        struct file *f = wcl_handle_to_file(a1);
        uint32_t len = (uint32_t)a3;
        if (!f || (len > 0 && !wcl_uok(a2, len, false))) {
            wcl_set_last_error(6);      /* ERROR_INVALID_HANDLE / EFAULT */
            r->rax = 0;
            return;
        }
        ssize_t n = (len > 0) ? vfs_write(f, (const void *)a2, len) : 0;
        if (n < 0) {
            wcl_set_last_error(5);
            r->rax = 0;
            return;
        }
        if (a4 && wcl_uok(a4, 4, true))
            *(uint32_t *)a4 = (uint32_t)n;
        r->rax = 1;                     /* TRUE */
        return;
    }

    case WCL_API_READ_FILE: {
        /* BOOL ReadFile(HANDLE hFile, LPVOID lpBuffer, DWORD nNumberOfBytesToRead,
         *               LPDWORD lpNumberOfBytesRead, LPOVERLAPPED lpOverlapped) */
        struct file *f = wcl_handle_to_file(a1);
        uint32_t len = (uint32_t)a3;
        if (!f || (len > 0 && !wcl_uok(a2, len, true))) {
            wcl_set_last_error(6);
            r->rax = 0;
            return;
        }
        ssize_t n = (len > 0) ? vfs_read(f, (void *)a2, len) : 0;
        if (n < 0) {
            wcl_set_last_error(5);
            r->rax = 0;
            return;
        }
        if (a4 && wcl_uok(a4, 4, true))
            *(uint32_t *)a4 = (uint32_t)n;
        r->rax = 1;                     /* TRUE */
        return;
    }

    case WCL_API_CLOSE_HANDLE: {
        if (a1 >= 0x103 && a1 < 0x100 + MAX_FDS && current->files) {
            int fd = (int)(a1 - 0x100);
            uint64_t ffl = spin_lock_irqsave(&current->files->lock);
            struct file *cf = current->files->fds[fd];
            current->files->fds[fd] = NULL;
            spin_unlock_irqrestore(&current->files->lock, ffl);
            if (cf) {
                file_close(cf);
                fd_set_cloexec(current->files, (uint64_t)fd, false);
            }
        }
        r->rax = 1;                     /* TRUE */
        return;
    }

    case WCL_API_GET_CURRENT_PROCESS_ID:
        r->rax = (uint64_t)current->tgid;
        return;

    case WCL_API_GET_CURRENT_THREAD_ID:
        r->rax = (uint64_t)current->pid;
        return;

    case WCL_API_GET_TICK_COUNT64:
        r->rax = timer_ticks();
        return;

    case WCL_API_SLEEP:
        sleep_ms((uint64_t)(uint32_t)a1);
        r->rax = 0;
        return;

    case WCL_API_GET_LAST_ERROR:
        r->rax = wcl_get_last_error();
        return;

    case WCL_API_SET_LAST_ERROR:
        wcl_set_last_error((uint32_t)a1);
        r->rax = 0;
        return;

    case WCL_API_VIRTUAL_ALLOC:
        /* LPVOID VirtualAlloc(LPVOID lpAddress, SIZE_T dwSize, DWORD flAllocationType, DWORD flProtect) */
        r->rax = wcl_alloc_mem(a2);
        return;

    case WCL_API_VIRTUAL_FREE:
        r->rax = 1;                     /* TRUE */
        return;

    case WCL_API_GET_COMMAND_LINE_A:
        r->rax = WCL_TEB_BASE + 0x800;
        return;

    case WCL_API_GET_MODULE_HANDLE_A:
        if (a1 == 0 && wcl_uok(WCL_TEB_BASE + 0xC10, 8, false))
            r->rax = *(uint64_t *)(WCL_TEB_BASE + 0xC10);
        else
            r->rax = 0x0000000140000000ULL;
        return;

    case WCL_API_GET_PROC_ADDRESS: {
        /* FARPROC GetProcAddress(HMODULE hModule, LPCSTR lpProcName) */
        char sym[64];
        if (!a2 || !wcl_uok(a2, 1, false)) {
            r->rax = 0;
            return;
        }
        size_t i = 0;
        for (; i < sizeof(sym) - 1; i++) {
            if (!wcl_uok(a2 + i, 1, false)) {
                r->rax = 0;
                return;
            }
            sym[i] = ((const char *)a2)[i];
            if (!sym[i])
                break;
        }
        sym[i] = '\0';
        uint32_t id = wcl_resolve_symbol(sym);
        r->rax = id ? (WCL_THUNK_BASE + (uint64_t)id * 16) : 0;
        return;
    }

    case WCL_API_GET_PROCESS_HEAP:
        r->rax = WCL_HEAP_BASE;
        return;

    case WCL_API_HEAP_ALLOC:
        /* LPVOID HeapAlloc(HANDLE hHeap, DWORD dwFlags, SIZE_T dwBytes) */
        r->rax = wcl_alloc_mem(a3);
        return;

    case WCL_API_HEAP_FREE:
        r->rax = 1;
        return;

    case WCL_API_PUTS: {
        struct file *f = wcl_handle_to_file(WCL_STD_OUTPUT_HANDLE);
        if (!f || !a1 || !wcl_uok(a1, 1, false)) {
            r->rax = (uint64_t)-1LL;
            return;
        }
        size_t len = 0;
        while (len < 4096 && wcl_uok(a1 + len, 1, false) && ((const char *)a1)[len])
            len++;
        if (len > 0)
            vfs_write(f, (const void *)a1, len);
        vfs_write(f, "\n", 1);
        r->rax = 0;
        return;
    }

    case WCL_API_CREATE_FILE_A: {
        /* HANDLE CreateFileA(LPCSTR lpFileName, DWORD dwDesiredAccess, DWORD dwShareMode,
         *                    LPSECURITY_ATTRIBUTES lpSec, DWORD dwCreationDisposition,
         *                    DWORD dwFlagsAndAttributes, HANDLE hTemplateFile)
         * arg5 (dwCreationDisposition) is at *(uint32_t *)(r->rsp + 40). */
        char path[PATH_MAX];
        if (wcl_copy_win_path(path, a1) < 0) {
            wcl_set_last_error(3);      /* ERROR_PATH_NOT_FOUND */
            r->rax = (uint64_t)-1LL;
            return;
        }
        uint32_t access = (uint32_t)a2;
        uint32_t disp = 3;              /* OPEN_EXISTING default */
        if (wcl_uok(r->rsp + 40, 4, false))
            disp = *(uint32_t *)(r->rsp + 40);

        bool rd = (access & 0x80000000U) != 0;  /* GENERIC_READ */
        bool wr = (access & 0x40000000U) != 0;  /* GENERIC_WRITE */
        int flags = (rd && wr) ? O_RDWR : (wr ? O_WRONLY : O_RDONLY);
        /* CREATE_NEW=1, CREATE_ALWAYS=2, OPEN_EXISTING=3, OPEN_ALWAYS=4, TRUNCATE_EXISTING=5 */
        if (disp == 1 || disp == 2 || disp == 4)
            flags |= O_CREAT;
        if (disp == 2 || disp == 5)
            flags |= O_TRUNC;

        int err = 0;
        struct file *f = vfs_open(path, flags, &err);
        if (!f) {
            wcl_set_last_error(2);      /* ERROR_FILE_NOT_FOUND */
            r->rax = (uint64_t)-1LL;
            return;
        }
        int fd = fd_alloc(current, f);
        if (fd < 0) {
            file_close(f);
            wcl_set_last_error(4);      /* ERROR_TOO_MANY_OPEN_FILES */
            r->rax = (uint64_t)-1LL;
            return;
        }
        r->rax = (uint64_t)(0x100 + fd);
        return;
    }

    case WCL_API_DELETE_FILE_A: {
        char path[PATH_MAX];
        if (wcl_copy_win_path(path, a1) < 0 || vfs_unlink(path) < 0) {
            wcl_set_last_error(2);
            r->rax = 0;
            return;
        }
        r->rax = 1;
        return;
    }

    case WCL_API_SET_FILE_POINTER: {
        /* DWORD SetFilePointer(HANDLE hFile, LONG lDistanceToMove, PLONG lpDistHigh, DWORD dwMoveMethod) */
        struct file *f = wcl_handle_to_file(a1);
        if (!f) {
            wcl_set_last_error(6);
            r->rax = (uint64_t)0xFFFFFFFFULL;
            return;
        }
        int64_t off = (int64_t)(int32_t)a2;
        int whence = (int)(a4 & 3);     /* FILE_BEGIN=0, FILE_CURRENT=1, FILE_END=2 */
        int64_t res = vfs_seek(f, off, whence);
        if (res < 0) {
            wcl_set_last_error(6);
            r->rax = (uint64_t)0xFFFFFFFFULL;
            return;
        }
        r->rax = (uint64_t)(uint32_t)res;
        return;
    }

    case WCL_API_GET_FILE_SIZE: {
        struct file *f = wcl_handle_to_file(a1);
        if (!f || !f->ino) {
            wcl_set_last_error(6);
            r->rax = (uint64_t)0xFFFFFFFFULL;
            return;
        }
        struct stat st;
        vfs_stat(f->ino, &st);
        if (a2 && wcl_uok(a2, 8, true))
            *(uint64_t *)a2 = st.st_size;
        r->rax = (uint64_t)(uint32_t)st.st_size;
        return;
    }

    case WCL_API_CREATE_DIRECTORY_A: {
        char path[PATH_MAX];
        if (wcl_copy_win_path(path, a1) < 0 || vfs_mkdir(path) < 0) {
            wcl_set_last_error(3);
            r->rax = 0;
            return;
        }
        r->rax = 1;
        return;
    }

    case WCL_API_REMOVE_DIRECTORY_A: {
        char path[PATH_MAX];
        if (wcl_copy_win_path(path, a1) < 0 || vfs_unlink(path) < 0) {
            wcl_set_last_error(3);
            r->rax = 0;
            return;
        }
        r->rax = 1;
        return;
    }

    case WCL_API_QUERY_PERF_COUNTER:
        if (!a1 || !wcl_uok(a1, 8, true)) {
            r->rax = 0;
            return;
        }
        *(uint64_t *)a1 = timer_ticks() * 1000ULL;
        r->rax = 1;
        return;

    case WCL_API_QUERY_PERF_FREQ:
        if (!a1 || !wcl_uok(a1, 8, true)) {
            r->rax = 0;
            return;
        }
        *(uint64_t *)a1 = 1000000ULL;   /* 1 MHz microsecond ticks */
        r->rax = 1;
        return;

    case WCL_API_GET_SYSTEM_INFO:
        if (a1 && wcl_uok(a1, 48, true)) {
            uint8_t *si = (uint8_t *)a1;
            memset(si, 0, 48);
            *(uint16_t *)(si + 0)  = 9;                     /* PROCESSOR_ARCHITECTURE_AMD64 */
            *(uint32_t *)(si + 4)  = PAGE_SIZE;             /* dwPageSize */
            *(uint64_t *)(si + 8)  = 0x10000ULL;            /* lpMinimumApplicationAddress */
            *(uint64_t *)(si + 16) = USER_STACK_TOP - 1;    /* lpMaximumApplicationAddress */
            uint32_t nc = (ncpus_online > 0) ? (uint32_t)ncpus_online : 1;
            *(uint64_t *)(si + 24) = (nc >= 64) ? ~0ULL : ((1ULL << nc) - 1);
            *(uint32_t *)(si + 32) = nc;                    /* dwNumberOfProcessors */
            *(uint32_t *)(si + 36) = 8664;                  /* PROCESSOR_AMD_X8664 */
            *(uint32_t *)(si + 40) = 65536;                 /* dwAllocationGranularity */
        }
        r->rax = 0;
        return;

    case WCL_API_IS_DEBUGGER_PRESENT:
        r->rax = 0;
        return;

    case WCL_API_TLS_ALLOC: {
        if (!wcl_uok(WCL_TEB_BASE + 0x1F8, 8, true)) {
            r->rax = 0xFFFFFFFFULL;
            return;
        }
        uint64_t *bmap = (uint64_t *)(WCL_TEB_BASE + 0x1F8);
        for (uint32_t bit = 0; bit < 64; bit++) {
            if (!(*bmap & (1ULL << bit))) {
                *bmap |= (1ULL << bit);
                *(uint64_t *)(WCL_TEB_BASE + 0x200 + bit * 8) = 0;
                r->rax = bit;
                return;
            }
        }
        r->rax = 0xFFFFFFFFULL;         /* TLS_OUT_OF_INDEXES */
        return;
    }

    case WCL_API_TLS_GET_VALUE: {
        uint32_t idx = (uint32_t)a1;
        if (idx >= 64 || !wcl_uok(WCL_TEB_BASE + 0x200 + idx * 8, 8, false)) {
            wcl_set_last_error(87);     /* ERROR_INVALID_PARAMETER */
            r->rax = 0;
            return;
        }
        wcl_set_last_error(0);
        r->rax = *(uint64_t *)(WCL_TEB_BASE + 0x200 + idx * 8);
        return;
    }

    case WCL_API_TLS_SET_VALUE: {
        uint32_t idx = (uint32_t)a1;
        if (idx >= 64 || !wcl_uok(WCL_TEB_BASE + 0x200 + idx * 8, 8, true)) {
            wcl_set_last_error(87);
            r->rax = 0;
            return;
        }
        *(uint64_t *)(WCL_TEB_BASE + 0x200 + idx * 8) = a2;
        r->rax = 1;
        return;
    }

    case WCL_API_TLS_FREE: {
        uint32_t idx = (uint32_t)a1;
        if (idx >= 64 || !wcl_uok(WCL_TEB_BASE + 0x1F8, 8, true)) {
            r->rax = 0;
            return;
        }
        *(uint64_t *)(WCL_TEB_BASE + 0x1F8) &= ~(1ULL << idx);
        r->rax = 1;
        return;
    }

    case WCL_API_INIT_CRIT_SECT:
    case WCL_API_ENTER_CRIT_SECT:
    case WCL_API_LEAVE_CRIT_SECT:
    case WCL_API_DELETE_CRIT_SECT:
        r->rax = 1;
        return;

    case WCL_API_GET_ENV_VAR_A: {
        /* DWORD GetEnvironmentVariableA(LPCSTR lpName, LPSTR lpBuffer, DWORD nSize) */
        const char *val = "Monis_WCL";
        size_t vlen = strlen(val);
        if (a2 && a3 > vlen && wcl_uok(a2, vlen + 1, true)) {
            memcpy((void *)a2, val, vlen + 1);
            r->rax = vlen;
        } else {
            r->rax = 0;
        }
        return;
    }

    case WCL_API_MESSAGE_BOX_A: {
        /* int MessageBoxA(HWND hWnd, LPCSTR lpText, LPCSTR lpCaption, UINT uType) */
        char text[128] = "(null)", cap[64] = "Windows Application";
        if (a2 && wcl_uok(a2, 1, false)) {
            size_t i = 0;
            for (; i < sizeof(text) - 1 && wcl_uok(a2 + i, 1, false) && ((const char *)a2)[i]; i++)
                text[i] = ((const char *)a2)[i];
            text[i] = '\0';
        }
        if (a3 && wcl_uok(a3, 1, false)) {
            size_t i = 0;
            for (; i < sizeof(cap) - 1 && wcl_uok(a3 + i, 1, false) && ((const char *)a3)[i]; i++)
                cap[i] = ((const char *)a3)[i];
            cap[i] = '\0';
        }
        kprintf("[WCL USER32 MessageBox] %s: %s\n", cap, text);
        r->rax = 1;                     /* IDOK */
        return;
    }

    /* ---- Stage 3: ADVAPI32 Registry Emulation ---- */

    case WCL_API_REG_OPEN_KEY_EX_A:
    case WCL_API_REG_CREATE_KEY_EX_A: {
        /* LSTATUS RegOpenKeyExA(HKEY hKey, LPCSTR lpSubKey, DWORD ulOptions, REGSAM samDesired, PHKEY phkResult)
         * LSTATUS RegCreateKeyExA(HKEY hKey, LPCSTR lpSubKey, DWORD Reserved, LPSTR lpClass, DWORD dwOptions,
         *                         REGSAM samDesired, LPSECURITY_ATTRIBUTES lpSec, PHKEY phkResult, LPDWORD lpdwDisp) */
        __atomic_fetch_add(&wcl_reg_ops, 1, __ATOMIC_RELAXED);
        if (a2 && wcl_uok(a2, 1, false)) {
            size_t i = 0;
            for (; i < sizeof(wcl_open_subkey) - 1 && wcl_uok(a2 + i, 1, false) && ((const char *)a2)[i]; i++)
                wcl_open_subkey[i] = ((const char *)a2)[i];
            wcl_open_subkey[i] = '\0';
        }
        uint64_t phk_off = (api == WCL_API_REG_OPEN_KEY_EX_A) ? (r->rsp + 40) : (r->rsp + 64);
        if (wcl_uok(phk_off, 8, false)) {
            uint64_t phk = *(uint64_t *)phk_off;
            if (phk && wcl_uok(phk, 8, true))
                *(uint64_t *)phk = 0x5001ULL;
        }
        r->rax = 0;                     /* ERROR_SUCCESS */
        return;
    }

    case WCL_API_REG_SET_VALUE_EX_A: {
        /* LSTATUS RegSetValueExA(HKEY hKey, LPCSTR lpValueName, DWORD Reserved, DWORD dwType,
         *                        const BYTE *lpData, DWORD cbData) */
        __atomic_fetch_add(&wcl_reg_ops, 1, __ATOMIC_RELAXED);
        char vname[48] = "";
        if (a2 && wcl_uok(a2, 1, false)) {
            size_t i = 0;
            for (; i < sizeof(vname) - 1 && wcl_uok(a2 + i, 1, false) && ((const char *)a2)[i]; i++)
                vname[i] = ((const char *)a2)[i];
            vname[i] = '\0';
        }
        uint64_t lpData = 0;
        uint32_t cbData = 0;
        if (wcl_uok(r->rsp + 40, 16, false)) {
            lpData = *(uint64_t *)(r->rsp + 40);
            cbData = *(uint32_t *)(r->rsp + 48);
        }
        if (lpData && cbData > 0 && cbData <= 96 && wcl_uok(lpData, cbData, false)) {
            wcl_reg_set_internal(wcl_open_subkey, vname, (uint32_t)a4, (const void *)lpData, cbData);
            r->rax = 0;                 /* ERROR_SUCCESS */
        } else {
            r->rax = 87;                /* ERROR_INVALID_PARAMETER */
        }
        return;
    }

    case WCL_API_REG_QUERY_VALUE_EX_A: {
        /* LSTATUS RegQueryValueExA(HKEY hKey, LPCSTR lpValueName, LPDWORD lpReserved,
         *                          LPDWORD lpType, LPBYTE lpData, LPDWORD lpcbData) */
        __atomic_fetch_add(&wcl_reg_ops, 1, __ATOMIC_RELAXED);
        char vname[48] = "";
        if (a2 && wcl_uok(a2, 1, false)) {
            size_t i = 0;
            for (; i < sizeof(vname) - 1 && wcl_uok(a2 + i, 1, false) && ((const char *)a2)[i]; i++)
                vname[i] = ((const char *)a2)[i];
            vname[i] = '\0';
        }
        uint64_t lpData = 0, lpcbData = 0;
        if (wcl_uok(r->rsp + 40, 16, false)) {
            lpData   = *(uint64_t *)(r->rsp + 40);
            lpcbData = *(uint64_t *)(r->rsp + 48);
        }
        for (int i = 0; i < WCL_REG_MAX; i++) {
            if (wcl_reg[i].used && wcl_strcasecmp(wcl_reg[i].name, vname) == 0) {
                if (a4 && wcl_uok(a4, 4, true))
                    *(uint32_t *)a4 = wcl_reg[i].type;
                uint32_t len = wcl_reg[i].len;
                if (lpData && lpcbData && wcl_uok(lpcbData, 4, true)) {
                    uint32_t cap = *(uint32_t *)lpcbData;
                    *(uint32_t *)lpcbData = len;
                    if (cap >= len && wcl_uok(lpData, len, true)) {
                        memcpy((void *)lpData, wcl_reg[i].data, len);
                        r->rax = 0;     /* ERROR_SUCCESS */
                        return;
                    }
                    r->rax = 234;       /* ERROR_MORE_DATA */
                    return;
                }
                if (lpcbData && wcl_uok(lpcbData, 4, true))
                    *(uint32_t *)lpcbData = len;
                r->rax = 0;
                return;
            }
        }
        r->rax = 2;                     /* ERROR_FILE_NOT_FOUND */
        return;
    }

    case WCL_API_REG_CLOSE_KEY:
        __atomic_fetch_add(&wcl_reg_ops, 1, __ATOMIC_RELAXED);
        r->rax = 0;                     /* ERROR_SUCCESS */
        return;

    /* ---- Stage 3: USER32 & GDI32 Windowing / Drawing Bridge ---- */

    case WCL_API_REGISTER_CLASS_EX_A:
        r->rax = 0xC001;                /* Non-zero ATOM */
        return;

    case WCL_API_CREATE_WINDOW_EX_A: {
        /* HWND CreateWindowExA(DWORD dwExStyle, LPCSTR lpClassName, LPCSTR lpWindowName,
         *                      DWORD dwStyle, int X, int Y, int nWidth, int nHeight, ...) */
        int32_t w = 320, h = 200;
        if (wcl_uok(r->rsp + 56, 16, false)) {
            int32_t uw = *(int32_t *)(r->rsp + 56);
            int32_t uh = *(int32_t *)(r->rsp + 64);
            if (uw > 0 && uw <= 1920) w = uw;
            if (uh > 0 && uh <= 1080) h = uh;
        }
        strlcpy(wcl_win.title, "Win32 App", sizeof(wcl_win.title));
        if (a3 && wcl_uok(a3, 1, false)) {
            size_t i = 0;
            for (; i < sizeof(wcl_win.title) - 1 && wcl_uok(a3 + i, 1, false) && ((const char *)a3)[i]; i++)
                wcl_win.title[i] = ((const char *)a3)[i];
            wcl_win.title[i] = '\0';
        }
        uint64_t surf = wcl_alloc_mem((uint64_t)w * (uint64_t)h * 4);
        if (!surf) {
            r->rax = 0;
            return;
        }
        wcl_win.active = true;
        wcl_win.w = w;
        wcl_win.h = h;
        wcl_win.pixels = (uint32_t *)surf;
        wcl_win.quit_posted = false;
        wcl_win.quit_code = 0;
        wcl_win.msg_seq = 0;
        wcl_win.gui_id = -1;
        if (gui_active()) {
            struct win_desc d = { .w = w, .h = h, .flags = 0, .icon = 0 };
            strlcpy(d.title, wcl_win.title, sizeof(d.title));
            wcl_win.gui_id = gui_app_create(&d);
        }
        r->rax = 0x2001ULL;             /* Valid HWND */
        return;
    }

    case WCL_API_SHOW_WINDOW:
    case WCL_API_UPDATE_WINDOW:
        if (wcl_win.active && wcl_win.gui_id >= 0 && wcl_win.pixels) {
            struct win_blit b = {
                .pixels = wcl_win.pixels,
                .stride = wcl_win.w,
                .x = 0, .y = 0, .w = wcl_win.w, .h = wcl_win.h
            };
            gui_app_present(wcl_win.gui_id, &b);
        }
        r->rax = 1;
        return;

    case WCL_API_DESTROY_WINDOW:
        if (wcl_win.active && wcl_win.gui_id >= 0) {
            gui_app_ctl(wcl_win.gui_id, WINCTL_CLOSE, 0);
            wcl_win.gui_id = -1;
        }
        wcl_win.active = false;
        r->rax = 1;
        return;

    case WCL_API_GET_DC:
        r->rax = 0x3001ULL;             /* Valid HDC */
        return;

    case WCL_API_RELEASE_DC:
        r->rax = 1;
        return;

    case WCL_API_CREATE_SOLID_BRUSH: {
        /* COLORREF is 0x00BBGGRR; convert to 0x00RRGGBB */
        uint32_t cr = (uint32_t)a1;
        uint32_t rgb = ((cr & 0xFF) << 16) | (cr & 0xFF00) | ((cr >> 16) & 0xFF);
        r->rax = 0x40000000ULL | rgb;
        return;
    }

    case WCL_API_DELETE_OBJECT:
        r->rax = 1;
        return;

    case WCL_API_FILL_RECT: {
        /* int FillRect(HDC hDC, const RECT *lprc, HBRUSH hbr) */
        __atomic_fetch_add(&wcl_gdi_calls, 1, __ATOMIC_RELAXED);
        if (!wcl_win.active || !wcl_win.pixels || !a2 || !wcl_uok(a2, 16, false)) {
            r->rax = 0;
            return;
        }
        const int32_t *rc = (const int32_t *)a2;
        int32_t x0 = MAX(0, rc[0]), y0 = MAX(0, rc[1]);
        int32_t x1 = MIN(wcl_win.w, rc[2]), y1 = MIN(wcl_win.h, rc[3]);
        uint32_t color = (a3 >= 0x40000000ULL) ? (uint32_t)(a3 & 0xFFFFFFU) : 0x002B5797U;
        for (int32_t y = y0; y < y1; y++) {
            uint32_t *row = wcl_win.pixels + (size_t)y * (size_t)wcl_win.w;
            for (int32_t x = x0; x < x1; x++)
                row[x] = color;
        }
        if (wcl_win.gui_id >= 0) {
            struct win_blit b = {
                .pixels = wcl_win.pixels, .stride = wcl_win.w,
                .x = 0, .y = 0, .w = wcl_win.w, .h = wcl_win.h
            };
            gui_app_present(wcl_win.gui_id, &b);
        }
        r->rax = 1;
        return;
    }

    case WCL_API_SET_PIXEL: {
        /* COLORREF SetPixel(HDC hdc, int x, int y, COLORREF color) */
        __atomic_fetch_add(&wcl_gdi_calls, 1, __ATOMIC_RELAXED);
        int32_t x = (int32_t)a2, y = (int32_t)a3;
        uint32_t cr = (uint32_t)a4;
        uint32_t rgb = ((cr & 0xFF) << 16) | (cr & 0xFF00) | ((cr >> 16) & 0xFF);
        if (wcl_win.active && wcl_win.pixels && x >= 0 && x < wcl_win.w && y >= 0 && y < wcl_win.h)
            wcl_win.pixels[(size_t)y * (size_t)wcl_win.w + (size_t)x] = rgb;
        r->rax = cr;
        return;
    }

    case WCL_API_TEXT_OUT_A: {
        /* BOOL TextOutA(HDC hdc, int x, int y, LPCSTR lpString, int c) */
        __atomic_fetch_add(&wcl_gdi_calls, 1, __ATOMIC_RELAXED);
        int32_t x = (int32_t)a2, y = (int32_t)a3;
        int32_t c = 0;
        if (wcl_uok(r->rsp + 40, 4, false))
            c = *(int32_t *)(r->rsp + 40);
        if (wcl_win.active && wcl_win.pixels && a4 && c > 0 && c <= 256 && wcl_uok(a4, (uint64_t)c, false)) {
            for (int32_t i = 0; i < c; i++) {
                int32_t gx = x + i * 8;
                if (gx >= 0 && gx + 6 < wcl_win.w && y >= 0 && y + 10 < wcl_win.h) {
                    for (int32_t dy = 1; dy < 9; dy++)
                        for (int32_t dx = 1; dx < 6; dx++)
                            wcl_win.pixels[(size_t)(y + dy) * (size_t)wcl_win.w + (size_t)(gx + dx)] = 0x00FFFFFFU;
                }
            }
            if (wcl_win.gui_id >= 0) {
                struct win_blit b = {
                    .pixels = wcl_win.pixels, .stride = wcl_win.w,
                    .x = 0, .y = 0, .w = wcl_win.w, .h = wcl_win.h
                };
                gui_app_present(wcl_win.gui_id, &b);
            }
        }
        r->rax = 1;
        return;
    }

    case WCL_API_POST_QUIT_MESSAGE:
        wcl_win.quit_posted = true;
        wcl_win.quit_code = (int)a1;
        r->rax = 0;
        return;

    case WCL_API_PEEK_MESSAGE_A:
    case WCL_API_GET_MESSAGE_A: {
        /* BOOL GetMessageA(LPMSG lpMsg, HWND hWnd, UINT wMsgFilterMin, UINT wMsgFilterMax)
         * Win64 MSG (48 bytes): hwnd(0), message(8), wParam(16), lParam(24), time(32), pt(36). */
        if (!a1 || !wcl_uok(a1, 48, true)) {
            r->rax = 0;
            return;
        }
        uint8_t *msg = (uint8_t *)a1;
        memset(msg, 0, 48);
        *(uint64_t *)(msg + 0) = 0x2001ULL;
        *(uint32_t *)(msg + 32) = (uint32_t)timer_ticks();
        if (wcl_win.quit_posted) {
            *(uint32_t *)(msg + 8) = 0x0012U;   /* WM_QUIT */
            *(uint64_t *)(msg + 16) = (uint64_t)wcl_win.quit_code;
            r->rax = (api == WCL_API_GET_MESSAGE_A) ? 0 : 1;
            return;
        }
        if (wcl_win.msg_seq == 0) {
            wcl_win.msg_seq = 1;
            *(uint32_t *)(msg + 8) = 0x000FU;   /* WM_PAINT */
            r->rax = 1;
            return;
        }
        *(uint32_t *)(msg + 8) = 0x0012U;       /* WM_QUIT after initial paint in non-interactive run */
        r->rax = (api == WCL_API_GET_MESSAGE_A) ? 0 : 1;
        return;
    }

    case WCL_API_TRANSLATE_MESSAGE:
    case WCL_API_DISPATCH_MESSAGE_A:
    case WCL_API_DEF_WINDOW_PROC_A:
        r->rax = 0;
        return;

    default:
        wcl_set_last_error(50);         /* ERROR_NOT_SUPPORTED */
        r->rax = 0;
        return;
    }
}
