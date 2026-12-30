/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure decision policy for the SM8550 Adreno 740 GPU DCVS governor.
 * Shared verbatim by GpuPowerProbe.cpp and host unit tests (tests/gpu_dcvs_policy_host.cpp). */
#ifndef SHENG_GPU_DCVS_POLICY_H
#define SHENG_GPU_DCVS_POLICY_H

#include <stdbool.h>
#include <stdint.h>

enum {
    SHENG_GPU_TOP = 8u,
    SHENG_GPU_THERMAL_GROUP_GPU = 4u,
    SHENG_GPU_THERMAL_NONE = (-2147483647 - 1),
    SHENG_GPU_PM_AUTO = 0u,
    SHENG_GPU_PM_LOW_POWER = 1u,
    SHENG_GPU_PM_HIGH_POWER = 2u
};

#ifdef __APPLE__
#define SHENG_GPU_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define SHENG_GPU_RO_CONST
#endif

static const uint32_t sheng_gpu_mhz[SHENG_GPU_TOP + 1u] SHENG_GPU_RO_CONST = {0u, 220u, 295u, 348u, 401u, 475u, 550u, 615u, 680u};

typedef struct {
    unsigned floor;             /* Lowest OPP index [1..SHENG_GPU_TOP], default 1 (220 MHz) */
    unsigned max_level;         /* Highest OPP index [floor..SHENG_GPU_TOP] */
    bool allow_boost;           /* Boosts for late frames and after a pause (false in LowPower / PanelOff) */
    int32_t max_mc;             /* GPU cooldown threshold (millidegrees C), default 95000 (95 C) */
    int32_t hyst_mc;            /* Thermal ramp band below max_mc (millidegrees C), default 5000 (5 C -> 90..95 C) */
    unsigned thermal_floor;     /* Lowest OPP thermal cooldown may drop to [1..floor] */
} ShengGpuDcvsConfig;

typedef struct {
    unsigned cur;
    unsigned want;              /* the governor's level */
    uint32_t boost_mhz;         /* lowest frequency while a boost holds (msm_devfreq_boost), 0 without one */
    int32_t gpu_mc;
} ShengGpuDcvsInput;

typedef struct {
    bool cooling;
    uint8_t warm_cap;
} ShengGpuDcvsState;

/* Reasons of a level: 1 the governor's, 3 a temperature limit, 6 a boost, 7 the lowest level. */
typedef struct {
    unsigned want;
    unsigned reason;
    bool warm_capped;
    bool cooling_sample;
} ShengGpuDcvsDecision;

static inline unsigned sheng_gpu_level_for(uint64_t mhz)
{
    unsigned l = 1u;
    while (l < SHENG_GPU_TOP && sheng_gpu_mhz[l] < mhz) ++l;
    return l;
}

/* The governor of the Linux msm driver (drivers/gpu/drm/msm/msm_gpu_devfreq.c: simple_ondemand, .polling_ms 50, upthreshold 50,
 * downdifferential 10; drivers/devfreq/governor_simpleondemand.c): above 50 % load the highest frequency, above 40 % the present one,
 * otherwise the lowest that gives at most 45 %. */
#define SHENG_GPU_POLL_NS 50000000ull
enum { SHENG_GPU_UP_THRESHOLD = 50, SHENG_GPU_DOWN_DIFFERENTIAL = 10 };
typedef struct {
    uint64_t busy_ns, ns;       /* since the last decision */
    uint32_t busy_pm;           /* the load it was made on, per mille */
} ShengGpuDevfreq;

static inline unsigned sheng_gpu_devfreq_update(ShengGpuDevfreq *d, unsigned cur, uint64_t ns, uint64_t busy_ns)
{
    d->ns += ns;
    d->busy_ns += busy_ns;
    if (d->ns < SHENG_GPU_POLL_NS) return cur;
    const uint64_t busy = d->busy_ns / 1000u, total = d->ns / 1000u;
    const uint64_t target = total * (SHENG_GPU_UP_THRESHOLD - SHENG_GPU_DOWN_DIFFERENTIAL / 2);
    d->busy_ns = d->ns = 0u;
    d->busy_pm = (uint32_t)(busy * 1000u / total);
    if (busy * 100u > total * SHENG_GPU_UP_THRESHOLD) return SHENG_GPU_TOP;
    if (busy * 100u > total * (SHENG_GPU_UP_THRESHOLD - SHENG_GPU_DOWN_DIFFERENTIAL)) return cur;
    return sheng_gpu_level_for((busy * sheng_gpu_mhz[cur] * 100u + target - 1u) / target);
}

