/*
 * RX113 body microcontroller, faked at the CpuCommunication boundary (port of emu/soc/stubs/rx113.py;
 * the protocol notes are there). HandShake succeeds if the DC calls it within 2 s; Transact answers a
 * command with its information block, or with the next message the RX113 queued (power-on, version,
 * switch after the handshake); IsSshsHigh says a message waits, and SSHS (external interrupt 17) is pulsed for it.
 * The switch block follows kp-keys (disp, light, gps buttons: kp_keys_rx113_switch); the other information
 * blocks stay at zero. shortcut: no `rx113_log`.
 *
 * Two repairs for a slow host (docs/qemu-plan.md, lost RX113 presses), both checked where the DC's SwitchService
 * (BuildSwitchInfo) reads the CC's switch block, about every 80 ms: a pressed button stays down until the DC has read
 * it down (its task can stay away for over a second of guest time, and a 200 ms press came and went unseen), and the
 * switch message goes out again when the block still disagrees 100 ms after it was sent (the DC's single-slot
 * CoreCommunicationService message or the IPCU mailbox was overwritten before the CC got the 0x2a00). shortcut: two
 * presses within one unseen window merge into one.
 */
#include "qemu/osdep.h"
#include "qemu/timer.h"
#include "kp-hook.h"
#include "kp-ui.h"

#define HANDSHAKE 0x4041B48C     /* CpuHandShakeService::HandShake(this) -> 0 ok, 1 timeout; result byte at this+0x2c */
#define TRANSACT 0x40378CC8      /* CpuCommunication::Transact(this, Packet *request, Packet *answer) -> 0 ok */
#define IS_SSHS_HIGH 0x4037922C  /* CpuCommunication::IsSshsHigh(this) */
#define BUILD_SWITCH_INFO 0x403753FC  /* DC SwitchService::BuildSwitchInfo: reads the CC's switch block */
#define BLOCK_RX (0x41300020 + 12) /* switch block byte 12 = RX113 switch byte 0 (the CC copies it there) */
#define BUTTONS 0x64             /* disp, light, gps in switch byte 0, 0 = pressed */
#define UNSEEN_MAX_MS 3000       /* a DC that never reads (SD Writer, power cut) gets the release after this */
#define RESEND_MS 100            /* the switch message reaches the block in a few ms */
#define SSHS_PIN 17        /* external interrupt 17, GIC 189 */
#define SSHS_RETRY_MS 5
#define HS_DTOC2_MS 2000         /* RX113: wait DSP_TO_CPU_2 low, then DSP_TO_CPU_1 high */
#define HS_DTOC1_MS 10000
#define MAX_DATA 0xFE            /* byte mode: the length byte */
#define CMD_NULL 0x00
#define CMD_SWITCH 0x41
#define CMD_VERSION 0x4E
#define CMD_POWER_ON 0x58

/* CpuCommunication+0x34 selects the packet size: 0 = byte by byte, else fixed packets (command, data, checksum) */
static const int packet_size[] = { 0, 0x10, 0x18, 0x20, 0x30 };
/* Answer payload length by command (tables at 0x40aa80ca..0x40aa811d); 0: answers without payload */
static const uint8_t answer_len[256] = {
    [0x40] = 3, [0x41] = 5, [0x47] = 4, [0x4E] = 10, [0x51] = 39, [0x53] = 2, [0x58] = 2, [0x5E] = 39,
    [0x5F] = 26, [0x72] = 1, [0x73] = 1, [0x74] = 1, [0x7E] = 5, [0x7F] = 1, [0x88] = 1,
};

static struct {
    uint8_t info[256][39];
    GQueue queue;   /* messages waiting for the DC: GByteArray, command then payload */
    GQueue parts;   /* rest of the message being sent: GByteArray, command, index, data */
    bool timer_set;
    bool dtoc_late;  /* the 2 s wait for DSP_TO_CPU_2 is over */
    uint8_t unseen;  /* buttons pressed that the DC has not read down yet: kept down */
    uint8_t changed; /* buttons the switch message changed that the block does not show yet */
    int64_t sent_ms; /* when the switch message last went out */
    enum { HANDSHAKE_WAIT, ACTIVE, SD_BOOT_HOLD } state;
    int64_t start_ms;
    QEMUTimer *sshs, *dtoc, *unseen_cap;
} rx;

