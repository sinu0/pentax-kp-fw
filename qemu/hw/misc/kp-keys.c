/*
 * KP keys, dials and lens as the CC reads them (port of emu/soc/devices/cc_keys.py; the key list and the
 * RX113 buttons are in emu/soc/keys.py and stubs/rx113.py).
 *
 * The CC builds its switch block from the key matrix (4 rows x 8 columns behind its port chip), two chip
 * ports (switch levels, lens contacts), the power monitor's switch levels (the SWITCH register, 0xD0004008),
 * SoC pins (kp-gpio) and the e-dials' click counters. The port chip is a CSIO slave on USIO ch1 (kp_keys_port_chip);
 * the e-dials are read through a firmware hook (kp_keys_edial_read, kp-ui.h). Every line is active low: a pressed
 * key reads 0.
 *
 * State, set at run time through QOM (QMP qom-set on /machine/kp-keys):
 *   keys      bit mask of pressed keys, bit i = i-th name of key-names; the camera starts with `main` down
 *   dial      mode dial code (the 4-bit code, e.g. 1 = P, 6 = Av; only the 13 positions of the DC are accepted)
 *   sfd       smart function dial, 0..7
 *   turn-fd, turn-rd, turn-sd   write: turn the front, rear or 3rd dial by N signed clicks.
 *             read: the clicks the CC has not fetched (fd, rd) or the 3rd dial's code index (sd)
 *   lens      none | ka | kaf | kaf:HEX (kaf with these 19 or 46 lens ROM bytes, or 46 + the 64-byte lens page of MakerNote
 *             tag 0x207 bytes 64..127; the host reads them from a photo, emu/kp/keys.py lens_arg)
 *   guest-ms  the guest clock in ms (read only; it stands still while a stub works on the host, see kp_time_stop)
 *   key-names comma-separated key names, in bit order (read only)
 *   matrix    rows 0..3 as the CC scans them, row 0 in the low byte; ports = port 1 | port 25 << 8;
 *             wake = the SWITCH register (read only: what the guest reads)
 *
 * The keyboard (qemu_input_handler) drives the same keys as the browser page's BUTTONS (emu/soc/viewer.py);
 * a quick tap is held down long enough for the CC's 42 ms scan, like the viewer does.
 */
#include "qemu/osdep.h"
#include "qemu/timer.h"
#include "qemu/bswap.h"
#include "hw/core/sysbus.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "ui/input.h"
#include "standard-headers/linux/input-event-codes.h"
#include "qom/object.h"
#include "kp-ui.h"
#include "system/runstate.h"

#define TYPE_KP_KEYS "kp-keys"
OBJECT_DECLARE_SIMPLE_TYPE(KpKeysState, KP_KEYS)

enum { ROW, PORT, WAKE, PIN, RX };
#define P0 0x00
#define PD 0x34
#define SWITCH_PORT 1
#define LENS_PORT 25
#define ROW_PORT 7
#define ROW_SHIFT 2
#define MIN_HOLD_NS (120 * SCALE_MS)
#define MIN_HOLD_SHUTTER_NS (350 * SCALE_MS)

static const struct { const char *name; int src; unsigned idx; uint8_t mask; } keys[] = {
    { "ok", ROW, 0, 0x01 }, { "info", ROW, 0, 0x02 }, { "menu", ROW, 0, 0x04 }, { "raw", ROW, 0, 0x08 },
    { "afmdsel", ROW, 0, 0x10 }, { "afmode", ROW, 0, 0x20 },
    { "left", ROW, 1, 0x01 }, { "right", ROW, 1, 0x02 }, { "up", ROW, 1, 0x04 }, { "down", ROW, 1, 0x08 },
    { "live", ROW, 2, 0x20 }, { "movie", ROW, 2, 0x40 }, { "erase", ROW, 2, 0x80 },
    { "usb", PORT, SWITCH_PORT, 0x04 }, { "xvavset", PORT, SWITCH_PORT, 0x08 }, { "green", PORT, SWITCH_PORT, 0x20 },
    { "main", WAKE, 0, 0x01 }, { "sws", WAKE, 0, 0x02 },
    { "swr", PIN, P0, 0x20 }, { "afstart", PIN, PD, 0x02 }, { "aelock", PIN, PD, 0x02 }, { "flpop", PIN, PD, 0x01 },
    { "disp", RX, 0, 0x04 }, { "light", RX, 0, 0x20 }, { "gps", RX, 0, 0x40 },
};
#define NKEYS ARRAY_SIZE(keys)
#define K(name) (1ull << key_bit(name))
#define RX_DOOR_CLOSED 0x80

