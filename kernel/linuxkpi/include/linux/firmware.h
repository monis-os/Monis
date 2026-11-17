#ifndef _LINUXKPI_FIRMWARE_H
#define _LINUXKPI_FIRMWARE_H

#include <linux/types.h>
#include <linux/device.h>

struct module;

struct firmware {
    size_t size;
    const u8 *data;
    void *priv;
};

int lkpi_request_firmware(const struct firmware **fw, const char *name, struct device *dev);
int lkpi_request_firmware_nowait(struct module *module, bool uevent, const char *name,
                                 struct device *dev, gfp_t gfp, void *context,
                                 void (*cont)(const struct firmware *fw, void *context));
void lkpi_release_firmware(const struct firmware *fw);

#define request_firmware(fw, n, d) lkpi_request_firmware(fw, n, d)
#define firmware_request_nowarn(fw, n, d) lkpi_request_firmware(fw, n, d)
#define request_firmware_nowait(m, u, n, d, g, c, cb) lkpi_request_firmware_nowait(m, u, n, d, g, c, cb)
#define release_firmware(fw) lkpi_release_firmware(fw)

#endif /* _LINUXKPI_FIRMWARE_H */
