#ifndef _LINUXKPI_EXPORT_H
#define _LINUXKPI_EXPORT_H
#include <linux/module.h>
#ifndef EXPORT_SYMBOL
#define EXPORT_SYMBOL(sym)
#endif
#ifndef EXPORT_SYMBOL_GPL
#define EXPORT_SYMBOL_GPL(sym)
#endif
#ifndef EXPORT_SYMBOL_NS_GPL
#define EXPORT_SYMBOL_NS_GPL(sym, ns)
#endif
#endif
