/* PNG and JPEG content handlers for NetSurf on Monis (Monis's own decoders). */
#ifndef MONIS_IMAGE_MONIS_H
#define MONIS_IMAGE_MONIS_H

#include "utils/errors.h"

/* Call after netsurf_init(): registers image/png and image/jpeg. */
nserror monis_image_init(void);

#endif
