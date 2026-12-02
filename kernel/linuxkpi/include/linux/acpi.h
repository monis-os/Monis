#ifndef _LINUXKPI_ACPI_H
#define _LINUXKPI_ACPI_H
#include <linux/types.h>
#include <linux/err.h>
#include <linux/uuid.h>

union acpi_object {
    u32 type;
    struct { u32 type; u64 value; } integer;
    struct { u32 type; u32 length; char *pointer; } string;
    struct { u32 type; u32 length; u8 *pointer; } buffer;
    struct { u32 type; u32 count; union acpi_object *elements; } package;
};

#endif /* _LINUXKPI_ACPI_H */
