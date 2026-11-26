/*
 * Doom sound effects through the KP speaker (doomgeneric DG_sound_module; no music yet).
 *
 * The firmware's AudioService plays a queue of 48 kHz 16-bit stereo PCM buffers from RAM: the movie player and the
 * debug WAV player (AudioDebug 0x409480f4) use it. We mix up to 8 effect channels (8-bit 11025 Hz DMX lumps,
 * resampled by stepping) into buffers of 1024 frames (21 ms) and keep at most QUEUE_MAX of them queued, refilled from
 * Update() once per Doom frame. Calls and offsets: docs/features.md section 11 notes; not yet heard on the camera.
 *   svc = *(FUN_408d63d8() + 4); route 1 = speaker; format {+4 rate, +8 u16 1, +10 u16 channels};
 *   descriptor {+0 addr, +4 bytes, +0xc u8 0, +0x10 tag}; queue count at svc+0x60; state svc+0x3d (1 = idle).
 * Queuing swaps the 16-bit halves of each word in place and cleans the D-cache: a buffer is the firmware's until
 * played, so we only reuse one after QUEUE_MAX newer ones were queued (2 spare buffers in the ring).
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "kphb_api.h"
#include "doomtype.h"
#include "i_sound.h"
#include "w_wad.h"
#include "z_zone.h"

extern const kphb_api_t *g_kphb_api;

#define FW_AUDIO_GET   0x408D63D8u   /* returns the holder; AudioService* at +4 (FUN_408d6588) */
#define FW_AU_ROUTE    0x406E4200u   /* (svc, 1): speaker */
#define FW_AU_CLEAR    0x406E4A00u   /* (svc): empty both queues */
#define FW_AU_FORMAT   0x406E4A48u   /* (svc, &fmt): 48000 Hz only */
#define FW_AU_VOLUME   0x406E3F4Cu   /* (svc, 0..20) */
#define FW_AU_QUEUE    0x406E494Cu   /* (svc, &desc) */
#define FW_AU_START    0x406E4ACCu   /* (svc, 1, 0): only from idle (+0x3d == 1) */
#define FW_AU_STOP     0x406E4B80u   /* (svc) */
#define FW_AU_OUTPUT   0x406E4DC4u   /* (svc): driver stereo flag + output on (FUN_405ef504 calls it for playback) */
#define FW_DRV_KICK    0x4055F584u   /* (drv): start the DMA on the driver's next buffer and clear it, what the
                                        play IRQ (AudioDriver::OnInterrupt 0x91) does when the next one is set */
#define FW_DRV_VOLUME  0x4055F6BCu   /* (drv, 0..20): what AudioService's volume setter ends in; that setter
                                        returns early when svc+0x114 is set (it logs "Debug Mode Return") */

#define RATE       48000u
#define FRAMES     2048u   /* 43 ms: more time for AudioService to set the driver's next buffer before the IRQ */
#define NBUF       6u
#define QUEUE_MAX  4u
#define NCH        8
#define VOLUME     14u   /* camera speaker volume 0..20 */

typedef struct {
    uint32_t addr, bytes, r8;
    uint8_t swap, pad[3];
    uint32_t tag, r14, r18;
} au_desc_t;   /* 0x1c bytes */

typedef struct {
    uint32_t r0, rate;
    uint16_t one, channels;
} au_fmt_t;

typedef struct {
    const uint8_t *data;   /* unsigned 8-bit samples */
    uint32_t len, pos;     /* pos: 16.16 */
    uint32_t step;         /* 16.16 source samples per output frame */
    int left, right;       /* 0..256 */
    sfxinfo_t *sfx;
} channel_t;

static uint32_t svc;
static int16_t *bufs;
static au_desc_t desc[NBUF];
static uint32_t head, queued;
static channel_t ch[NCH];
static boolean use_prefix;

/* C:\KPHB\SOUND.LOG: the service's state at start, after 5 s and at exit, to see on the card why it is silent */
static char logbuf[2048];
static uint32_t loglen, done_bufs, starts, stalls, kicks, updates, logged_5s;

static uint32_t drv_next(void) {
    uint32_t drv = *(volatile uint32_t *)(svc + 0xC0u);
    return drv ? *(volatile uint32_t *)(drv + 0x84u) : 0u;
}

