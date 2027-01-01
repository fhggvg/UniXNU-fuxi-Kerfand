/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Charging thermal level of Xiaomi 13 (fuxi) as the vendor daemon mi_thermald sets it: a virtual shell temperature picks a level, and
 * the charger DSP turns the level into its own current limit. Tables and formula are fuxi's odm/etc/thermal-normal.conf
 * (OS2.0.213.0.VMCCNXM, the default scene of vendor/etc/thermal-map.conf); "0x..." are offsets in vendor/bin/mi_thermald of the
 * SM8550 phones (sm8550-common OS2.0.212.VMKCNXM).
 * The configuration has no battery current table, so the board writes levels only.
 *
 * Freestanding C11/C++17: integer arithmetic, no allocation. */
#ifndef SHENG_CHARGE_THERMAL_H
#define SHENG_CHARGE_THERMAL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__APPLE__) && defined(KERNEL)
#define SHENG_CT_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define SHENG_CT_RO_CONST
#endif

enum {
    SHENG_CT_POLL_MS         = 1000,  /* polling */
    SHENG_CT_GLITCH_DELTA_MC = 10001, /* 0xe01c */
    SHENG_CT_GLITCH_RETRIES  = 3,     /* 0xe034 */
    SHENG_CT_BATTERY_STEPS   = 10,
    SHENG_CT_WIRELESS_STEPS  = 12
};

/* target: the level with the screen on in the hundreds, with it off in the rest (generic_set_level, 0xfa2c..0xfa5c). */
typedef struct {
    int32_t trig_mc, clr_mc;
    uint16_t target;
} ShengCtStep;

/* [NORMAL-MONITOR-BAT], device battery: BATT_CHG_CTRL_LIM. */
static const ShengCtStep kShengCtBattery[SHENG_CT_BATTERY_STEPS] SHENG_CT_RO_CONST = {
    {34000, 32000,  500}, {36000, 34200,  702}, {37500, 36200, 1103}, {38500, 38000, 1204}, {39500, 39200, 1205},
    {40500, 39500, 1406}, {41500, 41000, 1408}, {43000, 42000, 1411}, {44000, 43200, 1414}, {45000, 44200, 1515},
};
/* [NORMAL-MONITOR-WIRELESS], device wireless_charge: XM_PROP_WLSCHARGE_CONTROL_LIMIT. */
static const ShengCtStep kShengCtWireless[SHENG_CT_WIRELESS_STEPS] SHENG_CT_RO_CONST = {
    {36800, 36000,  301}, {37900, 36800,  402}, {38600, 37900,  503}, {39300, 38600,  604}, {40000, 39300,  705}, {40700, 40000,  806},
    {41300, 40700, 1008}, {41900, 41300, 1210}, {42500, 41900, 1311}, {43100, 42500, 1412}, {43700, 43100, 1413}, {44500, 43700, 1515},
};

/* The sensors of [VIRTUAL-SENSOR0], in thousandths of a degree. */
typedef struct {
    int32_t pa0_mc;      /* pa_therm0: pm8550_pa_therm_1 (0x147) */
    int32_t quiet_mc;    /* quiet_therm: pm8550_msm_therm (0x144) */
    int32_t charger0_mc; /* charger_therm0: pm8550_charger_therm0 (0x149) */
    int32_t cpu_mc;      /* cpu_therm: pm8550_wlan_therm (0x146) */
    int32_t battery_mc;  /* battery: XM_PROP_THERMAL_TEMP * 100 */
} ShengCtInput;

typedef struct {
    int32_t virtual_mc;
    uint8_t has_virtual, glitches;
    uint16_t battery_flags, wireless_flags;
} ShengChargeThermal;

typedef struct {
    int32_t virtual_mc;
    uint8_t profile;
    uint8_t sensor_fallback;
    uint8_t jeita_tier;
    uint8_t usb_hot;
    uint8_t wls_hot;
    uint8_t thermal_level;
    uint32_t fcc_ua;
    uint8_t write_due;
} ShengCtOutput;

/* Compact handheld [MONITOR-BAT] table for Xiaomi 13 (fuxi):
 * Keep ADSP BATT_CHG_CTRL_LIM (thermal_level) at 0 below 50 C so 67W MiPPS runs at full
 * speed without ADSP hardware double-throttling; high-temp backstop ramps 7..15 across 50..55 C. */