static inline ShengGpuDcvsConfig sheng_gpu_dcvs_make_config(unsigned floor, unsigned max_c, unsigned hyst_c)
{
    ShengGpuDcvsConfig cfg;
    if (floor < 1u) floor = 1u;
    if (floor > SHENG_GPU_TOP) floor = SHENG_GPU_TOP;
    if (max_c < 70u) max_c = 70u;
    if (max_c > 105u) max_c = 105u;
    if (hyst_c < 2u) hyst_c = 2u;
    if (hyst_c >= max_c - 50u) hyst_c = 5u;
    cfg.floor = floor;
    cfg.max_level = SHENG_GPU_TOP;
    cfg.allow_boost = true;
    cfg.max_mc = (int32_t)max_c * 1000;
    cfg.hyst_mc = (int32_t)hyst_c * 1000;
    cfg.thermal_floor = floor;
    return cfg;
}

/* Runtime DCVS config from the boot defaults, the power mode, the panel state and the crystal's temperature tier
 * (ThermalPolicy.h fuxi_thermal_xo_update). */
static inline ShengGpuDcvsConfig sheng_gpu_dcvs_effective_config(
    const ShengGpuDcvsConfig *base,
    uint32_t power_mode,
    bool panel_off,
    uint32_t xo_tier)
{
    ShengGpuDcvsConfig cfg = *base;
    if (cfg.max_level < 1u || cfg.max_level > SHENG_GPU_TOP) cfg.max_level = SHENG_GPU_TOP;
    cfg.thermal_floor = 1u;

    if (power_mode == SHENG_GPU_PM_LOW_POWER) {
        cfg.floor = 1u;
        if (cfg.max_level > 5u) cfg.max_level = 5u;
        cfg.allow_boost = false;
    }

    if (panel_off) {
        cfg.floor = 1u;
        if (cfg.max_level > 3u) cfg.max_level = 3u;
        cfg.allow_boost = false;
    }

    /* kalama-thermal-overlay.dtsi xo-therm gpu_cdev: from 78 C (hysteresis 8 C) cooling-device = <&msm_gpu 5 THERMAL_NO_LIMIT>,
     * power level 5 counted from the top: 348 MHz. */
    if (xo_tier && cfg.max_level > 3u) cfg.max_level = 3u;

    if (cfg.floor < 1u) cfg.floor = 1u;
    if (cfg.floor > SHENG_GPU_TOP) cfg.floor = SHENG_GPU_TOP;
    if (cfg.max_level < cfg.floor) cfg.max_level = cfg.floor;
    if (cfg.thermal_floor < 1u) cfg.thermal_floor = 1u;
    if (cfg.thermal_floor > cfg.floor) cfg.thermal_floor = cfg.floor;
    return cfg;
}

static inline unsigned sheng_gpu_dcvs_poll_ms(bool panel_off, bool idle_at_floor, bool trace_perf)
{
    if (panel_off) return idle_at_floor ? 250u : 100u;
    if (trace_perf) return 16u;
    return idle_at_floor ? 100u : 16u;
}

/* Whether a frame that waits for the GPU wakes the governor before its next poll. It then decides by the load as at any poll. */
static inline bool sheng_gpu_dcvs_eligible(const ShengGpuDcvsConfig *cfg, bool cooling, int32_t gpu_mc, unsigned cur)
{
    const unsigned top = (cfg->max_level >= 1u && cfg->max_level <= SHENG_GPU_TOP) ? cfg->max_level : SHENG_GPU_TOP;
    const int32_t resume_mc = cfg->max_mc - cfg->hyst_mc;
    return cfg->allow_boost && !cooling && (gpu_mc == SHENG_GPU_THERMAL_NONE || gpu_mc < resume_mc) && cur < top;
}