static void slog_state(const char *when) {
    if (!svc || loglen > sizeof(logbuf) - 200u) return;
    volatile uint8_t *s = (volatile uint8_t *)svc;
    loglen += (uint32_t)snprintf(logbuf + loglen, sizeof(logbuf) - loglen,
        "%s t=%u state=%u 3f=%u 40=%u route=%u ac=%u ad=%u vol=%u dbg114=%u count=%u next=0x%08x queued=%u done=%u "
        "starts=%u stalls=%u kicks=%u updates=%u\r\n",
        when, g_kphb_api->ticks_ms(), s[0x3D], s[0x3F], s[0x40], s[0x41], s[0xAC], s[0xAD], s[0xB8], s[0x114],
        *(volatile uint32_t *)(svc + 0x60u), drv_next(), queued, done_bufs, starts, stalls, kicks, updates);
}

static void slog_stall(uint32_t idle_ms) {
    uint32_t drv = *(volatile uint32_t *)(svc + 0xC0u);
    if (!drv || loglen > sizeof(logbuf) - 200u) return;
    volatile uint8_t *d = (volatile uint8_t *)drv;
    loglen += (uint32_t)snprintf(logbuf + loglen, sizeof(logbuf) - loglen,
        "stall t=%u idle=%u done=%u drv5c=%u 5d=%u 5e=%u 96=%u next=0x%08x len=%u count=%u state=%u\r\n",
        g_kphb_api->ticks_ms(), idle_ms, done_bufs, d[0x5C], d[0x5D], d[0x5E], d[0x96],
        *(volatile uint32_t *)(drv + 0x84u), *(volatile uint32_t *)(drv + 0x88u),
        *(volatile uint32_t *)(svc + 0x60u), *(volatile uint8_t *)(svc + 0x3Du));
}

static void slog_flush(void) {
    uint32_t h = 0;
    g_kphb_api->file_delete("C:\\KPHB\\SOUND.LOG");
    if (!g_kphb_api->file_open("C:\\KPHB\\SOUND.LOG", KPHB_O_CREATE, &h)) return;
    g_kphb_api->file_write(h, logbuf, loglen);
    g_kphb_api->file_close(h);
}

#define FW(addr, type) ((type)(addr))

static void set_params(channel_t *c, int vol, int sep) {
    if (vol < 0) vol = 0;
    if (vol > 127) vol = 127;
    if (sep < 0) sep = 0;
    if (sep > 254) sep = 254;
    c->left = (254 - sep) * vol / 127;
    c->right = sep * vol / 127;
}

static boolean Init(boolean use_sfx_prefix) {
    use_prefix = use_sfx_prefix;
    if (g_kphb_api->version < 2u) return false;
    uint32_t holder = FW(FW_AUDIO_GET, uint32_t (*)(void))();
    svc = holder ? *(volatile uint32_t *)(holder + 4u) : 0u;
    bufs = (int16_t *)g_kphb_api->alloc(NBUF * FRAMES * 4u);
    if (!svc || !bufs) {
        g_kphb_api->printf("[DOOM] sound: no AudioService (svc=0x%08x)\n", svc);
        svc = 0;
        return false;
    }
    static au_fmt_t fmt;
    fmt.rate = RATE;
    fmt.one = 1;
    fmt.channels = 2;
    *(volatile uint32_t *)(svc + 0xCCu) = 0;   /* no listener: the movie player may have left one */
    FW(FW_AU_ROUTE, int (*)(uint32_t, uint32_t))(svc, 1u);
    FW(FW_AU_CLEAR, void (*)(uint32_t))(svc);
    int ok = FW(FW_AU_FORMAT, int (*)(uint32_t, au_fmt_t *))(svc, &fmt);
    FW(FW_AU_VOLUME, int (*)(uint32_t, uint32_t))(svc, VOLUME);
    uint32_t drv = *(volatile uint32_t *)(svc + 0xC0u);
    if (drv) {
        FW(FW_DRV_VOLUME, void (*)(uint32_t, uint32_t))(drv, VOLUME);   /* also when the service skipped it */
        FW(FW_AU_OUTPUT, void (*)(uint32_t))(svc);
    }
    head = queued = 0;
    memset(ch, 0, sizeof(ch));
    g_kphb_api->printf("[DOOM] sound: AudioService 0x%08x format %d state %u\n", svc, ok,
                       *(volatile uint8_t *)(svc + 0x3Du));
    loglen = (uint32_t)snprintf(logbuf, sizeof(logbuf), "svc=0x%08x drv=0x%08x format_ok=%d volume=%u\r\n",
                                svc, drv, ok, VOLUME);
    slog_state("init");
    slog_flush();
    return true;
}