/* mode dial: DC position codes (cc_keys.py DIAL_POSITIONS) */
static const uint8_t dial_codes[] = { 1, 5, 7, 6, 14, 15, 12, 3, 2, 10, 11, 9, 8 };
/* 14-step cyclic code of the 3rd (setting) dial in row 3 bits 0..3 (inverse of CC FUN_400d252c) */
static const uint8_t sd_codes[] = { 0xF, 0xD, 0x9, 0xB, 0x3, 0x1, 0x5, 0x7, 0x6, 0x2, 0xA, 0x8, 0xC, 0xE };
static const char *const lens_names[] = { "none", "ka", "kaf" };
static const uint8_t lens_port[] = { 0x17, 0x05, 0x0D };
uint8_t kp_keys_kaf_rom[46] = {   /* the CC's own test ROM (0x400bb85c), f/1.4 KAF lens; `kaf:HEX` replaces it */
    0x18, 0xD4, 0x2D, 0xB5, 0x86, 0x03, 0x4F, 0x41, 0x51, 0x28, 0x89, 0x3C, 0x01, 0x11, 0xA6, 0xFB, 0x00, 0x00, 0x00,   /* 19..45 zero: byte 7 bit 5 clear, the CC never reads them */
};
uint8_t kp_keys_kaf_page[64];     /* lens command 0xc0 page (this + 0x114 block); zero unless `kaf:HEX` has 110 bytes */

struct KpKeysState {
    SysBusDevice parent_obj;
    MemoryRegion iomem;
    uint64_t down;            /* pressed keys, bit = index in keys[] */
    uint8_t dial, sfd, lens;
    bool door_open;           /* card door: the RX113 switch byte bit 7 is active-low (open = 0) */
    unsigned sd_idx;
    int64_t edial[2];         /* clicks the CC has not fetched */
    uint32_t selected;        /* port 7 as the CC last wrote it */
    uint8_t chip_addr;        /* port chip: register of the next data byte, bit 7 = write */
    void (*rx_notify)(void *opaque);
    void *rx_opaque;
    /* keyboard */
    QemuInputHandlerState *input;
    bool shift;
    uint64_t held[KEY_MAX + 1];   /* keys[] mask pressed by each keyboard key */
    int64_t pressed_at[NKEYS];
    uint64_t pending;         /* released by the keyboard, still held down for the minimum time */
    QEMUTimer *release_timer;
};

static KpKeysState *the_keys;

static unsigned key_bit(const char *name)
{
    for (unsigned i = 0; i < NKEYS; i++) {
        if (!strcmp(keys[i].name, name)) {
            return i;
        }
    }
    g_assert_not_reached();
}

/* The level of a matrix row or chip port: all high but the pressed keys of that source. */
static uint8_t level(KpKeysState *s, int src, unsigned idx)
{
    uint8_t v = 0xFF;

    for (unsigned i = 0; i < NKEYS; i++) {
        if ((s->down >> i & 1) && keys[i].src == src && keys[i].idx == idx) {
            v &= ~keys[i].mask;
        }
    }
    return v;
}

static uint8_t row_value(KpKeysState *s, unsigned r)
{
    uint8_t v = level(s, ROW, r);

    if (r == 2) {
        v = (v & ~7) | s->sfd;
    } else if (r == 3) {
        v = s->dial << 4 | sd_codes[s->sd_idx];
    }
    return v;
}

static uint8_t wake_value(KpKeysState *s)
{
    return level(s, WAKE, 0) & 0x0F;   /* bit 0 main switch (0 = on), bit 1 half press */
}

uint8_t kp_keys_rx113_switch(void)
{
    return (the_keys && the_keys->door_open ? 0 : RX_DOOR_CLOSED) | (the_keys ? level(the_keys, RX, 0) & 0x64 : 0x64);
}

void kp_keys_rx113_notify(void (*notify)(void *), void *opaque)
{
    the_keys->rx_notify = notify;
    the_keys->rx_opaque = opaque;
}

static bool power_cut;

/* Auto power off: the DC has shut the camera down and the RX113 would cut the supply (kp-stub-ppu.c). */
void kp_keys_power_cut(void)
{
    power_cut = true;
    kp_disp_power_cut();
}

