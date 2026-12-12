/* Processes: creation, fork, exec (ELF loader), exit, wait, kill, sbrk. */
#include "sched.h"
#include "prof.h"
#include "mm.h"
#include "fs.h"
#include "lib.h"
#include "elf.h"
#include "drivers.h"
#include "tty.h"
#include "futex.h"
#include "../linux/linux_abi.h"
#include "linux.h"
#include "wcl.h"
#include <monis/tz.h>

void gui_process_exit(int pid);   /* gui.c (its header clashes with struct image) */

#define MAX_ARGS 128

static int next_pid = 1;

struct image {
    uint64_t pml4, entry, sp, brk, gs_base;
    int personality;
    struct vma *vmas;
};

/* Scan PT_NOTE payloads for the Monis identity note; its presence means
 * PERS_MONIS, its absence PERS_LINUX. */
static int scan_personality(const uint8_t *data, uint64_t size, const Elf64_Phdr *ph)
{
    if (ph->p_offset > size || ph->p_filesz > size - ph->p_offset)
        return PERS_LINUX;
    uint64_t off = 0, len = ph->p_filesz;
    while (off + sizeof(Elf64_Nhdr) <= len) {
        const Elf64_Nhdr *nh = (const Elf64_Nhdr *)(data + ph->p_offset + off);
        uint64_t namesz = ALIGN_UP(nh->n_namesz, 4), descsz = ALIGN_UP(nh->n_descsz, 4);
        uint64_t entry_len = sizeof(Elf64_Nhdr) + namesz + descsz;
        if (entry_len < sizeof(Elf64_Nhdr) || off + entry_len > len)
            break;
        if (nh->n_type == NOTE_MONIS_TYPE && nh->n_namesz == sizeof(NOTE_MONIS_NAME) &&
            memcmp(data + ph->p_offset + off + sizeof(Elf64_Nhdr), NOTE_MONIS_NAME,
                   sizeof(NOTE_MONIS_NAME)) == 0)
            return PERS_MONIS;
        off += entry_len;
    }
    return PERS_LINUX;
}