static inline ShengGpuDcvsDecision sheng_gpu_dcvs_decide(
    const ShengGpuDcvsConfig *cfg,
    const ShengGpuDcvsInput *in,
    ShengGpuDcvsState *st)
{
    ShengGpuDcvsDecision out = {in->want, 1u, false, false};
    const unsigned top = (cfg->max_level >= 1u && cfg->max_level <= SHENG_GPU_TOP) ? cfg->max_level : SHENG_GPU_TOP;
    const unsigned tfloor = (cfg->thermal_floor >= 1u && cfg->thermal_floor <= cfg->floor) ? cfg->thermal_floor : cfg->floor;
    if (cfg->allow_boost && in->boost_mhz) {
        const unsigned boost = sheng_gpu_level_for(in->boost_mhz);
        if (out.want < boost) {
            out.want = boost;
            out.reason = 6u;
        }
    }
    if (out.want > top) {
        out.want = top;
        out.reason = 3u;
    }
    if (out.want < cfg->floor) {
        out.want = cfg->floor;
        out.reason = 7u;
    }

    /* Smooth thermal headroom envelope using ThermalProbe GPU TSENS:
     * default max_mc=95 C, hyst_mc=5 C (resume_mc=90 C, 15 C below SM8550 110 C critical trip, avoiding throttling during
     * normal 86-89 C gaming equilibrium). Full top level through 90.6 C, smooth nearest-step easing across 90.7..94.9 C down to
     * warm_floor (L4 = 401 MHz when top >= 4, preventing steep mid-band drops), hard cooldown >= 95 C down to thermal_floor
     * (L1 = 220 MHz / 2.14 GB/s under runtime effective config) until <= 90 C. */
    const int32_t resume_mc = cfg->max_mc - cfg->hyst_mc;
    if (in->gpu_mc != SHENG_GPU_THERMAL_NONE) {
        if (in->gpu_mc >= cfg->max_mc) {
            st->cooling = true;
            st->warm_cap = 0u;
        } else if (in->gpu_mc <= resume_mc) {
            st->cooling = false;
            st->warm_cap = 0u;
        }
        if (st->cooling) {
            if (out.want > tfloor) {
                out.want = tfloor;
                out.reason = 3u;
            }
            out.cooling_sample = true;
        } else if (in->gpu_mc > resume_mc) {
            const unsigned warm_floor = (top >= 4u && tfloor < 4u) ? 4u : tfloor;
            const uint32_t headroom = (uint32_t)(cfg->max_mc - in->gpu_mc);
            const uint32_t span_levels = top > warm_floor ? (uint32_t)(top - warm_floor) : 0u;
            const uint32_t step = (span_levels * headroom + (uint32_t)cfg->hyst_mc / 2u) / (uint32_t)cfg->hyst_mc;
            unsigned limit = warm_floor + (unsigned)step;
            if (limit > top) limit = top;
            /* Match SM8550 DTS 1 C hysteresis before relaxing an active intermediate warm cap. */
            if (st->warm_cap != 0u && limit > st->warm_cap) {
                const int32_t hyst_mc = in->gpu_mc + 1000;
                if (hyst_mc >= cfg->max_mc) {
                    limit = st->warm_cap;
                } else {
                    const uint32_t h_head = (uint32_t)(cfg->max_mc - hyst_mc);
                    const uint32_t h_step = (span_levels * h_head + (uint32_t)cfg->hyst_mc / 2u) / (uint32_t)cfg->hyst_mc;
                    const unsigned h_limit = warm_floor + (unsigned)h_step;
                    if (h_limit <= st->warm_cap) limit = st->warm_cap;
                }
            }
            st->warm_cap = limit < top ? (uint8_t)limit : 0u;
            if (out.want > limit) {
                out.want = limit;
                out.reason = 3u;
                out.warm_capped = true;
            }
        }
    } else {
        st->cooling = false;
        st->warm_cap = 0u;
    }
    return out;
}

#endif /* SHENG_GPU_DCVS_POLICY_H */
