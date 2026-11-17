#ifndef _LINUXKPI_IO_H
#define _LINUXKPI_IO_H

#include <linux/types.h>
#include <asm/barrier.h>

static inline u8  readb(const volatile void __iomem *addr) { return *(const volatile u8 *)addr; }
static inline u16 readw(const volatile void __iomem *addr) { return *(const volatile u16 *)addr; }
static inline u32 readl(const volatile void __iomem *addr) { return *(const volatile u32 *)addr; }
static inline u64 readq(const volatile void __iomem *addr) { return *(const volatile u64 *)addr; }

static inline void writeb(u8  v, volatile void __iomem *addr) { *(volatile u8  *)addr = v; }
static inline void writew(u16 v, volatile void __iomem *addr) { *(volatile u16 *)addr = v; }
static inline void writel(u32 v, volatile void __iomem *addr) { *(volatile u32 *)addr = v; }
static inline void writeq(u64 v, volatile void __iomem *addr) { *(volatile u64 *)addr = v; }

#define ioread8(p)   readb(p)
#define ioread16(p)  readw(p)
#define ioread32(p)  readl(p)
#define iowrite8(v, p)  writeb(v, p)
#define iowrite16(v, p) writew(v, p)
#define iowrite32(v, p) writel(v, p)
#define mmiowb()     wmb()

phys_addr_t lkpi_virt_to_phys(volatile void *address);
void *lkpi_phys_to_virt(phys_addr_t address);
#define virt_to_phys(a) lkpi_virt_to_phys(a)
#define phys_to_virt(a) lkpi_phys_to_virt(a)

#endif /* _LINUXKPI_IO_H */