static const char *base_name(const char *path)
{
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

static struct task *task_alloc(const char *name)
{
    struct task *t = kzalloc(sizeof *t);
    if (!t)
        return NULL;
    t->kstack = kmalloc(KSTACK_SIZE);
    if (!t->kstack) {
        kfree(t);
        return NULL;
    }
    t->pid = next_pid++;
    t->pgid = t->pid;
    t->tgid = t->pid;            /* a fresh thread group of one; clone(CLONE_THREAD) overrides this */
    t->sigaltstack_flags = LINUX_SS_DISABLE;
    strlcpy(t->name, name, sizeof t->name);
    memcpy(task_fpu(t), fpu_default_state, FPU_STATE_SIZE);
    t->start_tick = timer_ticks();
    t->cpu_affinity = ~0ULL;
    t->rq_cpu = -1;
    t->on_rq = 0;

    /* A fresh kernel stack: trap frame on top, below it a context_switch frame
     * whose return address is isr_return, so the first switch "returns" to user mode. */
    t->tf = (struct regs *)(t->kstack + KSTACK_SIZE - sizeof(struct regs));
    memset(t->tf, 0, sizeof *t->tf);
    uint64_t *sp = (uint64_t *)t->tf;
    *--sp = (uint64_t)task_first_run;     /* WP-246: releases the BKL, then falls into isr_return */
    for (int i = 0; i < 6; i++)
        *--sp = 0;
    t->ksp = (uint64_t)sp;
    t->on_cpu = -1;
    t->last_cpu = -1;
    t->bkl_depth = 1;                    /* a new task is entered with the lock held, once */
    t->state = TASK_SLEEPING;
    return t;
}

static void task_free(struct task *t)
{
    sighand_unref(t->sighand);
    kfree(t->kstack);
    kfree(t);
}

static void task_rcu_cb(struct rcu_head *head)
{
    struct task *t = container_of(head, struct task, rcu);
    task_free(t);
}

static void task_link(struct task *t)
{
    struct task **pp = &task_list;
    while (*pp)
        pp = &(*pp)->next;
    t->next = NULL;
    rcu_assign_pointer(*pp, t);
}

static void task_unlink(struct task *t)
{
    for (struct task **pp = &task_list; *pp; pp = &(*pp)->next) {
        if (*pp == t) {
            rcu_assign_pointer(*pp, t->next);
            return;
        }
    }
}

/* Frees a TASK_DEAD thread (a non-leader thread that exited); called from
 * schedule() once it is safely off that thread's own kernel stack. */
void task_reap(struct task *t)
{
    rq_remove(t);
    task_unlink(t);
    call_rcu(&t->rcu, task_rcu_cb);
}

/* WP-313: Preemptible kernel thread creation */
struct task *kthread_create(int (*threadfn)(void *data), void *data, const char *name)
{
    struct task *t = kzalloc(sizeof *t);
    if (!t)
        return NULL;
    t->kstack = kmalloc(KSTACK_SIZE);
    if (!t->kstack) {
        kfree(t);
        return NULL;
    }
    t->pid = next_pid++;
    t->pgid = t->pid;
    t->tgid = t->pid;
    t->personality = PERS_MONIS;
    t->cpu_affinity = ~0ULL;
    t->sigaltstack_flags = LINUX_SS_DISABLE;
    strlcpy(t->name, name, sizeof t->name);
    memcpy(task_fpu(t), fpu_default_state, FPU_STATE_SIZE);
    t->start_tick = timer_ticks();
    t->mm = NULL;
    t->tf = NULL;

    uint64_t *sp = (uint64_t *)(t->kstack + KSTACK_SIZE);
    *--sp = (uint64_t)kthread_first_run; /* return address */
    *--sp = 0;                           /* rbp */
    *--sp = 0;                           /* rbx */
    *--sp = (uint64_t)threadfn;          /* r12 */
    *--sp = (uint64_t)data;              /* r13 */
    *--sp = 0;                           /* r14 */
    *--sp = 0;                           /* r15 */

    t->ksp = (uint64_t)sp;
    t->on_cpu = -1;
    t->last_cpu = 0;
    t->bkl_depth = 1;
    t->state = TASK_READY;
    t->rq_cpu = -1;
    t->on_rq = 0;

    task_link(t);
    rq_enqueue(0, t);
    sched_kick(t);
    kthreads_publish();
    return t;
}

/* Native Monis stack: argc, argv[0..argc-1], NULL, envp NULL; rsp 16-byte aligned. */
static uint64_t setup_monis_stack(char *const argv[], int argc)
{
    uint64_t sp = USER_STACK_TOP;
    uint64_t uargv[MAX_ARGS + 1];
    for (int i = argc - 1; i >= 0; i--) {
        size_t len = strlen(argv[i]) + 1;
        sp -= len;
        memcpy((void *)sp, argv[i], len);
        uargv[i] = sp;
    }
    uargv[argc] = 0;
    sp = ALIGN_DOWN(sp, 16);
    if ((argc + 3) & 1)
        sp -= 8;
    sp -= 8;
    *(uint64_t *)sp = 0;
    sp -= (uint64_t)(argc + 1) * 8;
    memcpy((void *)sp, uargv, (size_t)(argc + 1) * 8);
    sp -= 8;
    *(uint64_t *)sp = (uint64_t)argc;
    return sp;
}

#define LINUX_NENV 13   /* PATH, HOME, TERM + the Wayland session (WP-204) + TZ (WP-223) */
#define AUXV_MAX   22 /* entries below, plus the terminating AT_NULL pair */

/* Linux SysV ABI initial stack: argc, argv[], NULL, envp[], NULL, auxv[], AT_NULL,
 * then the strings/AT_RANDOM/AT_PLATFORM the pointers above refer to. 16-byte aligned.
 * `interp_base` is the PT_INTERP dynamic linker's load base (AT_BASE), 0 when the
 * binary has none; `execfn` is the path it was exec'd with (AT_EXECFN). */
static uint64_t setup_linux_stack(const Elf64_Ehdr *eh, uint64_t base, uint64_t phdr_vaddr,
                                   uint64_t interp_base, const char *execfn,
                                   char *const argv[], int argc, char *const cenvp[], int cenvc)
{
    char tzenv[TZ_NAME_MAX + 8], tzn[TZ_NAME_MAX];
    rtc_tz_name(tzn, sizeof tzn);
    ksnprintf(tzenv, sizeof tzenv, "TZ=:%s", tzn);
    const char *const denvp[LINUX_NENV] = { "PATH=/linux/bin:/bin", "HOME=/home", "TERM=linux",
        "WAYLAND_DISPLAY=wayland-0", "XDG_RUNTIME_DIR=/tmp/xdg", "GDK_BACKEND=wayland", "XDG_DATA_DIRS=/usr/share", "LANG=C.UTF-8",
        "GTK_CSD=0", "NO_AT_BRIDGE=1", "GSETTINGS_BACKEND=memory", "GTK_A11Y=none", tzenv };
    /* execve passes the caller's environment through (cenvp != NULL, possibly
     * empty); only processes spawned by Monis-native parents get the default. */
    char *const *envp = cenvp ? cenvp : (char *const *)denvp;
    const int nenv = cenvp ? cenvc : LINUX_NENV;
    uint64_t sp = USER_STACK_TOP;
    uint64_t uargv[MAX_ARGS + 1];
    uint64_t uenvp[LX_ENV_MAX + 1];

    for (int i = argc - 1; i >= 0; i--) {
        size_t len = strlen(argv[i]) + 1;
        sp -= len;
        memcpy((void *)sp, argv[i], len);
        uargv[i] = sp;
    }
    for (int i = nenv - 1; i >= 0; i--) {
        size_t len = strlen(envp[i]) + 1;
        sp -= len;
        memcpy((void *)sp, envp[i], len);
        uenvp[i] = sp;
    }
    uargv[argc] = 0;
    uenvp[nenv] = 0;

    static const char platform[] = "x86_64";
    sp -= sizeof platform;
    uint64_t at_platform = sp;
    memcpy((void *)sp, platform, sizeof platform);

    size_t execfn_len = strlen(execfn) + 1;
    sp -= execfn_len;
    uint64_t at_execfn = sp;
    memcpy((void *)sp, execfn, execfn_len);

    sp = ALIGN_DOWN(sp, 16);
    sp -= 16;
    uint64_t at_random = sp;
    for (int i = 0; i < 16; i++)
        ((uint8_t *)sp)[i] = (uint8_t)(timer_ticks() * 2654435761u + i * 97);

    uint64_t auxv[2 * AUXV_MAX];
    int n = 0;
#define AUX(t, v) do { auxv[n++] = (t); auxv[n++] = (uint64_t)(v); } while (0)
    AUX(LINUX_AT_PHDR, phdr_vaddr + eh->e_phoff);
    AUX(LINUX_AT_PHENT, eh->e_phentsize);
    AUX(LINUX_AT_PHNUM, eh->e_phnum);
    AUX(LINUX_AT_PAGESZ, PAGE_SIZE);
    AUX(LINUX_AT_BASE, interp_base);
    AUX(LINUX_AT_ENTRY, base + eh->e_entry);
    AUX(LINUX_AT_UID, 0);
    AUX(LINUX_AT_EUID, 0);
    AUX(LINUX_AT_GID, 0);
    AUX(LINUX_AT_EGID, 0);
    AUX(LINUX_AT_SECURE, 0);
    AUX(LINUX_AT_RANDOM, at_random);
    AUX(LINUX_AT_HWCAP, 0);
    AUX(LINUX_AT_CLKTCK, 100);
    AUX(LINUX_AT_PLATFORM, at_platform);
    AUX(LINUX_AT_EXECFN, at_execfn);
    AUX(LINUX_AT_HWCAP2, 0);
    AUX(LINUX_AT_MINSIGSTKSZ, 2048);
    if (vdso_base())
        AUX(33, vdso_base());                 /* AT_SYSINFO_EHDR (WP-247): glibc binds clock_gettime & co to the vDSO */
    AUX(LINUX_AT_NULL, 0);
#undef AUX

    /* Total pushed below sp so far must leave (argc+1 + LINUX_NENV+1 + n + 1[argc]) * 8
     * bytes 16-byte aligned at the final sp. */
    uint64_t below = (uint64_t)(1 + (argc + 1) + (nenv + 1)) * 8 + (uint64_t)n * 8;
    sp = ALIGN_DOWN(sp - below, 16) + below;   /* pre-align so sp after all pushes is 16-aligned */

    sp -= (uint64_t)n * 8;
    memcpy((void *)sp, auxv, (size_t)n * 8);
    sp -= 8;
    *(uint64_t *)sp = 0;                              /* envp NULL */
    sp -= (uint64_t)nenv * 8;
    memcpy((void *)sp, uenvp, (size_t)nenv * 8);
    sp -= 8;
    *(uint64_t *)sp = 0;                              /* argv NULL */
    sp -= (uint64_t)argc * 8;
    memcpy((void *)sp, uargv, (size_t)argc * 8);
    sp -= 8;
    *(uint64_t *)sp = (uint64_t)argc;
    return sp;
}

/* Maps every PT_LOAD segment of one ELF image (program or PT_INTERP
 * interpreter) into `pml4`/`scratch` at `base` + p_vaddr, eagerly copying
 * file contents and zeroing the .bss tail (WP-193 Stage 2 predates real
 * file-backed VMAs for the initial image; a later syscall mmap() of the
 * same file still gets proper file-backed VMAs). `limit` bounds every
 * mapped address from above (exclusive) so program and interpreter can
 * each be checked against their own placement window. */
static int map_elf_segments_eager(struct task *scratch, uint64_t pml4, const uint8_t *data, uint64_t size,
                             uint64_t base, const Elf64_Phdr *phdrs, int phnum, uint64_t limit,
                             uint64_t *top_out)
{
    uint64_t nx = vmm_nx(), top = 0;
    for (int i = 0; i < phnum; i++) {
        const Elf64_Phdr *ph = &phdrs[i];
        if (ph->p_type != PT_LOAD || ph->p_memsz == 0)
            continue;
        if (ph->p_vaddr > limit - base || base + ph->p_vaddr < 0x1000 ||
            base + ph->p_vaddr >= limit || ph->p_memsz > limit - (base + ph->p_vaddr) ||
            ph->p_filesz > ph->p_memsz || ph->p_offset > size || ph->p_filesz > size - ph->p_offset)
            return -ENOEXEC;
        uint64_t vaddr = base + ph->p_vaddr;
        uint64_t flags = PTE_U | PTE_W | ((ph->p_flags & PF_X) ? 0 : nx);
        for (uint64_t va = ALIGN_DOWN(vaddr, PAGE_SIZE); va < vaddr + ph->p_memsz; va += PAGE_SIZE) {
            uint64_t e = vmm_query(pml4, va);
            if (e) {
                if (!(flags & PTE_NX) && (e & PTE_NX))
                    vmm_map(pml4, va, e & PTE_ADDR, PTE_U | PTE_W);   /* shared page needs exec */
                continue;
            }
            uint64_t pa = pmm_alloc_zero();
            if (!pa || vmm_map(pml4, va, pa, flags) < 0) {
                if (pa)
                    pmm_free(pa);
                return -ENOMEM;
            }
        }
        memcpy((void *)vaddr, data + ph->p_offset, ph->p_filesz);
        memset((void *)(vaddr + ph->p_filesz), 0, ph->p_memsz - ph->p_filesz);
        top = MAX(top, vaddr + ph->p_memsz);

        uint32_t vprot = VMA_PROT_READ | VMA_PROT_WRITE | ((ph->p_flags & PF_X) ? VMA_PROT_EXEC : 0);
        uint64_t vstart = ALIGN_DOWN(vaddr, PAGE_SIZE), vend = ALIGN_UP(vaddr + ph->p_memsz, PAGE_SIZE);
        /* Adjacent PT_LOAD segments occasionally share a page-aligned boundary
         * page; every byte of every segment is already eagerly resident above,
         * so a small overlap here only affects mprotect/fork bookkeeping, not
         * correctness of the mapping itself - skip the insert rather than
         * corrupt the sorted list. */
        if (!vma_overlaps(scratch, vstart, vend) &&
            !vma_insert(scratch, vstart, vend, vprot, VMA_ANON, NULL, 0))
            return -ENOMEM;
    }
    *top_out = top;
    return 0;
}

/* WP-213: file-backed, lazily faulted PT_LOAD mapping. Pages that lie entirely
 * inside a segment's file contents become a MAP_PRIVATE VMA on the inode and are
 * served read-only from the shared page cache on first touch (writes COW). The
 * partial page at the file/.bss boundary is built here (file bytes + zero tail)
 * and the pure .bss pages are a lazily zero-filled anonymous VMA. Images whose
 * segments aren't page-congruent or share boundary pages use the eager path. */
static int map_elf_segments(struct task *scratch, uint64_t pml4, struct inode *ino, const uint8_t *data,
                             uint64_t size, uint64_t base, const Elf64_Phdr *phdrs, int phnum,
                             uint64_t limit, uint64_t *top_out)
{
    bool lazy = PAGECACHE_ON && ino != NULL;
    for (int i = 0; i < phnum && lazy; i++) {
        const Elf64_Phdr *a = &phdrs[i];
        if (a->p_type != PT_LOAD || a->p_memsz == 0)
            continue;
        if (a->p_vaddr > limit - base || base + a->p_vaddr >= limit || a->p_memsz > limit - (base + a->p_vaddr) ||
            ((a->p_vaddr ^ a->p_offset) & (PAGE_SIZE - 1))) {
            lazy = false;
            break;
        }
        uint64_t as = ALIGN_DOWN(a->p_vaddr, PAGE_SIZE), ae = ALIGN_UP(a->p_vaddr + a->p_memsz, PAGE_SIZE);
        for (int j = 0; j < i; j++) {
            const Elf64_Phdr *b = &phdrs[j];
            if (b->p_type != PT_LOAD || b->p_memsz == 0)
                continue;
            uint64_t bs = ALIGN_DOWN(b->p_vaddr, PAGE_SIZE), be = ALIGN_UP(b->p_vaddr + b->p_memsz, PAGE_SIZE);
            if (as < be && bs < ae)
                lazy = false;
        }
    }
    if (!lazy)
        return map_elf_segments_eager(scratch, pml4, data, size, base, phdrs, phnum, limit, top_out);

    uint64_t nx = vmm_nx(), top = 0;
    for (int i = 0; i < phnum; i++) {
        const Elf64_Phdr *ph = &phdrs[i];
        if (ph->p_type != PT_LOAD || ph->p_memsz == 0)
            continue;
        if (base + ph->p_vaddr < 0x1000 || ph->p_filesz > ph->p_memsz || ph->p_offset > size ||
            ph->p_filesz > size - ph->p_offset)
            return -ENOEXEC;
        uint64_t vaddr = base + ph->p_vaddr, fileend = vaddr + ph->p_filesz;
        uint64_t vstart = ALIGN_DOWN(vaddr, PAGE_SIZE), vend = ALIGN_UP(vaddr + ph->p_memsz, PAGE_SIZE);
        bool wr = (ph->p_flags & PF_W) != 0;
        uint32_t vprot = VMA_PROT_READ | (wr ? VMA_PROT_WRITE : 0) | ((ph->p_flags & PF_X) ? VMA_PROT_EXEC : 0);
        uint64_t fend = (!wr && ph->p_memsz == ph->p_filesz) ? ALIGN_UP(fileend, PAGE_SIZE)
                                                             : ALIGN_DOWN(fileend, PAGE_SIZE);
        if (fend < vstart)
            fend = vstart;
        if (fend > vend)
            fend = vend;
        if (fend > vstart &&
            !vma_insert(scratch, vstart, fend, vprot, VMA_FILE, ino, ALIGN_DOWN(ph->p_offset, PAGE_SIZE)))
            return -ENOMEM;
        if (vend > fend) {
            if (!vma_insert(scratch, fend, vend, vprot, VMA_ANON, NULL, 0))
                return -ENOMEM;
            if (fileend > fend) {                     /* boundary page: file bytes + zero tail */
                uint64_t from = MAX(fend, vaddr);
                uint64_t pa = pmm_alloc_zero();
                if (!pa)
                    return -ENOMEM;
                memcpy((uint8_t *)P2V(pa) + (from - fend), data + ph->p_offset + (from - vaddr), fileend - from);
                uint64_t bits = PTE_U | (wr ? PTE_W : 0) | ((ph->p_flags & PF_X) ? 0 : nx);
                if (vmm_map(pml4, fend, pa, bits) < 0) {
                    pmm_free(pa);
                    return -ENOMEM;
                }
            }
        }
        top = MAX(top, vaddr + ph->p_memsz);
    }
    *top_out = top;
    return 0;
}

/* Looks up `path` through the Linux sysroot overlay (WP-201 step 1): tries
 * "/linux"+path first when applicable, else the plain path. Used for the
 * PT_INTERP interpreter path, which is itself an absolute path (e.g.
 * "/lib64/ld-linux-x86-64.so.2") that must resolve the same way a Linux
 * syscall would resolve it. */
static struct inode *load_overlay_lookup(const char *path, int *err)
{
    char ov[PATH_MAX];
    if (linux_overlay_path(path, ov, sizeof ov)) {
        struct inode *ino = vfs_lookup(ov, err);
        if (ino)
            return ino;
    }
    return vfs_lookup(path, err);
}

static int img_depth;   /* #! recursion guard (loads are serialised by the caller) */
/* Build a new address space containing the ELF program at `path` with argv on its stack. */
static int load_image(const char *path, char *const argv[], int argc, char *const envp[], int envc, struct image *img)
{
    int err = 0;
    struct inode *ino = vfs_lookup(path, &err);
    if (!ino)
        return err;
    if (S_ISDIR(ino->mode))
        return -EISDIR;
    if (!S_ISREG(ino->mode))
        return -EACCES;

    if (ino->lz && inode_materialize(ino) < 0)
        return -ENOMEM;
    const uint8_t *data = ino->data;
    uint64_t size = ino->size;
    /* "#!interpreter [arg]": run the interpreter with the script path as its argument
     * (one level only; the interpreter itself must be an ELF). */
    if (size > 2 && data[0] == '#' && data[1] == '!') {
        char line[200], *interp, *opt = NULL;
        uint64_t n = 0;
        while (n + 2 < size && n < sizeof line - 1 && data[2 + n] != '\n') {
            line[n] = (char)data[2 + n];
            n++;
        }
        line[n] = 0;
        interp = line;
        while (*interp == ' ' || *interp == '\t')
            interp++;
        char *sp = interp;
        while (*sp && *sp != ' ' && *sp != '\t')
            sp++;
        if (*sp) {
            *sp++ = 0;
            while (*sp == ' ' || *sp == '\t')
                sp++;
            if (*sp) {
                opt = sp;
                char *e = sp + strlen(sp);
                while (e > sp && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r'))
                    *--e = 0;
            }
        }
        if (!*interp || img_depth)
            return -ENOEXEC;
        char *nargv[MAX_ARGS + 1];
        int nargc = 0;
        nargv[nargc++] = interp;
        if (opt)
            nargv[nargc++] = opt;
        nargv[nargc++] = (char *)path;
        for (int i = 1; i < argc && nargc < MAX_ARGS; i++)
            nargv[nargc++] = argv[i];
        nargv[nargc] = NULL;
        img_depth++;
        int r = load_image(interp, nargv, nargc, envp, envc, img);
        img_depth--;
        return r;
    }
    if (wcl_is_pe32plus(data, size)) {
        struct wcl_image wimg = {0};
        int r = wcl_load_pe(path, data, size, argv, argc, &wimg);
        if (r == 0) {
            img->pml4 = wimg.pml4;
            img->entry = wimg.entry;
            img->sp = wimg.sp;
            img->brk = wimg.brk;
            img->gs_base = wimg.gs_base;
            img->personality = wimg.personality;
            img->vmas = wimg.vmas;
        }
        return r;
    }
    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)data;
    if (size < sizeof *eh || memcmp(eh->e_ident, "\x7f" "ELF", 4) != 0 ||
        eh->e_ident[4] != ELFCLASS64 || eh->e_ident[5] != ELFDATA2LSB ||
        (eh->e_type != ET_EXEC && eh->e_type != ET_DYN) || eh->e_machine != EM_X86_64 ||
        eh->e_phentsize != sizeof(Elf64_Phdr) || eh->e_phnum == 0 || eh->e_phnum > 32 ||
        eh->e_phoff > size || (uint64_t)eh->e_phnum * sizeof(Elf64_Phdr) > size - eh->e_phoff)
        return -ENOEXEC;

    /* ET_DYN (static-pie, or any PIE with PT_INTERP) loads at a fixed base,
     * same as ET_EXEC. PT_INTERP means a dynamic linker (ET_DYN) is loaded
     * separately at a high base just below LINUX_MMAP_TOP (WP-201 step 2). */
    const uint64_t base = (eh->e_type == ET_DYN) ? 0x400000 : 0;
    int personality = PERS_LINUX;
    uint64_t ehdr_vaddr = 0;   /* p_vaddr of the PT_LOAD segment covering file offset 0 */
    const Elf64_Phdr *phdrs0 = (const Elf64_Phdr *)(data + eh->e_phoff);
    const Elf64_Phdr *interp_ph = NULL;
    for (int i = 0; i < eh->e_phnum; i++) {
        if (phdrs0[i].p_type == PT_INTERP)
            interp_ph = &phdrs0[i];
        if (phdrs0[i].p_type == PT_NOTE)
            personality = scan_personality(data, size, &phdrs0[i]);
        if (phdrs0[i].p_type == PT_LOAD && phdrs0[i].p_offset == 0)
            ehdr_vaddr = phdrs0[i].p_vaddr;
    }
    /* PT_INTERP is a Linux-only concept; Monis binaries never carry one. */
    if (interp_ph && personality != PERS_LINUX)
        return -ENOEXEC;

    /* Read + validate the interpreter path string now, before touching any
     * address space, so a bad PT_INTERP fails cleanly with -ENOEXEC. */
    char interp_path[PATH_MAX];
    if (interp_ph) {
        if (interp_ph->p_filesz == 0 || interp_ph->p_filesz > sizeof interp_path ||
            interp_ph->p_offset > size || interp_ph->p_filesz > size - interp_ph->p_offset ||
            data[interp_ph->p_offset + interp_ph->p_filesz - 1] != '\0')
            return -ENOEXEC;
        memcpy(interp_path, data + interp_ph->p_offset, interp_ph->p_filesz);
    }

    /* The scratch task is ~7 KB: on the 16 KB kernel stack it overflowed into the neighbouring heap object when a
     * "#!" script was exec'd (two nested load_image frames plus the execve syscall's path buffers), so it lives on the heap. */
    struct task *sc = kzalloc(sizeof *sc);
    if (!sc)
        return -ENOMEM;
    uint64_t pml4 = vmm_new_space();
    if (!pml4) {
        kfree(sc);
        return -ENOMEM;
    }
    uint64_t saved_cr3 = vmm_current();
    write_cr3(pml4);                     /* copy straight into the new space */

    /* VMAs are built on a scratch task (no struct task exists for this image
     * yet) and handed to the caller in img->vmas. */
    struct mm scratch_mm = {0};
    scratch_mm.pml4 = pml4;
    sc->mm = &scratch_mm;

    const uint64_t stack_base = USER_STACK_TOP - USER_STACK_VMA_SIZE;
    const uint64_t limit = stack_base;
    uint64_t top = 0;
    err = map_elf_segments(sc, pml4, ino, data, size, base, phdrs0, eh->e_phnum, limit, &top);
    if (err)
        goto fail;
    if (!top || base + eh->e_entry < 0x1000 || base + eh->e_entry >= top) {
        err = -ENOEXEC;
        goto fail;
    }

    /* Load the interpreter (always ET_DYN) at a high base just below
     * LINUX_MMAP_TOP, page-aligned, leaving the top-down mmap search
     * (kernel/linux/linux_syscall.c: do_mmap) to skip it via the normal
     * VMA-overlap check exactly like it skips any other mapping. */
    uint64_t interp_base = 0, ientry = base + eh->e_entry;
    if (interp_ph) {
        struct inode *iino = load_overlay_lookup(interp_path, &err);
        if (!iino) goto fail;
        if (!S_ISREG(iino->mode)) { err = -EACCES; goto fail; }
        if (iino->lz && inode_materialize(iino) < 0) { err = -ENOMEM; goto fail; }
        const uint8_t *idata = iino->data;
        uint64_t isize = iino->size;
        const Elf64_Ehdr *ieh = (const Elf64_Ehdr *)idata;
        if (isize < sizeof *ieh || memcmp(ieh->e_ident, "\x7f" "ELF", 4) != 0 ||
            ieh->e_ident[4] != ELFCLASS64 || ieh->e_ident[5] != ELFDATA2LSB ||
            ieh->e_type != ET_DYN || ieh->e_machine != EM_X86_64 ||
            ieh->e_phentsize != sizeof(Elf64_Phdr) || ieh->e_phnum == 0 || ieh->e_phnum > 32 ||
            ieh->e_phoff > isize || (uint64_t)ieh->e_phnum * sizeof(Elf64_Phdr) > isize - ieh->e_phoff) {
            err = -ENOEXEC;
            goto fail;
        }
        const Elf64_Phdr *iphdrs = (const Elf64_Phdr *)(idata + ieh->e_phoff);
        uint64_t imax = 0;
        for (int i = 0; i < ieh->e_phnum; i++)
            if (iphdrs[i].p_type == PT_LOAD)
                imax = MAX(imax, iphdrs[i].p_vaddr + iphdrs[i].p_memsz);
        if (!imax || imax > LINUX_MMAP_TOP) {
            err = -ENOEXEC;
            goto fail;
        }
        interp_base = ALIGN_DOWN(LINUX_MMAP_TOP - imax, PAGE_SIZE);
        uint64_t itop = 0;
        err = map_elf_segments(sc, pml4, iino, idata, isize, interp_base, iphdrs, ieh->e_phnum,
                                LINUX_MMAP_TOP, &itop);
        if (err)
            goto fail;
        if (!itop || interp_base + ieh->e_entry < interp_base || interp_base + ieh->e_entry >= itop) {
            err = -ENOEXEC;
            goto fail;
        }
        ientry = interp_base + ieh->e_entry;
    }

    if (!vma_insert(sc, stack_base, USER_STACK_TOP, VMA_PROT_READ | VMA_PROT_WRITE,
                     VMA_STACK, NULL, 0)) {
        err = -ENOMEM;
        goto fail;
    }
    if (personality == PERS_LINUX && vdso_map(sc) < 0) {     /* WP-247: vDSO + vvar pages */
        err = -ENOMEM;
        goto fail;
    }
    /* Eagerly pre-fault only the top of the stack VMA (enough for the initial
     * argv/envp/auxv setup below); the rest of the 8 MiB is demand-paged. */
    uint64_t nx = vmm_nx();
    for (uint64_t va = USER_STACK_TOP - USER_STACK_SIZE; va < USER_STACK_TOP; va += PAGE_SIZE) {
        uint64_t pa = pmm_alloc_zero();
        if (!pa || vmm_map(pml4, va, pa, PTE_U | PTE_W | nx) < 0) {
            if (pa)
                pmm_free(pa);
            err = -ENOMEM;
            goto fail;
        }
    }

    uint64_t sp;
    if (personality == PERS_LINUX)
        sp = setup_linux_stack(eh, base, base + ehdr_vaddr, interp_base, path, argv, argc, envp, envc);
    else
        sp = setup_monis_stack(argv, argc);

    write_cr3(saved_cr3);
    img->pml4 = pml4;
    img->entry = ientry;
    img->sp = sp;
    img->brk = ALIGN_UP(top, PAGE_SIZE);
    img->gs_base = 0;
    img->personality = personality;
    img->vmas = scratch_mm.vmas;
    kfree(sc);
    return 0;

fail:
    write_cr3(saved_cr3);
    vma_free_all(sc);
    vmm_free_space(pml4);
    kfree(sc);
    return err;
}

static void set_user_entry(struct regs *tf, const struct image *img)
{
    memset(tf, 0, sizeof *tf);
    tf->rip = img->entry;
    tf->rsp = img->sp;
    tf->rcx = (img->personality == PERS_WINDOWS) ? (WCL_TEB_BASE + 0xC00) : 0;
    tf->cs = USER_CS;
    tf->ss = USER_DS;
    tf->rflags = 0x202;                  /* IF set */
}

/* Start a brand-new process on a terminal (init and the programs of GUI windows). */
int proc_spawn(const char *path, char *const argv[], int argc, struct tty *tty, int ppid)
{
    struct task *t = task_alloc(base_name(path));
    if (!t)
        return -ENOMEM;
    struct image img;
    int err = load_image(path, argv, argc, NULL, 0, &img);
    if (err) {
        task_free(t);
        return err;
    }
    t->mm = mm_new_with(img.pml4, img.vmas, img.brk);
    if (!t->mm) {
        vmm_free_space(img.pml4);
        task_free(t);
        return -ENOMEM;
    }
    t->personality = img.personality;
    t->gs_base = img.gs_base;
    t->ppid = ppid;
    t->tty = tty;
    t->fs = fs_new(vfs_root());
    t->files = files_new();
    if (!t->fs || !t->files) {
        mm_unref(t);
        fs_unref(t->fs);
        files_unref(t->files);
        task_free(t);
        return -ENOMEM;
    }
    struct file *con = vfs_open("/dev/tty", O_RDWR, &err);
    if (con) {
        t->files->fds[0] = con;
        t->files->fds[1] = file_dup(con);
        t->files->fds[2] = file_dup(con);
    }
    if (t->personality == PERS_LINUX)
        t->sighand = sighand_new();
    set_user_entry(t->tf, &img);
    task_link(t);
    sched_wake_task(t);
    return t->pid;
}

int proc_fork(void)
{
    struct task *p = current;
    struct task *c = task_alloc(p->name);
    if (!c)
        return -ENOMEM;
    if (!mm_fork(c, p)) {
        task_free(c);
        return -ENOMEM;
    }
    c->ppid = p->pid;
    c->pgid = p->pgid;
    c->tty = p->tty;
    c->personality = p->personality;     /* fork keeps the personality and fs_base */
    c->cpu_affinity = p->cpu_affinity;
    c->fs_base = p->fs_base;
    c->gs_base = p->gs_base;
    c->fs = fs_fork(p->fs);
    c->files = files_fork(p->files);
    if (!c->fs || !c->files) {
        mm_unref(c);
        fs_unref(c->fs);
        files_unref(c->files);
        task_free(c);
        return -ENOMEM;
    }
    fpu_save(task_fpu(c));                    /* the parent's live FPU state */
    *c->tf = *p->tf;
    c->tf->rax = 0;                      /* fork() returns 0 in the child */
    if (p->sighand) {
        /* fork(2): the disposition table and blocked mask are copied, never
         * shared, and pending signals are not inherited (WP-200). */
        c->sighand = sighand_new();
        if (c->sighand)
            memcpy(c->sighand->action, p->sighand->action, sizeof p->sighand->action);
        c->sig_blocked = p->sig_blocked;
        c->sigaltstack_sp = p->sigaltstack_sp;
        c->sigaltstack_size = p->sigaltstack_size;
        c->sigaltstack_flags = p->sigaltstack_flags;
    }
    task_link(c);
    sched_wake_task(c);
    return c->pid;
}

/* clone(2): the glibc/musl pthread_create set (CLONE_VM|FS|FILES|SIGHAND|
 * THREAD|SYSVSEM|SETTLS|PARENT_SETTID|CHILD_CLEARTID) and the fork/vfork-like
 * case (only CSIGNAL, 0 or SIGCHLD). CLONE_VFORK|CLONE_VM (posix_spawn) makes
 * the parent block until the child execs or exits - sharing an mm without
 * that would let both run on it concurrently and corrupt it (WP-195). */
#define CLONE_THREAD_MASK (LINUX_CLONE_VM | LINUX_CLONE_FS | LINUX_CLONE_FILES | \
                            LINUX_CLONE_SIGHAND | LINUX_CLONE_THREAD | LINUX_CLONE_SYSVSEM)
