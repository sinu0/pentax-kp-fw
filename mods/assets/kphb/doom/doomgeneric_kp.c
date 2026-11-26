/*
 * doomgeneric platform backend for Pentax KP (fw 1.31, KPHB API v1).
 *
 * Video:  320x200 DG_ScreenBuffer (0x00RRGGBB) -> 2x scaled (640x400) centered
 *         at (40, 40) on 720x480 RGBA8888 LCD OSD1 (0x200C7000).
 * Input:  CC switch block (0x41300020) via api->key_is_down:
 *           UP/DOWN/LEFT/RIGHT -> arrows
 *           OK                 -> ENTER
 *           MENU               -> ESCAPE
 *           INFO / GREEN       -> USE (space)
 *           SWR / SWS / AF     -> FIRE
 *           ERASE              -> quit Doom cleanly back to stock Pentax GUI
 * WAD:    C:\KPHB\DOOM1.WAD
 */
#include <stdint.h>
#include <stddef.h>
#include "kphb_api.h"
#include "doomgeneric.h"
#include "i_sound.h"
#include "doomkeys.h"

const kphb_api_t *g_kphb_api = NULL;

static uint32_t *g_osd_fb = NULL;
static uint32_t g_orig_fb = 0;
static uint32_t g_orig_w = 0;
static uint32_t g_orig_h = 0;
static uint32_t g_orig_pitch = 0;
static uint32_t g_frame_count = 0;
static int g_quit = 0;
static int g_main_was_on = 0;

/* Firmware 1.31 µITRON task helpers (verified in SYS_sustsk_2 / SYS_rsmtsk_2) */
#define FW_GET_TSK_NAME 0x407402C8u  /* const char *FUN_407402c8(int tid), tid=1..0x96 */
#define FW_SUS_TSK      0x403C348Cu  /* int FUN_403c348c(int tid) -> 0 ok */
#define FW_RSM_TSK      0x403E4690u  /* int rsm_tsk(int tid) -> 0 ok */
#define MAX_SUSP_TASKS  16u

static int32_t g_susp_tids[MAX_SUSP_TASKS];
static uint32_t g_susp_count = 0;

/* Stock DC tasks that react to buttons, shutter release, or redraw LCD OSD1.
 * Suspending them while Doom runs stops background camera actions and shutter/OSD
 * conflicts while keeping CC switch scanning (0x41300020) and FileSystemService live. */
static const char *const g_block_tasks[] = {
    "ReleaseDriveService",
    "ReleaseCheckService",
    "SwitchService",
    "Scheduler",
    "AppSwitcher",
    "CameraUiService",
    "GuiApp",
    "SchdlrGui",
    "SchedulerUi",
    "AESwitchDial",
};

static int str_eq_local(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        if (*a != *b) return 0;
        a++; b++;
    }
    return *a == *b;
}

static void suspend_camera_tasks(void) {
    const char *(*get_name)(int) = (const char *(*)(int))FW_GET_TSK_NAME;
    int (*sus_fn)(int) = (int (*)(int))FW_SUS_TSK;
    g_susp_count = 0;
    for (int tid = 1; tid <= 0x96; tid++) {
        const char *name = get_name(tid);
        if (!name || !name[0]) continue;
        for (uint32_t i = 0; i < sizeof(g_block_tasks) / sizeof(g_block_tasks[0]); i++) {
            if (str_eq_local(name, g_block_tasks[i])) {
                int rc = sus_fn(tid);
                if (rc == 0 && g_susp_count < MAX_SUSP_TASKS) {
                    g_susp_tids[g_susp_count++] = tid;
                }
                g_kphb_api->printf("[DOOM] suspend tid=%d (%s) rc=%d\n", tid, name, rc);
                break;
            }
        }
    }
}

static void resume_camera_tasks(void) {
    int (*rsm_fn)(int) = (int (*)(int))FW_RSM_TSK;
    for (int i = (int)g_susp_count - 1; i >= 0; i--) {
        int rc = rsm_fn(g_susp_tids[i]);
        g_kphb_api->printf("[DOOM] resume tid=%d rc=%d\n", g_susp_tids[i], rc);
    }
    g_susp_count = 0;
}

/* Key mapping & event queue */
typedef struct {
    uint32_t kp_id;
    unsigned char doom_key;
} key_map_t;

