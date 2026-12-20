/*
 * KPx launcher preview for a web browser: the launcher's own menu.c, compiled to WebAssembly (build_sim.py), with the
 * camera replaced by this file. The page (kp2-films launcher/) seeds the card files, sends keys and clicks, and shows
 * the 720x480 frame buffer the menu draws. Nothing of the camera is simulated but what the menu reads and writes:
 *   - the SD card: an in-memory file table (APPS.INI, FILMS.TXT per look set, THEME.CFG, MODS.INI, STYLE.CFG, ...);
 *   - keys: the key tester sees what the page holds down (sim_hold);
 *   - apps: an overlay starts and stops, a full-screen app "runs" at once and the page is told (js_app);
 *   - the Custom Image: OK on a preset (looks tab) chooses it; at close (sim_close) the menu writes AGENT.IN
 *     `shell camctl_setci N`, as on the camera; here that sets it.
 */
#include <stdint.h>
#include <stdarg.h>

#define KPX_SIM 1

/* the compiler may emit these for loops and struct copies */
void *memset(void *d, int c, unsigned long n) {
    unsigned char *p = d;
    while (n--) *p++ = (unsigned char)c;
    return d;
}
void *memcpy(void *d, const void *s, unsigned long n) {
    unsigned char *p = d;
    const unsigned char *q = s;
    while (n--) *p++ = *q++;
    return d;
}

/* from the page */
__attribute__((import_module("env"), import_name("js_now"))) uint32_t js_now(void);
__attribute__((import_module("env"), import_name("js_log"))) void js_log(const char *s, uint32_t n);
__attribute__((import_module("env"), import_name("js_app"))) void js_app(const char *path, uint32_t n, int kind);

#include "../menu.c"

/* --- the SD card --- */
#define N_FILES  40
#define FILE_MAX 8192
typedef struct {
    char path[64];
    uint8_t data[FILE_MAX];
    uint32_t len, used;
} sim_file_t;
static sim_file_t files[N_FILES];
static uint32_t pos[N_FILES + 1];

