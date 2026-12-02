/*
 * Monis LinuxKPI Core Runtime (memory, DMA, timers, workqueues, skb, firmware, printk).
 */
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/gfp.h>
#include <linux/string.h>
#include <linux/spinlock.h>
#include <linux/jiffies.h>
#include <linux/delay.h>
#include <linux/timer.h>
#include <linux/workqueue.h>
#include <linux/skbuff.h>
#include <linux/firmware.h>
#include <linux/dma-mapping.h>
#include <linux/io.h>
#include <linux/wait.h>
#include <linux/netdevice.h>

/* ---- Monis kernel ABI (declared directly to avoid header macro collisions) ---- */
#ifndef MONIS_HHDM_BASE
#define MONIS_HHDM_BASE   0xFFFF800000000000ULL
#endif
#define MONIS_KHEAP_BASE  0xFFFFC00000000000ULL
#define MONIS_PAGE_SIZE   4096ULL
#define MONIS_P2V(p)      ((void *)((uint64_t)(p) + MONIS_HHDM_BASE))
#define MONIS_V2P(v)      ((uint64_t)(v) - MONIS_HHDM_BASE)

extern void *monis_kmalloc(size_t n);
extern void *monis_kzalloc(size_t n);
extern void *monis_krealloc(void *p, size_t n);
extern void  monis_kfree(void *p);

extern uint64_t pmm_alloc(void);
extern uint64_t pmm_alloc_zero(void);
extern uint64_t pmm_alloc_contig(size_t npages);
extern void     pmm_free(uint64_t phys);
extern uint64_t dma_alloc_page(void);
extern uint64_t vmm_query(uint64_t pml4, uint64_t va);

extern void     monis_udelay(uint64_t us);
extern void     monis_mdelay(uint64_t ms);
extern uint64_t monis_tsc_now_us(void);

extern int  kvsnprintf(char *buf, size_t cap, const char *fmt, va_list ap);
extern void kprintf(const char *fmt, ...);

struct file;
extern struct file *vfs_open(const char *path, int flags, int *err);
extern ssize_t      vfs_read(struct file *f, void *buf, size_t n);
extern void         file_close(struct file *f);

extern void lkpi_irq_poll_all(void);

static inline uint64_t monis_read_cr3(void) {
    uint64_t v;
    __asm__ volatile("mov %%cr3, %0" : "=r"(v));
    return v & ~0xFFFULL;
}

static inline void monis_irq_window(void) {
    uint64_t f;
    __asm__ volatile("pushfq; pop %0" : "=r"(f));
    if (!(f & 0x200))
        __asm__ volatile("sti; nop; nop; nop; cli" ::: "memory");
}

/* ---- Heap allocation ---- */
void *lkpi_kmalloc(size_t size, gfp_t flags) {
    if (size == 0) size = 1;
    return (flags & __GFP_ZERO) ? monis_kzalloc(size) : monis_kmalloc(size);
}

void *lkpi_kzalloc(size_t size, gfp_t flags) {
    (void)flags;
    if (size == 0) size = 1;
    return monis_kzalloc(size);
}

void *lkpi_krealloc(const void *p, size_t new_size, gfp_t flags) {
    (void)flags;
    return monis_krealloc((void *)p, new_size);
}

void lkpi_kfree(const void *ptr) {
    if (ptr) monis_kfree((void *)ptr);
}

/* ---- Physical / virtual address translation ---- */
phys_addr_t lkpi_virt_to_phys(volatile void *address) {
    uint64_t va = (uint64_t)address;
    if (!va) return 0;
    if (va >= MONIS_HHDM_BASE && va < MONIS_KHEAP_BASE)
        return va - MONIS_HHDM_BASE;
    uint64_t pte = vmm_query(monis_read_cr3(), va);
    if (!(pte & 1ULL)) return 0;
    return (pte & 0x000FFFFFFFFFF000ULL) | (va & 0xFFFULL);
}