static const ShengCtMonitorStep kShengCtMonitorBat[SHENG_CT_MONITOR_LEVELS] SHENG_CT_RO_CONST = {
    { 33000, 31000,    0u },
    { 34000, 33000,    0u },
    { 35000, 34000,    0u },
    { 37000, 35000,    0u },
    { 38500, 37000,    0u },
    { 39000, 38500,    0u },
    { 39500, 39300,    0u },
    { 50000, 48500,  700u },
    { 51500, 50000,  900u },
    { 53000, 51500, 1100u },
    { 54000, 52500, 1300u },
    { 55000, 53500, 1500u },
};

/* fuxi 67 W normal screen-on curve (12.2 A max FCC -> 300 mA safety floor at 55.5 C). */
static const ShengCtSicStep kShengCtSicNormal[SHENG_CT_SIC_NORMAL_LEVELS] SHENG_CT_RO_CONST = {
    { 15000, 14000,     0,        0,      0, 0, 12200u, 12200u },
    { 40000, 38000, 42000,        0,      0, 0, 12200u, 12200u },
    { 45000, 43500, 46000,  8000000, 500000, 0, 12200u,  8000u },
    { 48000, 46500, 49000,  8000000, 500000, 0, 10000u,  6000u },
    { 50000, 48500, 51000,  8000000, 500000, 0,  8000u,  4000u },
    { 52000, 50500, 53000,  8000000, 500000, 0,  5000u,  2200u },
    { 53500, 52500, 53500,  8000000, 500000, 0,  1000u,  1000u },
    { 54500, 53500, 54500,  8000000, 500000, 0,   500u,   500u },
    { 55500, 54500, 55500,  8000000, 500000, 0,   300u,   300u },
};

/* fuxi 67 W / 50 W screen-off charging-only curve. */
static const ShengCtSicStep kShengCtSicChgOnly[SHENG_CT_SIC_CHGONLY_LEVELS] SHENG_CT_RO_CONST = {
    { 15000, 14000,     0,        0,      0, 0, 12200u, 12200u },
    { 40000, 38000, 42000,        0,      0, 0, 12200u, 12200u },
    { 45000, 43500, 46000,  8000000, 500000, 0, 12200u,  7000u },
    { 48000, 46500, 49000,  8000000, 500000, 0, 10000u,  5000u },
    { 50000, 48500, 51000,  8000000, 500000, 0,  7000u,  3500u },
    { 52000, 50500, 53000,  8000000, 500000, 0,  4000u,  2500u },
    { 54000, 53000, 54000,  8000000, 500000, 0,  1000u,  1000u },
    { 55000, 54000, 55000,  8000000, 500000, 0,   500u,   500u },
    { 55500, 54500, 55500,  8000000, 500000, 0,   300u,   300u },
};

/* fuxi sustained 3D gaming curve. */
static const ShengCtSicStep kShengCtSicTgame[SHENG_CT_SIC_TGAME_LEVELS] SHENG_CT_RO_CONST = {
    { 15000, 14000,     0,        0,      0, 0, 12200u, 12200u },
    { 35000, 33000,     0,        0,      0, 0, 12200u, 12200u },
    { 40000, 38000,     0,        0,      0, 0, 12200u, 12200u },
    { 44000, 42000, 45500,        0,      0, 0, 10000u, 10000u },
    { 46000, 44500, 47500,  8000000, 500000, 0,  9000u,  6000u },
    { 48000, 46500, 49000,  8000000, 500000, 0,  6000u,  2500u },
    { 50500, 49000, 52000,  8000000, 500000, 0,  3500u,  1800u },
    { 53500, 52500, 53500,  8000000, 500000, 0,  2000u,  1200u },
    { 55000, 54000, 55000,  8000000, 500000, 0,  1200u,   600u },
    { 56000, 55000, 56000,  5000000, 500000, 0,   500u,   500u },
};

static inline void sheng_ct_init(ShengChargeThermal *st)
{
    return (134 * in->pa0_mc + 79 * in->quiet_mc - 76 * in->charger0_mc + 238 * in->cpu_mc + 510 * in->battery_mc) / 1000 + 3268;
}