/* Take a new set of pressed keys; SoC pins and the RX113 follow the keys that changed. */
static void set_down(KpKeysState *s, uint64_t down)
{
    uint64_t changed = s->down ^ down;
    bool rx = false;

    if (power_cut && (down & changed)) {  /* a key press wakes the RX113: the camera boots again */
        power_cut = false;
        kp_gpio_set_level(0, KP_PP_HS, true);
        qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
    }

    s->down = down;
    for (unsigned i = 0; i < NKEYS; i++) {
        if (changed >> i & 1) {
            if (keys[i].src == PIN) {
                kp_gpio_set_level(keys[i].idx, keys[i].mask, !(down >> i & 1));
            }
            rx |= keys[i].src == RX;
        }
    }
    if (rx && s->rx_notify) {
        s->rx_notify(s->rx_opaque);
    }
}

static void port_write(KpKeysState *s, unsigned port, uint8_t value)
{
    if (port == ROW_PORT) {
        s->selected = value;
    }
}

static bool port_read(KpKeysState *s, unsigned port, uint8_t *byte)
{
    if (port == 0) {
        *byte = 0xFF;
        for (unsigned r = 0; r < 4; r++) {   /* two selected rows would short their columns together */
            if (s->selected >> (ROW_SHIFT + r) & 1) {
                *byte &= row_value(s, r);
            }
        }
    } else if (port == SWITCH_PORT) {
        *byte = level(s, PORT, SWITCH_PORT);
    } else if (port == LENS_PORT) {
        *byte = lens_port[s->lens];
    } else {
        return false;
    }
    return true;
}

/* The port chip, a CSIO slave on USIO ch1 (DpuDriver, CC and DC): a frame is an address byte (bit 7 = write), then
 * one data byte per register from there up (GetMultipleReg). Ports the model does not know read 0. */
uint8_t kp_keys_port_chip(void *opaque, uint8_t out, bool first)
{
    KpKeysState *s = the_keys;
    uint8_t in = 0;

    if (!s) {
        return 0;
    }
    if (first) {
        s->chip_addr = out;
        return 0;
    }
    if (s->chip_addr & 0x80) {
        port_write(s, s->chip_addr & 0x7F, out);
    } else {
        port_read(s, s->chip_addr, &in);
    }
    s->chip_addr++;   /* registers end at 0x1b: never carries into the write bit */
    return in;
}

uint8_t kp_keys_edial_read(unsigned ch)
{
    int64_t delta;

    if (!the_keys || ch > 1) {
        return 0;
    }
    delta = MAX(-127, MIN(127, the_keys->edial[ch]));
    the_keys->edial[ch] -= delta;
    return delta & 0xFF;
}

bool kp_keys_lens_kaf(void)
{
    return the_keys && the_keys->lens == 2;
}

/* ---- QOM properties ---- */

enum { P_KEYS, P_NAMES, P_DIAL, P_SFD, P_TFD, P_TRD, P_TSD, P_LENS, P_MATRIX, P_PORTS, P_WAKE, P_NOW, P_DOOR };

static void prop_get(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    KpKeysState *s = KP_KEYS(obj);
    int64_t n = 0;
    char *str;

    switch (GPOINTER_TO_INT(opaque)) {
    case P_KEYS: n = s->down; break;
    case P_DIAL: n = s->dial; break;
    case P_SFD: n = s->sfd; break;
    case P_TFD: n = s->edial[0]; break;
    case P_TRD: n = s->edial[1]; break;
    case P_TSD: n = s->sd_idx; break;
    case P_MATRIX: n = row_value(s, 0) | row_value(s, 1) << 8 | row_value(s, 2) << 16 | (int64_t)row_value(s, 3) << 24; break;
    case P_PORTS: n = level(s, PORT, SWITCH_PORT) | lens_port[s->lens] << 8; break;
    case P_WAKE: n = wake_value(s); break;
    case P_DOOR: n = s->door_open; break;
    case P_NOW: n = qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL); break;
    case P_LENS:
        str = g_strdup(lens_names[s->lens]);
        visit_type_str(v, name, &str, errp);
        g_free(str);
        return;
    case P_NAMES: {
        GString *g = g_string_new(NULL);

        for (unsigned i = 0; i < NKEYS; i++) {
            g_string_append_printf(g, "%s%s", i ? "," : "", keys[i].name);
        }
        str = g_string_free(g, false);
        visit_type_str(v, name, &str, errp);
        g_free(str);
        return;
    }
    }
    visit_type_int(v, name, &n, errp);
}