void *lkpi_phys_to_virt(phys_addr_t address) {
    return MONIS_P2V(address);
}

/* ---- Page allocator ---- */
struct page *lkpi_alloc_pages(gfp_t gfp, unsigned int order) {
    struct page *pg = monis_kzalloc(sizeof(*pg));
    if (!pg) return NULL;
    pg->order = order;
    pg->refcnt = 1;
    size_t npages = 1ULL << order;
    uint64_t pa = (order == 0)
        ? ((gfp & __GFP_ZERO) ? pmm_alloc_zero() : pmm_alloc())
        : pmm_alloc_contig(npages);
    if (!pa) { monis_kfree(pg); return NULL; }
    pg->phys = pa;
    pg->addr = MONIS_P2V(pa);
    if (order > 0 && (gfp & __GFP_ZERO))
        memset(pg->addr, 0, npages * MONIS_PAGE_SIZE);
    return pg;
}

void lkpi__free_pages(struct page *page, unsigned int order) {
    if (!page) return;
    if (--page->refcnt > 0) return;
    if (page->phys) {
        size_t npages = 1ULL << order;
        for (size_t i = 0; i < npages; i++)
            pmm_free(page->phys + i * MONIS_PAGE_SIZE);
    }
    monis_kfree(page);
}

unsigned long lkpi_get_free_pages(gfp_t gfp, unsigned int order) {
    size_t npages = 1ULL << order;
    uint64_t pa = (order == 0)
        ? ((gfp & __GFP_ZERO) ? pmm_alloc_zero() : pmm_alloc())
        : pmm_alloc_contig(npages);
    if (!pa) return 0;
    void *v = MONIS_P2V(pa);
    if (order > 0 && (gfp & __GFP_ZERO))
        memset(v, 0, npages * MONIS_PAGE_SIZE);
    return (unsigned long)v;
}

void lkpi_free_pages(unsigned long addr, unsigned int order) {
    if (!addr) return;
    if (addr >= MONIS_HHDM_BASE && addr < MONIS_KHEAP_BASE) {
        uint64_t pa = MONIS_V2P(addr);
        size_t npages = 1ULL << order;
        for (size_t i = 0; i < npages; i++)
            pmm_free(pa + i * MONIS_PAGE_SIZE);
    } else {
        monis_kfree((void *)addr);
    }
}

/* ---- DMA mapping ---- */
void *lkpi_dma_alloc_coherent(struct device *dev, size_t size, dma_addr_t *dma_handle, gfp_t gfp) {
    (void)dev; (void)gfp;
    if (size == 0) size = MONIS_PAGE_SIZE;
    size_t npages = (size + MONIS_PAGE_SIZE - 1) / MONIS_PAGE_SIZE;
    uint64_t pa = (npages == 1) ? dma_alloc_page() : 0;
    if (!pa) pa = pmm_alloc_contig(npages);
    if (!pa) return NULL;
    void *va = MONIS_P2V(pa);
    memset(va, 0, npages * MONIS_PAGE_SIZE);
    if (dma_handle) *dma_handle = pa;
    return va;
}

void lkpi_dma_free_coherent(struct device *dev, size_t size, void *cpu_addr, dma_addr_t dma_handle) {
    (void)dev; (void)cpu_addr;
    if (!dma_handle) return;
    size_t npages = (size + MONIS_PAGE_SIZE - 1) / MONIS_PAGE_SIZE;
    if (npages == 0) npages = 1;
    for (size_t i = 0; i < npages; i++)
        pmm_free(dma_handle + i * MONIS_PAGE_SIZE);
}

dma_addr_t lkpi_dma_map_single(struct device *dev, void *ptr, size_t size, enum dma_data_direction dir) {
    (void)dev; (void)size; (void)dir;
    return (dma_addr_t)lkpi_virt_to_phys(ptr);
}

