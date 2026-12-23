/*
 * Audio DMA at function level, record and play. HDMAC0 channel 4 (0x2C020050) is the record DMA, GIC 147 = id 0x93.
 * In movie mode the AudioService runs the microphone monitor: AudioDriver programs the record DMA one 0x1680-byte
 * chunk at a time (FUN_4055ecf0) and counts the chunks in its interrupt (AudioDriver::OnInterrupt). REC start stops the
 * monitor and waits for the last chunk (AudioService state 0xd -> 1 on driver event 0x10) before LiveViewService starts
 * the movie sequence, so without this interrupt a full press in movie mode never records (docs/movie-qemu-plan.md, S1a).
 * Playback (id 0x91 = GIC 145, the same rule) starts at FUN_4055ee40(driver, src, bytes): the buffer goes to a QEMU
 * voice (the -audiodev given; emu/targets/qemu.py passes `none`, or $KP_AUDIODEV) and the done IRQ comes after its play
 * time, which lets AudioDriver::OnInterrupt start the driver's next buffer (drv+0x84) and tell AudioService, which
 * pops the played one and sets the next: the queue drains. OnInterrupt does that for 0x91 only when the channel's stop
 * status (DMACB bits 16..18, read by the HDMAC handler at 0x4036df40) is 5 = normal end; the HDMAC registers are
 * unimplemented (read 0), so a tap after those loads gives the play and record channels the normal-end status. With
 * status 0 the done IRQ was ignored and Doom's queue only moved by its own kick and 400 ms watchdog (bursts of 4).
 * The microphone hears a steady 1 kHz tone (peak 1/8 of full scale), so a movie's sound track can be checked for gaps.
 * shortcut: no host microphone, and the other HDMAC registers stay unimplemented.
 * A play buffer can be longer than the voice has room for (a movie's are half a second): it waits in `queue`.
 * shortcut: play is fixed 48 kHz stereo s16 (the only format the driver accepts); no volume or speaker routing.
 */
#include "qemu/osdep.h"
#include "qemu/timer.h"
#include "qemu/audio.h"
#include <math.h>
#include "qapi/error.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "kp-hook.h"

#define REC_DMA_START 0x4055ECF0   /* FUN_4055ecf0(driver, dest, bytes): program and start the record DMA */
#define PLAY_DMA_START 0x4055EE40  /* FUN_4055ee40(driver, src, bytes): program and start the play DMA */
#define HDMAC_IRQ 0x4036E01C       /* HDMAC channel interrupt handler (r1 = GIC number), shared by all channels */
#define HDMAC_STATUS 0x4036DF48    /* in it: r0 = r2 = DMACB just loaded, about to be masked with 0x70000 */
#define STOP_NORMAL 0x50000        /* DMACB stop status 5: transfer ended normally */
#define REC_IRQ 147
#define PLAY_IRQ 145
#define BYTES_PER_S 192000         /* 48 kHz, 2 channels, 16 bit */

static QEMUTimer *rec_timer, *play_timer;
static AudioBackend *be;
static SWVoiceOut *voice;
static bool no_audio;
static GByteArray *queue;          /* sound the voice had no room for yet */

static uint32_t rec_dest, rec_bytes, rec_frame;   /* rec_frame: position in the tone, 48 frames a period */

static void rec_done(void *opaque)
{
    g_autofree int16_t *pcm = g_malloc(rec_bytes);

    for (uint32_t i = 0; i < rec_bytes / 4; i++) {
        pcm[2 * i] = pcm[2 * i + 1] = cpu_to_le16((int16_t)lrint(4096 * sin(2 * M_PI * rec_frame / 48)));
        rec_frame = (rec_frame + 1) % 48;
    }
    address_space_write(&address_space_memory, rec_dest, MEMTXATTRS_UNSPECIFIED, pcm, rec_bytes / 4 * 4);
    qemu_set_irq(kp_irq(REC_IRQ), 1);
}

static void play_done(void *opaque)
{
    qemu_set_irq(kp_irq(PLAY_IRQ), 1);
}

static void voice_cb(void *opaque, int avail)
{
    guint n = MIN(queue->len, (guint)MAX(avail, 0));

    if (n) {
        g_byte_array_remove_range(queue, 0, audio_be_write(be, voice, queue->data, n));
    }
}

static void arm(QEMUTimer *t, uint32_t bytes)
{
    timer_mod(t, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + (int64_t)bytes * NANOSECONDS_PER_SECOND / BYTES_PER_S);
}

static bool rec_start(ARMCPU *cpu, void *opaque)
{
    rec_dest = kp_arg(cpu, 1);
    rec_bytes = MIN(kp_arg(cpu, 2), 0x100000);
    arm(rec_timer, rec_bytes);
    return false;
}

static bool play_start(ARMCPU *cpu, void *opaque)
{
    uint32_t src = kp_arg(cpu, 1), bytes = kp_arg(cpu, 2);
    static const struct audsettings as = { 48000, 2, AUDIO_FORMAT_S16, 0 };

    if (!voice && !no_audio) {
        Error *err = NULL;
        be = audio_be_by_name("kp", &err);   /* the -audiodev of emu/targets/qemu.py: it is not QEMU's default one */
        voice = be ? audio_be_open_out(be, NULL, "kp", NULL, voice_cb, &as) : NULL;
        if (voice) {
            audio_be_set_active_out(be, voice, true);
        } else {
            no_audio = true;
            if (err) {   /* the backend opened but the voice did not: no Error set */
                error_report_err(err);
            }
        }
    }
    if (voice && bytes <= 0x100000 && queue->len <= 0x100000) {
        guint at = queue->len;

        g_byte_array_set_size(queue, at + bytes);
        kp_read(cpu, src, queue->data + at, bytes);
    }
    kp_log("[AUDIO] play %u bytes\n", bytes);
    arm(play_timer, bytes);
    return false;
}

static bool handler(ARMCPU *cpu, void *opaque)
{
    uint32_t id = cpu->env.regs[1];

    if (id == REC_IRQ || id == PLAY_IRQ) {
        qemu_set_irq(kp_irq(id), 0);   /* level held until the handler runs, as the stop status would be */
    }
    return false;
}

static bool status(ARMCPU *cpu, void *opaque)
{
    uint32_t id = cpu->env.regs[1];

    if (id == REC_IRQ || id == PLAY_IRQ) {
        cpu->env.regs[0] = cpu->env.regs[2] = STOP_NORMAL;
    }
    return false;
}

void kp_stub_audio_init(void)
{
    queue = g_byte_array_new();
    rec_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, rec_done, NULL);
    play_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, play_done, NULL);
    kp_hook(REC_DMA_START, KP_DC, rec_start, NULL);
    kp_hook(PLAY_DMA_START, KP_DC, play_start, NULL);
    kp_hook(HDMAC_IRQ, KP_DC, handler, NULL);
    kp_hook(HDMAC_STATUS, KP_DC, status, NULL);
}
