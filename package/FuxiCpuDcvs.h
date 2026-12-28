/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* CPU, L3, LLCC and DDR frequency tables of the Xiaomi 13 (fuxi, SM8550 v2) stock software, and the arithmetic that uses them.
 * Sources:
 *   [dt]  MiCode Xiaomi_Kernel_OpenSource fuxi device tree, qcom/kalama.dtsi and qcom/kalama-v2.dtsi; the DTB in vendor_boot.img of
 *         OS2.0.203.0.VMCCNXM has the same values.
 *   [src] MiCode Xiaomi_Kernel_OpenSource, branch fuxi-t-oss.
 * Pure integer code without kernel dependencies. */
#ifndef FUXI_CPU_DCVS_H
#define FUXI_CPU_DCVS_H
#include <stdint.h>

#ifdef __APPLE__
#define FUXI_DCVS_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define FUXI_DCVS_RO_CONST
#endif

/* Frequency domains: 0 silver (CPU 0 to 2, A510), 1 gold (CPU 3 to 6, A715 and A710), 2 prime (CPU 7, X3). */
enum { FUXI_CPU_DOMAINS = 3 };

/* L3, LLCC and DDR frequency for a CPU's effective frequency, the cpufreq-memfreq tables of [dt] kalama-v2.dtsi qcom_memlat.
 * [src] drivers/soc/qcom/dcvs/memlat.c: the effective frequency is the CPU's cycles over the sampling time (calculate_sampling_stats),
 * and the first row whose CPU frequency is not below it applies (cpufreq_to_memfreq). The driver takes a CPU into account when its
 * instructions per cache miss are at most the monitor's ipm_ceil; without that count here every CPU is, which gives the highest
 * frequency the driver could ask for. */
struct fuxi_memlat_row { uint32_t cpu_khz, mem_khz; };

static const struct fuxi_memlat_row fuxi_memlat_l3_silver[] FUXI_DCVS_RO_CONST = {
    { 307200, 307200 }, { 441600, 384000 }, { 556800, 499200 }, { 787200, 729600 }, { 902400, 844800 }, { 1017600, 940800 },
    { 1113600, 1056000 }, { 1228800, 1152000 }, { 1344000, 1267200 }, { 1555200, 1478400 }, { 1900800, 1689600 }, { 2016000, 1804800 },
};
static const struct fuxi_memlat_row fuxi_memlat_l3_gold[] FUXI_DCVS_RO_CONST = {
    { 499200, 307200 }, { 614400, 499200 }, { 940800, 729600 }, { 1171200, 940800 }, { 1401600, 1056000 }, { 1651200, 1267200 },
    { 2054400, 1478400 }, { 2803200, 1689600 }, { 3398400, 1804800 },
};
static const struct fuxi_memlat_row fuxi_memlat_llcc_silver[] FUXI_DCVS_RO_CONST = {
    { 902400, 300000 }, { 1555200, 466000 }, { 2016000, 600000 },
};
static const struct fuxi_memlat_row fuxi_memlat_llcc_gold[] FUXI_DCVS_RO_CONST = {
    { 614400, 300000 }, { 1171200, 466000 }, { 1401600, 600000 }, { 1920000, 806000 }, { 2726400, 933000 }, { 3398400, 1066000 },
};
static const struct fuxi_memlat_row fuxi_memlat_ddr_silver[] FUXI_DCVS_RO_CONST = {
    { 1113600, 547000 }, { 1555200, 768000 }, { 2016000, 1555000 },
};
static const struct fuxi_memlat_row fuxi_memlat_ddr_gold[] FUXI_DCVS_RO_CONST = {
    { 614400, 547000 }, { 940800, 768000 }, { 1171200, 1555000 }, { 1401600, 1708000 }, { 1920000, 2736000 }, { 2726400, 3686000 },
    { 3398400, 4224000 },
};
/* The lowest row of the LLCC and DDR tables, voted while nothing asks for more ([src] memlat.c mon_min_freq). */
enum { FUXI_LLCC_MIN_KHZ = 300000, FUXI_DDR_MIN_KHZ = 547000 };
/* What the stock performance service asks for at a camera launch (vendor/etc/perf/perfboostsconfig.xml, Id 0x1081 Type 201, kalama).
 * Stock holds it for 500 ms and then relies on the camera driver's own bandwidth votes; here it is held while the camera or video
 * rails are on. */
enum { FUXI_LLCC_CAMERA_KHZ = 1066000, FUXI_DDR_CAMERA_KHZ = 4224000 };

static inline uint32_t fuxi_memlat_lookup(const struct fuxi_memlat_row *rows, unsigned count, uint32_t cpu_khz)
{
    unsigned i = 0;
    while (i + 1u < count && rows[i].cpu_khz < cpu_khz) ++i;
    return rows[i].mem_khz;
}
#define FUXI_MEMLAT(table, cpu_khz) fuxi_memlat_lookup(table, (unsigned)(sizeof(table) / sizeof((table)[0])), cpu_khz)

struct fuxi_mem_request { uint32_t l3_khz, llcc_khz, ddr_khz; };

/* Raise the request to what one CPU of the domain asks for at this effective frequency. */
static inline void fuxi_memlat_add(struct fuxi_mem_request *r, unsigned domain, uint32_t cpu_khz)
{
    const uint32_t l3 = domain ? FUXI_MEMLAT(fuxi_memlat_l3_gold, cpu_khz) : FUXI_MEMLAT(fuxi_memlat_l3_silver, cpu_khz);
    const uint32_t llcc = domain ? FUXI_MEMLAT(fuxi_memlat_llcc_gold, cpu_khz) : FUXI_MEMLAT(fuxi_memlat_llcc_silver, cpu_khz);
    const uint32_t ddr = domain ? FUXI_MEMLAT(fuxi_memlat_ddr_gold, cpu_khz) : FUXI_MEMLAT(fuxi_memlat_ddr_silver, cpu_khz);
    if (l3 > r->l3_khz) r->l3_khz = l3;
    if (llcc > r->llcc_khz) r->llcc_khz = llcc;
    if (ddr > r->ddr_khz) r->ddr_khz = ddr;
}

/* The peak field of a bus clock manager vote for a frequency: kHz x width / (unit / 1000), width and unit from the manager's command
 * DB entry ([src] drivers/soc/qcom/dcvs/dcvs_fp.c ddrllcc_fp_commit and populate_bcm_data). 14 bits; a small vote stays at least 1
 * ([src] drivers/interconnect/qcom/bcm-voter.c bcm_div). */
static inline uint32_t fuxi_bcm_vote(uint32_t khz, uint32_t width, uint32_t unit)
{
    const uint32_t unit_k = unit / 1000u;
    if (!khz || !width || !unit_k) return 0u;
    uint64_t v = (uint64_t)khz * width / unit_k;
    if (v < 1u) v = 1u;
    return v > 0x3fffu ? 0x3fffu : (uint32_t)v;
}
/* ACV's vote while the DDR node has one ([src] drivers/interconnect/qcom/kalama.c bcm_acv.enable_mask). */
enum { FUXI_BCM_ACV_ENABLE = 0x8 };
/* A lower LLCC or DDR vote goes out once the higher one was not asked for this long (window_ms of the bandwidth monitors, stock
 * vendor/bin/init.kernel.post_boot-kalama.sh). */
#define FUXI_MEM_DOWN_HOLD_NS UINT64_C(40000000)
#endif