/* ---- Printk / formatting + ring buffer ---- */
#define LKPI_LOG_LINES 64
#define LKPI_LOG_LEN   128
static char g_lkpi_log[LKPI_LOG_LINES][LKPI_LOG_LEN];
static int  g_lkpi_log_head = 0;

void lkpi_log_foreach(void (*out)(const char *line)) {
    if (!out) return;
    int start = (g_lkpi_log_head > LKPI_LOG_LINES) ? (g_lkpi_log_head - LKPI_LOG_LINES) : 0;
    for (int i = start; i < g_lkpi_log_head; i++) {
        out(g_lkpi_log[i % LKPI_LOG_LINES]);
    }
}

int lkpi_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);

static int lkpi_vsnprintf_pV(char *buf, size_t size, const char *fmt, va_list ap) {
    size_t pos = 0;
    const char *p = fmt;
    while (*p) {
        if (*p != '%') {
            if (pos + 1 < size) buf[pos] = *p;
            pos++;
            p++;
            continue;
        }
        if (p[1] == '%') {
            if (pos + 1 < size) buf[pos] = '%';
            pos++;
            p += 2;
            continue;
        }
        if (p[1] == 'p' && p[2] == 'V') {
            struct va_format *vaf = va_arg(ap, struct va_format *);
            if (vaf && vaf->fmt && vaf->va) {
                va_list copy;
                va_copy(copy, *vaf->va);
                int n = lkpi_vsnprintf(
                    (pos < size) ? (buf + pos) : NULL,
                    (pos < size) ? (size - pos) : 0,
                    vaf->fmt, copy);
                va_end(copy);
                if (n > 0) pos += (size_t)n;
            }
            p += 3;
            continue;
        }
        const char *start = p++;
        while (*p && !((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z')))
            p++;
        while (*p == 'l' || *p == 'h' || *p == 'z' || *p == 'j' || *p == 't')
            p++;
        if (*p) p++;
        size_t slen = (size_t)(p - start);
        if (slen < 32) {
            char spec[32];
            for (size_t i = 0; i < slen; i++) spec[i] = start[i];
            spec[slen] = '\0';
            int n = kvsnprintf(
                (pos < size) ? (buf + pos) : NULL,
                (pos < size) ? (size - pos) : 0,
                spec, ap);
            if (n > 0) pos += (size_t)n;
        }
    }
    if (size > 0)
        buf[(pos < size) ? pos : (size - 1)] = '\0';
    return (int)pos;
}

void lkpi_printk(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    lkpi_vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    kprintf("%s", buf);

    char *dst = g_lkpi_log[g_lkpi_log_head % LKPI_LOG_LINES];
    size_t i = 0;
    for (; i + 1 < LKPI_LOG_LEN && buf[i] && buf[i] != '\n'; i++)
        dst[i] = buf[i];
    dst[i] = '\0';
    g_lkpi_log_head++;
}

int lkpi_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap) {
    if (!fmt) return 0;
    if (strstr(fmt, "%pV"))
        return lkpi_vsnprintf_pV(buf, size, fmt, ap);
    return kvsnprintf(buf, size, fmt, ap);
}

int lkpi_snprintf(char *buf, size_t size, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = kvsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return r;
}

int lkpi_sprintf(char *buf, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = kvsnprintf(buf, 4096, fmt, ap);
    va_end(ap);
    return r;
}

char *lkpi_kasprintf(gfp_t gfp, const char *fmt, ...) {
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = kvsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0) return NULL;
    size_t len = (size_t)n;
    if (len >= sizeof(tmp)) len = sizeof(tmp) - 1;
    char *out = lkpi_kmalloc(len + 1, gfp);
    if (!out) return NULL;
    memcpy(out, tmp, len);
    out[len] = '\0';
    return out;
}

/* ---- Spinlocks ---- */
void lkpi_spin_lock(spinlock_t *lock) {
    if (!lock) return;
    while (__atomic_exchange_n(&lock->v, 1, __ATOMIC_ACQUIRE)) {
        __asm__ volatile("pause" ::: "memory");
    }
}

void lkpi_spin_unlock(spinlock_t *lock) {
    if (!lock) return;
    __atomic_store_n(&lock->v, 0, __ATOMIC_RELEASE);
}

unsigned long lkpi_spin_lock_irqsave(spinlock_t *lock) {
    unsigned long flags;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) :: "memory");
    lkpi_spin_lock(lock);
    return flags;
}

