/*
 * Test agent (resident, started by the RAM loader when C:\KPHB\AGENT.KPHB exists): lets the PC drive the camera over
 * USB without taking the card out. The PC (tools/kp_usb.py, stock PTP file transfer) writes C:\KPHB\AGENT.IN; every
 * 250 ms the agent takes it, runs its lines and writes C:\KPHB\AGENT.OUT ("id N" first, then one line per command).
 *
 *   id N                  echoed back so the PC knows which batch the result is for
 *   press KEY [MS]        key down, MS ms (default 150), key up
 *   hold KEY / release KEY
 *   sleep MS
 *   run PATH              exec_kphb (waits for the app), spawn PATH = background app (again = stop it)
 *   peek ADDR [LEN]       read-only hex dump, LEN <= 256
 *   ping                  uptime
 *   usbstart              start the stock USB PTP session (ExtComApp, as StartupMode USB does) on a task of ours
 *                         while the camera keeps running: plug the cable, then ./kp usb works (PTP only, never MSC)
 * KEY: a name from the firmware's own key-emulation table (FUN_4037486c: ok left right up down info live afareasel
 * afmode erase raw afmdsel lock movie md flpop iso xvavset preview green afstart swr self sws menu disp light ...).
 * Keys go through the stock key emulation (0x40a57538(key, 1|0) -> SwitchService KeyEmu), the path the firmware's
 * debug shell `SW_*` commands use: the GUI sees them like real presses. Shutter: hold sws (half), press swr (full).
 */
#include <stdint.h>
#include "kphb_api.h"

#define FW_KEY_EMULATE 0x40A57538u   /* (key, state): state 1 = down, 0 = up; 0x82 = rejected */
#define CMD_PATH "C:\\KPHB\\AGENT.IN"
#define RES_PATH "C:\\KPHB\\AGENT.OUT"

static const kphb_api_t *api;

/* --- USB PTP on the running camera ---
 * The firmware runs USB as its own application, ExtComApp (vtable 0x40e2bbd4, name at +0x38), which the scheduler
 * switches to only at power-on with a cable in (StartupMode USB); GuiApp is then off and the camera blocked. Its
 * session loop 0x40559fb4 (vt[14]: start 0x40559e68, then events until the cable goes) is called here on our own
 * task with the PTP order 0x17 at +0xc, so GuiApp keeps running. Traced on QEMU (2026-11-26, gdb on StartupMode USB). */
#define FW_ACRE_TSK      0x40326ECCu
#define FW_EXT_TSK       0x40316B74u
#define EXTCOM_VTABLE    0x40e2bbd4u
#define EXTCOM_SESSION   0x40559FB4u
#define EXTCOM_ORDER_PTP 0x17u
#define EXTCOM_NAME_LIT  0x40559d00u   /* "ExtComApp" */
#define EXTCOM_SET_CLASS 0x4055A148u   /* (app, class): +0x92 = class, raise the class-change event (what a Setup
                                          menu change does while connected); the session loop then restarts the
                                          USB function with +0x93 = class (FUN_40559c48). 2 = PTP (the printer one) */

typedef struct { uint32_t tskatr, exinf, task, itskpri, stksz, stk; } t_ctsk_t;
static uint32_t g_extcom;
static volatile int g_usb_state;   /* 0 idle, 1 running, 2 ended */

static uint32_t find_extcom(void) {
    for (uint32_t a = 0x42000000u; a < 0x44000000u; a += 4u) {
        const volatile uint32_t *w = (const volatile uint32_t *)a;
        if (w[0] == EXTCOM_VTABLE && w[0x38 / 4] == EXTCOM_NAME_LIT) return a;
    }
    return 0;
}

static void usb_task(uint32_t exinf) {
    /* the order picks the USB class: 0x40559e68 passes class 1 (MSC) for order 0x18 and 2 (PTP) for the others
       (0x17, printer 0x19, auto test 0x1a = "PC DEBUG", which was PTP). KP 2026-11-26: order 0x18 came up as MSC.
       Never MSC here: it would hand the card to the PC while the camera runs and writes it */
    *(volatile uint32_t *)(exinf + 0xCu) = EXTCOM_ORDER_PTP;
    api->printf("[AGENT] USB PTP session start (ExtComApp 0x%08x)\n", exinf);
    ((void (*)(uint32_t))EXTCOM_SESSION)(exinf);
    api->printf("[AGENT] USB PTP session ended\n");
    g_usb_state = 2;
    ((void (*)(void))FW_EXT_TSK)();
}