#define CLONE_SUPPORTED (LINUX_CSIGNAL | CLONE_THREAD_MASK | LINUX_CLONE_VFORK | \
                          LINUX_CLONE_SETTLS | LINUX_CLONE_PARENT_SETTID | \
                          LINUX_CLONE_CHILD_CLEARTID | LINUX_CLONE_CHILD_SETTID)

static void log_bad_clone(uint64_t flags)
{
    static bool logged;
    if (!logged) {
        logged = true;
        kprintf("linux: clone(0x%llx) rejected: unsupported flag combination\n",
                (unsigned long long)flags);
    }
}

int proc_clone(uint64_t flags, uint64_t newsp, uint64_t parent_tidptr, uint64_t child_tidptr, uint64_t tls)
{
    struct task *p = current;
    bool is_thread = flags & LINUX_CLONE_THREAD;
    int sig = (int)(flags & LINUX_CSIGNAL);

    if (flags & ~(uint64_t)CLONE_SUPPORTED) {
        log_bad_clone(flags);
        return -EINVAL;
    }
    bool is_vfork_vm = !is_thread && (flags & (LINUX_CLONE_VM | LINUX_CLONE_VFORK)) ==
                                      (LINUX_CLONE_VM | LINUX_CLONE_VFORK);

    if (is_thread) {
        if ((flags & CLONE_THREAD_MASK) != CLONE_THREAD_MASK) {
            log_bad_clone(flags);
            return -EINVAL;
        }
    } else if (is_vfork_vm) {
        /* posix_spawn's legacy-clone(2) fallback once clone3 -> -ENOSYS:
         * CLONE_VM|CLONE_VFORK, no FS/FILES/SIGHAND sharing (WP-195). */
        if (flags & (LINUX_CLONE_FS | LINUX_CLONE_FILES | LINUX_CLONE_SIGHAND)) {
            log_bad_clone(flags);
            return -EINVAL;
        }
        if (sig != 0 && sig != LINUX_SIGCHLD) {
            log_bad_clone(flags);
            return -EINVAL;
        }
    } else {
        if (flags & (LINUX_CLONE_VM | LINUX_CLONE_FS | LINUX_CLONE_FILES | LINUX_CLONE_SIGHAND)) {
            log_bad_clone(flags);
            return -EINVAL;         /* only the two combos above may share these */
        }
        if (sig != 0 && sig != LINUX_SIGCHLD) {
            log_bad_clone(flags);
            return -EINVAL;
        }
    }

    struct task *c = task_alloc(p->name);
    if (!c)
        return -ENOMEM;

    if (flags & LINUX_CLONE_VM) {
        c->mm = p->mm;
        mm_ref(p->mm);
    } else if (!mm_fork(c, p)) {
        task_free(c);
        return -ENOMEM;
    }
    if (flags & LINUX_CLONE_FILES) {
        c->files = p->files;
        files_ref(p->files);
    } else {
        c->files = files_fork(p->files);
    }
    if (flags & LINUX_CLONE_FS) {
        c->fs = p->fs;
        fs_ref(p->fs);
    } else {
        c->fs = fs_fork(p->fs);
    }
    if (!c->files || !c->fs) {
        mm_unref(c);
        files_unref(c->files);
        fs_unref(c->fs);
        task_free(c);
        return -ENOMEM;
    }

    c->ppid = p->pid;
    c->pgid = p->pgid;
    c->tgid = is_thread ? p->tgid : c->pid;
    c->tty = p->tty;
    c->personality = p->personality;
    c->fs_base = (flags & LINUX_CLONE_SETTLS) ? tls : p->fs_base;
    c->gs_base = p->gs_base;

    fpu_save(task_fpu(c));                    /* the parent's live FPU state */
    *c->tf = *p->tf;
    c->tf->rax = 0;                      /* clone() returns 0 in the child */
    if (newsp)
        c->tf->rsp = newsp;

    if (p->sighand) {
        if (is_thread) {
            /* CLONE_THREAD requires CLONE_SIGHAND (enforced above): the whole
             * group shares one disposition table; each thread keeps its own
             * blocked mask and altstack (WP-200). */
            c->sighand = p->sighand;
            sighand_ref(p->sighand);
            c->sig_blocked = p->sig_blocked;
        } else {
            c->sighand = sighand_new();
            if (c->sighand)
                memcpy(c->sighand->action, p->sighand->action, sizeof p->sighand->action);
            c->sig_blocked = p->sig_blocked;
            c->sigaltstack_sp = p->sigaltstack_sp;
            c->sigaltstack_size = p->sigaltstack_size;
            c->sigaltstack_flags = p->sigaltstack_flags;
        }
    }

    if ((flags & LINUX_CLONE_PARENT_SETTID) && vmm_user_ok(p->mm->pml4, parent_tidptr, 4, true))
        *(int *)parent_tidptr = c->pid;
    if ((flags & LINUX_CLONE_CHILD_SETTID) && (flags & LINUX_CLONE_VM) &&
        vmm_user_ok(p->mm->pml4, child_tidptr, 4, true))
        *(int *)child_tidptr = c->pid;
    if (flags & LINUX_CLONE_CHILD_CLEARTID)
        c->clear_child_tid = child_tidptr;

    c->cpu_affinity = p->cpu_affinity;
    task_link(c);
    sched_wake_task(c);

    /* CLONE_VFORK: block until the child wakes us (proc_exec on a successful
     * execve, or task_exit) - see the wakeup(current) calls there. */
    if (flags & LINUX_CLONE_VFORK)
        sleep_on(c);

    return c->pid;
}