static void prop_set(Object *obj, Visitor *v, const char *name, void *opaque, Error **errp)
{
    KpKeysState *s = KP_KEYS(obj);
    int id = GPOINTER_TO_INT(opaque);
    int64_t n;
    char *str;

    if (id == P_LENS) {
        if (!visit_type_str(v, name, &str, errp)) {
            return;
        }
        if (!strncmp(str, "kaf:", 4)) {
            uint8_t rom[46 + 64] = {};
            unsigned k;

            for (k = 0; k < sizeof(rom) && sscanf(str + 4 + 2 * k, "%2hhx", &rom[k]) == 1; k++) {
            }
            if ((k != 19 && k != 46 && k != sizeof(rom)) || str[4 + 2 * k]) {
                error_setg(errp, "lens '%s': kaf: takes 38, 92 or 220 hex digits", str);
            } else {
                memcpy(kp_keys_kaf_rom, rom, sizeof(kp_keys_kaf_rom));
                memcpy(kp_keys_kaf_page, rom + sizeof(kp_keys_kaf_rom), sizeof(kp_keys_kaf_page));
                s->lens = 2;
            }
            g_free(str);
            return;
        }
        for (unsigned i = 0; i < ARRAY_SIZE(lens_names); i++) {
            if (!strcmp(str, lens_names[i])) {
                s->lens = i;
                g_free(str);
                return;
            }
        }
        error_setg(errp, "lens '%s': use none, ka, kaf or kaf:HEX", str);
        g_free(str);
        return;
    }
    if (!visit_type_int(v, name, &n, errp)) {
        return;
    }
    switch (id) {
    case P_KEYS:
        if (n < 0 || n >> NKEYS) {
            error_setg(errp, "keys: bits 0..%zu only", NKEYS - 1);
            return;
        }
        s->pending = 0;
        set_down(s, n);
        break;
    case P_DIAL:
        for (unsigned i = 0; i < ARRAY_SIZE(dial_codes); i++) {
            if (dial_codes[i] == n) {
                s->dial = n;
                return;
            }
        }
        error_setg(errp, "dial %" PRId64 ": not a dial position", n);
        break;
    case P_SFD:
        if (n < 0 || n > 7) {
            error_setg(errp, "sfd %" PRId64 ": expected 0..7", n);
            return;
        }
        s->sfd = n;
        break;
    case P_DOOR:
        s->door_open = n;
        if (s->rx_notify) {   /* the RX113 model keeps the byte */
            s->rx_notify(s->rx_opaque);
        }
        break;
    case P_TFD:
    case P_TRD:
        s->edial[id == P_TRD] += n;
        break;
    case P_TSD:   /* the CC negates the index delta, so decreasing the index produces positive clicks */
        n = ((int64_t)s->sd_idx - n) % (int64_t)ARRAY_SIZE(sd_codes);
        s->sd_idx = n < 0 ? n + ARRAY_SIZE(sd_codes) : n;
        break;
    default:
        error_setg(errp, "'%s' is read only", name);
    }
}

static void add_prop(Object *obj, const char *name, const char *type, int id, bool writable)
{
    object_property_add(obj, name, type, prop_get, writable ? prop_set : NULL, NULL, GINT_TO_POINTER(id));
}

/* ---- the SWITCH register ---- */

static uint64_t switch_read(void *opaque, hwaddr off, unsigned size)
{
    return (uint32_t)wake_value(opaque) >> (8 * off);
}

static void switch_write(void *opaque, hwaddr off, uint64_t val, unsigned size)
{
}

static const MemoryRegionOps switch_ops = {
    .read = switch_read,
    .write = switch_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
};

/* ---- keyboard: the browser page's BUTTONS (viewer.py), by Linux key code ---- */

static uint64_t kbd_mask(int code, bool shift)
{
    switch (code) {
    case KEY_M: return K("menu");
    case KEY_I: return K("info");
    case KEY_UP: return K("up");
    case KEY_LEFT: return K("left");
    case KEY_ENTER: case KEY_KPENTER: return shift ? K("sws") | K("swr") : K("ok");
    case KEY_RIGHT: return K("right");
    case KEY_DOWN: return K("down");
    case KEY_P: return K("disp");
    case KEY_L: return K("live");
    case KEY_SPACE: return K("sws");
    case KEY_S: return K("sws") | K("swr");
    case KEY_G: return K("green");
    case KEY_BACKSPACE: return K("erase");
    case KEY_A: return K("afstart");
    case KEY_R: return K("raw");
    }
    return 0;
}