static int up(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static int path_eq(const char *a, const char *b) {
    while (*a && *b && up(*a) == up(*b)) { a++; b++; }
    return !*a && !*b;
}
static int find(const char *path) {
    for (int i = 0; i < N_FILES; i++)
        if (files[i].used && path_eq(files[i].path, path)) return i;
    return -1;
}
static int make(const char *path) {
    int i = find(path);
    if (i < 0)
        for (i = 0; i < N_FILES && files[i].used; i++) {}
    if (i >= N_FILES) return -1;
    files[i].used = 1;
    files[i].len = 0;
    uint32_t n = 0;
    for (; path[n] && n < sizeof(files[i].path) - 1u; n++) files[i].path[n] = path[n];
    files[i].path[n] = 0;
    return i;
}

static uint32_t ci = 1;   /* the camera's Custom Image, internal preset id (1 = Bright) */
uint32_t sim_custom_image(void) { return ci; }
/* camctl_setci's N -> internal preset id (QEMU, fw 1.31; menu.c STYLE_SETCI) */
static const uint8_t SETCI_ID[13] = {0, 1, 2, 3, 4, 8, 5, 7, 6, 11, 9, 12, 10};

static void agent_in(const sim_file_t *f) {   /* the agent's side: only the command the menu sends for the preset */
    static const char cmd[] = "shell camctl_setci ";
    uint32_t i = 0;
    for (; cmd[i]; i++)
        if (i >= f->len || f->data[i] != (uint8_t)cmd[i]) return;
    uint32_t n = 0;
    for (; i < f->len && f->data[i] >= '0' && f->data[i] <= '9'; i++) n = n * 10u + (f->data[i] - '0');
    if (n < sizeof(SETCI_ID)) ci = SETCI_ID[n];
}

static int f_open(const char *path, int mode, uint32_t *h) {
    int i = mode == KPHB_O_CREATE ? make(path) : find(path);
    if (i < 0) return 0;
    pos[i + 1] = 0;
    *h = (uint32_t)i + 1u;
    return 1;
}
static int f_close(uint32_t h) {
    if (h && h <= N_FILES && path_eq(files[h - 1].path, "C:\\KPHB\\AGENT.IN")) {
        agent_in(&files[h - 1]);
        files[h - 1].used = 0;   /* the agent takes the command and deletes the file */
    }
    return 1;
}
static int f_read(uint32_t h, void *buf, uint32_t len) {
    if (!h || h > N_FILES) return 0;
    sim_file_t *f = &files[h - 1];
    uint32_t n = f->len - pos[h] < len ? f->len - pos[h] : len;
    memcpy(buf, f->data + pos[h], n);
    pos[h] += n;
    return 1;
}
static int f_write(uint32_t h, const void *buf, uint32_t len) {
    if (!h || h > N_FILES) return 0;
    sim_file_t *f = &files[h - 1];
    if (pos[h] + len > FILE_MAX) return 0;
    memcpy(f->data + pos[h], buf, len);
    pos[h] += len;
    if (pos[h] > f->len) f->len = pos[h];
    return 1;
}
static int f_size(uint32_t h, uint32_t *size) {
    if (!h || h > N_FILES) return 0;
    *size = files[h - 1].len;
    return 1;
}
static int f_delete(const char *path) {
    int i = find(path);
    if (i < 0) return 0;
    files[i].used = 0;
    return 1;
}
static int f_seek(uint32_t h, int32_t off, int whence) { (void)whence; pos[h] = (uint32_t)off; return 1; }
static int f_mkdir(const char *path) { (void)path; return 1; }

/* --- the rest of the API --- */
static uint8_t keys[64];
static uint32_t k_down(uint32_t id) { return id < sizeof(keys) ? keys[id] : 0; }
static uint32_t now(void) { return js_now(); }
static void nap(uint32_t ms) { (void)ms; }
static void bye(void) {}
static void clean(const void *a, uint32_t n) { (void)a; (void)n; }
static uint32_t osd_fb;
static uint32_t osd_get(uint32_t *w, uint32_t *h, uint32_t *p) {
    if (w) *w = W;
    if (h) *h = H;
    if (p) *p = KPHB_LCD_PITCH;
    return osd_fb;
}
static void osd_set(uint32_t fbp, uint32_t w, uint32_t h, uint32_t p) { (void)w; (void)h; (void)p; osd_fb = fbp; }
static int pause_cam(int on) { (void)on; return 0; }

static uint32_t slen(const char *s) { uint32_t n = 0; while (s[n]) n++; return n; }
static int run_app(const char *path) { js_app(path, slen(path), 0); return 0; }
static const char *overlay;   /* the running overlay's path */
static int spawn_app(const char *path) {
    if (overlay && path_eq(overlay, path)) { overlay = 0; js_app(path, slen(path), 2); return 0; }
    if (overlay) return -1;
    overlay = path;
    js_app(path, slen(path), 1);
    return 1;
}
static int no_stop(void) { return 0; }

static int logf(const char *fmt, ...) {   /* %s %d %u, enough for the menu's lines */
    char out[256];
    uint32_t n = 0;
    va_list ap;
    va_start(ap, fmt);
    for (const char *p = fmt; *p && n < sizeof(out) - 12u; p++) {
        if (*p != '%') { out[n++] = *p; continue; }
        p++;
        if (*p == 's') {
            const char *s = va_arg(ap, const char *);
            while (s && *s && n < sizeof(out) - 12u) out[n++] = *s++;
        } else if (*p == 'd' || *p == 'u') {
            int v = va_arg(ap, int);
            uint32_t u = *p == 'd' && v < 0 ? (out[n++] = '-', (uint32_t)-v) : (uint32_t)v;
            n = (uint32_t)(put_u(out + n, u) - out);
        } else out[n++] = *p;
    }
    va_end(ap);
    js_log(out, n);
    return (int)n;
}

static kphb_api_t sim_api = {
    .version = 2,
    .size = __builtin_offsetof(kphb_api_t, shared),   /* no shared words: no crash records */
    .printf = logf, .ticks_ms = now, .sleep_ms = nap, .exit_task = bye,
    .file_open = f_open, .file_close = f_close, .file_read = f_read, .file_write = f_write, .file_seek = f_seek,
    .file_size = f_size, .file_mkdir = f_mkdir, .file_delete = f_delete,
    .dcache_clean = clean, .osd_get_fb = osd_get, .osd_set_fb = osd_set, .key_is_down = k_down,
    .camera_pause = pause_cam, .exec_kphb = run_app, .spawn_kphb = spawn_app, .stop_requested = no_stop,
};

/* --- what the page calls --- */
static uint32_t frame[2][W * H];
static int s_tab, s_sel, s_open;
static uint32_t s_info;
static char io[FILE_MAX + 256];   /* path, a 0, then the data: the page's side of sim_put and sim_get */

__attribute__((export_name("sim_io"))) char *sim_io(void) { return io; }

/* io = "path\0data", n = data bytes: put a file on the card */
__attribute__((export_name("sim_put"))) int sim_put(uint32_t n) {
    uint32_t pl = slen(io);
    int i = make(io);
    if (i < 0 || n > FILE_MAX) return 0;
    memcpy(files[i].data, io + pl + 1, n);
    files[i].len = n;
    return 1;
}

/* io = "path": the file's bytes after the path's 0 in io; returns the length, -1 = no such file */
__attribute__((export_name("sim_get"))) int sim_get(void) {
    int i = find(io);
    if (i < 0) return -1;
    uint32_t pl = slen(io);
    memcpy(io + pl + 1, files[i].data, files[i].len);
    return (int)files[i].len;
}

__attribute__((export_name("sim_del"))) int sim_del(void) { return f_delete(io); }

__attribute__((export_name("sim_init"))) void sim_init(void) {
    api = &sim_api;
    bufs[0] = frame[0];
    bufs[1] = frame[1];
}

/* the hotkey: read the card, show the looks tab with the tab bar focused */
__attribute__((export_name("sim_open"))) void sim_open(void) {
    load_apps();   /* the camera reads APPS.INI once at start (app_main); the page may have put a new card in */
    menu_load(-1);
    s_tab = TAB_LOOKS;
    s_sel = -1;
    status[0] = 0;
    shown = 0;
    s_open = 1;
    s_info = live_state(s_tab, s_sel);
    draw(s_tab, s_sel);
}

__attribute__((export_name("sim_close"))) void sim_close(void) {
    if (s_open) ci_apply();   /* as menu_session: the chosen preset goes to the camera at close */
    s_open = 0;
}
__attribute__((export_name("sim_is_open"))) int sim_is_open(void) { return s_open; }

/* k: 0 up, 1 down, 2 left, 3 right, 4 ok, 5 info (menu.c K_*) */
__attribute__((export_name("sim_key"))) void sim_key(int k) {
    if (!s_open || k < 0 || k > 5) return;
    if (bsod) bsod = 0;
    else menu_key(k, &s_tab, &s_sel);
    draw(s_tab, s_sel);
}

/* a camera key held (1) or let go (0), for the key tester; ids as kphb_api.h KPHB_KEY_* */
__attribute__((export_name("sim_hold"))) void sim_hold(uint32_t id, int down) {
    if (id < sizeof(keys)) keys[id] = (uint8_t)(down != 0);
}

/* as the menu loop: redraws when live_state changes (looks: each second; board, key tester). 1: redrawn */
__attribute__((export_name("sim_tick"))) int sim_tick(void) {
    if (!s_open || live_state(s_tab, s_sel) == s_info) return 0;
    s_info = live_state(s_tab, s_sel);
    draw(s_tab, s_sel);
    return 1;
}

/* A click at (x, y) on the 720x480 screen: a tab selects it; an entry selects it, or if it is selected already, OK,
 * or on its value LEFT (left half) / RIGHT (right half). Returns 1 if anything changed. */
__attribute__((export_name("sim_click"))) int sim_click(int x, int y) {
    if (!s_open) return 0;
    if (bsod) { bsod = 0; draw(s_tab, s_sel); return 1; }
    if (y >= TAB_Y && y < TAB_Y + 38) {
        int tw = ratio(W - 16 - (n_tabs - 1) * 5, n_tabs);
        for (int i = 0; i < n_tabs; i++) {
            int tx = 8 + i * (tw + 5);
            if (x >= tx && x < tx + tw) {
                if (i != s_tab) { s_tab = i; s_sel = -1; status[0] = 0; }
                else s_sel = -1;
                draw(s_tab, s_sel);
                return 1;
            }
        }
        return 0;
    }
    int n = tab_rows(s_tab);
    if (y < ROW_Y || y >= ROW_Y + VIS_ROWS * ROW_H || x < 14 || x >= 692 || !n) return 0;
    int top = list_top(s_sel < 0 ? 0 : s_sel, n), i = top + ratio(y - ROW_Y, ROW_H);
    if (i >= n || rows[s_tab][i].kind == R_HEAD) return 0;
    if (i != s_sel) {
        s_sel = i;
        draw(s_tab, s_sel);
        return 1;
    }
    sim_key(x >= VAL_X && x < 600 ? K_LEFT : x >= 600 ? K_RIGHT : K_OK);
    return 1;
}

/* the frame on screen (720x480, RGBA bytes) */
__attribute__((export_name("sim_frame"))) uint32_t *sim_frame(void) { return shown ? shown : frame[0]; }
/* the theme in use (menu.c THEMES[].cfg) and the selected tab, for the page */
__attribute__((export_name("sim_tab"))) int sim_tab(void) { return s_tab; }

/* the page's theme picker wrote THEME.CFG: read it again and redraw, on the same tab and entry */
__attribute__((export_name("sim_theme"))) void sim_theme(void) {
    if (!s_open) return;
    load_theme();
    draw(s_tab, s_sel);
}