int proc_exec(const char *path, char *const argv[], int argc, char *const envp[], int envc)
{
    struct image img;
    int err = load_image(path, argv, argc, envp, envc, &img);
    if (err)
        return err;
    write_cr3(img.pml4);
    mm_cpu_leave(current->mm);
    mm_unref(current);                   /* frees the old space, or drops a CLONE_VM share */
    current->mm = mm_new_with(img.pml4, img.vmas, img.brk);
    mm_cpu_enter(current->mm);
    current->personality = img.personality;
    /* execve(2): caught handlers reset to SIG_DFL, the blocked mask and
     * sigaltstack survive, pending signals are dropped (WP-200). */
    sighand_unref(current->sighand);
    current->sighand = (img.personality == PERS_LINUX) ? sighand_new() : NULL;
    current->sig_pending = 0;
    current->on_sigaltstack = false;
    current->fs_base = 0;                /* exec resets fs_base; MSR takes effect now, not at
                                           * the next context switch, since we're still `current` */
    wrmsr(0xC0000100, 0);
    current->gs_base = img.gs_base;
    wrmsr(0xC0000102, img.gs_base);      /* user GS base lives in KERNEL_GS_BASE (WP-244 / WP-306 WCL TEB) */
    strlcpy(current->name, base_name(path), sizeof current->name);
    strlcpy(current->exe, path, sizeof current->exe);
    prof_exec(base_name(path), current->pid);
    if (strrchr(path, '/') && !strcmp(strrchr(path, '/') + 1, "firefox"))
        kprintf("EXEC: %s at %lu ms\n", path, (unsigned long)timer_ticks());   /* WP-226: time to first window */
    if (img.personality == PERS_LINUX && argc > 1)
        kprintf("lxexec: pid %d %s (argc=%d) %.48s %.48s\n", current->pid, path, argc,
                argv[1], argc > 2 ? argv[2] : "");
    set_user_entry(current->tf, &img);
    memcpy(task_fpu(current), fpu_default_state, FPU_STATE_SIZE);
    fpu_restore(task_fpu(current));
    /* Wakes a CLONE_VFORK parent blocked in sleep_on(this task) (proc_clone);
     * a no-op unless one actually is (WP-195). */
    wakeup(current);
    return 0;
}

