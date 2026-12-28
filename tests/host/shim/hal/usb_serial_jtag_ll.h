/* The pull resistor bits of USB_SERIAL_JTAG_CONF0 and the four functions that write them, bit by bit like ESP-IDF
 * 5.5.5's hal/esp32s3/include/hal/usb_serial_jtag_ll.h: taking the override back leaves the values as they are. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct { bool dp_pu, dm_pu, dp_pd, dm_pd; } usb_serial_jtag_pull_override_vals_t;

extern uint32_t shim_conf0;
static inline void shim_bit(int bit, bool on) { shim_conf0 = on ? shim_conf0 | 1u << bit : shim_conf0 & ~(1u << bit); }

static inline void usb_serial_jtag_ll_phy_enable_pull_override(const usb_serial_jtag_pull_override_vals_t *v)
{
    shim_bit(9, v->dp_pu);
    shim_bit(10, v->dp_pd);
    shim_bit(11, v->dm_pu);
    shim_bit(12, v->dm_pd);
    shim_bit(8, true);
}
static inline void usb_serial_jtag_ll_phy_disable_pull_override(void) { shim_bit(8, false); }
static inline void usb_serial_jtag_ll_phy_enable_pad(bool on) { shim_bit(14, on); }