/* Hysteresis of the monitor algorithm (0x11b38..0x11bbc); returns the target of the highest step in force, 0 below the first. */
static inline uint32_t sheng_ct_monitor(const ShengCtStep *steps, unsigned count, uint16_t *flags, int32_t temp_mc)
{
    for (unsigned i = count; i-- > 0;) {
        if (temp_mc >= steps[i].trig_mc) *flags |= (uint16_t)(1u << i);
        if (temp_mc <= steps[i].clr_mc) *flags &= (uint16_t)~(1u << i);
    }
    unsigned set = 0;
    while (set < count && (*flags >> set & 1u)) set++;
    return set ? steps[set - 1].target : 0u;
}

static inline uint32_t sheng_ct_level(uint32_t target, int screen_on)
{
    return target < 100u ? target : screen_on ? target / 100u : target % 100u;
}

/* One poll. A jump of more than 10 C has to repeat before it counts. */
static inline void sheng_ct_step(ShengChargeThermal *st, const ShengCtInput *in, int screen_on, uint32_t *battery, uint32_t *wireless)
{
    const int32_t next = sheng_ct_virtual_mc(in);
    const int32_t delta = next > st->virtual_mc ? next - st->virtual_mc : st->virtual_mc - next;
    if (st->has_virtual && delta >= SHENG_CT_GLITCH_DELTA_MC && st->glitches < SHENG_CT_GLITCH_RETRIES) {
        st->glitches++;
    } else {
        st->virtual_mc = next; st->has_virtual = 1; st->glitches = 0;
    }
    return SHENG_CT_PROFILE_NORMAL;
}

static inline int sheng_ct_hyst_monitor(uint16_t *flags, int32_t temp_mc)
{
    uint16_t f = *flags;
    for (int i = (int)SHENG_CT_MONITOR_LEVELS - 1; i >= 0; --i) {
        if (temp_mc >= kShengCtMonitorBat[i].trig_mc)
            f |= (uint16_t)(1u << (unsigned)i);
        else if (temp_mc <= kShengCtMonitorBat[i].clr_mc)
            f &= (uint16_t)~(1u << (unsigned)i);
    }
    *flags = f;
    for (int i = (int)SHENG_CT_MONITOR_LEVELS - 1; i >= 0; --i) {
        if (f & (uint16_t)(1u << (unsigned)i)) return i;
    }
    return -1;
}

static inline int sheng_ct_hyst_sic(uint16_t *flags, const ShengCtSicStep *table, unsigned count, int32_t temp_mc)
{
    uint16_t f = *flags;
    for (int i = (int)count - 1; i >= 0; --i) {
        if (temp_mc >= table[i].trig_mc)
            f |= (uint16_t)(1u << (unsigned)i);
        else if (temp_mc <= table[i].clr_mc)
            f &= (uint16_t)~(1u << (unsigned)i);
    }
    *flags = f;
    for (int i = (int)count - 1; i >= 0; --i) {
        if (f & (uint16_t)(1u << (unsigned)i)) return i;
    }
    return -1;
}

static inline uint8_t sheng_ct_update_jeita(uint8_t cur_tier, int32_t battery_mc)
{
    static const int32_t kTrig[3] SHENG_CT_RO_CONST = { 55000, 56000, 57000 };
    static const int32_t kClr[3]  SHENG_CT_RO_CONST = { 53500, 54500, 55500 };
    if (battery_mc == SHENG_CT_TEMP_NONE) return 0u;
    uint8_t tier = 0u;
    for (unsigned i = 0; i < 3u; ++i) {
        const int32_t thr = (cur_tier > i) ? kClr[i] : kTrig[i];
        if (battery_mc < thr) break;
        tier = (uint8_t)(i + 1u);
    }
    return tier;
}

static inline uint32_t sheng_ct_quantize_fcc(uint32_t ua, uint32_t min_ua, uint32_t max_ua)
{
    if (ua <= min_ua) return min_ua;
    if (ua >= max_ua) return max_ua;
    uint32_t q = ((ua + SHENG_CT_FCC_QUANT_UA / 2u) / SHENG_CT_FCC_QUANT_UA) * SHENG_CT_FCC_QUANT_UA;
    if (q < min_ua) q = min_ua;
    if (q > max_ua) q = max_ua;
    return q;
}

