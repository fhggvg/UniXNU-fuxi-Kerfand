// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef SHENG_CPU_FREQ_SNAPSHOT_H
#define SHENG_CPU_FREQ_SNAPSHOT_H
#include <stddef.h>
#include <stdint.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif

enum { SHENG_CPUFREQ_SNAPSHOT_TEXT = 2048 };
enum {
    SHENG_CPUFREQ_LUT_VERSION = 2,
    SHENG_CPUFREQ_LUT_DOMAINS = 3,
    SHENG_CPUFREQ_LUT_ENTRIES = 40,
    SHENG_CPUFREQ_LUT_FLAG_CAPTURED = 1u << 0,
    SHENG_CPUFREQ_LUT_FLAG_ENABLED = 1u << 1,
    SHENG_CPUFREQ_LUT_FLAG_DUPLICATE_FREQUENCY = 1u << 2
};
#define SHENG_CPUFREQ_LUT_NO_DUPLICATE_INDEX UINT32_C(0xffffffff)

enum {
    SHENG_CPUFREQ_PM_AUTO = 0u,
    SHENG_CPUFREQ_PM_LOW_POWER = 1u,
    SHENG_CPUFREQ_PM_HIGH_POWER = 2u,
    SHENG_CPUFREQ_LPM_D1_MAX_KHZ = 1600000u,
    SHENG_CPUFREQ_LPM_D2_MAX_KHZ = 1800000u
};

/* What the power mode and the panel state set for the governor. */
typedef struct {
    uint32_t max_khz[3];         /* 0 = no limit; otherwise the domain's ceiling in kHz */
    uint8_t  sched_low_power;    /* 1 = bias AMP P-cluster scheduler toward A710 before waking X3 */
    uint16_t poll_active_ms;     /* governor active window in ms */
    uint16_t poll_idle_ms;       /* governor idle window in ms */
} sheng_cpufreq_policy;

