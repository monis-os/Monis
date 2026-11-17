#ifndef _LINUXKPI_INTERRUPT_H
#define _LINUXKPI_INTERRUPT_H

#include <linux/types.h>
#include <linux/device.h>

typedef enum irqreturn {
    IRQ_NONE = 0,
    IRQ_HANDLED = 1,
    IRQ_WAKE_THREAD = 2,
} irqreturn_t;

typedef irqreturn_t (*irq_handler_t)(int, void *);

#define IRQF_SHARED 0x00000080

int lkpi_request_threaded_irq(unsigned int irq, irq_handler_t handler, irq_handler_t thread_fn,
                              unsigned long flags, const char *name, void *dev);
void lkpi_free_irq(unsigned int irq, void *dev_id);

static inline int request_threaded_irq(unsigned int irq, irq_handler_t handler, irq_handler_t thread_fn,
                                       unsigned long flags, const char *name, void *dev) {
    return lkpi_request_threaded_irq(irq, handler, thread_fn, flags, name, dev);
}
static inline int request_irq(unsigned int irq, irq_handler_t handler, unsigned long flags,
                              const char *name, void *dev) {
    return lkpi_request_threaded_irq(irq, handler, NULL, flags, name, dev);
}
static inline void free_irq(unsigned int irq, void *dev_id) { lkpi_free_irq(irq, dev_id); }
static inline void synchronize_irq(unsigned int irq) { (void)irq; }
#define devm_request_threaded_irq(dev, irq, h, th, fl, name, id) \
    ((void)(dev), request_threaded_irq(irq, h, th, fl, name, id))
#define devm_free_irq(dev, irq, id) ((void)(dev), free_irq(irq, id))
static inline void disable_irq(unsigned int irq) { (void)irq; }
static inline void enable_irq(unsigned int irq) { (void)irq; }

#define local_bh_disable() do {} while (0)
#define local_bh_enable()  do {} while (0)

#endif /* _LINUXKPI_INTERRUPT_H */