void task_exit(int code)
{
    struct task *t = current;
    if (t->pid == 1)
        panic("init exited (status %d)", code);
    if (t->personality == PERS_LINUX && t->pid == t->tgid)
        lx_lock_release(t->tgid);
    if (t->personality == PERS_LINUX && t->pid == t->tgid)
        kprintf("linux: pid %d (%s) exited with status 0x%x\n", t->pid, t->name, (unsigned)code);
    /* Wakes a CLONE_VFORK parent blocked in sleep_on(this task) (proc_clone),
     * in case this thread exits without ever exec'ing; a no-op otherwise. */
    wakeup(t);
    tty_task_exit(t);
    gui_process_exit(t->pid);

    if (t->clear_child_tid && t->mm) {
        /* set_tid_address()/CLONE_CHILD_CLEARTID: wake a pthread_join()
         * blocked on this slot via futex (WP-195). Must run before mm_unref
         * below, while t->mm (and the mapping) is still guaranteed alive. */
        if (vmm_user_ok(t->mm->pml4, t->clear_child_tid, 4, true))
            *(int *)t->clear_child_tid = 0;
        if (!futex_wake(t->clear_child_tid, 1, LINUX_FUTEX_BITSET_MATCH_ANY, false))
            futex_wake(t->clear_child_tid, 1, LINUX_FUTEX_BITSET_MATCH_ANY, true);
    }

    files_unref(t->files);
    t->files = NULL;
    fs_unref(t->fs);
    t->fs = NULL;
    if (t->mm) {
        write_cr3(kernel_pml4);
        mm_cpu_leave(t->mm);
        mm_unref(t);
    }

    if (t->pid != t->tgid) {
        /* Children this thread forked belong to the process, not to the thread: hand them to the group
         * leader (while it lives), so a later wait4/waitid from any thread still finds them and their
         * exit still raises SIGCHLD. Qt starts child processes from worker threads. */
        struct task *lead = task_find(t->tgid);
        if (lead && lead != t && lead->state != TASK_ZOMBIE && lead->state != TASK_DEAD) {
            for (struct task *c = task_list; c; c = c->next)
                if (c->ppid == t->pid && c != t)
                    c->ppid = t->tgid;
            wakeup(lead);
        }
        /* A non-leader thread exiting via exit(2): Linux never reports this
         * to the parent's wait4 (WP-195, Stage 3) - proc_waitpid only ever
         * considers pid==tgid. It self-reaps via schedule()'s reap_pending
         * once execution has moved off this task's own kernel stack. */
        t->state = TASK_DEAD;
        schedule();
        panic("dead thread %d was scheduled", t->pid);
    }

    struct task *init = task_find(1);
    for (struct task *c = task_list; c; c = c->next) {
        if (c->ppid == t->pid && c != t) {
            c->ppid = 1;
            if (c->state == TASK_ZOMBIE && init)
                wakeup(init);
        }
    }

    t->exit_code = code & 0xFF;
    t->state = TASK_ZOMBIE;
    struct task *parent = task_find(t->ppid);
    if (parent) {
        if (parent->personality == PERS_LINUX && parent->sighand) {
            struct minimal_siginfo si = { .pid = t->pid,
                .status = t->exit_signaled ? t->exit_code : (t->exit_code << 8) };
            signal_send_process(parent->tgid, LINUX_SIGCHLD, &si);
        }
        wakeup(parent);
        /* a thread other than the forking one may be the one blocked in wait4/waitid */
        for (struct task *p = task_list; p; p = p->next)
            if (p != parent && p->tgid == parent->tgid)
                wakeup(p);
    }
    schedule();
    panic("zombie task %d was scheduled", t->pid);
}