static const key_map_t g_keymap[] = {
    { KPHB_KEY_UP,      KEY_UPARROW    },
    { KPHB_KEY_DOWN,    KEY_DOWNARROW  },
    { KPHB_KEY_LEFT,    KEY_LEFTARROW  },
    { KPHB_KEY_RIGHT,   KEY_RIGHTARROW },
    { KPHB_KEY_OK,      KEY_ENTER      },
    { KPHB_KEY_MENU,    KEY_ESCAPE     },
    { KPHB_KEY_INFO,    KEY_USE        },
    { KPHB_KEY_GREEN,   KEY_USE        },
    { KPHB_KEY_SWR,     KEY_FIRE       },
    { KPHB_KEY_SWS,     KEY_FIRE       },
    { KPHB_KEY_AFSTART, KEY_FIRE       },
    { KPHB_KEY_RAW,     KEY_FIRE       },
};

#define KEYMAP_LEN (sizeof(g_keymap) / sizeof(g_keymap[0]))
#define KEYQ_SIZE  32u

static uint8_t  g_prev_state[KEYMAP_LEN];
static uint16_t g_keyq[KEYQ_SIZE];
static uint32_t g_keyq_r = 0;
static uint32_t g_keyq_w = 0;

static void keyq_push(int pressed, unsigned char key) {
    uint32_t next = (g_keyq_w + 1u) % KEYQ_SIZE;
    if (next != g_keyq_r) {
        g_keyq[g_keyq_w] = (uint16_t)(((pressed ? 1u : 0u) << 8) | key);
        g_keyq_w = next;
    }
}

static void poll_keys(void) {
    if (g_kphb_api->key_is_down(KPHB_KEY_ERASE)) {
        g_quit = 1;
        return;
    }
    if (g_main_was_on && !g_kphb_api->key_is_down(KPHB_KEY_MAIN)) {
        g_quit = 1;
        return;
    }
    for (uint32_t i = 0; i < KEYMAP_LEN; i++) {
        uint8_t down = (uint8_t)g_kphb_api->key_is_down(g_keymap[i].kp_id);
        if (down != g_prev_state[i]) {
            g_prev_state[i] = down;
            keyq_push(down, g_keymap[i].doom_key);
        }
    }
}

extern void kp_libc_cleanup(void);
static int g_api_paused = 0;   /* camera paused through the loader (API v2), else by our own task list */

static void pause_camera(void) {
    if (g_kphb_api->version >= 2u && g_kphb_api->camera_pause(1) > 0) {
        g_api_paused = 1;
    } else {
        suspend_camera_tasks();
    }
}

static void resume_camera(void) {
    if (g_api_paused) {
        g_kphb_api->camera_pause(0);
        g_api_paused = 0;
    } else {
        resume_camera_tasks();
    }
}

void kp_doom_exit(int code) {
    g_kphb_api->printf("[DOOM] exit(%d) frames=%u at %u ms\n",
                       code, g_frame_count, g_kphb_api->ticks_ms());
    if (g_orig_fb) {
        g_kphb_api->osd_set_fb(g_orig_fb, g_orig_w, g_orig_h, g_orig_pitch);
    }
    I_ShutdownSound();   /* stop the speaker DMA before Doom's memory is given back */
    if (g_osd_fb) {
        g_kphb_api->free(g_osd_fb);
        g_osd_fb = NULL;
    }
    kp_libc_cleanup();
    resume_camera();
    g_kphb_api->exit_task();
}