void lkpi_spin_unlock_irqrestore(spinlock_t *lock, unsigned long flags) {
    lkpi_spin_unlock(lock);
    __asm__ volatile("pushq %0; popfq" :: "r"(flags) : "memory", "cc");
}

/* ---- Time & Delays ---- */
unsigned long lkpi_jiffies(void) {
    return (unsigned long)(monis_tsc_now_us() / 1000ULL);
}

void lkpi_udelay(unsigned long us) {
    monis_udelay(us);
}

void lkpi_mdelay(unsigned long ms) {
    monis_mdelay(ms);
}

void lkpi_msleep(unsigned int ms) {
    uint64_t end = monis_tsc_now_us() + (uint64_t)ms * 1000ULL;
    while (monis_tsc_now_us() < end) {
        lkpi_poll_once();
        monis_udelay(200);
    }
}

/* ---- Timers ---- */
static LIST_HEAD(lkpi_timers);

void lkpi_timer_setup(struct timer_list *t, void (*func)(struct timer_list *), unsigned int flags) {
    (void)flags;
    if (!t) return;
    INIT_LIST_HEAD(&t->entry);
    t->function = func;
    t->expires = 0;
    t->armed = false;
}

int lkpi_mod_timer(struct timer_list *t, unsigned long expires) {
    if (!t) return 0;
    int was_armed = t->armed ? 1 : 0;
    t->expires = expires;
    if (!t->armed) {
        t->armed = true;
        list_add_tail(&t->entry, &lkpi_timers);
    }
    return was_armed;
}

int lkpi_del_timer(struct timer_list *t) {
    if (!t || !t->armed) return 0;
    t->armed = false;
    list_del_init(&t->entry);
    return 1;
}

/* ---- Workqueues ---- */
static struct workqueue_struct lkpi_sys_wq = { .name = "events" };
static struct workqueue_struct lkpi_sys_unbound_wq = { .name = "events_unbound" };
struct workqueue_struct *system_wq = &lkpi_sys_wq;
struct workqueue_struct *system_unbound_wq = &lkpi_sys_unbound_wq;

static LIST_HEAD(lkpi_work_list);

static void lkpi_dwork_timer_cb(struct timer_list *t) {
    struct delayed_work *dw = container_of(t, struct delayed_work, timer);
    lkpi_schedule_work(&dw->work);
}

bool lkpi_schedule_work(struct work_struct *work) {
    if (!work || work->pending) return false;
    work->pending = true;
    list_add_tail(&work->entry, &lkpi_work_list);
    return true;
}

bool lkpi_schedule_delayed_work(struct delayed_work *dwork, unsigned long delay) {
    if (!dwork) return false;
    if (delay == 0)
        return lkpi_schedule_work(&dwork->work);
    dwork->timer.function = lkpi_dwork_timer_cb;
    lkpi_mod_timer(&dwork->timer, lkpi_jiffies() + delay);
    return true;
}

bool lkpi_cancel_work_sync(struct work_struct *work) {
    if (!work || !work->pending) return false;
    work->pending = false;
    list_del_init(&work->entry);
    return true;
}

bool lkpi_cancel_delayed_work_sync(struct delayed_work *dwork) {
    if (!dwork) return false;
    bool a = lkpi_del_timer(&dwork->timer) != 0;
    bool b = lkpi_cancel_work_sync(&dwork->work);
    return a || b;
}

void lkpi_flush_workqueue(struct workqueue_struct *wq) {
    (void)wq;
    while (!list_empty(&lkpi_work_list)) {
        struct work_struct *w = list_first_entry(&lkpi_work_list, struct work_struct, entry);
        list_del_init(&w->entry);
        w->pending = false;
        if (w->func) w->func(w);
    }
}

