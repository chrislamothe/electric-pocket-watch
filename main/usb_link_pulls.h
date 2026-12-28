#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "hal/usb_serial_jtag_ll.h"

/*
 * The pull resistors on the USB data lines: a computer sees the watch when D+ is pulled up, and nothing else.
 *
 * The values written for the override stay in the register after the override is taken back, and they count. 0.16.3
 * to 0.19.4 left the bus this way and never wrote the pull-up back: after a cable was noticed in sleep no computer
 * saw the watch again. Plugging in again or restarting does not change the register, only cutting the power does.
 * ESP-IDF 5.5's driver does not write it either (5.1 did). So: always go back to the power-on values.
 */
static inline void usb_pulls_off(void)
{
    const usb_serial_jtag_pull_override_vals_t v = {.dp_pu = false, .dp_pd = true, .dm_pu = false, .dm_pd = true};
    usb_serial_jtag_ll_phy_enable_pull_override(&v);
}

static inline void usb_pulls_default(void)
{
    const usb_serial_jtag_pull_override_vals_t v = {.dp_pu = true, .dp_pd = false, .dm_pu = false, .dm_pd = false};
    usb_serial_jtag_ll_phy_enable_pull_override(&v);
    usb_serial_jtag_ll_phy_disable_pull_override();
    usb_serial_jtag_ll_phy_enable_pad(true);
}

/* The bits above in USB_SERIAL_JTAG_CONF0: pull override, D+ and D- pull-up and pull-down, pads on. */
#define USB_PULLS_MASK      0x5F00u
#define USB_PULLS_POWER_ON  0x4200u

static inline bool usb_pulls_ok(uint32_t conf0)
{
    return (conf0 & USB_PULLS_MASK) == USB_PULLS_POWER_ON;
}