static void schedule(int ms);

static void send_msg(uint8_t cmd)
{
    if (cmd == CMD_SWITCH) {
        rx.sent_ms = qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL);
    }
    GByteArray *m = g_byte_array_new();

    g_byte_array_append(m, &cmd, 1);
    g_byte_array_append(m, rx.info[cmd], answer_len[cmd]);
    g_queue_push_tail(&rx.queue, m);
    schedule(1);
}

static void raise_sshs(void *opaque)
{
    rx.timer_set = false;
    if (rx.queue.length || rx.parts.length) {
        qemu_irq_pulse(kp_ext_irq(SSHS_PIN));  /* the handler asks IsSshsHigh, then sends the empty command */
        schedule(SSHS_RETRY_MS);
    }
}

static void schedule(int ms)
{
    if (!rx.timer_set && (rx.queue.length || rx.parts.length)) {
        rx.timer_set = true;
        timer_mod(rx.sshs, qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + ms);
    }
}

static void switch_changed(void *opaque)
{
    uint8_t now = kp_keys_rx113_switch(), pressed = rx.info[CMD_SWITCH][0] & ~now & BUTTONS;

    if (pressed) {
        rx.unseen |= pressed;
        timer_mod(rx.unseen_cap, qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + UNSEEN_MAX_MS);
    }
    now &= ~rx.unseen;
    if (now == rx.info[CMD_SWITCH][0]) {
        return;   /* a release that waits for the DC */
    }
    rx.changed |= (rx.info[CMD_SWITCH][0] ^ now) & BUTTONS;
    rx.info[CMD_SWITCH][0] = now;
    if (rx.state == ACTIVE) {
        send_msg(CMD_SWITCH);
    }
}

static void unseen_expired(void *opaque)
{
    rx.unseen = 0;
    switch_changed(NULL);
}

/* The DC reads the switch block: the buttons it finds down are seen (a release that waited goes out now); a change
 * the block still lacks lost its message. Only our own changes: a CC record (the agent's hold) may differ for good. */
static bool build_switch_info(ARMCPU *cpu, void *opaque)
{
    uint8_t block;

    kp_read(cpu, BLOCK_RX, &block, 1);
    rx.changed &= block ^ rx.info[CMD_SWITCH][0];
    if (rx.unseen & ~block) {
        rx.unseen &= block;
        switch_changed(NULL);
    } else if (rx.changed && rx.state == ACTIVE && !rx.queue.length && !rx.parts.length && qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) - rx.sent_ms > RESEND_MS) {
        /* only when nothing is still queued or half sent: a slow DC would otherwise pile up copies */
        send_msg(CMD_SWITCH);
    }
    return false;
}

static void hs_error(void)
{
    kp_log("rx113: HS Timeout, waiting for DSP_TO_CPU_1 High.\n");
    kp_log("rx113: HS Timeout, waiting for DSP_TO_CPU_1 Low.\n");
    kp_log("rx113: HS error, SD BOOT mode.\n");
    rx.state = SD_BOOT_HOLD;
}

static void dtoc_timeout(void *opaque)
{
    if (rx.state != HANDSHAKE_WAIT) {
        return;
    }
    if (!rx.dtoc_late) {
        kp_log("rx113: HS Timeout, waiting for DSP_TO_CPU_2 Low.\n");
        rx.dtoc_late = true;
        timer_mod(rx.dtoc, qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + HS_DTOC1_MS);
    } else {
        hs_error();
    }
}

static bool handshake(ARMCPU *cpu, void *opaque)
{
    uint32_t this = kp_arg(cpu, 0);

    if (rx.state == HANDSHAKE_WAIT && qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) - rx.start_ms > HS_DTOC2_MS) {
        hs_error();  /* too late: the RX113 still answers, but counts the handshake as failed */
    } else if (rx.state == SD_BOOT_HOLD) {  /* after 12 s nobody answers */
        kp_w8(cpu, this + 0x2C, 1);
        return kp_return(cpu, 1);
    } else {
        rx.state = ACTIVE;
        send_msg(CMD_POWER_ON);
        send_msg(CMD_VERSION);
        send_msg(CMD_SWITCH);
    }
    kp_w8(cpu, this + 0x2C, 0);
    return kp_return(cpu, 0);
}

