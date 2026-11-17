#ifndef _LINUXKPI_THERMAL_H
#define _LINUXKPI_THERMAL_H
enum thermal_trip_type {
    THERMAL_TRIP_ACTIVE = 0,
    THERMAL_TRIP_PASSIVE,
    THERMAL_TRIP_HOT,
    THERMAL_TRIP_CRITICAL,
};
struct thermal_trip {
    int temperature;
    int hysteresis;
    enum thermal_trip_type type;
};
struct thermal_zone_device { int dummy; };
struct thermal_cooling_device { int dummy; };
#endif
