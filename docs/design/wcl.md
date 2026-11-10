# Windows Compatibility Layer (WCL) Architecture (`WP-306`)

## 1. Overview & Goals

The **LumOS Windows Compatibility Layer (WCL)** (`kernel/wcl/wcl.c`, `kernel/include/wcl.h`) enables 64-bit Windows PE32+ (`.exe`) executables to run directly as `PERS_WINDOWS` (`2`) user-mode processes alongside native LumOS (`PERS_MONIS`) and Linux (`PERS_LINUX`) processes without a virtual machine.

## 2. Process Personality & Execution Flow (`PERS_WINDOWS`)

1. **PE32+ Image Detection (`wcl_is_pe32plus`)**:
   - `load_image()` in `kernel/proc/proc.c` inspects the file header before the ELF check:
     - DOS Header (`IMAGE_DOS_HEADER`): `e_magic == 0x5A4D` (`"MZ"`) and valid `e_lfanew`.
     - NT Headers (`IMAGE_NT_HEADERS64`): `Signature == 0x00004550` (`"PE\0\0"`), `FileHeader.Machine == 0x8664` (`IMAGE_FILE_MACHINE_AMD64`), and `OptionalHeader.Magic == 0x020B` (`PE32+`).

2. **Address Space & Section Mapping (`wcl_load_pe`)**:
   - Maps the PE headers and each `IMAGE_SECTION_HEADER` (`.text`, `.rdata`, `.data`, `.pdata`, `.idata`, `.reloc`) at `ImageBase + VirtualAddress` (default `0x140000000`, relocated if below `0x400000` or above `USER_STACK_TOP`).
   - Applies 64-bit base relocations (`IMAGE_REL_BASED_DIR64 = 10`) when `ImageBase` is relocated.
   - Inserts VMAs for each mapped section so demand paging, `fork()`, and `/proc/self/maps` track the PE32+ segments cleanly.

3. **Windows x64 TEB & PEB Layout (`WCL_TEB_BASE = 0x7FFFD0000000`)**:
   - Allocates a 4 KiB page for the **Thread Environment Block (TEB)** and **Process Environment Block (PEB)** and sets `img->gs_base = WCL_TEB_BASE` (`MSR_KERNEL_GS_BASE`, swapped into `GS.base` by `swapgs` on return to ring 3):
     - `%gs:0x00` (`NtTib.ExceptionList`)
     - `%gs:0x08` (`NtTib.StackBase` = `USER_STACK_TOP`)
     - `%gs:0x10` (`NtTib.StackLimit` = `USER_STACK_TOP - USER_STACK_VMA_SIZE`)
     - `%gs:0x30` (`NtTib.Self` = `WCL_TEB_BASE`, used by `NtCurrentTeb()`)
     - `%gs:0x40` (`ClientId.UniqueProcess`) & `%gs:0x48` (`ClientId.UniqueThread`)
     - `%gs:0x60` (`ProcessEnvironmentBlock` = `WCL_TEB_BASE + 0x800`)
     - `%gs:0x68` (`LastErrorValue`, used by `GetLastError()` / `SetLastError()`)

4. **Built-in Win32 DLL Import Thunk Table (`WCL_THUNK_BASE = 0x7FFFE0000000`)**:
   - Walks `IMAGE_DIRECTORY_ENTRY_IMPORT` (`KERNEL32.dll`, `ntdll.dll`, `msvcrt.dll`, `ucrtbase.dll`, `USER32.dll`, `GDI32.dll`).
   - Resolves each Import Address Table (`FirstThunk`) entry to a 16-byte x86_64 syscall stub inside the WCL thunk page:
     ```nasm
     mov eax, <WCL_API_ID>   ; B8 imm32
     int 0x80                ; CD 80 -> wcl_syscall(struct regs *r)
     ret                     ; C3
     ```
   - Preserves the Microsoft x64 calling convention (`rcx`, `rdx`, `r8`, `r9`, 32-byte shadow space at `[rsp+8..rsp+32]`, 5th argument at `[rsp+40]`).