static void Shutdown(void) {
    if (!svc) return;
    slog_state("exit");
    slog_flush();
    FW(FW_AU_STOP, int (*)(uint32_t))(svc);
    g_kphb_api->sleep_ms(60);   /* let the DMA finish its buffer before Doom's memory goes */
    FW(FW_AU_CLEAR, void (*)(uint32_t))(svc);
    svc = 0;
    g_kphb_api->free(bufs);
    bufs = NULL;
}

static int GetSfxLumpNum(sfxinfo_t *sfx) {
    char name[9];
    if (sfx->link) sfx = sfx->link;
    if (use_prefix) {
        name[0] = 'd';
        name[1] = 's';
        strncpy(name + 2, sfx->name, 6);
        name[8] = 0;
    } else {
        strncpy(name, sfx->name, 8);
        name[8] = 0;
    }
    return W_GetNumForName(name);
}

static void mix(int16_t *out) {
    for (uint32_t f = 0; f < FRAMES; f++) {
        int l = 0, r = 0;
        for (int i = 0; i < NCH; i++) {
            channel_t *c = &ch[i];
            if (!c->data) continue;
            uint32_t idx = c->pos >> 16;
            if (idx >= c->len) {
                c->data = NULL;
                continue;
            }
            int s = ((int)c->data[idx] - 128) << 8;
            l += (s * c->left) >> 8;
            r += (s * c->right) >> 8;
            c->pos += c->step;
        }
        out[f * 2u] = (int16_t)(l > 32767 ? 32767 : (l < -32768 ? -32768 : l));
        out[f * 2u + 1u] = (int16_t)(r > 32767 ? 32767 : (r < -32768 ? -32768 : r));
    }
}

static void queue_one(void) {
    int16_t *b = bufs + head * FRAMES * 2u;
    mix(b);
    au_desc_t *d = &desc[head];
    memset(d, 0, sizeof(*d));
    d->addr = (uint32_t)b;
    d->bytes = FRAMES * 4u;
    d->tag = 0xFF;
    FW(FW_AU_QUEUE, int (*)(uint32_t, au_desc_t *))(svc, d);
    head = (head + 1u) % NBUF;
    queued++;
}

/*
 * The driver plays one buffer and holds one "next" (drv+0x84); its play-done IRQ starts that next one and only then
 * does AudioService (message 17, 0x406e5388) pop the played buffer and set the next from the queue's second entry.
 * The queue call fills the next slot only when it is empty and the queue is not, and the start handler (0x406e5ab4)
 * overwrites it and clears it: so everything queued before the start ran is lost as "next" and the DMA stops after
 * the first buffer (seen on the KP: done=1, then nothing). Hence: start with one buffer, queue the rest once playing.
 */
static uint32_t last_progress;

static void Update(void) {
    if (!svc) return;
    volatile uint8_t *st = (volatile uint8_t *)(svc + 0x3Du);
    uint32_t fw = *(volatile uint32_t *)(svc + 0x60u);
    uint32_t now = g_kphb_api->ticks_ms();
    updates++;
    if (fw < queued) {   /* the firmware finished (or dropped) the oldest ones */
        done_bufs += queued - fw;
        last_progress = now;
    }
    queued = fw;
    if (*st == 1u) {   /* idle: at first, after an underrun or after the watchdog's stop */
        if (fw) FW(FW_AU_CLEAR, void (*)(uint32_t))(svc);
        queued = 0;
        queue_one();
        FW(FW_AU_START, int (*)(uint32_t, uint32_t, uint32_t))(svc, 1u, 0u);
        starts++;
        for (int i = 0; i < 20 && *st != 3u; i++) g_kphb_api->sleep_ms(1);   /* AudioService task runs the start */
        last_progress = now;
    }
    if (*st != 3u) return;
    while (queued < QUEUE_MAX) queue_one();
    uint32_t drv = *(volatile uint32_t *)(svc + 0xC0u);
    if (now - last_progress > 2u * FRAMES * 1000u / RATE && drv && *(volatile uint32_t *)(drv + 0x84u) &&
        *(volatile uint8_t *)(drv + 0x5Eu) == 1u && kicks < 1000u) {
        /* KP: the play IRQ came before AudioService had set the next buffer, so the DMA stopped with a next one
           waiting (drv+0x5e still 1). Start it the way the IRQ would; no gap beyond the one buffer */
        FW(FW_DRV_KICK, void (*)(uint32_t))(drv);
        kicks++;
        last_progress = now;
    }
    if (now - last_progress > 400u) {
        /* shortcut: a stalled DMA (KP: stopped after 87 buffers with the next one set) is stopped and restarted,
           a ~0.3 s gap; the first stalls are logged with the driver's flags to find the cause */
        if (stalls < 3u) slog_stall(now - last_progress);
        FW(FW_AU_STOP, int (*)(uint32_t))(svc);
        stalls++;
        last_progress = now;
    }
    if (!logged_5s && now > 5000u && updates > 100u) {
        logged_5s = 1;
        slog_state("running");
        slog_flush();
    }
}

