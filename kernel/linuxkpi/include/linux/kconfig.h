#ifndef _LINUXKPI_KCONFIG_H
#define _LINUXKPI_KCONFIG_H

#define __ARG_PLACEHOLDER_1 0,
#define __take_second_arg(__ignored, val, ...) val

#define __is_defined(x)         ___is_defined(x)
#define ___is_defined(val)      ____is_defined(__ARG_PLACEHOLDER_##val)
#define ____is_defined(arg1_or_junk) __take_second_arg(arg1_or_junk 1, 0)

#define IS_BUILTIN(option)      __is_defined(option)
#define IS_MODULE(option)       0
#define IS_ENABLED(option)      IS_BUILTIN(option)
#define IS_REACHABLE(option)    IS_BUILTIN(option)

#define CONFIG_64BIT            1
#define CONFIG_X86              1
#define CONFIG_X86_64           1
#define CONFIG_PCI              1
#define CONFIG_PCI_MSI          1
#define CONFIG_IWLWIFI          1
#define CONFIG_IWLMVM           1
#ifndef CONFIG_INET
#define CONFIG_INET             1
#endif
#define CONFIG_NL80211_TESTMODE 0
#define CONFIG_IWLWIFI_OPMODE_MODULAR 0

#endif /* _LINUXKPI_KCONFIG_H */