/* Real WIFSIGNALED exit for PERS_LINUX tasks: `code` = sig | (core ? 0x80 : 0),
 * not the PERS_MONIS 128+sig convention (WP-200). */
NORETURN void task_exit_signaled(int sig, bool core)
{
    current->exit_signaled = true;
    task_exit(sig | (core ? 0x80 : 0));
}

/* exit_group(2): kills every other thread in the calling task's group (they
 * die on their next return to user mode / wake, via task_exit's TASK_DEAD
 * path above), then exits the calling thread itself. If the caller is the
 * thread-group leader its zombie/exit status becomes visible to wait4 as
 * soon as task_exit() below runs - the other threads were never visible to
 * wait4 in the first place (WP-195). */
NORETURN void proc_exit_group(int code)
{
    struct task *t = current;
    for (struct task *o = task_list; o; o = o->next) {
        if (o != t && o->tgid == t->tgid && o->state != TASK_ZOMBIE && o->state != TASK_DEAD) {
            o->killed = true;
            o->kill_code = code;
            if (o->state == TASK_SLEEPING)
                sched_wake_task(o);
        }
    }
    sched_request();
    task_exit(code);
}

/* Linux: wait4/waitid report the children of every thread in the caller's process (unless __WNOTHREAD).
 * The parent link here is the forking thread's tid, so match on the parent's thread group. Without this a
 * SIGCHLD handler that ran on another thread than the one that spawned the child found "no children" and
 * Qt's QProcess never learned that the child exited (Prism's Java check hung until its timeout). */
