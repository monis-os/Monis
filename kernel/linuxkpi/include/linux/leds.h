#ifndef _LINUXKPI_LEDS_H
#define _LINUXKPI_LEDS_H
enum led_brightness { LED_OFF = 0, LED_ON = 1, LED_FULL = 255 };
struct led_classdev { const char *name; };
#endif