static inline sheng_cpufreq_policy sheng_cpufreq_compute_policy(uint32_t power_mode, uint32_t panel_off)
{
    sheng_cpufreq_policy p;
    const int low_power = power_mode == SHENG_CPUFREQ_PM_LOW_POWER;
    p.max_khz[0] = 0u;
    p.max_khz[1] = 0u;
    p.max_khz[2] = 0u;
    p.thermal_pct = 100u;
    p.allow_turbo = 1u;
    p.hid_boost_mode = SHENG_CPUFREQ_HID_FULL;
    p.allow_framing = 1u;
    p.allow_quiet_floor = 1u;
    p.frame_pct[0] = (uint8_t)(base_frame_e > 100u ? 100u : base_frame_e);
    p.frame_pct[1] = (uint8_t)(base_frame_p > 100u ? 100u : base_frame_p);
    p.frame_pct[2] = (uint8_t)(base_frame_prime > 100u ? 100u : base_frame_prime);
    p.l3_mode = SHENG_CPUFREQ_L3_MAX;
    p.mem_bcm_max_tier = 2u;
    p.sched_low_power = 0u;
    p.poll_active_ms = 8u;
    p.poll_idle_ms = 16u;

    if (power_mode == SHENG_CPUFREQ_PM_LOW_POWER) {
        p.max_khz[1] = SHENG_CPUFREQ_LPM_D1_MAX_KHZ;
        p.max_khz[2] = SHENG_CPUFREQ_LPM_D2_MAX_KHZ;
        p.allow_turbo = 0u;
        p.hid_boost_mode = SHENG_CPUFREQ_HID_GENTLE;
        p.frame_pct[0] = sheng_cpufreq_u8_min(p.frame_pct[0], 50u);
        p.frame_pct[1] = sheng_cpufreq_u8_min(p.frame_pct[1], 55u);
        p.frame_pct[2] = sheng_cpufreq_u8_min(p.frame_pct[2], 60u);
        p.l3_mode = SHENG_CPUFREQ_L3_ADAPTIVE;
        p.mem_bcm_max_tier = 1u;
        p.sched_low_power = 1u;
    } else if (power_mode == SHENG_CPUFREQ_PM_HIGH_POWER) {
        /* Performance mode: 1 CPU tier higher (aggressive framing floors, full turbo, L3 max, DDR Tier 2). */
        p.allow_turbo = 1u;
        p.hid_boost_mode = SHENG_CPUFREQ_HID_FULL;
        if (p.frame_pct[0] < 80u) p.frame_pct[0] = 80u;
        if (p.frame_pct[1] < 90u) p.frame_pct[1] = 90u;
        p.frame_pct[2] = 100u;
        p.l3_mode = SHENG_CPUFREQ_L3_MAX;
        p.mem_bcm_max_tier = 2u;
        p.poll_active_ms = 8u;
        p.poll_idle_ms = 12u;
    }

    if (panel_off) {
        p.allow_turbo = 0u;
        p.hid_boost_mode = SHENG_CPUFREQ_HID_NONE;
        p.allow_framing = 0u;
        p.allow_quiet_floor = 0u;
        if (panel_off_save) {
            p.max_khz[1] = sheng_cpufreq_u32_cap(p.max_khz[1], SHENG_CPUFREQ_PANEL_OFF_D1_MAX_KHZ);
            p.max_khz[2] = sheng_cpufreq_u32_cap(p.max_khz[2], SHENG_CPUFREQ_PANEL_OFF_D2_MAX_KHZ);
            p.l3_mode = SHENG_CPUFREQ_L3_MIN;
            p.mem_bcm_max_tier = 0u;
            p.poll_active_ms = 64u;
            p.poll_idle_ms = 200u;
        } else {
            p.l3_mode = sheng_cpufreq_u8_min(p.l3_mode, SHENG_CPUFREQ_L3_ADAPTIVE);
            p.mem_bcm_max_tier = sheng_cpufreq_u8_min(p.mem_bcm_max_tier, 1u);
            p.poll_active_ms = 32u;
            p.poll_idle_ms = 50u;
        }
    }

    if (thermal_level >= 1u) {
        p.allow_turbo = 0u;
        p.l3_mode = sheng_cpufreq_u8_min(p.l3_mode, SHENG_CPUFREQ_L3_ADAPTIVE);
        p.mem_bcm_max_tier = sheng_cpufreq_u8_min(p.mem_bcm_max_tier, 1u);
        if (thermal_level == 1u) {
            p.thermal_pct = 85u;
        } else if (thermal_level == 2u) {
            p.thermal_pct = 70u;
            p.hid_boost_mode = sheng_cpufreq_u8_min(p.hid_boost_mode, SHENG_CPUFREQ_HID_GENTLE);
        } else if (thermal_level == 3u) {
            p.thermal_pct = 55u;
            p.hid_boost_mode = SHENG_CPUFREQ_HID_NONE;
            p.allow_framing = 0u;
            p.allow_quiet_floor = 0u;
            p.l3_mode = SHENG_CPUFREQ_L3_MIN;
            p.mem_bcm_max_tier = 0u;
        } else {
            p.thermal_pct = 40u;
            p.hid_boost_mode = SHENG_CPUFREQ_HID_NONE;
            p.allow_framing = 0u;
            p.allow_quiet_floor = 0u;
            p.l3_mode = SHENG_CPUFREQ_L3_MIN;
            p.mem_bcm_max_tier = 0u;
        }
    }

    return p;
}

// Versioned, fixed-width copy of the EPSS frequency LUT. Rows contain the exact
// 32-bit MMIO value. A captured domain always contains all 40 rows;
// duplicate_frequency_index marks the second row of the first adjacent equal-
// frequency pair as an analysis candidate, not a proven table terminator. No
// pointer or live register mapping crosses this ABI.
typedef struct {
    uint32_t flags;
    uint32_t row_count;
    uint32_t first_cpu;
    uint32_t cpu_count;
    uint64_t register_base;
    uint64_t sample_ns;
    uint32_t duplicate_frequency_index;
    uint32_t row[SHENG_CPUFREQ_LUT_ENTRIES];
} sheng_cpufreq_lut_domain;

typedef struct {
    uint32_t version;
    uint32_t byte_size;
    uint32_t domain_count;
    uint32_t entries_per_domain;
    sheng_cpufreq_lut_domain domain[SHENG_CPUFREQ_LUT_DOMAINS];
} sheng_cpufreq_lut_snapshot;

#ifdef __cplusplus
extern "C" {
#endif
// Copies a cached sample under the governor lock; formats after unlocking. No hardware or storage access.
size_t sheng_cpufreq_snapshot_text(char *out, size_t capacity);
// Copies only the cached LUT under the sampler lock. Returns 0 for a short buffer.
size_t sheng_cpufreq_lut_snapshot_copy(void *out, size_t capacity);
#ifdef __cplusplus
}
#endif
#endif
