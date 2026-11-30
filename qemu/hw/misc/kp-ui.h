/*
 * What the KP display and key devices export (kp-disp.c, kp-keys.c): created by the board,
 * used by the firmware hooks. Python reference: emu/soc/devices/{disp,cc_keys}.py, emu/soc/frame.py.
 */
#ifndef HW_MISC_KP_UI_H
#define HW_MISC_KP_UI_H

#include "hw/core/qdev.h"
#include "hw/core/irq.h"

/* Display controller at `base` (0x200C0000, 0x8000 bytes); outputs: HDMI vsync (GIC 77), LCD vsync (GIC 76).
 * QOM path /machine/kp-disp; its graphic console is the 720x480 LCD picture (QMP screendump). */
DeviceState *kp_disp_create(hwaddr base, qemu_irq hdmi_irq, qemu_irq lcd_irq);

/* Auto power off: the display outputs stop, the LCD picture is black. */
void kp_disp_power_cut(void);

/* Key and dial state; `switch_reg` = 0xD0004008, the power monitor's switch levels (overlaid on kp-pmon).
 * QOM path /machine/kp-keys. */
DeviceState *kp_keys_create(hwaddr switch_reg);

/* CC side, for the hooks that replace the CC's port chip (emu/soc/devices/cc_keys.py):
 *  PORT_WRITE 0x4002D60C  Modify(this, port, clear, set)  -> kp_keys_port_write(port, clear, set)
 *  PORT_BYTE  0x4002C71C  r5 = port, r0 = byte read       -> if (kp_keys_port_read(r5, &b)) r0 = b
 *  EDIAL_READ 0x400D4104  (obj, ch)                       -> r0 = kp_keys_edial_read(ch)
 *  KAF_ROM_READ 0x400BAB20 when kp_keys_lens_kaf(): write kp_keys_kaf_rom (first 19 bytes) to arg0 + 0xE4;
 *  KAF_ROM_BYTES 0x400BA864 (this, first, count) when kp_keys_lens_kaf(): rom[first..first+count) to this + 0xE4 + first;
 *  KAF_PAGE_BYTE 0x400BDAB4 in FUN_400bda14's read loop, r0 = byte, r5 = index: r0 = kp_keys_kaf_page[r5] for a kaf lens */
void kp_keys_port_write(unsigned port, uint32_t clear, uint32_t set);
bool kp_keys_port_read(unsigned port, uint8_t *byte);
uint8_t kp_keys_edial_read(unsigned ch);
bool kp_keys_lens_kaf(void);
extern uint8_t kp_keys_kaf_rom[46];
extern uint8_t kp_keys_kaf_page[64];

/* RX113 buttons (disp, light, gps; rx113.py SWITCH_BUTTONS): switch byte 0 as the RX113 reports it (door closed |
 * released buttons). `notify` runs when a button changes: the hook then sends CMD_SWITCH. */
uint8_t kp_keys_rx113_switch(void);
void kp_keys_rx113_notify(void (*notify)(void *opaque), void *opaque);

/* The camera cut its own power (auto power off): the next key press switches it on again, a reset. */
void kp_keys_power_cut(void);
#define KP_PP_HS 0x80   /* P0 bit 7, PP_Hs: the PPU answers the DC's shutdown request by pulling it low */

/* kp-gpio.c: set the level of input pins in port byte `port` (offset in PDR, 0x00 = P0) */
void kp_gpio_set_level(unsigned port, uint8_t mask, bool high);
bool kp_gpio_get_level(unsigned port, uint8_t mask);

#endif
