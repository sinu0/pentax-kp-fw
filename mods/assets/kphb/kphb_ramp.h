#ifndef KPHB_RAMP_H
#define KPHB_RAMP_H
/*
 * Time-lapse exposure ramping: studio/server/src/ramp.rs (the reasons are there) in fixed point, same constants. Pure: no
 * camera in it, tests/test_kphb_ramp.py runs the Rust rule's cases on it.
 * Exposures are the camera's codes, 8 per EV (Tv 68 = 1 s, higher = faster; Sv 32 = ISO 100); light is a code << 16.
 */
#include <stdint.h>

#define RAMP_GAP_S       4u      /* what one frame needs besides the exposure */
#define RAMP_TV_FASTEST  168     /* 1/6000 */
#define RAMP_TV_1S       68
#define RAMP_ISO_100     32
#define RAMP_E_60        1055994434u   /* exp(-1/60) << 30: one second of the light filter's 60 */

enum { RAMP_HOLD, RAMP_LIMIT, RAMP_SLOWER, RAMP_FASTER, RAMP_ISO };

typedef struct {
    int32_t per_ev, tv_min, sv_max;     /* 3 or 2 steps per EV; the slowest shutter and the highest ISO, as codes */
    int32_t alpha;                      /* << 16 */
    int32_t started, keep, first, light, slow;
} ramp_t;

/* 1000000 * 2^(n/8) */
static uint64_t ramp_pow(int32_t n) {
    static const uint32_t part[8] = {1000000, 1090508, 1189207, 1296840, 1414214, 1542211, 1681793, 1834008};
    uint64_t v = part[n & 7];
    return n >= 0 ? v << (n >> 3) : v >> -(n >> 3);
}

/* The neighbour of `code` on the camera's list of 1/per_ev EV steps through `base`: offsets 0 3 5 or 0 4 in each EV. */
static int32_t ramp_neighbour(int32_t base, int32_t code, int32_t dir, int32_t per_ev) {
    int32_t in_ev;
    do {
        code += dir;
        in_ev = (code - base) & 7;
    } while (in_ev && (per_ev == 2 ? in_ev != 4 : in_ev != 3 && in_ev != 5));
    return code;
}

/* `shutter_us` 1..30000000 and `iso_max` are the names on the camera: 30" is 32 s long, hence up to 8 % over them. */
static void ramp_init(ramp_t *r, uint32_t every_s, uint32_t shutter_us, uint32_t iso_max, int32_t per_ev) {
    uint32_t e = 1u << 30;
    while (every_s--) e = (uint32_t)((uint64_t)e * RAMP_E_60 >> 30);
    r->alpha = (int32_t)(((1u << 30) - e) >> 14);
    r->per_ev = per_ev;
    r->started = 0;
    for (r->tv_min = 0; ramp_pow(RAMP_TV_1S - r->tv_min) > shutter_us + shutter_us / 25u * 2u; r->tv_min++) {}
    for (r->sv_max = RAMP_ISO_100; ramp_pow(r->sv_max + 1 - RAMP_ISO_100) <= (uint64_t)iso_max * 10800u; r->sv_max++) {}
}

/* After a frame: the exposure it had and the light metered just after it. RAMP_ISO: the new code is in *iso. */
static int ramp_next(ramp_t *r, int32_t tv, int32_t sv, int32_t light, int32_t *iso) {
    const int32_t exposure = (tv - sv) * 65536;   /* higher = darker, as the light's scale */
    if (!r->started) {
        r->started = 1;
        r->keep = exposure - light;
        r->first = r->light = r->slow = light;
        return RAMP_HOLD;
    }
    r->light += (int32_t)((int64_t)r->alpha * (light - r->light) >> 16);
    r->slow += (int32_t)((int64_t)r->alpha * (light - r->slow) >> 18);
    const int32_t dark = exposure - r->keep - r->light, band = (r->per_ev == 2 ? 3 : 2) * 65536;   /* 3/4 of a step */
    if (dark <= band && dark >= -band) return RAMP_HOLD;
    if (dark > 0) {
        if (ramp_neighbour(RAMP_TV_1S, tv, -1, r->per_ev) >= r->tv_min) return RAMP_SLOWER;
        *iso = ramp_neighbour(RAMP_ISO_100, sv, 1, r->per_ev);
        return *iso <= r->sv_max ? RAMP_ISO : RAMP_LIMIT;
    }
    if (sv > RAMP_ISO_100) {
        *iso = ramp_neighbour(RAMP_ISO_100, sv, -1, r->per_ev);
        if (*iso < RAMP_ISO_100) *iso = RAMP_ISO_100;
        return RAMP_ISO;
    }
    return ramp_neighbour(RAMP_TV_1S, tv, 1, r->per_ev) <= RAMP_TV_FASTEST ? RAMP_FASTER : RAMP_LIMIT;
}

/* Where the light goes: 1 rising, -1 falling, 0 steady. */
static int ramp_trend(const ramp_t *r) {
    return r->light - r->slow > 65536 ? 1 : r->light - r->slow < -65536 ? -1 : 0;
}
#endif
