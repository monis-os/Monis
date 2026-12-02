/* 8259A programmable interrupt controllers: IRQ 0-15 -> vectors 32-47.
 * WP-310: When IOAPIC routing is active, pic_eoi/pic_unmask/pic_mask forward
 * to the local APIC EOI and IOAPIC redirection table automatically. */
#include "arch.h"
#include "smp.h"

#define PIC1_CMD  0x20
#define PIC1_DATA 0x21
#define PIC2_CMD  0xA0
#define PIC2_DATA 0xA1

void pic_init(void)
{
    outb(PIC1_CMD, 0x11);  io_wait();     /* ICW1: init, expect ICW4 */
    outb(PIC2_CMD, 0x11);  io_wait();
    outb(PIC1_DATA, 0x20); io_wait();     /* ICW2: vector offsets    */
    outb(PIC2_DATA, 0x28); io_wait();
    outb(PIC1_DATA, 0x04); io_wait();     /* ICW3: slave on IRQ2     */
    outb(PIC2_DATA, 0x02); io_wait();
    outb(PIC1_DATA, 0x01); io_wait();     /* ICW4: 8086 mode         */
    outb(PIC2_DATA, 0x01); io_wait();
    outb(PIC1_DATA, 0xFB);                /* mask all but the cascade */
    outb(PIC2_DATA, 0xFF);
}

void pic_eoi(int irq)
{
    if (smp_ioapic_active()) {
        lapic_eoi();
        return;
    }
    if (irq >= 8)
        outb(PIC2_CMD, 0x20);
    outb(PIC1_CMD, 0x20);
}

void pic_unmask(int irq)
{
    if (smp_ioapic_active()) {
        if (irq >= 0 && irq < 16 && irq != 2)
            ioapic_route_isa_irq((uint8_t)irq, (uint8_t)(32 + irq), 0, false);
        return;
    }
    uint16_t port = irq < 8 ? PIC1_DATA : PIC2_DATA;
    outb(port, inb(port) & (uint8_t)~(1u << (irq & 7)));
}

void pic_mask(int irq)
{
    if (smp_ioapic_active()) {
        if (irq >= 0 && irq < 16 && irq != 2)
            ioapic_route_isa_irq((uint8_t)irq, (uint8_t)(32 + irq), 0, true);
        return;
    }
    uint16_t port = irq < 8 ? PIC1_DATA : PIC2_DATA;
    outb(port, inb(port) | (uint8_t)(1u << (irq & 7)));
}
