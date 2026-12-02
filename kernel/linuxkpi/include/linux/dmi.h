#ifndef _LINUXKPI_DMI_H
#define _LINUXKPI_DMI_H
#include <linux/types.h>
enum dmi_field { DMI_NONE, DMI_SYS_VENDOR, DMI_PRODUCT_NAME, DMI_BOARD_VENDOR, DMI_BOARD_NAME };
struct dmi_system_id { int dummy; };
static inline const char *dmi_get_system_info(int field) { (void)field; return NULL; }
static inline int dmi_check_system(const struct dmi_system_id *list) { (void)list; return 0; }
#endif
