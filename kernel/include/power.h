#pragma once
#include "types.h"

/* Battery and power management support (WP-315) */
struct battery_info {
    bool present;
    bool charging;
    int  percent;
};

void power_battery_info(struct battery_info *bi);
void power_battery_set(bool present, bool charging, int percent);

NORETURN void power_reboot(void);
void power_off(void);
