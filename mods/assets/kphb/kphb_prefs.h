#ifndef KPHB_PREFS_H
#define KPHB_PREFS_H
/* The settings of the apps, as the launcher offers them (AF mode button on an app), and the lines of their INI files.
 * An app reads its file itself: tests/test_kphb_prefs.py holds these values and defaults against its code. */
#include <stdint.h>

#define PREFS_MAX   1024u   /* longest INI file; the apps read as much */
#define PREFS_ROWS  5u

typedef struct {
    const char *key, *label;
    const char *def;      /* what the app takes without the line */
    const char *values;   /* "a|b|c" as in the file */
    const char *names;    /* the same on the screen, 0 = the values */
} pref_t;

typedef struct {
    const char *app;      /* in the path of its bin= */
    const char *path;
    pref_t rows[PREFS_ROWS];
} pref_file_t;

static const pref_file_t PREF_FILES[] = {
    {"\\MOTION.", "C:\\KPHB\\MOTION.INI", {
        {"sens", "Sensitivity", "5", "1|2|3|4|5|6|7|8|9", "1 (big changes)|2|3|4|5|6|7|8|9 (smallest)"},
        {"cells", "Size of the subject", "4", "1|2|4|8|16|32|64", "tiny|very small|small|medium|big|very big|huge"},
        {"shots", "Pictures", "20", "1|5|10|20|50|100|200|500|999", 0},
        {"gap_ms", "Pause after each", "1000", "0|300|1000|2000|5000|10000|30000|60000", "none|0.3 s|1 s|2 s|5 s|10 s|30 s|1 min"},
        {"dry", "Take pictures", "0", "0|1", "yes|no, only count"},
    }},
    {"\\FOCSTACK.", "C:\\KPHB\\FOCSTACK.INI", {
        {"shots", "Pictures", "5", "2|3|5|7|10|15|20|30|50|99", 0},
        {"step", "Focus step", "0", "0|25|50|100|200|400|800|1600", "from the aperture|25|50|100|200|400|800|1600"},
        {"delay_ms", "Wait before each", "500", "100|300|500|1000|2000|5000|10000", "0.1 s|0.3 s|0.5 s|1 s|2 s|5 s|10 s"},
        {"reverse", "Direction", "0", "0|1", "normal|the other way"},
        {"return_zero", "Lens at the end", "1", "0|1", "stays|goes back"},
    }},
    {"\\TIMELAPS.", "C:\\KPHB\\TIMELAPS.INI", {
        {"every_s", "A picture every", "10", "5|10|15|20|30|60|120|300|600|1800|3600",
         "5 s|10 s|15 s|20 s|30 s|1 min|2 min|5 min|10 min|30 min|1 hour"},
        {"frames", "Pictures", "300", "10|50|100|200|300|500|1000|2000|5000|9999", 0},
        {"shutter_max_ms", "Longest shutter", "0", "0|17|33|125|500|1000|2000|4000|8000|15000|30000",
         "as time allows|1/60|1/30|1/8|0.5 s|1 s|2 s|4 s|8 s|15 s|30 s"},
        {"iso_max", "Highest ISO", "3200", "100|200|400|800|1600|3200|6400|12800|25600|51200", 0},
    }},
    {"\\LIVEND.", "C:\\KPHB\\LIVEND.INI", {
        {"lighten", "Way", "0", "0|1", "Average (smooth)|Lighten (lights)"},
        {"frames", "Ends", "0", "0|16|32|64|128|256", "with RAW|after 1 s|after 2 s|after 4 s|after 9 s|after 17 s"},
        {"tiff", "Also a TIFF", "0", "0|1", "no|yes, 36 MB"},
    }},
    {"\\FXHOLD.", "C:\\KPHB\\FXHOLD.INI", {
        {"key", "While I hold", "raw", "raw|green|afmode|erase", "RAW|GREEN|AF mode|ERASE"},
        {"preset", "the camera uses", "spot_meter", "spot_meter|raw_plus|hdr|zebra|mono", "spot metering|RAW+|HDR|Highlight Alert|black and white"},
    }},
};
#define PREF_N_FILES (sizeof(PREF_FILES) / sizeof(PREF_FILES[0]))

/* item i of "a|b|c" with its length in *n; 0 past the last one */
static inline const char *pref_item(const char *list, int i, uint32_t *n) {
    while (i > 0 && *list) if (*list++ == '|') i--;
    if (i) return 0;
    for (*n = 0u; list[*n] && list[*n] != '|';) ++*n;
    return list;
}

/* The place of text s[0..n) in "a|b|c", -1 = not there */
static inline int pref_index(const char *list, const char *s, uint32_t n) {
    uint32_t len;
    const char *it;
    for (int i = 0; (it = pref_item(list, i, &len)); i++) {
        uint32_t k = 0;
        while (k < n && k < len && it[k] == s[k]) k++;
        if (k == n && k == len) return i;
    }
    return -1;
}

/* The line `key=` of an INI file, 0 = none */
static inline char *pref_line(char *buf, const char *key) {
    for (char *p = buf; *p;) {
        const char *k = key, *q = p;
        while (*k && *q == *k) q++, k++;
        if (!*k && *q == '=') return p;
        while (*p && *p != '\n') p++;
        if (*p) p++;
    }
    return 0;
}

/* The value of `key=` with its length in *n, 0 = no such line */
static inline const char *pref_value(char *buf, const char *key, uint32_t *n) {
    const char *p = pref_line(buf, key);
    if (!p) return 0;
    while (*p++ != '=') {}
    for (*n = 0u; p[*n] && p[*n] != '\r' && p[*n] != '\n' && p[*n] != ' ' && p[*n] != '\t';) ++*n;
    return p;
}

/* Puts `key=v[0..n)` at the end of the file in buf[PREFS_MAX] in place of its old lines; the other lines stay. At the end,
 * so that a preset= wins over the setting_id= of a hand-made FXHOLD.INI. 0 = no room, nothing changed. */
static inline int pref_put(char *buf, const char *key, const char *v, uint32_t n) {
    uint32_t len = 0u, k = 0u;
    while (buf[len]) len++;
    while (key[k]) k++;
    if (len + k + n + 6u > PREFS_MAX) return 0;   /* = and two line ends, the 0 */
    for (char *p; (p = pref_line(buf, key));) {
        const char *e = p;
        while (*e && *e != '\n') e++;
        if (*e) e++;
        while ((*p++ = *e++)) {}
    }
    for (len = 0u; buf[len];) len++;
    if (len && buf[len - 1u] != '\n') buf[len++] = '\r', buf[len++] = '\n';
    for (uint32_t i = 0; i < k; i++) buf[len++] = key[i];
    buf[len++] = '=';
    for (uint32_t i = 0; i < n; i++) buf[len++] = v[i];
    buf[len++] = '\r', buf[len++] = '\n', buf[len] = 0;
    return 1;
}

#endif