static bool child_of_group(const struct task *c, const struct task *cur)
{
    if (c->ppid == cur->pid)
        return true;
    for (const struct task *p = task_list; p; p = p->next)
        if (p->pid == c->ppid)
            return p->tgid == cur->tgid;
    return false;
}

int proc_waitpid(int pid, int *ustatus, int options)
{
    for (;;) {
        bool have_child = false;
        for (struct task *t = task_list; t; t = t->next) {
            if (t == current || t->pid == 0 || t->pid != t->tgid || !child_of_group(t, current))
                continue;
            if (t->pid != t->tgid)
                continue;          /* threads are never reported to the parent's wait (WP-195) */
            if (pid > 0 && t->pid != pid)
                continue;
            have_child = true;
            if (t->state == TASK_ZOMBIE && t->on_cpu < 0) {
                int cpid = t->pid, code = t->exit_code;
                bool signaled = t->exit_signaled;
                if (!(options & 0x01000000)) {      /* WNOWAIT (waitid): report it but leave the zombie for the real wait */
                    rq_remove(t);
                    task_unlink(t);
                    call_rcu(&t->rcu, task_rcu_cb);
                }
                if (ustatus)
                    *ustatus = signaled ? code : (code << 8);
                return cpid;
            }
        }
        if (!have_child)
            return -ECHILD;
        if (options & WNOHANG)
            return 0;
        if (current->killed)
            return -EINTR;
        if (signal_check_interrupt())
            return -EINTR;
        sleep_on(current);
    }
}