static LIST_HEAD(lkpi_napi_list);

void lkpi_napi_add(struct napi_struct *n, struct net_device *dev, int (*poll)(struct napi_struct *, int)) {
    if (!n) return;
    n->dev = dev;
    n->poll = poll;
    INIT_LIST_HEAD(&n->poll_list);
    n->scheduled = false;
    n->enabled = false;
}

void lkpi_napi_del(struct napi_struct *n) {
    if (!n) return;
    n->enabled = false;
    n->scheduled = false;
    if (n->poll_list.next && n->poll_list.prev)
        list_del_init(&n->poll_list);
}

void lkpi_napi_enable(struct napi_struct *n) {
    if (!n) return;
    if (!n->poll_list.next || !n->poll_list.prev)
        INIT_LIST_HEAD(&n->poll_list);
    n->enabled = true;
}

void lkpi_napi_disable(struct napi_struct *n) {
    if (!n) return;
    n->enabled = false;
    n->scheduled = false;
    if (n->poll_list.next && n->poll_list.prev)
        list_del_init(&n->poll_list);
}

bool lkpi_napi_schedule_prep(struct napi_struct *n) {
    return n && n->enabled && !n->scheduled;
}

void lkpi___napi_schedule(struct napi_struct *n) {
    if (!n) return;
    if (!n->poll_list.next || !n->poll_list.prev)
        INIT_LIST_HEAD(&n->poll_list);
    if (!n->scheduled) {
        n->scheduled = true;
        list_add_tail(&n->poll_list, &lkpi_napi_list);
    }
}

void lkpi_napi_schedule(struct napi_struct *n) {
    if (lkpi_napi_schedule_prep(n))
        lkpi___napi_schedule(n);
}

bool lkpi_napi_complete_done(struct napi_struct *n, int work_done) {
    (void)work_done;
    if (!n) return true;
    n->scheduled = false;
    if (n->poll_list.next && n->poll_list.prev)
        list_del_init(&n->poll_list);
    return true;
}

void lkpi_poll_once(void) {
    unsigned long now = lkpi_jiffies();

    /* 1. Poll hardware IRQs */
    lkpi_irq_poll_all();

    /* 1b. Drain scheduled NAPI RX pollers */
    int napi_budget = 16;
    while (!list_empty(&lkpi_napi_list) && napi_budget-- > 0) {
        struct napi_struct *n = list_first_entry(&lkpi_napi_list, struct napi_struct, poll_list);
        if (!n->poll) {
            n->scheduled = false;
            list_del_init(&n->poll_list);
            continue;
        }
        int work = n->poll(n, 64);
        if (work < 64 && n->scheduled) {
            n->scheduled = false;
            list_del_init(&n->poll_list);
        }
    }

    /* 2. Fire expired timers */
    struct timer_list *t, *tmp;
    list_for_each_entry_safe(t, tmp, &lkpi_timers, entry) {
        if ((long)(now - t->expires) >= 0) {
            t->armed = false;
            list_del_init(&t->entry);
            if (t->function) t->function(t);
        }
    }

    /* 3. Drain queued work items */
    int budget = 32;
    while (!list_empty(&lkpi_work_list) && budget-- > 0) {
        struct work_struct *w = list_first_entry(&lkpi_work_list, struct work_struct, entry);
        list_del_init(&w->entry);
        w->pending = false;
        if (w->func) w->func(w);
    }
}

/* ---- sk_buff ---- */
struct sk_buff *lkpi_alloc_skb(unsigned int size, gfp_t priority) {
    (void)priority;
    unsigned int alloc_sz = size + 128;
    struct sk_buff *skb = monis_kzalloc(sizeof(*skb));
    if (!skb) return NULL;
    u8 *buf = monis_kzalloc(alloc_sz);
    if (!buf) { monis_kfree(skb); return NULL; }
    skb->head = buf;
    skb->data = buf + 64;
    skb->tail = skb->data;
    skb->end  = buf + alloc_sz;
    skb->len  = 0;
    skb->truesize = alloc_sz + sizeof(*skb);
    INIT_LIST_HEAD(&skb->list);
    return skb;
}