## 3. Supported Win32 / NT Base APIs (Stage 1)

| ID | DLL | Function | Behaviour |
|---|---|---|---|
| `1` | `KERNEL32.dll` | `ExitProcess(uExitCode)` | Terminates process with `uExitCode` via `task_exit()` |
| `2` | `KERNEL32.dll` | `GetStdHandle(nStdHandle)` | Maps `STD_INPUT_HANDLE (-10)` -> `0`, `STD_OUTPUT_HANDLE (-11)` -> `1`, `STD_ERROR_HANDLE (-12)` -> `2` |
| `3` | `KERNEL32.dll` | `WriteFile(hFile, lpBuf, nBytes, lpWritten, lpOvl)` | Writes to VFS handle, populates `*lpWritten`, returns `TRUE (1)` |
| `4` | `KERNEL32.dll` | `ReadFile(hFile, lpBuf, nBytes, lpRead, lpOvl)` | Reads from VFS handle, populates `*lpRead`, returns `TRUE (1)` |
| `5` | `KERNEL32.dll` | `CloseHandle(hObject)` | Closes VFS file descriptor (>2), returns `TRUE (1)` |
| `6` | `KERNEL32.dll` | `GetCurrentProcessId()` | Returns `current->tgid` |
| `7` | `KERNEL32.dll` | `GetCurrentThreadId()` | Returns `current->pid` |
| `8` | `KERNEL32.dll` | `GetTickCount64()` / `GetTickCount()` | Returns `timer_ticks()` (ms since boot) |
| `9` | `KERNEL32.dll` | `Sleep(dwMilliseconds)` | Sleeps for `dwMilliseconds` via `sleep_ms()` |
| `10` | `KERNEL32.dll` | `GetLastError()` | Reads `TEB->LastErrorValue` (`%gs:0x68`) |
| `11` | `KERNEL32.dll` | `SetLastError(dwErrCode)` | Writes `TEB->LastErrorValue` (`%gs:0x68`) |
| `12` | `KERNEL32.dll` | `VirtualAlloc(lpAddr, dwSize, flType, flProt)` | Allocates anonymous RW/RX VMA pages |
| `13` | `KERNEL32.dll` | `VirtualFree(lpAddr, dwSize, dwFreeType)` | Unmaps VMA range |
| `14` | `KERNEL32.dll` | `GetCommandLineA()` | Returns pointer to ANSI command line string in the TEB/PEB page |
| `15` | `KERNEL32.dll` | `GetModuleHandleA(lpModuleName)` | Returns `ImageBase` for `NULL`, or synthetic module handle |
| `16` | `KERNEL32.dll` | `GetProcAddress(hModule, lpProcName)` | Dynamically resolves exported function name to its WCL thunk address |
| `17` | `msvcrt.dll`   | `puts(str)` | Writes string + newline to stdout |

## 4. Roadmap (Stages 2–3)

- **Stage 2 (File System, Registry & Synchronization)**:
  - `CreateFileA/W`, `DeleteFileA/W`, `GetFileAttributesA/W` with backslash (`\`) -> forward-slash (`/`) and `C:\` -> `/` path translation.
  - In-memory Registry hive (`/home/.wcl_registry`) backing `RegOpenKeyEx`, `RegQueryValueEx`, `RegSetValueEx`.
  - `CreateThread`, `WaitForSingleObject`, `InitializeCriticalSection`, and `SRWLock` backed by LumOS `futex`.
- **Stage 3 (Win32 User32 / GDI32 Desktop Integration)**:
  - `RegisterClassEx`, `CreateWindowEx`, `PeekMessage`/`GetMessage`, `BeginPaint`/`EndPaint`, `StretchDIBits`/`BitBlt` bridged directly to LumOS Rail windows (`SYS_WIN_CREATE`, `SYS_WIN_EVENT`, `SYS_WIN_PRESENT`).
