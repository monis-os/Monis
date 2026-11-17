#ifndef _LINUXKPI_STRINGIFY_H
#define _LINUXKPI_STRINGIFY_H
#define __stringify_1(x...) #x
#define __stringify(x...)   __stringify_1(x)
#endif