static void UpdateSoundParams(int channel, int vol, int sep) {
    if (channel >= 0 && channel < NCH) set_params(&ch[channel], vol, sep);
}

static int StartSound(sfxinfo_t *sfx, int channel, int vol, int sep) {
    if (!svc || channel < 0 || channel >= NCH) return -1;
    int lump = sfx->lumpnum;
    if (lump < 0) return -1;
    const uint8_t *data = W_CacheLumpNum(lump, PU_STATIC);
    uint32_t lumplen = W_LumpLength(lump);
    if (lumplen < 8u + 32u || data[0] != 3 || data[1] != 0) return -1;   /* DMX format 3 */
    uint32_t rate = data[2] | (data[3] << 8);
    uint32_t len = data[4] | (data[5] << 8) | (data[6] << 16) | ((uint32_t)data[7] << 24);
    if (len > lumplen - 8u || len <= 32u) return -1;
    channel_t *c = &ch[channel];
    c->data = NULL;   /* Update runs in this same task: no race with the mixer */
    c->len = len - 32u;   /* DMX pads 16 bytes before and after the samples */
    c->pos = 0;
    c->step = (rate << 16) / RATE;
    c->sfx = sfx;
    set_params(c, vol, sep);
    c->data = data + 8u + 16u;
    return channel;
}

static void StopSound(int channel) {
    if (channel >= 0 && channel < NCH) ch[channel].data = NULL;
}

static boolean SoundIsPlaying(int channel) {
    return channel >= 0 && channel < NCH && ch[channel].data != NULL;
}

static void CacheSounds(sfxinfo_t *sounds, int num_sounds) {
    (void)sounds;
    (void)num_sounds;
}

static snddevice_t devices[] = {SNDDEVICE_SB, SNDDEVICE_PAS, SNDDEVICE_GUS, SNDDEVICE_WAVEBLASTER,
                                SNDDEVICE_SOUNDCANVAS, SNDDEVICE_AWE32};

sound_module_t DG_sound_module = {
    devices, sizeof(devices) / sizeof(devices[0]),
    Init, Shutdown, GetSfxLumpNum, Update, UpdateSoundParams, StartSound, StopSound, SoundIsPlaying, CacheSounds,
};

/* shortcut: no music (MUS -> OPL synthesis); the module only keeps Doom happy */
static boolean MusInit(void) { return true; }
static void MusNone(void) {}
static void MusVolume(int v) { (void)v; }
static void *MusRegister(void *data, int len) { (void)data; (void)len; return NULL; }
static void MusUnregister(void *h) { (void)h; }
static void MusPlay(void *h, boolean loop) { (void)h; (void)loop; }
static boolean MusPlaying(void) { return false; }

music_module_t DG_music_module = {
    devices, sizeof(devices) / sizeof(devices[0]),
    MusInit, MusNone, MusVolume, MusNone, MusNone, MusRegister, MusUnregister, MusPlay, MusNone, MusPlaying, NULL,
};

/* config variables and the Timidity hook that FEATURE_SOUND builds expect (i_sdlsound.c / dummy.c normally) */
int use_libsamplerate = 0;
float libsamplerate_scale = 0.65f;
char *timidity_cfg_path = "";
void I_InitTimidityConfig(void) {}