/* a quick tap stays down for a few CC scans; the shutter needs ~300 ms for its release check */
static int64_t hold_ns(KpKeysState *s, unsigned bit, int64_t now)
{
    if (bit == key_bit("swr") ||
        (bit == key_bit("sws") && now - s->pressed_at[key_bit("swr")] < MIN_HOLD_SHUTTER_NS)) {
        return MIN_HOLD_SHUTTER_NS;
    }
    return MIN_HOLD_NS;
}

static void release_due(KpKeysState *s)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), next = INT64_MAX;
    uint64_t release = 0;

    for (unsigned i = 0; i < NKEYS; i++) {
        if (s->pending >> i & 1) {
            int64_t due = s->pressed_at[i] + hold_ns(s, i, now);

            if (due <= now) {
                release |= 1ull << i;
            } else {
                next = MIN(next, due);
            }
        }
    }
    s->pending &= ~release;
    set_down(s, s->down & ~release);
    if (s->pending) {
        timer_mod(s->release_timer, next);
    }
}

static void kbd_event(DeviceState *dev, QemuConsole *src, QemuInputEvent *evt)
{
    KpKeysState *s = KP_KEYS(dev);
    unsigned code = evt->key.key;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    uint64_t mask;

    if (code == KEY_LEFTSHIFT || code == KEY_RIGHTSHIFT) {
        s->shift = evt->key.down;
        return;
    }
    if (code > KEY_MAX) {
        return;
    }
    if (evt->key.down) {
        mask = s->held[code] ? 0 : kbd_mask(code, s->shift);
        if (code == KEY_L && mask) {   /* the live view lever toggles */
            set_down(s, s->down ^ mask);
            return;
        }
        s->held[code] = mask;
        for (unsigned i = 0; i < NKEYS; i++) {
            if (mask >> i & 1) {
                s->pressed_at[i] = now;
            }
        }
        s->pending &= ~mask;
        set_down(s, s->down | mask);
    } else if (code != KEY_L) {
        s->pending |= s->held[code];
        s->held[code] = 0;
        release_due(s);
    }
}

static const QemuInputHandler kbd_handler = {
    .name = "kp-keys",
    .mask = INPUT_EVENT_MASK_KEY,
    .event = kbd_event,
};

static void release_cb(void *opaque)
{
    release_due(opaque);
}

/* ---- device ---- */

static void kp_keys_realize(DeviceState *dev, Error **errp)
{
    KpKeysState *s = KP_KEYS(dev);
    Object *obj = OBJECT(dev);

    memory_region_init_io(&s->iomem, obj, &switch_ops, s, "kp-keys-switch", 4);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->iomem);
    s->down = K("main");   /* the camera is on */
    s->dial = 1;           /* P */
    s->sfd = 7;
    s->release_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, release_cb, s);
    add_prop(obj, "keys", "int", P_KEYS, true);
    add_prop(obj, "key-names", "str", P_NAMES, false);
    add_prop(obj, "guest-ms", "int", P_NOW, false);
    add_prop(obj, "dial", "int", P_DIAL, true);
    add_prop(obj, "sfd", "int", P_SFD, true);
    add_prop(obj, "turn-fd", "int", P_TFD, true);
    add_prop(obj, "turn-rd", "int", P_TRD, true);
    add_prop(obj, "turn-sd", "int", P_TSD, true);
    add_prop(obj, "door-open", "int", P_DOOR, true);
    add_prop(obj, "lens", "str", P_LENS, true);
    add_prop(obj, "matrix", "int", P_MATRIX, false);
    add_prop(obj, "ports", "int", P_PORTS, false);
    add_prop(obj, "wake", "int", P_WAKE, false);
    s->input = qemu_input_handler_register(dev, &kbd_handler);
    qemu_input_handler_activate(s->input);
    the_keys = s;
}

static void kp_keys_class_init(ObjectClass *oc, const void *data)
{
    DEVICE_CLASS(oc)->realize = kp_keys_realize;
}

static const TypeInfo kp_keys_info = {
    .name = TYPE_KP_KEYS,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(KpKeysState),
    .class_init = kp_keys_class_init,
};

DeviceState *kp_keys_create(hwaddr switch_reg)
{
    DeviceState *dev = qdev_new(TYPE_KP_KEYS);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    object_property_add_child(qdev_get_machine(), "kp-keys", OBJECT(dev));
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map_overlap(sbd, 0, switch_reg, 1);   /* over the power monitor's page */
    return dev;
}

static void kp_keys_register_types(void)
{
    type_register_static(&kp_keys_info);
}

type_init(kp_keys_register_types)