void lkpi_kfree_skb(struct sk_buff *skb) {
    if (!skb) return;
    for (u8 i = 0; i < skb->shinfo.nr_frags && i < MAX_SKB_FRAGS; i++) {
        if (skb->shinfo.frags[i].page)
            put_page(skb->shinfo.frags[i].page);
    }
    if (skb->head) monis_kfree(skb->head);
    monis_kfree(skb);
}

/* ---- Firmware loading via Monis VFS ---- */
static int lkpi_load_fw_path(const char *path, u8 **out_buf, size_t *out_sz) {
    int err = 0;
    struct file *f = vfs_open(path, 0 /* O_RDONLY */, &err);
    if (!f) return err ? err : -ENOENT;

    size_t cap = 64 * 1024;
    size_t len = 0;
    u8 *buf = monis_kmalloc(cap);
    if (!buf) { file_close(f); return -ENOMEM; }

    for (;;) {
        if (len == cap) {
            size_t ncap = cap * 2;
            u8 *nbuf = monis_krealloc(buf, ncap);
            if (!nbuf) { monis_kfree(buf); file_close(f); return -ENOMEM; }
            buf = nbuf;
            cap = ncap;
        }
        ssize_t n = vfs_read(f, buf + len, cap - len);
        if (n < 0) { monis_kfree(buf); file_close(f); return (int)n; }
        if (n == 0) break;
        len += (size_t)n;
    }
    file_close(f);
    if (len == 0) { monis_kfree(buf); return -ENOENT; }
    *out_buf = buf;
    *out_sz = len;
    return 0;
}

int lkpi_request_firmware(const struct firmware **fw_p, const char *name, struct device *dev) {
    (void)dev;
    if (!fw_p || !name) return -EINVAL;
    *fw_p = NULL;

    static const char *const prefixes[] = {
        "/lib/firmware/",
        "/linux/lib/firmware/",
        "/firmware/",
    };
    char path[256];
    for (size_t i = 0; i < ARRAY_SIZE(prefixes); i++) {
        lkpi_snprintf(path, sizeof(path), "%s%s", prefixes[i], name);
        u8 *buf = NULL;
        size_t sz = 0;
        if (lkpi_load_fw_path(path, &buf, &sz) == 0) {
            struct firmware *fw = monis_kzalloc(sizeof(*fw));
            if (!fw) { monis_kfree(buf); return -ENOMEM; }
            fw->data = buf;
            fw->size = sz;
            fw->priv = buf;
            *fw_p = fw;
            lkpi_printk("iwl: loaded firmware %s (%u bytes)\n", path, (unsigned)sz);
            return 0;
        }
    }
    lkpi_printk("iwl: firmware not found: %s\n", name);
    return -ENOENT;
}

int lkpi_request_firmware_nowait(struct module *module, bool uevent, const char *name,
                                 struct device *dev, gfp_t gfp, void *context,
                                 void (*cont)(const struct firmware *fw, void *context)) {
    (void)module; (void)uevent; (void)gfp;
    const struct firmware *fw = NULL;
    int rc = lkpi_request_firmware(&fw, name, dev);
    if (cont) cont(rc == 0 ? fw : NULL, context);
    return rc;
}

void lkpi_release_firmware(const struct firmware *fw) {
    if (!fw) return;
    if (fw->priv) monis_kfree(fw->priv);
    monis_kfree((void *)fw);
}

char *strncpy(char *dst, const char *src, size_t n) {
    size_t i = 0;
    for (; i < n && src[i]; i++)
        dst[i] = src[i];
    for (; i < n; i++)
        dst[i] = '\0';
    return dst;
}
