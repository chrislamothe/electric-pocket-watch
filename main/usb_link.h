#pragma once

#include <stdbool.h>
#include "esp_err.h"

/*
 * The USB cable: makes sure that a computer finds the watch, also when it slept as the cable went in.
 *
 * - Asleep, the watch keeps D+ pulled up, so a computer sees it and resets the bus, which pulls D+ low: that wakes
 *   the watch, at no cost in battery, while the computer is still trying. The USB hardware answers by itself.
 * - If no computer talks within 3 s the watch leaves the bus and comes back, up to four times (usb_link_step.h).
 * - A charger does neither: it is noticed by the regular look for USB power (controller.c).
 *
 * The last 16 cables are kept in NVS, so the log still has them after the power was cut: USBLOG lines.
 */
typedef enum {
    USB_AT_START,                           /* there when the watch started, or started it */
    USB_SCREEN_ON,                          /* plugged in while the screen was on */
    USB_BY_COMPUTER,                        /* a computer's bus reset woke the watch */
    USB_BY_BOOT,                            /* found when BOOT woke the watch */
    USB_BY_LOOK,                            /* found by the regular look */
} usb_found_t;

void usb_link_init(void);                   /* right after the USB driver: the pull-ups, whatever was left behind */
void usb_link_cable(usb_found_t how);       /* USB power has appeared */
void usb_link_poll(bool usb);               /* from the controller's loops, every 200 ms while awake */

void usb_link_sleep_begin(void);            /* right before light sleep: a computer may wake the watch */
bool usb_link_sleep_end(esp_err_t slept);   /* right after, with its result: true if one did (USB power is there) */

void usb_link_dump(void);                   /* SYSTEM,usb and USBLOG lines of the USB log */