/* kill(2): `sig` is the raw POSIX signal number (0-64), never the PERS_MONIS
 * 128+sig exit-code convention. Targets every thread in pid's thread group,
 * not just its leader task (WP-195, Stage 3). PERS_MONIS targets keep the
 * plain task->killed/kill_code force-kill (WP-200): those tasks have no
 * handlers, so "deliver the default action" and "kill it now" coincide. */
int proc_kill(int pid, int sig)
{
    if (pid == 0)
        return -ESRCH;
    if (pid == 1)
        return -EPERM;
    struct task *rep = NULL;
    for (struct task *t = task_list; t; t = t->next) {
        if (t->tgid == pid && t->state != TASK_ZOMBIE && t->state != TASK_DEAD) {
            rep = t;
            break;
        }
    }
    if (!rep)
        return -ESRCH;
    if (rep->personality == PERS_MONIS) {
        int n = 0;
        for (struct task *t = task_list; t; t = t->next) {
            if (t->tgid != pid || t->state == TASK_ZOMBIE || t->state == TASK_DEAD)
                continue;
            t->killed = true;
            t->kill_code = 128 + sig;
            if (t->state == TASK_SLEEPING)
                sched_wake_task(t);
            n++;
        }
        sched_request();
        return n ? 0 : -ESRCH;
    }
    signal_send_process(pid, sig, NULL);
    return 0;
}

/* tgkill(2): targets exactly thread `tid`, verifying it belongs to `tgid`. */
int proc_tgkill(int tgid, int tid, int sig)
{
    struct task *t = task_find(tid);
    if (!t || t->pid == 0 || t->tgid != tgid || t->state == TASK_ZOMBIE || t->state == TASK_DEAD)
        return -ESRCH;
    if (t->pid == 1)
        return -EPERM;
    if (t->personality == PERS_MONIS) {
        t->killed = true;
        t->kill_code = 128 + sig;
        if (t->state == TASK_SLEEPING)
            sched_wake_task(t);
        sched_request();
        return 0;
    }
    signal_send_thread(t, sig, NULL);
    return 0;
}

/* tkill(2): the legacy single-thread-targeted kill, no tgid check. */
int proc_tkill(int tid, int sig)
{
    struct task *t = task_find(tid);
    if (!t)
        return -ESRCH;
    return proc_tgkill(t->tgid, tid, sig);
}

int proc_kill_group(int pgid, int sig)
{
    int n = 0;
    for (struct task *t = task_list; t; t = t->next) {
        if (t->pgid == pgid && t->pid > 1 && t->state != TASK_ZOMBIE) {
            proc_kill(t->pid, sig);
            n++;
        }
    }
    return n ? 0 : -ESRCH;
}

int64_t proc_sbrk(int64_t incr)
{
    uint64_t fl = mm_lock(current->mm);
    uint64_t old = current->mm->brk;
    uint64_t newbrk = old + (uint64_t)incr;
    if (incr > 0) {
        if (newbrk < old || newbrk > USER_STACK_TOP - USER_STACK_SIZE - (16ULL << 20)) {
            mm_unlock(current->mm, fl);
            return -ENOMEM;
        }
        uint64_t va;
        for (va = ALIGN_UP(old, PAGE_SIZE); va < ALIGN_UP(newbrk, PAGE_SIZE); va += PAGE_SIZE) {
            uint64_t pa = pmm_alloc_zero();
            if (!pa || vmm_map(current->mm->pml4, va, pa, PTE_U | PTE_W | vmm_nx()) < 0) {
                if (pa)
                    pmm_free(pa);
                for (uint64_t u = ALIGN_UP(old, PAGE_SIZE); u < va; u += PAGE_SIZE) {
                    uint64_t f = vmm_unmap(current->mm->pml4, u);
                    if (f)
                        pmm_free(f);
                }
                mm_unlock(current->mm, fl);
                return -ENOMEM;
            }
        }
    } else if (incr < 0) {
        if (newbrk < current->mm->brk_start || newbrk > old) {
            mm_unlock(current->mm, fl);
            return -EINVAL;
        }
        for (uint64_t va = ALIGN_UP(newbrk, PAGE_SIZE); va < ALIGN_UP(old, PAGE_SIZE); va += PAGE_SIZE) {
            uint64_t f = vmm_unmap(current->mm->pml4, va);
            if (f)
                page_unref(f);
        }
    }
    current->mm->brk = newbrk;
    /* proc_sbrk stays eager (pages above are already mapped/unmapped); keep
     * the heap VMA's bounds in sync so mmap/mprotect/fork see the true extent. */
    vma_heap_sync(current, ALIGN_UP(current->mm->brk_start, PAGE_SIZE), ALIGN_UP(newbrk, PAGE_SIZE));
    mm_unlock(current->mm, fl);
    return (int64_t)old;
}

int fd_alloc(struct task *t, struct file *f)
{
    uint64_t fl = spin_lock_irqsave(&t->files->lock);
    for (int i = 0; i < MAX_FDS; i++) {
        if (!t->files->fds[i]) {
            t->files->fds[i] = f;
            spin_unlock_irqrestore(&t->files->lock, fl);
            return i;
        }
    }
    spin_unlock_irqrestore(&t->files->lock, fl);
    return -EMFILE;
}