static int usb_start(void) {
    if (g_usb_state == 1) return -1;
    if (!g_extcom) g_extcom = find_extcom();
    if (!g_extcom) return -2;
    static t_ctsk_t c;
    c.tskatr = 2u;   /* TA_ACT */
    c.exinf = g_extcom;
    c.task = (uint32_t)usb_task;
    c.itskpri = 16u;   /* ExtComApp's own priority */
    c.stksz = 0x4000u;
    c.stk = (uint32_t)api->alloc(c.stksz);
    if (!c.stk) return -3;
    int tid = ((int (*)(const t_ctsk_t *))FW_ACRE_TSK)(&c);
    if (tid <= 0) return -4;
    g_usb_state = 1;
    /* the start always brings the function up as class 1 (MSC: +0x93 = 1 in 0x40559e68; KP 2026-11-26 came up as
       a disk three times, also with +0x92 preset to 2); switch it to PTP the way a menu change does */
    api->sleep_ms(1500);
    ((int (*)(uint32_t, uint32_t))EXTCOM_SET_CLASS)(g_extcom, 2u);
    return tid;
}

static const struct { const char *name; uint8_t id; } keys[] = {
    {"ok", 0}, {"left", 1}, {"right", 2}, {"up", 3}, {"down", 4}, {"info", 5}, {"live", 6}, {"afareasel", 7},
    {"afmode", 8}, {"erase", 9}, {"raw", 10}, {"afmdsel", 11}, {"lock", 12}, {"movie", 13}, {"md", 14},
    {"flpop", 16}, {"iso", 19}, {"xvavset", 20}, {"preview", 23}, {"green", 29}, {"afstart", 30}, {"swr", 31},
    {"self", 32}, {"sws", 33}, {"menu", 34}, {"disp", 49}, {"light", 50}, {"usb", 26},
};

static char res[4096];
static uint32_t rlen;

static void out(const char *s) {
    while (*s && rlen < sizeof(res) - 1u) res[rlen++] = *s++;
}

static void out_hex(uint32_t v, int digits) {
    char b[9];
    for (int i = digits - 1; i >= 0; i--, v >>= 4) b[i] = "0123456789abcdef"[v & 15u];
    b[digits] = 0;
    out(b);
}

static void out_dec(uint32_t v) {
    char b[11];
    int i = 10;
    b[i] = 0;
    do { b[--i] = (char)('0' + v % 10u); v /= 10u; } while (v);
    out(b + i);
}

static int streq(const char *a, const char *b) {
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}

/* next space-separated word of the line, NUL-terminated in place */
static char *word(char **p) {
    while (**p == ' ' || **p == '\t') (*p)++;
    char *w = *p;
    while (**p && **p != ' ' && **p != '\t') (*p)++;
    if (**p) *(*p)++ = 0;
    return w;
}

static int number(const char *s, uint32_t *v) {
    uint32_t n = 0, base = 10;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) base = 16, s += 2;
    if (!*s) return 0;
    for (; *s; s++) {
        uint32_t d = (*s >= '0' && *s <= '9') ? (uint32_t)(*s - '0')
                   : (*s >= 'a' && *s <= 'f') ? (uint32_t)(*s - 'a' + 10)
                   : (*s >= 'A' && *s <= 'F') ? (uint32_t)(*s - 'A' + 10) : 99u;
        if (d >= base) return 0;
        n = n * base + d;
    }
    *v = n;
    return 1;
}