static inline void sheng_ct_step(ShengChargeThermal *st, const ShengCtInput *in, ShengCtOutput *out)
{
    if (!st || !in || !out) return;
    out->virtual_mc = SHENG_CT_TEMP_NONE;
    out->profile = st->profile;
    out->sensor_fallback = st->sensor_fallback;
    out->jeita_tier = 0u;
    out->usb_hot = 0u;
    out->wls_hot = 0u;
    out->thermal_level = 0u;
    out->fcc_ua = SHENG_CT_FCC_DEFAULT_UA;
    out->write_due = 0u;

    if (!in->external) {
        const int had_control = st->active || st->need_reset_send ||
                                st->applied_level != 0u || st->applied_fcc_ua != SHENG_CT_FCC_DEFAULT_UA;
        sheng_ct_init(st);
        if (had_control) {
            out->thermal_level = 0u;
            out->fcc_ua = SHENG_CT_FCC_DEFAULT_UA;
            out->write_due = 1u;
        }
        return;
    }

    uint8_t fallback = 0u;
    const int32_t raw_virtual = sheng_ct_virtual_raw_mc(in, &fallback);
    if (raw_virtual == SHENG_CT_TEMP_NONE) return;
    if (st->has_virtual) {
        int32_t diff = raw_virtual - st->virtual_mc;
        if (diff < 0) diff = -diff;
        if (diff >= SHENG_CT_GLITCH_DELTA_MC && st->glitch_streak < SHENG_CT_GLITCH_MAX_SKIPS) {
            st->glitch_streak++;
        } else {
            st->virtual_mc = raw_virtual;
            st->sensor_fallback = fallback;
            st->glitch_streak = 0u;
        }
    } else {
        st->virtual_mc = raw_virtual;
        st->sensor_fallback = fallback;
        st->has_virtual = 1u;
        st->glitch_streak = 0u;
    }

    const uint8_t next_profile = sheng_ct_select_profile(st, in);
    if (!st->active || next_profile != st->profile) {
        st->profile = next_profile;
        st->sic_flags = 0u;
        st->sic_hist_valid = 0u;
        st->active = 1u;
    }

    const int mon_idx = sheng_ct_hyst_monitor(&st->monitor_flags, st->virtual_mc);
    uint32_t max_lvl = (in->max_level >= 1u && in->max_level <= SHENG_CT_MAX_THERMAL_LEVEL)
                       ? in->max_level : SHENG_CT_MAX_THERMAL_LEVEL;
    uint32_t level = 0u;
    if (mon_idx >= 0 && st->profile == SHENG_CT_PROFILE_NORMAL) {
        level = (uint32_t)(kShengCtMonitorBat[mon_idx].target / 100u);
    }

    const ShengCtSicStep *sic_table = kShengCtSicNormal;
    unsigned sic_count = SHENG_CT_SIC_NORMAL_LEVELS;
    if (st->profile == SHENG_CT_PROFILE_CHG_ONLY) {
        sic_table = kShengCtSicChgOnly;
        sic_count = SHENG_CT_SIC_CHGONLY_LEVELS;
    } else if (st->profile == SHENG_CT_PROFILE_TGAME) {
        sic_table = kShengCtSicTgame;
        sic_count = SHENG_CT_SIC_TGAME_LEVELS;
    }

    if (!st->sic_hist_valid) {
        st->hist_mc[0] = st->hist_mc[1] = st->hist_mc[2] = st->virtual_mc;
        st->sic_hist_valid = 1u;
    } else {
        st->hist_mc[2] = st->hist_mc[1];
        st->hist_mc[1] = st->hist_mc[0];
        st->hist_mc[0] = st->virtual_mc;
    }

    const int sic_idx = sheng_ct_hyst_sic(&st->sic_flags, sic_table, sic_count, st->virtual_mc);
    uint32_t min_ua = SHENG_CT_FCC_DEFAULT_UA;
    uint32_t max_ua = SHENG_CT_FCC_DEFAULT_UA;
    if (sic_idx < 0) {
        st->sic_fcc_ua = SHENG_CT_FCC_DEFAULT_UA;
    } else {
        const ShengCtSicStep *step = &sic_table[sic_idx];
        min_ua = step->min_ma * 1000u;
        max_ua = step->max_ma * 1000u;
        if (step->ks == 0 && step->ki == 0 && step->kc == 0) {
            int64_t next = (int64_t)st->sic_fcc_ua;
            if (next < (int64_t)min_ua) next = (int64_t)min_ua;
            if (next > (int64_t)max_ua) next = (int64_t)max_ua;
            st->sic_fcc_ua = (uint32_t)next;
        } else {
            const int64_t ek   = (int64_t)step->target_mc - (int64_t)st->hist_mc[0];
            const int64_t ek_1 = (int64_t)step->target_mc - (int64_t)st->hist_mc[1];
            const int64_t ek_2 = (int64_t)step->target_mc - (int64_t)st->hist_mc[2];
            const int64_t delta = ((ek - ek_1) * (int64_t)step->ks +
                                   ek * (int64_t)step->ki +
                                   (ek - 2ll * ek_1 + ek_2) * (int64_t)step->kc) / 1000ll;
            int64_t next = (int64_t)st->sic_fcc_ua + delta;
            if (next < (int64_t)min_ua) next = (int64_t)min_ua;
            if (next > (int64_t)max_ua) next = (int64_t)max_ua;
            st->sic_fcc_ua = (uint32_t)next;
        }
    }

    /* Pack JEITA, USB-C NTC (60/55 C), and 50 W Qi wireless coil NTC (54/49 C) safety backstops. */
    st->jeita_tier = sheng_ct_update_jeita(st->jeita_tier, in->battery_mc);
    if (in->usb_valid) {
        if (in->usb_mc >= 60000) st->usb_hot = 1u;
        else if (in->usb_mc <= 55000) st->usb_hot = 0u;
    } else {
        st->usb_hot = 0u;
    }
    if (in->wls_valid) {
        if (in->wls_mc >= 54000) st->wls_hot = 1u;
        else if (in->wls_mc <= 49000) st->wls_hot = 0u;
    } else {
        st->wls_hot = 0u;
    }

    uint32_t eff_fcc = st->sic_fcc_ua;
    if (st->jeita_tier >= 3u) {
        if (eff_fcc > 300000u) eff_fcc = 300000u;
        if (st->profile == SHENG_CT_PROFILE_NORMAL && level < 15u) level = 15u;
    } else if (st->jeita_tier == 2u) {
        if (eff_fcc > 500000u) eff_fcc = 500000u;
        if (st->profile == SHENG_CT_PROFILE_NORMAL && level < 15u) level = 15u;
    } else if (st->jeita_tier == 1u) {
        if (eff_fcc > 1000000u) eff_fcc = 1000000u;
        if (st->profile == SHENG_CT_PROFILE_NORMAL && level < 14u) level = 14u;
    }
    if ((st->usb_hot || st->wls_hot) && eff_fcc > 1000000u) eff_fcc = 1000000u;

    if (level > max_lvl) level = max_lvl;
    if (eff_fcc < SHENG_CT_FCC_MIN_UA) eff_fcc = SHENG_CT_FCC_MIN_UA;
    if (eff_fcc > SHENG_CT_FCC_DEFAULT_UA) eff_fcc = SHENG_CT_FCC_DEFAULT_UA;

    const uint32_t q_fcc = sheng_ct_quantize_fcc(eff_fcc, SHENG_CT_FCC_MIN_UA, SHENG_CT_FCC_DEFAULT_UA);
    const uint32_t fcc_diff = q_fcc >= st->applied_fcc_ua ? (q_fcc - st->applied_fcc_ua) : (st->applied_fcc_ua - q_fcc);
    const int at_bound = (q_fcc == min_ua || q_fcc == max_ua ||
                          q_fcc == SHENG_CT_FCC_DEFAULT_UA || q_fcc == SHENG_CT_FCC_MIN_UA ||
                          st->jeita_tier != 0u || st->usb_hot != 0u || st->wls_hot != 0u);
    const int fcc_changed = (fcc_diff >= SHENG_CT_FCC_DEADBAND_UA) || (at_bound && q_fcc != st->applied_fcc_ua);
    const int lvl_changed = (uint8_t)level != st->applied_level;

    if (fcc_changed) st->applied_fcc_ua = q_fcc;
    if (lvl_changed) st->applied_level = (uint8_t)level;
    st->need_reset_send = 1u;

    out->virtual_mc = st->virtual_mc;
    out->profile = st->profile;
    out->sensor_fallback = st->sensor_fallback;
    out->jeita_tier = st->jeita_tier;
    out->usb_hot = st->usb_hot;
    out->wls_hot = st->wls_hot;
    out->thermal_level = st->applied_level;
    out->fcc_ua = st->applied_fcc_ua;
    out->write_due = (fcc_changed || lvl_changed) ? 1u : 0u;
}

#ifdef __cplusplus
}
#endif
#endif