/* Split a payload into packets of `room` bytes, each (command, index, data). */
static void split(uint8_t cmd, const uint8_t *payload, int len, int room, bool front)
{
    GQueue parts = G_QUEUE_INIT;

    for (int i = 0, at = 0; at < MAX(len, 1); i++, at += room) {
        GByteArray *p = g_byte_array_new();
        uint8_t head[2] = { cmd, i };

        g_byte_array_append(p, head, 2);
        g_byte_array_append(p, payload + at, MIN(room, len - at));
        g_queue_push_tail(&parts, p);
    }
    while (parts.length) {
        if (front) {
            g_queue_push_head(&rx.parts, g_queue_pop_tail(&parts));
        } else {
            g_queue_push_tail(&rx.parts, g_queue_pop_head(&parts));
        }
    }
}

static bool transact(ARMCPU *cpu, void *opaque)
{
    uint32_t this = kp_arg(cpu, 0), request = kp_arg(cpu, 1), answer = kp_arg(cpu, 2);
    uint8_t cmd, mode, body[MAX_DATA + 1] = { 0 };
    int fixed, room, len;
    GByteArray *part;

    kp_read(cpu, request, &cmd, 1);
    kp_read(cpu, this + 0x34, &mode, 1);
    fixed = packet_size[MIN(mode, ARRAY_SIZE(packet_size) - 1)];
    room = fixed ? fixed - 3 : MAX_DATA - 1;  /* payload bytes per packet, after the index byte */
    if (answer_len[cmd]) {
        split(cmd, rx.info[cmd], answer_len[cmd], room, true);
    } else if (!rx.parts.length && rx.queue.length) {
        GByteArray *m = g_queue_pop_head(&rx.queue);

        split(m->data[0], m->data + 1, m->len - 1, room, false);
        g_byte_array_unref(m);
    }
    part = g_queue_pop_head(&rx.parts);
    len = part ? part->len - 1 : 1;  /* index byte and data */
    if (part) {
        memcpy(body, part->data + 1, len);
    }
    kp_w8(cpu, answer, part ? part->data[0] : CMD_NULL);
    if (fixed) {
        len = fixed - 2;
    }
    kp_write(cpu, kp_r32(cpu, answer + 4), body, len);
    kp_w32(cpu, answer + 8, fixed || (part && part->len > 2) ? len : 0);
    kp_w32(cpu, this + 0x2C, 0);
    if (part) {
        g_byte_array_unref(part);
    }
    schedule(1);
    return kp_return(cpu, 0);
}

static bool is_sshs_high(ARMCPU *cpu, void *opaque)
{
    return kp_return(cpu, rx.queue.length || rx.parts.length);
}

void kp_stub_rx113_init(void)
{
    rx.info[CMD_SWITCH][0] = kp_keys_rx113_switch();
    kp_keys_rx113_notify(switch_changed, NULL);
    rx.start_ms = qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL);
    rx.sshs = timer_new_ms(QEMU_CLOCK_VIRTUAL, raise_sshs, NULL);
    rx.dtoc = timer_new_ms(QEMU_CLOCK_VIRTUAL, dtoc_timeout, NULL);
    rx.unseen_cap = timer_new_ms(QEMU_CLOCK_VIRTUAL, unseen_expired, NULL);
    timer_mod(rx.dtoc, rx.start_ms + HS_DTOC2_MS);
    kp_hook(HANDSHAKE, KP_DC, handshake, NULL);
    kp_hook(TRANSACT, KP_DC, transact, NULL);
    kp_hook(IS_SSHS_HIGH, KP_DC, is_sshs_high, NULL);
    kp_hook(BUILD_SWITCH_INFO, KP_DC, build_switch_info, NULL);
}