void DG_Init(void) {
    /* Wait until stock GUI brings up and unblanks LCD OSD1 */
    for (uint32_t i = 0; i < 200; i++) {
        uint32_t out_trg = *(volatile uint32_t *)0x200C5100u;
        uint32_t out_fdo = *(volatile uint32_t *)0x200C5410u;
        g_orig_fb = g_kphb_api->osd_get_fb(&g_orig_w, &g_orig_h, &g_orig_pitch);
        if ((out_trg & 3u) == 3u && (out_fdo & 1u) == 0u &&
            g_orig_fb != 0u && g_orig_w == KPHB_LCD_W && g_orig_h == KPHB_LCD_H) {
            break;
        }
        g_kphb_api->sleep_ms(20);
    }

    /* Record whether MAIN power switch reads active-on so flipping it OFF exits cleanly */
    g_main_was_on = g_kphb_api->key_is_down(KPHB_KEY_MAIN) ? 1 : 0;

    /* Pause stock UI / input / shutter tasks before taking over LCD OSD1 */
    pause_camera();

    uint32_t fb_bytes = KPHB_LCD_W * KPHB_LCD_H * 4u;
    g_osd_fb = (uint32_t *)g_kphb_api->alloc(fb_bytes);
    if (g_osd_fb) {
        for (uint32_t i = 0; i < KPHB_LCD_W * KPHB_LCD_H; i++) {
            g_osd_fb[i] = 0xFF000000u; /* opaque black border */
        }
        g_kphb_api->dcache_clean(g_osd_fb, fb_bytes);
        g_kphb_api->osd_set_fb((uint32_t)g_osd_fb, KPHB_LCD_W, KPHB_LCD_H, KPHB_LCD_PITCH);
    }
    g_kphb_api->printf("[DOOM] DG_Init ok fb=0x%08x (orig=0x%08x) at %u ms\n",
                       (uint32_t)g_osd_fb, g_orig_fb, g_kphb_api->ticks_ms());
}

void DG_DrawFrame(void) {
    if (!g_osd_fb || !DG_ScreenBuffer) return;

    /* 320x200 (0x00RRGGBB) -> 2x scaled 640x400 centered at (40, 40) on 720x480 RGBA8888 */
    const uint32_t x_off = (KPHB_LCD_W - DOOMGENERIC_RESX * 2u) / 2u; /* 40 */
    const uint32_t y_off = (KPHB_LCD_H - DOOMGENERIC_RESY * 2u) / 2u; /* 40 */

    for (uint32_t y = 0; y < DOOMGENERIC_RESY; y++) {
        const uint32_t *src = (const uint32_t *)DG_ScreenBuffer + y * DOOMGENERIC_RESX;
        uint32_t *dst0 = g_osd_fb + (y_off + y * 2u) * KPHB_LCD_W + x_off;
        uint32_t *dst1 = dst0 + KPHB_LCD_W;
        for (uint32_t x = 0; x < DOOMGENERIC_RESX; x++) {
            uint32_t p = src[x];
            uint32_t px = 0xFF000000u | ((p & 0xFFu) << 16) | (p & 0xFF00u) | ((p >> 16) & 0xFFu);
            dst0[x * 2u]      = px;
            dst0[x * 2u + 1u] = px;
            dst1[x * 2u]      = px;
            dst1[x * 2u + 1u] = px;
        }
    }

    g_kphb_api->dcache_clean(g_osd_fb, KPHB_LCD_W * KPHB_LCD_H * 4u);
    g_kphb_api->osd_set_fb((uint32_t)g_osd_fb, KPHB_LCD_W, KPHB_LCD_H, KPHB_LCD_PITCH);

    g_frame_count++;
    if (g_frame_count <= 5u || (g_frame_count % 30u) == 0u) {
        g_kphb_api->printf("[DOOM] frame %u at %u ms\n", g_frame_count, g_kphb_api->ticks_ms());
    }
    poll_keys();
}

void DG_SleepMs(uint32_t ms) {
    g_kphb_api->sleep_ms(ms);
}

uint32_t DG_GetTicksMs(void) {
    return g_kphb_api->ticks_ms();
}

int DG_GetKey(int *pressed, unsigned char *key) {
    poll_keys();
    if (g_keyq_r == g_keyq_w) return 0;
    uint16_t ev = g_keyq[g_keyq_r];
    g_keyq_r = (g_keyq_r + 1u) % KEYQ_SIZE;
    *pressed = (ev >> 8) & 1;
    *key = (unsigned char)(ev & 0xFFu);
    return 1;
}

void DG_SetWindowTitle(const char *title) {
    if (title) g_kphb_api->printf("[DOOM] title: %s\n", title);
}

__attribute__((section(".text.entry")))
void app_main(const kphb_api_t *api) {
    g_kphb_api = api;
    api->printf("[DOOM] task started at %u ms\n", api->ticks_ms());

    char *argv[] = { "doom", "-iwad", "C:\\KPHB\\DOOM1.WAD", NULL };
    doomgeneric_Create(3, argv);

    while (!g_quit) {
        doomgeneric_Tick();
    }
    kp_doom_exit(0);
}
