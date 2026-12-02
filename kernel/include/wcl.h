/* Windows Compatibility Layer (WCL) — PE32+ x64 loader & Win32/NT ABI (WP-306). */
#pragma once
#include "types.h"
#include "arch.h"

struct vma;

#define WCL_TEB_BASE    0x00007FFFD0000000ULL
#define WCL_THUNK_BASE  0x00007FFFE0000000ULL
#define WCL_HEAP_BASE   0x00007FFF00000000ULL

/* Win32 standard handles */
#define WCL_STD_INPUT_HANDLE   ((uint32_t)-10)
#define WCL_STD_OUTPUT_HANDLE  ((uint32_t)-11)
#define WCL_STD_ERROR_HANDLE   ((uint32_t)-12)

/* WCL syscall / IAT thunk IDs */
#define WCL_API_UNKNOWN               0
#define WCL_API_EXIT_PROCESS          1
#define WCL_API_GET_STD_HANDLE        2
#define WCL_API_WRITE_FILE            3
#define WCL_API_READ_FILE             4
#define WCL_API_CLOSE_HANDLE          5
#define WCL_API_GET_CURRENT_PROCESS_ID 6
#define WCL_API_GET_CURRENT_THREAD_ID 7
#define WCL_API_GET_TICK_COUNT64      8
#define WCL_API_SLEEP                 9
#define WCL_API_GET_LAST_ERROR        10
#define WCL_API_SET_LAST_ERROR        11
#define WCL_API_VIRTUAL_ALLOC         12
#define WCL_API_VIRTUAL_FREE          13
#define WCL_API_GET_COMMAND_LINE_A    14
#define WCL_API_GET_MODULE_HANDLE_A   15
#define WCL_API_GET_PROC_ADDRESS      16
#define WCL_API_GET_PROCESS_HEAP      17
#define WCL_API_HEAP_ALLOC            18
#define WCL_API_HEAP_FREE             19
#define WCL_API_PUTS                  20
#define WCL_API_CREATE_FILE_A         21
#define WCL_API_DELETE_FILE_A         22
#define WCL_API_SET_FILE_POINTER      23
#define WCL_API_GET_FILE_SIZE         24
#define WCL_API_CREATE_DIRECTORY_A    25
#define WCL_API_REMOVE_DIRECTORY_A    26
#define WCL_API_QUERY_PERF_COUNTER    27
#define WCL_API_QUERY_PERF_FREQ       28
#define WCL_API_GET_SYSTEM_INFO       29
#define WCL_API_IS_DEBUGGER_PRESENT   30
#define WCL_API_TLS_ALLOC             31
#define WCL_API_TLS_GET_VALUE         32
#define WCL_API_TLS_SET_VALUE         33
#define WCL_API_TLS_FREE              34
#define WCL_API_INIT_CRIT_SECT        35
#define WCL_API_ENTER_CRIT_SECT       36
#define WCL_API_LEAVE_CRIT_SECT       37
#define WCL_API_DELETE_CRIT_SECT      38
#define WCL_API_GET_ENV_VAR_A         39
#define WCL_API_MESSAGE_BOX_A         40
/* Stage 3: ADVAPI32 Registry + USER32/GDI32 Windowing & Drawing Bridge (WP-308) */
#define WCL_API_REG_OPEN_KEY_EX_A     41
#define WCL_API_REG_CREATE_KEY_EX_A   42
#define WCL_API_REG_QUERY_VALUE_EX_A  43
#define WCL_API_REG_SET_VALUE_EX_A    44
#define WCL_API_REG_CLOSE_KEY         45
#define WCL_API_REGISTER_CLASS_EX_A   46
#define WCL_API_CREATE_WINDOW_EX_A    47
#define WCL_API_SHOW_WINDOW           48
#define WCL_API_UPDATE_WINDOW         49
#define WCL_API_DESTROY_WINDOW        50
#define WCL_API_PEEK_MESSAGE_A        51
#define WCL_API_GET_MESSAGE_A         52
#define WCL_API_TRANSLATE_MESSAGE     53
#define WCL_API_DISPATCH_MESSAGE_A    54
#define WCL_API_POST_QUIT_MESSAGE     55
#define WCL_API_DEF_WINDOW_PROC_A     56
#define WCL_API_GET_DC                57
#define WCL_API_RELEASE_DC            58
#define WCL_API_CREATE_SOLID_BRUSH    59
#define WCL_API_DELETE_OBJECT         60
#define WCL_API_FILL_RECT             61
#define WCL_API_SET_PIXEL             62
#define WCL_API_TEXT_OUT_A            63
#define WCL_API_MAX                   64

struct wcl_image {
    uint64_t pml4;
    uint64_t entry;
    uint64_t sp;
    uint64_t brk;
    uint64_t gs_base;
    int personality;
    struct vma *vmas;
};

void wcl_init(void);
bool wcl_is_pe32plus(const uint8_t *data, uint64_t size);
int  wcl_load_pe(const char *path, const uint8_t *data, uint64_t size,
                 char *const argv[], int argc, struct wcl_image *out);
void wcl_syscall(struct regs *r);