static int key_id(const char *name) {
    for (uint32_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
        if (streq(name, keys[i].name)) return keys[i].id;
    return -1;
}

static int key(int id, int down) {
    return ((int (*)(uint32_t, uint32_t))FW_KEY_EMULATE)((uint32_t)id, down ? 1u : 0u);
}

/* peek only inside RAM and the firmware image (an unmapped address would fault the agent's task) */
static int peek_ok(uint32_t a, uint32_t n) {
    return n && n <= 256u && a + n > a && ((a >= 0x40000000u && a + n <= 0x80000000u));
}

static void run_line(char *line) {
    char *p = line;
    char *cmd = word(&p);
    if (!*cmd || *cmd == '#') return;
    char *a1 = word(&p), *a2 = word(&p);
    uint32_t v = 0, n = 0;
    int k;
    out(cmd);
    out(" ");
    if (streq(cmd, "id")) {
        out(a1);
    } else if (streq(cmd, "ping")) {
        out("ok ");
        out_dec(api->ticks_ms());
    } else if (streq(cmd, "sleep") && number(a1, &v) && v <= 60000u) {
        api->sleep_ms(v);
        out("ok");
    } else if ((streq(cmd, "press") || streq(cmd, "hold") || streq(cmd, "release")) && (k = key_id(a1)) >= 0) {
        int rc = 0;
        if (!streq(cmd, "release")) rc = key(k, 1);
        if (streq(cmd, "press")) {
            api->sleep_ms(number(a2, &v) && v <= 10000u ? v : 150u);
            rc |= key(k, 0);
        } else if (streq(cmd, "release")) {
            rc = key(k, 0);
        }
        out(rc ? "err rejected " : "ok ");
        out(a1);
    } else if (streq(cmd, "run") && *a1) {
        int rc = KPHB_HAS(api, exec_kphb) ? api->exec_kphb(a1) : -1;
        out("rc ");
        out_dec((uint32_t)rc);
    } else if (streq(cmd, "spawn") && *a1) {
        int rc = KPHB_HAS(api, spawn_kphb) ? api->spawn_kphb(a1) : -1;
        out("rc ");
        out_dec((uint32_t)rc);
    } else if (streq(cmd, "usbstart")) {
        if (!g_extcom) g_extcom = find_extcom();
        uint32_t c92 = g_extcom ? *(volatile uint8_t *)(g_extcom + 0x92u) : 0xFFu;
        uint32_t c93 = g_extcom ? *(volatile uint8_t *)(g_extcom + 0x93u) : 0xFFu;
        int rc = usb_start();
        out(rc > 0 ? "ok task " : "err ");
        out_dec((uint32_t)(rc > 0 ? rc : -rc));
        out(" was 92=");
        out_dec(c92);
        out(" 93=");
        out_dec(c93);
        if (g_extcom) {
            api->sleep_ms(1000);
            out(" now 92=");
            out_dec(*(volatile uint8_t *)(g_extcom + 0x92u));
            out(" 93=");
            out_dec(*(volatile uint8_t *)(g_extcom + 0x93u));
        }
    } else if (streq(cmd, "peek") && number(a1, &v) && (!*a2 || number(a2, &n))) {
        if (!*a2) n = 4;
        if (!peek_ok(v, n)) {
            out("err range");
        } else {
            out("ok");
            for (uint32_t i = 0; i < n; i++) {
                if (!(i & 15u)) { out("\r\n  "); out_hex(v + i, 8); out(":"); }
                out(" ");
                out_hex(((const volatile uint8_t *)v)[i], 2);
            }
        }
    } else {
        out("err unknown or bad arguments");
    }
    out("\r\n");
}

static char cmdbuf[2048];

static void take_commands(void) {
    uint32_t h = 0, size = 0;
    if (!api->file_open(CMD_PATH, KPHB_O_RDONLY, &h)) return;   /* nonzero = opened */
    api->file_size(h, &size);
    if (size >= sizeof(cmdbuf)) size = sizeof(cmdbuf) - 1u;
    if (!api->file_read(h, cmdbuf, size)) size = 0;   /* returns ok/fail, not a count */
    api->file_close(h);
    api->file_delete(CMD_PATH);
    cmdbuf[size] = 0;
    api->printf("[AGENT] %u bytes of commands\n", size);
    rlen = 0;
    for (char *line = cmdbuf; *line;) {
        char *end = line;
        while (*end && *end != '\n' && *end != '\r') end++;
        char c = *end;
        *end = 0;
        run_line(line);
        line = c ? end + 1 : end;
    }
    api->file_delete(RES_PATH);
    if (api->file_open(RES_PATH, KPHB_O_CREATE, &h)) {
        api->file_write(h, res, rlen);
        api->file_close(h);
    }
    api->printf("[AGENT] done, %u bytes of results\n", rlen);
}

__attribute__((section(".text.entry")))
void app_main(const kphb_api_t *a) {
    api = a;
    api->printf("[AGENT] resident, polling %s\n", CMD_PATH);
    for (;;) {
        api->sleep_ms(250);
        take_commands();
    }
}
