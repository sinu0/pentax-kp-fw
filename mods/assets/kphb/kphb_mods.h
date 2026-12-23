#ifndef KPHB_MODS_H
#define KPHB_MODS_H

#include "kphb_api.h"

/* The runtime mods as PATCHER.KPHB holds them, in its own memory (kept like its code). It is the only writer of the
 * mods' firmware words: at boot from MODS.INI, later for MENU.KPHB and AGENT.KPHB through set() in the caller's task.
 * They find the record by the two magic words inside the module "PATCHER" of api->shared, so no loader change and
 * nothing from an earlier boot. */
#define KPHB_MODREC_M0     0x444F4D4Bu  /* "KMOD" */
#define KPHB_MODREC_M1     0x32434552u  /* "REC2" */
#define KPHB_MODREC_WORDS  96u

/* kphb_mod_t.live: when a change of the words takes effect (evidence per mod: docs/mods.md "Live switching") */
#define KPHB_MOD_LIVE      0u   /* the next time the firmware runs the code */
#define KPHB_MOD_BOOT      1u   /* read at start only: set() changes no word */
#define KPHB_MOD_UNKNOWN   2u   /* the words change now; whether the camera follows before a restart is not known */

/* kphb_mod_state(), in this order of badness */
#define KPHB_MOD_OFF       0
#define KPHB_MOD_ON        1
#define KPHB_MOD_RESTART   2    /* what is wanted differs from what this boot runs with */
#define KPHB_MOD_FAILED    3    /* a word did not hold what the mod expects: nothing was changed */

typedef struct {
    const char *key, *label;     /* the last mod, "patch32", stands for the patch32= / patch16= lines: off only */
    int16_t min, max, step, def;
    const char *const *choices;  /* optional labels for (val - min); 0 = numeric */
    uint8_t is_text;             /* 1: MODS.INI stores choices[val - min] instead of the number */
    uint8_t live;                /* KPHB_MOD_LIVE.. */
    uint8_t want, on, failed;    /* want: for the next start (after save()); on: the words are in RAM */
    char val[12], now[12];       /* the value wanted, the value in RAM */
} kphb_mod_t;

typedef struct {
    uint32_t magic0, magic1;
    uint32_t safe;          /* safe mode: MODS.INI was not applied at boot */
    uint32_t n;             /* changed places */
    struct { uint32_t va, old, neu; uint16_t len, mod; } w[KPHB_MODREC_WORDS];   /* mod: index in mods */
    kphb_mod_t *mods;
    uint32_t n_mods;
    /* Mod i on with val, or off (val 0); i == n_mods: every mod off. All words of a mod or none. Returns the
     * kphb_mod_state (the worst one for all), -1: no such value. */
    int (*set)(const kphb_api_t *api, uint32_t i, const char *val);
    int (*save)(const kphb_api_t *api);   /* want and val to C:\KPHB\MODS.INI; 1 ok */
    uint32_t bad_va, bad_val;             /* KPHB_MOD_FAILED: the word and what it held (0: no memory or room) */
} kphb_modrec_t;

static inline int kphb_mod_state(const kphb_mod_t *m) {
    uint32_t i = 0;
    if (m->failed) return KPHB_MOD_FAILED;
    while (m->val[i] && m->val[i] == m->now[i]) i++;
    if (m->want != m->on || (m->on && m->val[i] != m->now[i])) return KPHB_MOD_RESTART;
    return m->on ? KPHB_MOD_ON : KPHB_MOD_OFF;
}

/* The patcher's entry in the loader's module table, or 0. */
static inline const volatile uint32_t *kphb_patcher(const kphb_api_t *api) {
    const volatile uint32_t *sh = KPHB_HAS(api, shared) ? api->shared : 0;
    for (uint32_t i = 0; sh && i < sh[KPHB_SH_MODS] && i < KPHB_SH_MAX_MODS; i++) {
        const volatile uint32_t *m = &sh[KPHB_SH_MOD0 + 4u * i];
        if (m[0] == 0x43544150u && m[1] == 0x00524548u) return m;   /* "PATCHER" */
    }
    return 0;
}

/* 0: no patcher, or one of another card set. `load`: the loader starts the patcher only when MODS.INI exists, so load
 * it now. Without `load` it only reads RAM (the agent's fault handler calls it). */
static inline const kphb_modrec_t *kphb_modrec(const kphb_api_t *api, int load) {
    const volatile uint32_t *m = kphb_patcher(api);
    /* shortcut: menu and agent may both load it in the same moment; the second copy then refuses (mismatch) */
    if (!m && load && KPHB_HAS(api, exec_kphb) && api->exec_kphb("C:\\KPHB\\PATCHER.KPHB") == 0) m = kphb_patcher(api);
    for (uint32_t a = m ? m[2] : 0u; m && a + sizeof(kphb_modrec_t) <= m[2] + m[3]; a += 4u) {
        const volatile uint32_t *r = (const volatile uint32_t *)a;
        if (r[0] == KPHB_MODREC_M0 && r[1] == KPHB_MODREC_M1) return (const kphb_modrec_t *)a;
    }
    return 0;
}

#endif /* KPHB_MODS_H */
