// SPDX-License-Identifier: BSD-2-Clause-Patent
// Default-off CPU frequency control for the SM8550 EPSS frequency domains and the EPSS L3. `cpufreq=<n>`:
//   1  read-only: report each domain's enable bit, current/requested level and its highest LUT entry
//   2  additionally request that highest non-turbo level in domain 0 (the boot CPU's cluster)
//   3  the same in every domain once it reads enabled, and the highest L3 level
//   4  a governor for the domains (below), and the L3, LLCC and DDR votes of FuxiCpuDcvs.h for the CPUs' effective frequencies
// Optional `cpufreq-cap=<MHz>`: mode 3 requests the highest non-turbo level at or below it (domains and L3).
// Register layout is the qcom-cpufreq-hw "epss" data of the pinned mainline tree (reg_enable 0x0, reg_domain_state 0x20,
// reg_dcvs_ctrl 0xb0, reg_freq_lut 0x100 with 4-byte rows, reg_perf_state 0x320, per-core perf_state rows +4*i for the
// policy's other CPUs when dcvs_ctrl bit 0 is set); the three domain windows come from the cpufreq@17d91000 node of
// sm8550.dtsi, their CPU counts from the cpus' qcom,freq-domain (3, 4, 1). The L3 is osm-l3.c "qcom,epss-l3" (the sm8550
// node interconnect@17d90000): REG_ENABLE 0x0, LUT 0x100 with 4-byte rows, vote EPSS_REG_L3_VOTE 0x90; only those three
// offsets are touched there. LUT row: bits 31:30 source, 18:16 core count (1 = turbo), 7:0 L value; an L value is a
// multiple of the 19.2 MHz bi_tcxo_div2 clock, source 0 is GPLL0/2.
// A cluster whose cores are all off reads enable 0 and state 0 (int-143 read at 7 s, before the secondary cores ran), so the
// probe maps the windows once and sheng_cpufreq_poll(), called every log round, votes each domain the first time it reads
// enabled and refreshes the row. Nothing here is validated on the device until a boot has shown it.
// Mode 4's governor runs every 16 ms: a CPU's busy share is 1 - its idle time over the window (sheng_cpu_idle_mach, a kernel helper
// over recount), a domain's the share of its busiest CPU. The domain gets the lowest LUT level at or above 1.25 x busy x its current
// frequency (schedutil's margin), the highest allowed level once a CPU is 90 % busy (a hispeed jump); it goes up at once and down only
// after 4 windows in a row that asked for less. Levels stay between `cpufreq-min=<MHz>` (default 0) and mode 3's highest
// non-turbo level (or the cap). The XNU CPU numbers follow the DTS cpu order: cpus 0-2 are the A510 cores (domain 0, the E cluster),
// cpus 3-6 the A715/A710 cores (domain 1), cpu 7 the X3 (domain 2).
// Touch boost: when the touch report count moves, the P domains (1, 2) hold their highest allowed level until
// `cpufreq-boost-ms=<ms>` (default 1000, 0 = off) after the last report, so an app launch or a scroll starts at full speed
// instead of ramping by 1.25x per window. Outside a boost the P domains stop at the lowest level at or above half their highest
// one, and go lower only after 12 windows in a row under 10 % busy.
// Frame floor: GPU submits (NativeAdreno's submit count) in 2 of the last 4 windows keep every domain at or above
// `cpufreq-frame-pct=<n>` (default 60) % of its highest level for `cpufreq-frame-ms=<ms>` (default 300, 0 = off), the E
// domain included: the render server also runs on the A510 cores (i566 profile: 23 % of backboardd's samples on cpus 0-2) and they
// sat at 307 MHz. i565 held the P domains at the top during frames and counted a domain's busy share as the sum of its CPUs: d1 then
// never left 2803 MHz (99 % busy), so both are gone; a touch still holds the P domains at the top.
// Throttle count: in a window where a domain's busiest CPU was at least half busy, its domain state (the frequency the hardware
// runs, which also drops while the whole cluster idles) under 80 % of the vote counts as a throttled window, with the lowest seen.
// Ramp count: over the last 10 s, per domain, the windows whose busiest CPU was at least 90 % busy (such a cluster is rarely all
// idle at the read), how many of them still ran under a vote below the highest level (the window before the jump), and the running
// frequency in them as a percentage of the vote. The first two say what the governor's reaction costs, the third what the firmware
// limit costs. macOS runs 56 to 61, 10 s rows at 95 % busy or more: the mean vote was 98.8 to 100 % of the highest level in all 146,
// while the hardware ran d1 under 80 % of its vote in 15 to 36 % of those windows (as low as 1171 MHz of 2803), d2 in 2 to 13 %
// and d0 in none. The limit grows with the time all clusters stay loaded (run56 d1: 3 % of the windows at 50 s, 60 % at 200 s).
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <pexpert/pexpert.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <string.h>
#include "CpuFreqSnapshot.h"
#include "FuxiCpuDcvs.h"
#define FUXI_ICC_API
#include "FuxiIcc.h"
#include "ShengPowerPolicy.h"
#include "ThermalProbe.h"
#include "ThermalPolicy.h"

extern "C" {
char native_cpufreq_row[120];
volatile uint32_t native_cpufreq_stage;
// Mode 4, per domain over the last 10 s: level changes, mean MHz, mean busy % of the busiest CPU
volatile uint32_t native_cpufreq_gov[9];
// Mode 4: touch boosts started since boot
volatile uint32_t native_cpufreq_boosts;
// Mode 4: frame floors started, governor windows spent in one
volatile uint32_t native_cpufreq_frame[2];
// Mode 4, per domain: busy windows (busiest CPU >= 50 %), throttled ones among them, lowest domain state (MHz) in a throttled one
volatile uint32_t native_cpufreq_throttle[9];
// Mode 4, per domain over the last 10 s: windows whose busiest CPU was at least 90 % busy, those of them voted below the highest level,
// the running frequency in them as a percentage of the vote
volatile uint32_t native_cpufreq_ramp[9];
// Mode 4, one record per governor window (8 ms while active, 16 ms idle) while the diagnostic export holds a ring (BootDiagExport.c kernel.cpufreq.bin): the window's end
// (mach units), per domain the voted and the running frequency (MHz, the domain state register) and the busiest CPU's busy share (per
// mille), and flags (1 touch boost, 2 frame floor). native_cpufreq_count counts every record; the ring keeps the last CpuFreqRing.
struct native_cpufreq_rec {uint64_t abs; uint16_t vote_mhz[3], state_mhz[3], busy_pm[3]; uint16_t flags; uint32_t reserved;};
struct native_cpufreq_rec *native_cpufreq_ring;
volatile uint32_t native_cpufreq_count;
volatile uint32_t sheng_bright_save = 0u;
extern volatile uint32_t native_adreno_method_stats[22][4] __attribute__((weak_import));
uint32_t native_adreno_submit_count(void) __attribute__((weak_import));
extern volatile uint32_t native_hid_input_events[8] __attribute__((weak_import));
extern volatile int32_t native_keyboard_hid_stats[6] __attribute__((weak_import));
extern volatile uint32_t native_thermal_info[9] __attribute__((weak_import));
extern volatile uint32_t native_thermal_over[3] __attribute__((weak_import));
extern volatile int32_t native_thermal_now[8] __attribute__((weak_import));
extern volatile uint32_t native_thermal_lmh[3][8] __attribute__((weak_import));
extern volatile uint32_t sheng_system_sleeping __attribute__((weak_import));
extern volatile uint32_t native_legacy_panel_off __attribute__((weak_import));
extern volatile uint32_t native_external_display_active __attribute__((weak_import));
extern volatile uint32_t sheng_thermal_pressure_level __attribute__((weak_import));
extern volatile uint32_t sheng_sched_low_power __attribute__((weak_import));
extern volatile uint32_t sheng_gpu_busy_pm __attribute__((weak_import));
extern void sheng_wifi_awdl_panel_power(int on) __attribute__((weak_import));
extern int sheng_edge_prime_cpu __attribute__((weak_import));
bool sheng_sched_has_active_gpu_render(void) __attribute__((weak_import));
uint32_t sheng_sched_cpu_running_role(int cpuid) __attribute__((weak_import));
bool sheng_thermal_boost_snapshot(ShengThermalBoostSnapshot *out) __attribute__((weak_import));
extern volatile uint32_t armcpu_cpu_init_completed __attribute__((weak_import));
void sched_perfcontrol_update_recommended_cores(uint32_t recommended_cores) __attribute__((weak_import));
void armcpu_psci_set_parked_mask(uint32_t mask) __attribute__((weak_import));
int armcpu_spi_park_to_boot(int park) __attribute__((weak_import));
uint64_t sheng_cpu_idle_mach(int cpu);
}
static_assert(sizeof(native_cpufreq_rec) == 32, "cpufreq record");
enum {kCpuFreqRing = 32768};   // BootDiagExport.c CpuFreqRing

namespace {
#ifdef __APPLE__
#define CF_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define CF_RO_CONST
#endif
static const uint64_t kDomainBase[3] CF_RO_CONST = {0x17d91000, 0x17d92000, 0x17d93000};
static const unsigned kDomainCpus[3] CF_RO_CONST = {3, 4, 1};
constexpr uint64_t kL3Base = 0x17d90000;
constexpr uint64_t kWindowSize = 0x1000;
constexpr uint32_t kRegEnable = 0x0, kRegDomainState = 0x20, kRegDcvsCtrl = 0xb0, kRegFreqLut = 0x100, kRegIntrClr = 0x308, kRegPerfState = 0x320;
constexpr uint32_t kIntrClrLmh = 1u << 2; // qcom-cpufreq-hw GT_IRQ_STATUS = BIT(2)
constexpr uint32_t kRegL3Vote = 0x90;
constexpr unsigned kLutEntries = 40;
constexpr uint32_t kXoKHz = 19200;        // bi_tcxo_div2
constexpr uint32_t kGpllHalfKHz = 300000; // GPLL0 600 MHz / CLK_HW_DIV 2
static const unsigned kDomainFirstCpu[3] CF_RO_CONST = {0, 3, 7};

struct Window {
    IOMemoryMap *map;
    uintptr_t va;
    int voted;          // level written, -1 none
    uint32_t votedKHz;
    uint32_t preKHz;    // domain state the first time it read enabled, before the vote
};
Window gDomain[3], gL3;
unsigned gMode;
uint32_t gCapKHz;
IOLock *gLock;
IOLock *gMemBcmLock;

struct L3Levels {
    unsigned count;
    uint8_t index[kLutEntries];
    uint32_t khz[kLutEntries];
};
L3Levels gL3Levels;

uint32_t rd32(uintptr_t base, uint32_t reg) {return *reinterpret_cast<volatile uint32_t *>(base + reg);}
void wr32(uintptr_t base, uint32_t reg, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(base + reg) = value;
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}
uint32_t lutKHz(uint32_t row) {return (row >> 30) ? kXoKHz * (row & 0xff) : kGpllHalfKHz;}

// Highest non-turbo LUT level (at or below the cap when one is set); the table ends at two equal frequencies.
int pickLevel(uintptr_t va, bool turboMatters, uint32_t *khzOut, unsigned *rowsOut) {
    int best = -1; uint32_t bestKHz = 0, prev = 0; unsigned rows = 0;
    for (unsigned i = 0; i < kLutEntries; ++i) {
        uint32_t row = rd32(va, kRegFreqLut + i * 4);
        uint32_t khz = lutKHz(row);
        if (i > 0 && khz == prev) break;
        rows = i + 1;
        prev = khz;
        if (turboMatters && ((row >> 16) & 7) == 1) continue;
        if (gCapKHz && khz > gCapKHz) continue;
        if (khz >= bestKHz) {best = (int)i; bestKHz = khz;}
    }
    if (khzOut) *khzOut = bestKHz;
    if (rowsOut) *rowsOut = rows;
    return best;
}

bool mapWindow(Window &w, uint64_t base) {
    IODeviceMemory *memory = IODeviceMemory::withRange(base, kWindowSize);
    w.map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    w.va = w.map ? static_cast<uintptr_t>(w.map->getVirtualAddress()) : 0;
    w.voted = -1;
    return w.va != 0;
}

void voteDomain(unsigned d) {
    Window &w = gDomain[d];
    uint32_t khz = 0;
    int level = pickLevel(w.va, true, &khz, nullptr);
    if (level < 0) return;
    w.preKHz = (rd32(w.va, kRegDomainState) & 0xff) * kXoKHz;
    wr32(w.va, kRegPerfState, (uint32_t)level);
    if (rd32(w.va, kRegDcvsCtrl) & 1)
        for (unsigned c = 1; c < kDomainCpus[d]; ++c) wr32(w.va, kRegPerfState + c * 4, (uint32_t)level);
    w.voted = level;
    w.votedKHz = khz;
}

void voteL3() {
    uint32_t khz = 0;
    int level = pickLevel(gL3.va, false, &khz, nullptr);
    if (level < 0) return;
    wr32(gL3.va, kRegL3Vote, (uint32_t)level);
    gL3.voted = level;
    gL3.votedKHz = khz;
}

void buildL3Levels() {
    gL3Levels.count = 0;
    if (!gL3.va) return;
    uint32_t prev = 0;
    for (unsigned i = 0; i < kLutEntries; ++i) {
        const uint32_t row = rd32(gL3.va, kRegFreqLut + i * 4), khz = lutKHz(row);
        if (i > 0 && khz == prev) break;
        prev = khz;
        if (gCapKHz && khz > gCapKHz) continue;
        unsigned at = gL3Levels.count;
        while (at > 0 && gL3Levels.khz[at - 1] > khz) {
            gL3Levels.khz[at] = gL3Levels.khz[at - 1];
            gL3Levels.index[at] = gL3Levels.index[at - 1];
            --at;
        }
        gL3Levels.khz[at] = khz;
        gL3Levels.index[at] = (uint8_t)i;
        ++gL3Levels.count;
    }
}

void setL3Level(unsigned at) {
    if (!gL3.va || at >= gL3Levels.count) return;
    const uint32_t level = gL3Levels.index[at];
    wr32(gL3.va, kRegL3Vote, level);
    gL3.voted = (int)level;
    gL3.votedKHz = gL3Levels.khz[at];
}

void lockMemBcm() { if (gMemBcmLock) IOLockLock(gMemBcmLock); }
void unlockMemBcm() { if (gMemBcmLock) IOLockUnlock(gMemBcmLock); }

uint32_t readPowerMode() {
    return sheng_power_read_mode();
}
volatile bool gDisplayPowered = true;
volatile uint32_t gGovWakeSeq = 0;
volatile uint32_t gGovWantInputWake = 0;
volatile uint32_t gBrightQuietActive = 0;
uint32_t readPanelOff() {
    const uint32_t internalOff =
        ((&native_legacy_panel_off && __atomic_load_n(&native_legacy_panel_off, __ATOMIC_ACQUIRE) != 0) ||
         !__atomic_load_n(&gDisplayPowered, __ATOMIC_ACQUIRE)) ? 1u : 0u;
    const uint32_t extActive =
        (&native_external_display_active && __atomic_load_n(&native_external_display_active, __ATOMIC_ACQUIRE) != 0) ? 1u : 0u;
    return (internalOff && !extActive) ? 1u : 0u;
}
uint32_t readThermalLevel() {
    return &sheng_thermal_pressure_level ? __atomic_load_n(&sheng_thermal_pressure_level, __ATOMIC_ACQUIRE) : 0u;
}

void refreshRow() {
    static const char kFmtHead[] CF_RO_CONST = "CPUFREQ";
    static const char kFmtNomap[] CF_RO_CONST = " d%u:nomap";
    static const char kFmtVoted[] CF_RO_CONST = " d%u:e%u c%u v%d@%u pre%u";
    static const char kFmtPerf[] CF_RO_CONST = " d%u:e%u c%u p%u";
    static const char kFmtL3Nomap[] CF_RO_CONST = " L3:nomap";
    static const char kFmtL3Voted[] CF_RO_CONST = " L3:e%u v%d@%u";
    static const char kFmtL3Idle[] CF_RO_CONST = " L3:e%u";
    char *out = native_cpufreq_row;
    const size_t cap = sizeof(native_cpufreq_row);
    unsigned n = (unsigned)snprintf(out, cap, kFmtHead);
    for (unsigned d = 0; d < 3 && n < cap; ++d) {
        Window &w = gDomain[d];
        if (!w.va) {n += (unsigned)snprintf(out + n, cap - n, kFmtNomap, d); continue;}
        uint32_t enable = rd32(w.va, kRegEnable) & 1, state = (rd32(w.va, kRegDomainState) & 0xff) * kXoKHz / 1000;
        if (w.voted >= 0)
            n += (unsigned)snprintf(out + n, cap - n, kFmtVoted, d, enable, state, w.voted, w.votedKHz / 1000,
                                    w.preKHz / 1000);
        else
            n += (unsigned)snprintf(out + n, cap - n, kFmtPerf, d, enable, state, rd32(w.va, kRegPerfState));
    }
    if (n < cap) {
        if (!gL3.va) snprintf(out + n, cap - n, kFmtL3Nomap);
        else if (gL3.voted >= 0) snprintf(out + n, cap - n, kFmtL3Voted, rd32(gL3.va, kRegEnable) & 1, gL3.voted, gL3.votedKHz / 1000);
        else snprintf(out + n, cap - n, kFmtL3Idle, rd32(gL3.va, kRegEnable) & 1);
    }
}

// Mode 4: the governor (see the header).
static const int kCpuDomain[] CF_RO_CONST = {0, 0, 0, 1, 1, 1, 1, 2};
constexpr unsigned kCpus = sizeof kCpuDomain / sizeof kCpuDomain[0];
struct Levels {
    unsigned count;
    uint8_t index[kLutEntries];   // LUT rows in ascending frequency, non-turbo, within the floor and the cap
    uint32_t khz[kLutEntries];
    bool hasBoost;
    uint8_t boostIndex;
    uint32_t boostKHz;
};
Levels gLevels[3];
uint32_t gFloorKHz;
uint32_t gEFloorKHz = 768000;
unsigned gBoostMs, gFrameMs, gFramePct, gFramePctP, gFramePctPrime;
bool gHidBoost = true;
bool gD0HidBoost = true;
bool gGameKneeEnabled = true;
bool gPanelOffSave = true;
// Default off on iOS (fuxi) until PSCI panel-off core parking is qualified; opt in with cpufreq-panel-off-park=1.
volatile uint32_t gPanelOffParkMode = SHENG_CPUFREQ_PANEL_PARK_OFF;
uint32_t gLastAwdlPanelOff = 0u;
bool gAntiLmhEnabled = true;
bool gBoostEnabled;
bool gMemBcmEnabled = true;
bool gThermalLegacy = false;
bool gEShedEnabled = true;
unsigned gGoldShedMode = 1u;
bool gD2ShedTurbo = false;
uint32_t gAppliedRecMask = SHENG_CPU_MASK_ALL;
volatile uint32_t gAppliedPsciParkedMask = 0u;
uint32_t gD1LmhCapKHz = 2323200u;
int gMemThermalActive = 0;
int32_t gBoostMaxMc = 95000, gBoostResumeMc = 90000;
bool gBoostThermalLatched[3];
constexpr int32_t kThermalNone = (-2147483647 - 1);

// The LLCC and DDR clients of the memory latency tables (kalama.dtsi llcc_dcvs_sp and ddr_dcvs_sp: MASTER_APPSS_PROC to SLAVE_LLCC
// and MASTER_LLCC to SLAVE_EBI1). dcvs_icc.c commit_icc_freq votes the frequency times qcom,bus-width as peak bandwidth.
constexpr uint32_t kDdrBytes = 4, kLlccBytes = 16;
struct MemVote {
    struct fuxi_icc_path *ddr, *llcc;
    uint32_t ddrKHz, llccKHz, sends, fails;
};
MemVote gMemVote;

// Published independently of the diagnostic ring. Only the sampler touches EPSS; readers copy under gLock.
struct DomainSnapshot {
    uint32_t mapped, enabled, ready, stateKHz, voteKHz, voteValid;
    uint32_t lutMinKHz, lutMaxKHz, minKHz, maxKHz, busyPm;
    uint32_t boostKHz, boostActive;
};
struct L3Snapshot {
    uint32_t mapped, enabled, voteValid, voteKHz, lutMinKHz, lutMaxKHz;
};
struct MemBcmSnapshot {
    uint32_t enabled, ready, ddrKHz, llccKHz, sends, fails;
    struct fuxi_icc_bcm_votes mc0, sh0, acv;   // of all clients together
};
struct CpuSnapshot {
    uint64_t sequence, sampleNs, intervalNs;
    uint32_t mode, busyValid, flags, cpuBusyPm[kCpus];
    uint32_t powerMode, panelOff, thermalLevel;
    DomainSnapshot domain[3];
    L3Snapshot l3;
    MemBcmSnapshot memBcm;
};
struct LutBounds {uint32_t minKHz, maxKHz; bool read;};
LutBounds gLutBounds[3], gL3LutBounds;
sheng_cpufreq_lut_snapshot gRawLutSnapshot;
static_assert(sizeof(sheng_cpufreq_lut_domain) == 200 && sizeof(sheng_cpufreq_lut_snapshot) == 616, "CPU LUT snapshot ABI v2");
CpuSnapshot gSnapshot;
uint64_t gSnapshotSequence;
IOLock *gSnapshotLock; // Release-published after the probe has initialized gLock and the first sample.

void snapshotBegin(uint64_t t, uint64_t intervalNs, const uint32_t *cpuBusy, uint32_t flags) {
    gSnapshot = {};
    gSnapshot.sequence = ++gSnapshotSequence;
    absolutetime_to_nanoseconds(t, &gSnapshot.sampleNs);
    gSnapshot.intervalNs = intervalNs;
    gSnapshot.mode = gMode;
    gSnapshot.busyValid = cpuBusy != nullptr;
    gSnapshot.flags = flags;
    gSnapshot.powerMode = readPowerMode();
    gSnapshot.panelOff = readPanelOff();
    gSnapshot.thermalLevel = readThermalLevel();
    if (cpuBusy) for (unsigned c = 0; c < kCpus; ++c) gSnapshot.cpuBusyPm[c] = cpuBusy[c];
}

void captureRawLut(unsigned d) {
    sheng_cpufreq_lut_domain &raw = gRawLutSnapshot.domain[d];
    if (raw.flags & SHENG_CPUFREQ_LUT_FLAG_CAPTURED) return;
    raw.first_cpu = kDomainFirstCpu[d];
    raw.cpu_count = kDomainCpus[d];
    raw.register_base = kDomainBase[d];
    raw.sample_ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &raw.sample_ns);
    raw.flags = SHENG_CPUFREQ_LUT_FLAG_CAPTURED | SHENG_CPUFREQ_LUT_FLAG_ENABLED;
    raw.duplicate_frequency_index = SHENG_CPUFREQ_LUT_NO_DUPLICATE_INDEX;
    uint32_t previousKHz = 0;
    for (unsigned i = 0; i < kLutEntries; ++i) {
        const uint32_t row = rd32(gDomain[d].va, kRegFreqLut + i * 4);
        const uint32_t khz = lutKHz(row);
        raw.row[i] = row;
        raw.row_count = i + 1;
        if (i && khz == previousKHz &&
            raw.duplicate_frequency_index == SHENG_CPUFREQ_LUT_NO_DUPLICATE_INDEX) {
            // Preserve the complete raw table. This is only a candidate end
            // marker for comparison with the reference parser.
            raw.duplicate_frequency_index = i;
            raw.flags |= SHENG_CPUFREQ_LUT_FLAG_DUPLICATE_FREQUENCY;
        }
        previousKHz = khz;
    }
    raw.row_count = kLutEntries;
}

void snapshotDomain(unsigned d, bool enabled, bool ready, uint32_t busyPm) {
    Window &w = gDomain[d];
    DomainSnapshot &s = gSnapshot.domain[d];
    s.mapped = w.va != 0;
    s.enabled = enabled;
    s.ready = enabled && ready;
    LutBounds &bounds = gLutBounds[d];
    if (enabled) captureRawLut(d);
    if (enabled && !bounds.read) {
        const sheng_cpufreq_lut_domain &raw = gRawLutSnapshot.domain[d];
        const unsigned rows = raw.duplicate_frequency_index == SHENG_CPUFREQ_LUT_NO_DUPLICATE_INDEX
            ? raw.row_count : raw.duplicate_frequency_index;
        for (unsigned i = 0; i < rows; ++i) {
            const uint32_t row = raw.row[i], khz = lutKHz(row);
            if (((row >> 16) & 7) == 1) continue;
            if (!bounds.minKHz || khz < bounds.minKHz) bounds.minKHz = khz;
            if (khz > bounds.maxKHz) bounds.maxKHz = khz;
        }
        bounds.read = true;
    }
    s.lutMinKHz = bounds.minKHz; s.lutMaxKHz = bounds.maxKHz;
    if (gLevels[d].count) {
        s.minKHz = gLevels[d].khz[0]; s.maxKHz = gLevels[d].khz[gLevels[d].count - 1];
    }
    s.boostKHz = gLevels[d].hasBoost ? gLevels[d].boostKHz : 0;
    s.boostActive = enabled && gLevels[d].hasBoost && w.voted >= 0 && w.voted == gLevels[d].boostIndex;
    s.busyPm = busyPm;
    if (!enabled) return;
    s.stateKHz = (rd32(w.va, kRegDomainState) & 0xff) * kXoKHz;
    s.voteValid = w.voted >= 0;
    if (s.voteValid) s.voteKHz = w.votedKHz;
}

void snapshotL3() {
    L3Snapshot &s = gSnapshot.l3;
    s.mapped = gL3.va != 0;
    if (!gL3.va) return;
    const bool enabled = (rd32(gL3.va, kRegEnable) & 1) != 0;
    s.enabled = enabled;
    if (enabled && !gL3LutBounds.read) {
        uint32_t prev = 0;
        for (unsigned i = 0; i < kLutEntries; ++i) {
            const uint32_t row = rd32(gL3.va, kRegFreqLut + i * 4), khz = lutKHz(row);
            if (i > 0 && khz == prev) break;
            prev = khz;
            if (!gL3LutBounds.minKHz || khz < gL3LutBounds.minKHz) gL3LutBounds.minKHz = khz;
            if (khz > gL3LutBounds.maxKHz) gL3LutBounds.maxKHz = khz;
        }
        gL3LutBounds.read = true;
    }
    s.lutMinKHz = gL3LutBounds.minKHz;
    s.lutMaxKHz = gL3LutBounds.maxKHz;
    if (enabled) {
        s.voteValid = gL3.voted >= 0;
        if (s.voteValid) s.voteKHz = gL3.votedKHz;
    }
}

void snapshotMemBcm() {
    MemBcmSnapshot &s = gSnapshot.memBcm;
    s.enabled = gMemBcmEnabled ? 1u : 0u;
    s.ready = gMemVote.ddr && gMemVote.llcc;
    s.ddrKHz = gMemVote.ddrKHz;
    s.llccKHz = gMemVote.llccKHz;
    s.sends = gMemVote.sends;
    s.fails = gMemVote.fails;
    (void)fuxi_icc_bcm("MC0", &s.mc0);
    (void)fuxi_icc_bcm("SH0", &s.sh0);
    (void)fuxi_icc_bcm("ACV", &s.acv);
}

void initMemVote() {
    if (!gMemBcmEnabled || gMemVote.ddr) return;
    gMemVote.ddr = fuxi_icc_get("memlat-ddr", FUXI_ICC_MASTER_LLCC, FUXI_ICC_SLAVE_EBI1, FUXI_ICC_TAG_ACTIVE_ONLY);
    gMemVote.llcc = fuxi_icc_get("memlat-llcc", FUXI_ICC_MASTER_APPSS_PROC, FUXI_ICC_SLAVE_LLCC, FUXI_ICC_TAG_ACTIVE_ONLY);
}

// The CPUs' request for the DDR and LLCC frequency; 0 drops it.
bool applyMemVote(uint32_t ddrKHz, uint32_t llccKHz) {
    bool ok = true;
    if (ddrKHz != gMemVote.ddrKHz) {
        if (!fuxi_icc_set_bw(gMemVote.ddr, 0, ddrKHz * kDdrBytes)) gMemVote.ddrKHz = ddrKHz; else ok = false;
    }
    if (llccKHz != gMemVote.llccKHz) {
        if (!fuxi_icc_set_bw(gMemVote.llcc, 0, llccKHz * kLlccBytes)) gMemVote.llccKHz = llccKHz; else ok = false;
    }
    ++(ok ? gMemVote.sends : gMemVote.fails);
    return ok;
}

uint8_t levelIndex(const Levels &l, unsigned at) {return at < l.count ? l.index[at] : l.boostIndex;}
uint32_t levelKHz(const Levels &l, unsigned at) {return at < l.count ? l.khz[at] : l.boostKHz;}

bool boostAdmitted(unsigned d, uint64_t nowNs, uint32_t stateKHz, uint32_t votedKHz,
                   const ShengThermalBoostSnapshot *cachedSnap = nullptr, bool cachedValid = false) {
    ShengThermalBoostSnapshot snap = {};
    if (cachedSnap) {
        if (!cachedValid) {
            gBoostThermalLatched[d] = true;
            return false;
        }
        snap = *cachedSnap;
    } else {
        if (!&sheng_thermal_boost_snapshot) return false;
        if (!sheng_thermal_boost_snapshot(&snap)) {
            gBoostThermalLatched[d] = true;
            return false;
        }
    }
    // Reject stale thermal snapshots when sampling stops or falls behind.
    const uint64_t periodNs = (uint64_t)snap.period_ms * 1000000ull;
    const uint64_t maxAgeNs = periodNs * 3ull > 1000000000ull ? periodNs * 3ull : 1000000000ull;
    if (!sheng_thermal_snapshot_fresh(snap.sample_count, snap.sample_ns, nowNs, maxAgeNs)) {
        gBoostThermalLatched[d] = true;
        return false;
    }
    const int32_t mc = snap.cpu_mc[d];
    if (mc == kThermalNone) return false;
    if (snap.pressure_level >= 3u) {
        gBoostThermalLatched[d] = true;
        return false;
    }
    if (gThermalLegacy) {
        if (snap.over_any) {
            gBoostThermalLatched[d] = true;
            return false;
        }
        // Legacy mode: reject both pending (1) and unmapped/unknown (2).
        if (snap.lmh_pending[d] != 0) {
            if (snap.lmh_pending[d] == 1 && gDomain[d].va) wr32(gDomain[d].va, kRegIntrClr, kIntrClrLmh);
            gBoostThermalLatched[d] = true;
            return false;
        }
        if (stateKHz && votedKHz && stateKHz * 5 < votedKHz * 4) {
            gBoostThermalLatched[d] = true;
            return false;
        }
    } else {
        if (gMemThermalActive || (snap.mem_mc != kThermalNone && snap.mem_mc >= 90000)) return false;
        // Clear pending HW LMh IRQ and skip boost this window without sticky thermal latch; ignore unmapped GIC (2).
        if (snap.lmh_pending[d] == 1u) {
            if (gDomain[d].va) wr32(gDomain[d].va, kRegIntrClr, kIntrClrLmh);
            return false;
        }
        if (stateKHz && votedKHz && (uint64_t)stateKHz * 100ull < (uint64_t)votedKHz * 88ull) return false;
    }
    if (mc >= gBoostMaxMc) {
        gBoostThermalLatched[d] = true;
        return false;
    }
    if (gBoostThermalLatched[d]) {
        if (mc > gBoostResumeMc) return false;
        gBoostThermalLatched[d] = false;
    }
    return true;
}

// Monotonic active thermal cap (% of non-turbo max): 100% below 90 C (unless over_any -> 75%),
// linearly ramping 75% -> 50% across 90..95 C and clamped to 50% at >= 95 C.
uint32_t thermalCapPercent(int32_t mc, bool overAny) {
    if (mc == kThermalNone) return 100u;
    if (mc >= 95000) return 50u;
    if (mc >= 90000) return 75u - (uint32_t)(((uint64_t)(mc - 90000) * 25ull) / 5000ull);
    return overAny ? 75u : 100u;
}

void buildLevels(unsigned d) {
    Levels &l = gLevels[d];
    l.count = 0;
    l.hasBoost = false;
    l.boostIndex = 0;
    l.boostKHz = 0;
    uint32_t prev = 0;
    unsigned rows = 0;
    uint32_t lastRow = 0, lastKHz = 0;
    for (unsigned i = 0; i < kLutEntries; ++i) {
        const uint32_t row = rd32(gDomain[d].va, kRegFreqLut + i * 4), khz = lutKHz(row);
        if (i > 0 && khz == prev) break;
        prev = khz;
        rows = i + 1;
        lastRow = row;
        lastKHz = khz;
        if (((row >> 16) & 7) == 1 || (gCapKHz && khz > gCapKHz)) continue;
        unsigned at = l.count;
        while (at > 0 && l.khz[at - 1] > khz) {l.khz[at] = l.khz[at - 1]; l.index[at] = l.index[at - 1]; --at;}
        l.khz[at] = khz; l.index[at] = (uint8_t)i; ++l.count;
    }
    // Drop the levels under the floor, keeping at least the highest.
    unsigned first = 0;
    while (first + 1 < l.count && l.khz[first] < gFloorKHz) ++first;
    for (unsigned i = first; i < l.count; ++i) {l.khz[i - first] = l.khz[i]; l.index[i - first] = l.index[i];}
    l.count -= first;
    if (rows > 0 && l.count > 0 && ((lastRow >> 16) & 7) == 1 &&
        (!gCapKHz || lastKHz <= gCapKHz) && lastKHz > l.khz[l.count - 1]) {
        l.hasBoost = true;
        l.boostIndex = (uint8_t)(rows - 1);
        l.boostKHz = lastKHz;
    }
}

void setLevel(unsigned d, unsigned at) {
    Window &w = gDomain[d];
    const uint32_t level = levelIndex(gLevels[d], at);
    wr32(w.va, kRegPerfState, level);
    if (rd32(w.va, kRegDcvsCtrl) & 1)
        for (unsigned c = 1; c < kDomainCpus[d]; ++c) wr32(w.va, kRegPerfState + c * 4, level);
    w.voted = (int)level;
    w.votedKHz = levelKHz(gLevels[d], at);
}

unsigned findLevelAtForVoted(const Levels &l, int voted) {
    if (voted < 0 || !l.count) return 0;
    if (l.hasBoost && voted == (int)l.boostIndex) return l.count;
    for (unsigned i = 0; i < l.count; ++i)
        if ((int)l.index[i] == voted) return i;
    return 0;
}

sheng_cpufreq_policy currentPolicy(uint32_t thermalLevelOverride = UINT32_MAX) {
    const uint32_t rawTherm = thermalLevelOverride != UINT32_MAX ? thermalLevelOverride : readThermalLevel();
    const uint32_t policyTherm = gThermalLegacy ? rawTherm : (rawTherm >= 3u ? rawTherm : 0u);
    return sheng_cpufreq_compute_policy_ex(readPowerMode(), readPanelOff(), policyTherm,
                                           gFramePct, gFramePctP, gFramePctPrime,
                                           gPanelOffSave ? 1u : 0u);
}

void quiesceForSleep() {
    if (!gMode || !gLock) return;
    IOLockLock(gLock);
    for (unsigned d = 0; d < 3; ++d) {
        Window &w = gDomain[d];
        if (!w.va || !(rd32(w.va, kRegEnable) & 1)) continue;
        Levels &l = gLevels[d];
        if (l.count > 0) {
            const unsigned minAt = sheng_cpufreq_min_safe_index(l.khz, l.count, d, gEFloorKHz);
            if (w.voted != (int)levelIndex(l, minAt)) setLevel(d, minAt);
            snapshotDomain(d, true, true, 0);
        } else if (gMode >= 2) {
            uint32_t minKHz = lutKHz(rd32(w.va, kRegFreqLut));
            uint32_t minIdx = 0;
            if (d == 0 && gEFloorKHz) {
                uint32_t maxKHz = 0, prev = 0;
                for (unsigned i = 0; i < kLutEntries; ++i) {
                    const uint32_t row = rd32(w.va, kRegFreqLut + i * 4), khz = lutKHz(row);
                    if (i > 0 && khz == prev) break;
                    prev = khz;
                    if (((row >> 16) & 7) == 1) continue;
                    if (khz > maxKHz) maxKHz = khz;
                }
                if (maxKHz >= 1500000u) {
                    prev = 0;
                    for (unsigned i = 0; i < kLutEntries; ++i) {
                        const uint32_t row = rd32(w.va, kRegFreqLut + i * 4), khz = lutKHz(row);
                        if (i > 0 && khz == prev) break;
                        prev = khz;
                        if (((row >> 16) & 7) == 1) continue;
                        if (khz >= gEFloorKHz) { minIdx = i; minKHz = khz; break; }
                    }
                }
            }
            if (w.voted != (int)minIdx) {
                wr32(w.va, kRegPerfState, minIdx);
                if (rd32(w.va, kRegDcvsCtrl) & 1)
                    for (unsigned c = 1; c < kDomainCpus[d]; ++c) wr32(w.va, kRegPerfState + c * 4, minIdx);
                w.voted = (int)minIdx;
                w.votedKHz = minKHz;
            }
            snapshotDomain(d, true, false, 0);
        }
    }
    if (gL3.va && gMode >= 3 && (rd32(gL3.va, kRegEnable) & 1)) {
        if (!gL3Levels.count) buildL3Levels();
        if (gL3Levels.count) {
            if (gL3.voted != (int)gL3Levels.index[0]) setL3Level(0);
        } else if (gL3.voted != 0) {
            wr32(gL3.va, kRegL3Vote, 0u);
            gL3.voted = 0;
            gL3.votedKHz = lutKHz(rd32(gL3.va, kRegFreqLut));
        }
        snapshotL3();
    }
    IOLockUnlock(gLock);
    if (gMemVote.ddr) {
        lockMemBcm();
        if (gMemVote.ddrKHz || gMemVote.llccKHz) (void)applyMemVote(0, 0);
        unlockMemBcm();
        IOLockLock(gLock);
        snapshotMemBcm();
        IOLockUnlock(gLock);
    }
    if (__atomic_load_n(&gAppliedPsciParkedMask, __ATOMIC_ACQUIRE) != 0u && &armcpu_psci_set_parked_mask) {
        armcpu_psci_set_parked_mask(0u);
        __atomic_store_n(&gAppliedPsciParkedMask, 0u, __ATOMIC_RELEASE);
    }
    const bool armInitDone = (&armcpu_cpu_init_completed != nullptr &&
        __atomic_load_n(&armcpu_cpu_init_completed, __ATOMIC_ACQUIRE) != 0);
    if (__atomic_load_n(&gAppliedRecMask, __ATOMIC_ACQUIRE) != SHENG_CPU_MASK_ALL &&
        &sched_perfcontrol_update_recommended_cores && armInitDone) {
        sched_perfcontrol_update_recommended_cores(SHENG_CPU_MASK_ALL);
        __atomic_store_n(&gAppliedRecMask, SHENG_CPU_MASK_ALL, __ATOMIC_RELEASE);
    }
}

void governorThread(void *, wait_result_t) {
    uint64_t lastIdle[kCpus] = {}, lastT = mach_absolute_time();
    for (unsigned c = 0; c < kCpus; ++c) lastIdle[c] = sheng_cpu_idle_mach((int)c);
    unsigned cur[3] = {};
    uint64_t downNs[3] = {}, quietNs[3] = {};
    bool ready[3] = {};
    bool l3Ready = false;
    uint64_t boostAbs = 0, gentleBoostAbs = 0, boostEnd = 0;
    nanoseconds_to_absolutetime((uint64_t)gBoostMs * 1000000, &boostAbs);
    const unsigned gentleMs = gBoostMs > SHENG_CPUFREQ_LPM_HID_MAX_MS ? SHENG_CPUFREQ_LPM_HID_MAX_MS : gBoostMs;
    nanoseconds_to_absolutetime((uint64_t)gentleMs * 1000000, &gentleBoostAbs);
    // Touch reports (native_hid_input_events[6]), plus when cpufreq-hid-boost=1 (default): hardware/home button HID
    // events ([4], [5]; strictly excluding [3] which is NativeHidInput's 1 s periodic idle tick) and keyboard/touchpad
    // pointer/mouse/scroll HID input reports (native_keyboard_hid_stats[1] from KeyboardCover.cpp).
    auto hidActivity = [&]() -> uint32_t {
        uint32_t count = &native_hid_input_events ? native_hid_input_events[6] : 0;
        if (gHidBoost) {
            if (&native_hid_input_events) count += native_hid_input_events[4] + native_hid_input_events[5];
            if (&native_keyboard_hid_stats) count += static_cast<uint32_t>(native_keyboard_hid_stats[1]);
        }
        return count;
    };
    uint32_t hidCount = hidActivity();
    uint64_t frameAbs = 0, frameEnd = 0;
    nanoseconds_to_absolutetime((uint64_t)gFrameMs * 1000000, &frameAbs);
    // Track all GPU submit methods (Method 5/19/21 via exported helper when linked, else [5]+[19]+[21]).
    auto gpuSubmitCount = [&]() -> uint32_t {
        if (&native_adreno_submit_count) return native_adreno_submit_count();
        if (!&native_adreno_method_stats) return 0;
        return native_adreno_method_stats[5][0] + native_adreno_method_stats[19][0] + native_adreno_method_stats[21][0];
    };
    uint32_t submits = gpuSubmitCount();
    uint64_t lastSubmitNs = 0;
    bool haveSubmit = false;
    uint64_t winNs = 0, khzNs[3] = {}, busyNs[3] = {};
    uint32_t changes[3] = {};
    uint32_t full[3] = {}, late[3] = {};
    uint64_t fullVote[3] = {}, fullState[3] = {};   // sums of MHz over the windows counted in full
    bool active = false, wasSleeping = false;
    uint64_t memDownNs = 0;
    ShengThermalBoostSnapshot lastValidTsnap = {};
    bool haveLastValidTsnap = false;
    uint64_t d1ClipHoldNs = 0, d1ActiveHoldNs = 0;
    sheng_gold_shed_state goldShedSt = {};
    sheng_render_workload_state renderWorkloadSt = {};
    sheng_game_knee_state gameKneeSt = {};
    uint32_t curRecMask = SHENG_CPU_MASK_ALL;
    uint64_t panelOffQuietNs = 0;
    uint32_t curPsciParkedMask = 0u;
    uint64_t brightQuietNs = 0;
    uint8_t brightBurstCount = 0;
    bool brightQuiet = false;
    bool spiParked = false;
    for (;;) {
        if (&sheng_system_sleeping && __atomic_load_n(&sheng_system_sleeping, __ATOMIC_ACQUIRE)) {
            if (!wasSleeping) {
                quiesceForSleep();
                curRecMask = __atomic_load_n(&gAppliedRecMask, __ATOMIC_ACQUIRE);
                curPsciParkedMask = 0u;
                panelOffQuietNs = 0ull;
                brightQuietNs = 0ull;
                brightBurstCount = 0u;
                brightQuiet = false;
                __atomic_store_n(&gBrightQuietActive, 0u, __ATOMIC_RELEASE);
                goldShedSt = {};
                renderWorkloadSt = {};
                gameKneeSt = {};
                wasSleeping = true;
            }
            IOSleep(50);
            continue;
        }
        if (wasSleeping) {
            wasSleeping = false;
            IOLockLock(gLock);
            for (unsigned d = 0; d < 3; ++d) {
                if (ready[d]) cur[d] = findLevelAtForVoted(gLevels[d], gDomain[d].voted);
                downNs[d] = 0;
                quietNs[d] = 0;
            }
            IOLockUnlock(gLock);
            memDownNs = 0;
            d1ClipHoldNs = 0;
            d1ActiveHoldNs = 0;
            goldShedSt = {};
            renderWorkloadSt = {};
            gameKneeSt = {};
            curRecMask = __atomic_load_n(&gAppliedRecMask, __ATOMIC_ACQUIRE);
            curPsciParkedMask = 0u;
            brightQuietNs = 0ull;
            brightBurstCount = 0u;
            brightQuiet = false;
            __atomic_store_n(&gBrightQuietActive, 0u, __ATOMIC_RELEASE);
            panelOffQuietNs = 0ull;
            haveSubmit = false;
            submits = gpuSubmitCount();
            lastT = mach_absolute_time();
            for (unsigned c = 0; c < kCpus; ++c) lastIdle[c] = sheng_cpu_idle_mach((int)c);
        }
        const sheng_cpufreq_policy prePolicy = currentPolicy();
        const bool prePanelOff = readPanelOff() != 0;
        const uint16_t idleSleepMs = (!active && brightQuiet && prePolicy.poll_idle_ms < 32u)
            ? 32u : prePolicy.poll_idle_ms;
        const uint32_t sleepMs = active ? prePolicy.poll_active_ms : idleSleepMs;
        if (!prePanelOff && !active && prePolicy.hid_boost_mode != SHENG_CPUFREQ_HID_NONE && boostAbs) {
            const uint32_t seenWake = __atomic_load_n(&gGovWakeSeq, __ATOMIC_ACQUIRE);
            __atomic_store_n(&gGovWantInputWake, 1u, __ATOMIC_SEQ_CST);
            if (hidActivity() != hidCount) {
                __atomic_store_n(&gGovWantInputWake, 0u, __ATOMIC_RELEASE);
            } else {
                assert_wait_timeout((event_t)&gGovWakeSeq, THREAD_UNINT, sleepMs, kMillisecondScale);
                if (__atomic_load_n(&gGovWakeSeq, __ATOMIC_ACQUIRE) != seenWake || hidActivity() != hidCount) {
                    clear_wait(current_thread(), THREAD_AWAKENED);
                } else {
                    thread_block(THREAD_CONTINUE_NULL);
                }
                __atomic_store_n(&gGovWantInputWake, 0u, __ATOMIC_RELEASE);
            }
        } else {
            IOSleep(sleepMs);
        }
        const uint64_t t = mach_absolute_time(), dt = t - lastT;
        lastT = t;
        if (!dt) continue;
        const uint32_t powerMode = readPowerMode();
        const bool panelOff = readPanelOff() != 0;
        const uint32_t liveThermLevel = readThermalLevel();
        const sheng_cpufreq_policy policy = currentPolicy(liveThermLevel);
        if (&sheng_sched_low_power)
            __atomic_store_n(&sheng_sched_low_power, policy.sched_low_power ? 1u : 0u, __ATOMIC_RELEASE);
        const uint32_t nowHid = hidActivity();
        if (nowHid != hidCount) {
            hidCount = nowHid;
            const uint64_t hidSpan = policy.hid_boost_mode == SHENG_CPUFREQ_HID_FULL ? boostAbs : gentleBoostAbs;
            if (policy.hid_boost_mode != SHENG_CPUFREQ_HID_NONE && hidSpan) {
                if (t >= boostEnd) native_cpufreq_boosts = native_cpufreq_boosts + 1;
                boostEnd = t + hidSpan;
            }
        }
        if (frameAbs && (&native_adreno_submit_count || &native_adreno_method_stats)) {
            const uint32_t now = gpuSubmitCount();
            if (now != submits) {
                uint64_t nowNs = 0;
                absolutetime_to_nanoseconds(t, &nowNs);
                submits = now;
                if (policy.allow_framing && haveSubmit && nowNs >= lastSubmitNs && (nowNs - lastSubmitNs) <= 64000000ull) {
                    if (t >= frameEnd) native_cpufreq_frame[0] = native_cpufreq_frame[0] + 1;
                    frameEnd = t + frameAbs;
                }
                lastSubmitNs = nowNs;
                haveSubmit = true;
            }
        }
        const bool framing = policy.allow_framing != 0 && t < frameEnd;
        const bool boost = policy.hid_boost_mode != SHENG_CPUFREQ_HID_NONE && t < boostEnd;
        uint64_t busy[3] = {};   // per mille of the busiest CPU
        uint32_t cpuBusy[kCpus] = {};
        uint32_t maxBusyPm = 0;
        uint32_t sumBusyPm = 0;
        for (unsigned c = 0; c < kCpus; ++c) {
            const uint64_t idle = sheng_cpu_idle_mach((int)c), di = idle - lastIdle[c];
            lastIdle[c] = idle;
            const uint64_t b = di >= dt ? 0 : (dt - di) * 1000 / dt;
            const int d = kCpuDomain[c];
            cpuBusy[c] = (uint32_t)b;
            sumBusyPm += (uint32_t)b;
            if (b > busy[d]) busy[d] = b;
            if (b > maxBusyPm) maxBusyPm = (uint32_t)b;
        }
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(dt, &ns);
        winNs += ns;
        const bool hasRenderTelemetry = (&sheng_sched_has_active_gpu_render != nullptr);
        const bool hasGpuRender = hasRenderTelemetry && sheng_sched_has_active_gpu_render();
        const uint32_t gpuBusyPm = (&sheng_gpu_busy_pm != nullptr)
            ? __atomic_load_n(&sheng_gpu_busy_pm, __ATOMIC_RELAXED) : 0u;
        // Distinguish genuine heavy rendering from light 1-2% busy 120 Hz compositor/poster flips
        // (ThermalPolicy.h sheng_cpufreq_heavy_framing, plus GPU-bound >= 25% busy rendering).
        const bool heavyFraming =
            sheng_cpufreq_heavy_framing(framing ? 1 : 0, boost ? 1 : 0,
                (uint32_t)busy[1], (uint32_t)busy[2], sumBusyPm) != 0 ||
            (framing && hasGpuRender && gpuBusyPm >= 250u);
        if (heavyFraming) native_cpufreq_frame[1] = native_cpufreq_frame[1] + 1;
        native_cpufreq_rec rec = {};
        rec.abs = t;
        rec.flags = (boost ? 1 : 0) | (heavyFraming ? 2 : 0);
        IOLockLock(gLock);
        fuxi_mem_request memWant = {};
        for (unsigned c = 0; c < kCpus; ++c) {
            const unsigned d = (unsigned)kCpuDomain[c];
            const uint32_t ranKHz = ready[d] ? levelKHz(gLevels[d], cur[d]) : 0u;
            fuxi_memlat_add(&memWant, d, (uint32_t)((uint64_t)ranKHz * cpuBusy[c] / 1000u));
        }
        snapshotBegin(t, ns, cpuBusy, rec.flags);
        ShengThermalBoostSnapshot tsnap = {};
        const bool tsnapHave = (&sheng_thermal_boost_snapshot) && sheng_thermal_boost_snapshot(&tsnap);
        uint64_t thermNowNs = gSnapshot.sampleNs;
        if (tsnapHave) {
            uint64_t afterNs = 0;
            absolutetime_to_nanoseconds(mach_absolute_time(), &afterNs);
            if (afterNs > thermNowNs) thermNowNs = afterNs;
        }
        const bool tsnapFresh = tsnapHave && sheng_thermal_snapshot_fresh(tsnap.sample_count, tsnap.sample_ns, thermNowNs, 2000000000ull);
        if (tsnapFresh) {
            lastValidTsnap = tsnap;
            haveLastValidTsnap = true;
            sheng_thermal_mem_update(&gMemThermalActive, tsnap.mem_mc);
        }
        const ShengThermalBoostSnapshot *capSnap = tsnapFresh ? &tsnap : (haveLastValidTsnap ? &lastValidTsnap : nullptr);
        const uint32_t snapPressure = capSnap ? capSnap->pressure_level : 0u;
        const uint32_t effPressure = snapPressure > liveThermLevel ? snapPressure : liveThermLevel;
        int32_t pHotMc = kThermalNone;
        if (capSnap) {
            if (capSnap->cpu_mc[1] != kThermalNone) pHotMc = capSnap->cpu_mc[1];
            if (capSnap->cpu_mc[2] != kThermalNone && (pHotMc == kThermalNone || capSnap->cpu_mc[2] > pHotMc)) pHotMc = capSnap->cpu_mc[2];
        }
        bool pLmhActive = false;
        bool d2ClippedNow = false;
        bool d2SevereClip = false;
        bool d2Stage2Clip = false;
        for (unsigned pd = 1; pd < 3; ++pd) {
            if (!gDomain[pd].va || !ready[pd] || busy[pd] < 700 || gDomain[pd].voted < 0) continue;
            const uint32_t pState = (rd32(gDomain[pd].va, kRegDomainState) & 0xff) * kXoKHz;
            if (pState && gDomain[pd].votedKHz && (uint64_t)pState * 100ull < (uint64_t)gDomain[pd].votedKHz * 92ull)
                pLmhActive = true;
            if (pd == 2 && gLevels[2].count > 0 && busy[2] >= 750) {
                const uint32_t nonTurbo = gLevels[2].khz[gLevels[2].count - 1];
                const uint32_t d2Ref = gDomain[2].votedKHz < nonTurbo ? gDomain[2].votedKHz : nonTurbo;
                if ((pState && d2Ref && (uint64_t)pState * 100ull < (uint64_t)d2Ref * 98ull) ||
                    (tsnapFresh && tsnap.lmh_pending[2] == 1u))
                    d2ClippedNow = true;
                if (pState && d2Ref && (uint64_t)pState * 100ull < (uint64_t)d2Ref * 92ull)
                    d2SevereClip = true;
                if (pState && d2Ref && (uint64_t)pState * 100ull < (uint64_t)d2Ref * 87ull)
                    d2Stage2Clip = true;
            }
        }
        if (d2ClippedNow) d1ClipHoldNs = 200000000ull;
        else d1ClipHoldNs = d1ClipHoldNs > ns ? d1ClipHoldNs - ns : 0;
        const bool d2Clipped = d2ClippedNow || d1ClipHoldNs > 0;
        bool renderFraming = heavyFraming;
        if (hasRenderTelemetry) {
            const int primeCpu = (&sheng_edge_prime_cpu != nullptr) ? sheng_edge_prime_cpu : 7;
            const bool primeIsRender = (&sheng_sched_cpu_running_role != nullptr) &&
                primeCpu >= 0 && sheng_sched_cpu_running_role(primeCpu) >= 3u;
            renderFraming = sheng_render_workload_update(
                &renderWorkloadSt, framing ? 1 : 0, hasGpuRender ? 1 : 0,
                primeIsRender ? 1 : 0, gpuBusyPm) != 0;
        }
        // On iOS, SpringBoard and animated wallpapers (e.g. MercuryPosterExtension) submit Metal
        // directly at 1-2% GPU busy, setting hasGpuRender=true; only treat it as active GPU load
        // when GPU busy is genuine (>= 80 pm or sustained renderFraming with >= 50 pm).
        const bool activeGpuLoad = hasGpuRender && (gpuBusyPm >= 80u || (renderFraming && gpuBusyPm >= 50u));
        const int gameKneeAllow = (!gThermalLegacy && gGameKneeEnabled && !panelOff && powerMode != SHENG_PM_LOW_POWER) ? 1 : 0;
        const bool gameKneeActive = sheng_game_knee_update(
            &gameKneeSt, gameKneeAllow, (hasRenderTelemetry && renderFraming) ? 1 : 0,
            gpuBusyPm, (uint32_t)busy[1], (uint32_t)busy[2]) != 0;
        const bool antiLmhActive = !gThermalLegacy && gAntiLmhEnabled && !panelOff &&
            powerMode != SHENG_PM_LOW_POWER && hasRenderTelemetry && renderFraming &&
            gpuBusyPm >= 500u && pHotMc != kThermalNone && pHotMc >= 86000;
        if (renderFraming && busy[2] >= 500u) d1ActiveHoldNs = 250000000ull;
        else d1ActiveHoldNs = d1ActiveHoldNs > ns ? d1ActiveHoldNs - ns : 0;
        const uint32_t d1EffD2Busy = (renderFraming && d1ActiveHoldNs > 0 && busy[2] < 500u) ? 500u : (uint32_t)busy[2];
        unsigned d1HotCores = 0;
        uint32_t d1SumBusy = 0;
        for (unsigned c = 3; c <= 6; ++c) {
            d1SumBusy += (uint32_t)cpuBusy[c];
            if (cpuBusy[c] >= 750u) ++d1HotCores;
        }
        const bool armInitDone = (&armcpu_cpu_init_completed != nullptr &&
            __atomic_load_n(&armcpu_cpu_init_completed, __ATOMIC_ACQUIRE) != 0);
        const bool schedReady = ready[0] && ready[1] && ready[2] && kCpus == 8 &&
            &sched_perfcontrol_update_recommended_cores && armInitDone;
        const unsigned effGoldShedMode = (gThermalLegacy || panelOff || powerMode == SHENG_PM_LOW_POWER) ? 0u : gGoldShedMode;
        const uint32_t wantRecMask = sheng_gold_shed_update_ex(
            &goldShedSt, effGoldShedMode, schedReady ? 1 : 0,
            renderFraming ? 1 : 0, (uint32_t)busy[2],
            d2Clipped ? 1 : 0, d2Stage2Clip ? 1 : 0, d1HotCores,
            effPressure, ns, gpuBusyPm, d1SumBusy);
        const uint8_t effPolicyThermPct = gThermalLegacy ? policy.thermal_pct : 100u;
        const uint32_t brightSave = __atomic_load_n(&sheng_bright_save, __ATOMIC_ACQUIRE);
        brightQuiet = sheng_cpufreq_bright_quiet_step(
            &brightQuietNs, &brightBurstCount, ns, brightSave, panelOff ? 1u : 0u, powerMode,
            boost ? 1 : 0, heavyFraming ? 1 : 0, activeGpuLoad ? 1 : 0, gpuBusyPm, maxBusyPm, sumBusyPm) != 0;
        __atomic_store_n(&gBrightQuietActive, brightQuiet ? 1u : 0u, __ATOMIC_RELEASE);
        const uint32_t effEFloorKHz = sheng_cpufreq_effective_e_floor_khz_ex(
            gEFloorKHz, panelOff, gPanelOffSave ? 1u : 0u, brightSave, brightQuiet ? 1 : 0);
        for (unsigned d = 0; d < 3; ++d) {
            Window &w = gDomain[d];
            if (!w.va || !(rd32(w.va, kRegEnable) & 1)) {
                snapshotDomain(d, false, false, (uint32_t)busy[d]);
                continue;
            }
            Levels &l = gLevels[d];
            if (!ready[d]) {
                buildLevels(d);
                if (!l.count) {snapshotDomain(d, true, false, (uint32_t)busy[d]); continue;}
                w.preKHz = (rd32(w.va, kRegDomainState) & 0xff) * kXoKHz;
                cur[d] = sheng_cpufreq_effective_max_index(l.khz, l.count, d, policy.max_khz[d], effPolicyThermPct, effEFloorKHz);
                setLevel(d, cur[d]);
                ready[d] = true;
            }
            const unsigned nonTurboMax = l.count - 1;
            const unsigned effMax = sheng_cpufreq_effective_max_index(l.khz, l.count, d, policy.max_khz[d], effPolicyThermPct, effEFloorKHz);
            const uint32_t curKHz = levelKHz(l, cur[d]);
            const uint32_t stateKHz = (rd32(w.va, kRegDomainState) & 0xff) * kXoKHz;
            unsigned want = effMax;
            if (busy[d] < 700) {
                const uint64_t need = (uint64_t)curKHz * busy[d] * 150 / 100000;
                want = 0;
                while (want < effMax && l.khz[want] < need) ++want;
                /* R11: modest 1017.6 MHz lift on unclipped GC/Sound bursts (strictly bounded by framing cap below). */
                if (d == 0 && !gThermalLegacy && heavyFraming && !d2Clipped && !d2SevereClip && !pLmhActive && busy[0] >= 500u) {
                    while (want < effMax && l.khz[want] < 1017600u) ++want;
                }
            }
            if (busy[d] >= 500 && cur[d] <= l.count) {
                volatile uint32_t *th = &native_cpufreq_throttle[d * 3];
                th[0] = th[0] + 1;
                if (stateKHz && stateKHz * 5 < curKHz * 4) {
                    th[1] = th[1] + 1;
                    if (!th[2] || stateKHz / 1000 < th[2]) th[2] = stateKHz / 1000;
                }
                if (busy[d] >= 900 && stateKHz) {
                    ++full[d];
                    if (cur[d] + 1 < l.count) ++late[d];
                    fullVote[d] += curKHz / 1000;
                    fullState[d] += stateKHz / 1000;
                }
            }
            if (heavyFraming && (d > 0 || gThermalLegacy)) {
                const unsigned framePct = policy.frame_pct[d];
                while (want < effMax && (uint64_t)l.khz[want] * 100 < (uint64_t)l.khz[effMax] * framePct) ++want;
            }
            if (d > 0) {
                quietNs[d] = busy[d] < 100 ? quietNs[d] + ns : 0;
                if (boost && policy.hid_boost_mode == SHENG_CPUFREQ_HID_FULL) {
                    want = effMax;
                } else if (boost && policy.hid_boost_mode == SHENG_CPUFREQ_HID_GENTLE) {
                    while (want < effMax && (uint64_t)l.khz[want] * 100 < (uint64_t)l.khz[effMax] * SHENG_CPUFREQ_LPM_HID_PCT) ++want;
                } else if (sheng_cpufreq_use_p_quiet_floor(
                               policy.allow_quiet_floor, brightSave, heavyFraming ? 1 : 0, boost ? 1 : 0,
                               activeGpuLoad ? 1 : 0, busy[d], quietNs[d])) {
                    while (want < effMax && l.khz[want] * 2 < l.khz[effMax]) ++want;
                }
            } else {
                if (effEFloorKHz && l.khz[nonTurboMax] >= 1500000) {
                    // Keep CPU0-2 (A510/E) above 307 MHz while display is on; drop to lut_min when panel_off && gPanelOffSave.
                    while (want < effMax && l.khz[want] < effEFloorKHz) ++want;
                }
                // Desktop HID burst: lift A510 (independent VDD_APC0 rail) floor to ~75% effMax (~1.5 GHz)
                // so synchronous XPC daemons (cfprefsd/lsd/tccd/runningboardd) do not stall ExtensionKit/UI clicks.
                // Suppressed during active GPU render (gaming), LPM, panel-off, or thermal pressure.
                if (gD0HidBoost && boost && policy.hid_boost_mode == SHENG_CPUFREQ_HID_FULL &&
                    !hasGpuRender && !panelOff && effPressure == 0u && powerMode == SHENG_PM_AUTO) {
                    while (want < effMax && (uint64_t)l.khz[want] * 100ull < (uint64_t)l.khz[effMax] * 75ull) ++want;
                }
            }
            if (want > effMax) want = effMax;
            // On SM8550 VDD_APC1 is shared by d1 (4xGold) and d2 (1xX3): voting d2 3187.2 MHz turbo
            // while >= 2 Gold cores are active never delivers 3187 MHz, only lifts Gold voltage/clocks
            // (2592 -> 2707 MHz) and trips HW LMh clipping d2 down to 2227-2477 MHz. Reserve 3187.2 MHz
            // for true <= 1 Gold core bursts (rollback via cpufreq-d1-lmh-cap=0).
            const bool shedCoresQuiet = (goldShedSt.active >= 2u)
                ? (cpuBusy[5] < 50u && cpuBusy[6] < 50u) : (cpuBusy[6] < 50u);
            const bool d2ShedTurboOk = gD2ShedTurbo && goldShedSt.active && !d2Clipped && shedCoresQuiet;
            const bool d2MultiGoldRailBlock = (!gThermalLegacy && d == 2 && gD1LmhCapKHz && heavyFraming &&
                ((d1HotCores >= 2u && !d2ShedTurboOk) || (goldShedSt.active && d2Clipped)));
            const bool boostAllowed = policy.allow_turbo != 0 && gBoostEnabled && l.hasBoost &&
                boostAdmitted(d, thermNowNs, stateKHz, w.voted >= 0 ? w.votedKHz : 0,
                              &sheng_thermal_boost_snapshot ? &tsnap : nullptr, tsnapHave) &&
                !d2MultiGoldRailBlock && !((gameKneeActive || antiLmhActive) && d > 0u);
            const uint64_t boostBusyMin = (!gThermalLegacy && d == 2) ? 750ull : 900ull;
            if (boostAllowed && busy[d] >= boostBusyMin)
                want = l.count;
            // Monotonic active thermal ceiling applied AFTER boostAllowed (verified via fresh snapshot).
            bool thermalUrgent = false;
            if (capSnap) {
                if (gThermalLegacy) {
                    const uint32_t pct = thermalCapPercent(capSnap->cpu_mc[d], capSnap->over_any != 0);
                    if (pct < 100u) {
                        const uint64_t capKHz = (uint64_t)l.khz[nonTurboMax] * pct / 100ull;
                        const unsigned minSafe = sheng_cpufreq_min_safe_index(l.khz, l.count, d, effEFloorKHz);
                        if (want > nonTurboMax) want = nonTurboMax;
                        while (want > minSafe && l.khz[want] > capKHz) --want;
                    }
                } else {
                    const uint32_t capKHz = sheng_thermal_domain_cap_khz(
                        d, l.khz[nonTurboMax], effEFloorKHz, capSnap->cpu_mc[d], pHotMc,
                        effPressure, pLmhActive ? 1 : 0, gEShedEnabled ? 1 : 0, gMemThermalActive);
                    if (capKHz < l.khz[nonTurboMax]) {
                        if (want > nonTurboMax) want = nonTurboMax;
                        while (want > 0 && l.khz[want] > capKHz) --want;
                        if (d == 0 && effEFloorKHz && l.khz[nonTurboMax] >= 1500000) {
                            while (want + 1 < l.count && l.khz[want] < effEFloorKHz) ++want;
                        }
                        if (effPressure >= 3u) thermalUrgent = true;
                    }
                }
            }
            if (d == 0 && !gThermalLegacy && gEShedEnabled) {
                const uint32_t d0Cap = sheng_d0_framing_cap_khz(
                    l.khz[nonTurboMax], effEFloorKHz, 1, renderFraming ? 1 : 0,
                    d1EffD2Busy, d2Clipped ? 1 : 0, d2SevereClip ? 1 : 0, pLmhActive ? 1 : 0, goldShedSt.active);
                if (d0Cap < l.khz[nonTurboMax]) {
                    const uint32_t prevWant = want;
                    if (want > nonTurboMax) want = nonTurboMax;
                    while (want > 0 && l.khz[want] > d0Cap && (!effEFloorKHz || l.khz[want - 1] >= effEFloorKHz)) --want;
                    if ((want < prevWant || (want < cur[d] && curKHz > d0Cap)) &&
                        (d2Clipped || d2SevereClip || pLmhActive))
                        thermalUrgent = true;
                }
            }
            if (d == 1 && !gThermalLegacy && gD1LmhCapKHz) {
                const uint32_t d1Cap = sheng_d1_lmh_cap_khz(
                    l.khz[nonTurboMax], gD1LmhCapKHz, 1, renderFraming ? 1 : 0,
                    d1EffD2Busy, d2Clipped ? 1 : 0, d1HotCores, pHotMc, goldShedSt.active);
                if (d1Cap < l.khz[nonTurboMax]) {
                    const uint32_t d1Floor = (goldShedSt.active >= 1u && d2Clipped) ? 2054400u : 2188800u;
                    const uint32_t prevWant = want;
                    if (want > nonTurboMax) want = nonTurboMax;
                    while (want > 0 && l.khz[want] > d1Cap && l.khz[want - 1] >= d1Floor) --want;
                    if (want < prevWant || (want < cur[d] && curKHz > d1Cap)) thermalUrgent = true;
                }
            }
            if (gameKneeActive && d > 0u) {
                const int32_t domMc = capSnap ? capSnap->cpu_mc[d] : kThermalNone;
                const uint32_t gkCap = sheng_game_knee_cap_khz(
                    d, l.khz[nonTurboMax], domMc, pHotMc, gGameKneeEnabled ? 1 : 0, 1);
                if (gkCap < l.khz[nonTurboMax]) {
                    const uint32_t prevWant = want;
                    if (want > nonTurboMax) want = nonTurboMax;
                    while (want > 0 && l.khz[want] > gkCap) --want;
                    if (want < prevWant || (want < cur[d] && curKHz > gkCap)) thermalUrgent = true;
                }
            }
            if (antiLmhActive && d > 0u) {
                const uint32_t antiCap = sheng_anti_lmh_cap_khz(
                    d, l.khz[nonTurboMax], pHotMc, gAntiLmhEnabled ? 1 : 0, 1, gpuBusyPm);
                if (antiCap < l.khz[nonTurboMax]) {
                    const uint32_t prevWant = want;
                    if (want > nonTurboMax) want = nonTurboMax;
                    while (want > 0 && l.khz[want] > antiCap) --want;
                    if (want < prevWant || (want < cur[d] && curKHz > antiCap)) thermalUrgent = true;
                }
            }
            if (want > cur[d]) {
                cur[d] = want; downNs[d] = 0; setLevel(d, want); ++changes[d];
            } else if (want < cur[d]) {
                downNs[d] += ns;
                const uint64_t downHoldNs = (!gThermalLegacy && heavyFraming && d == 2) ? 160000000ull : 64000000ull;
                const bool forceDrop = (cur[d] == l.count && !boostAllowed) ||
                                       thermalUrgent ||
                                       (cur[d] > effMax && !(cur[d] == l.count && boostAllowed));
                if (forceDrop || downNs[d] >= downHoldNs) {
                    cur[d] = want; downNs[d] = 0; setLevel(d, want); ++changes[d];
                }
            } else {
                downNs[d] = 0;
            }
            khzNs[d] += (uint64_t)levelKHz(l, cur[d]) / 1000 * ns;
            busyNs[d] += busy[d] * ns / 10;
            snapshotDomain(d, true, ready[d], (uint32_t)busy[d]);
            rec.vote_mhz[d] = (uint16_t)(levelKHz(l, cur[d]) / 1000);
            rec.state_mhz[d] = (uint16_t)(gSnapshot.domain[d].stateKHz / 1000);
            rec.busy_pm[d] = (uint16_t)busy[d];
        }
        if (gL3.va && gMode >= 3 && (rd32(gL3.va, kRegEnable) & 1)) {
            if (!l3Ready) {
                buildL3Levels();
                l3Ready = gL3Levels.count != 0;
                if (!l3Ready && gL3.voted < 0) voteL3();
            }
            if (l3Ready) {
                unsigned wantL3 = 0;
                while (wantL3 + 1 < gL3Levels.count && gL3Levels.khz[wantL3] < memWant.l3_khz) ++wantL3;
                if (gL3.voted != (int)gL3Levels.index[wantL3]) setL3Level(wantL3);
            }
        }
        snapshotL3();
        snapshotMemBcm();
        IOLockUnlock(gLock);
        if (panelOff != gLastAwdlPanelOff) {
            gLastAwdlPanelOff = panelOff;
            if (&sheng_wifi_awdl_panel_power) sheng_wifi_awdl_panel_power(panelOff ? 0 : 1);
        }
        const bool sleepingNow = (&sheng_system_sleeping != nullptr &&
            __atomic_load_n(&sheng_system_sleeping, __ATOMIC_ACQUIRE) != 0);
        if (panelOff && !sleepingNow) {
            if (panelOffQuietNs < SHENG_CPUFREQ_PANEL_PARK_HOLD_NS) panelOffQuietNs += ns;
        } else {
            panelOffQuietNs = 0ull;
        }
        const uint32_t parkMode = __atomic_load_n(&gPanelOffParkMode, __ATOMIC_ACQUIRE);
        const uint32_t panelParkMask = sheng_cpufreq_panel_off_rec_mask(
            parkMode, panelOff ? 1u : 0u, panelOffQuietNs, sleepingNow ? 1 : 0, schedReady ? 1 : 0);
        const bool wantPanelPark = (panelParkMask != SHENG_CPU_MASK_ALL);
        const uint32_t effectiveRecMask = wantPanelPark ? panelParkMask : wantRecMask;
        const uint32_t wantPsciParkedMask = wantPanelPark ? (SHENG_CPU_MASK_ALL & ~panelParkMask) : 0u;
        if (wantPanelPark) {
            if (!spiParked && &armcpu_spi_park_to_boot) {
                if (armcpu_spi_park_to_boot(1) == 0) spiParked = true;
            }
            const uint32_t safePreMask = curPsciParkedMask & wantPsciParkedMask;
            if (safePreMask != curPsciParkedMask) {
                if (&armcpu_psci_set_parked_mask) armcpu_psci_set_parked_mask(safePreMask);
                curPsciParkedMask = safePreMask;
                __atomic_store_n(&gAppliedPsciParkedMask, curPsciParkedMask, __ATOMIC_RELEASE);
            }
            if (effectiveRecMask != curRecMask && &sched_perfcontrol_update_recommended_cores && armInitDone) {
                sched_perfcontrol_update_recommended_cores(effectiveRecMask);
                curRecMask = effectiveRecMask;
                __atomic_store_n(&gAppliedRecMask, curRecMask, __ATOMIC_RELEASE);
            }
            if (wantPsciParkedMask != curPsciParkedMask) {
                if (&armcpu_psci_set_parked_mask) armcpu_psci_set_parked_mask(wantPsciParkedMask);
                curPsciParkedMask = wantPsciParkedMask;
                __atomic_store_n(&gAppliedPsciParkedMask, curPsciParkedMask, __ATOMIC_RELEASE);
            }
        } else {
            if (curPsciParkedMask != 0u) {
                if (&armcpu_psci_set_parked_mask) armcpu_psci_set_parked_mask(0u);
                curPsciParkedMask = 0u;
                __atomic_store_n(&gAppliedPsciParkedMask, 0u, __ATOMIC_RELEASE);
            }
            if (effectiveRecMask != curRecMask && &sched_perfcontrol_update_recommended_cores && armInitDone) {
                sched_perfcontrol_update_recommended_cores(effectiveRecMask);
                curRecMask = effectiveRecMask;
                __atomic_store_n(&gAppliedRecMask, curRecMask, __ATOMIC_RELEASE);
            }
            if (spiParked && !sleepingNow && &armcpu_spi_park_to_boot) {
                if (armcpu_spi_park_to_boot(0) == 0) spiParked = false;
            }
        }
        active = heavyFraming || boost || (!panelOff && (busy[1] >= 350 || busy[2] >= 350));
        fuxi_icc_retry();
        if (gMemVote.ddr) {
            lockMemBcm();
            // With the panel off the lowest rows are dropped to no vote, as the stock kernel's sleep set does (dcvs_fp.c).
            const uint32_t ddr = panelOff && memWant.ddr_khz <= FUXI_DDR_MIN_KHZ ? 0u : memWant.ddr_khz;
            const uint32_t llcc = panelOff && memWant.llcc_khz <= FUXI_LLCC_MIN_KHZ ? 0u : memWant.llcc_khz;
            const uint32_t ddrUp = ddr > gMemVote.ddrKHz ? ddr : gMemVote.ddrKHz;
            const uint32_t llccUp = llcc > gMemVote.llccKHz ? llcc : gMemVote.llccKHz;
            const bool lower = ddr < gMemVote.ddrKHz || llcc < gMemVote.llccKHz;
            memDownNs = lower ? memDownNs + ns : 0;
            if (lower && memDownNs >= FUXI_MEM_DOWN_HOLD_NS) {
                if (applyMemVote(ddr, llcc)) memDownNs = 0;
            } else if (ddrUp != gMemVote.ddrKHz || llccUp != gMemVote.llccKHz) {
                (void)applyMemVote(ddrUp, llccUp);
            }
            unlockMemBcm();
        }
        if (native_cpufreq_rec *ring = native_cpufreq_ring) {
            const uint32_t n = __atomic_fetch_add(&native_cpufreq_count, 1u, __ATOMIC_RELAXED);
            ring[n & (kCpuFreqRing - 1)] = rec;
        }
        if (winNs >= 10000000000ull) {
            for (unsigned d = 0; d < 3; ++d) {
                native_cpufreq_gov[d * 3] = changes[d];
                native_cpufreq_gov[d * 3 + 1] = (uint32_t)(khzNs[d] / winNs);
                native_cpufreq_gov[d * 3 + 2] = (uint32_t)(busyNs[d] / winNs);
                changes[d] = 0; khzNs[d] = busyNs[d] = 0;
                native_cpufreq_ramp[d * 3] = full[d];
                native_cpufreq_ramp[d * 3 + 1] = late[d];
                native_cpufreq_ramp[d * 3 + 2] = fullVote[d] ? (uint32_t)(fullState[d] * 100 / fullVote[d]) : 0;
                full[d] = late[d] = 0; fullVote[d] = fullState[d] = 0;
            }
            winNs = 0;
        }
    }
}
}

extern "C" size_t sheng_cpufreq_snapshot_text(char *out, size_t capacity) {
    if (!out || !capacity) return 0;
    CpuSnapshot s = {};
    if (IOLock *lock = __atomic_load_n(&gSnapshotLock, __ATOMIC_ACQUIRE)) {
        IOLockLock(lock);
        s = gSnapshot;
        IOLockUnlock(lock);
    }
    uint64_t nowNs = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &nowNs);
    const uint64_t ageNs = s.sequence && nowNs >= s.sampleNs ? nowNs - s.sampleNs : 0;
    const uint32_t recMask = __atomic_load_n(&gAppliedRecMask, __ATOMIC_ACQUIRE);
    const uint32_t goldShed = (recMask == SHENG_CPU_MASK_SHED_A710_2) ? 2u :
        ((recMask == SHENG_CPU_MASK_SHED_A710_1) ? 1u : 0u);
    static const char kFmtVer[] CF_RO_CONST =
        "version=1 available=%u sequence=%llu sample_ns=%llu age_ns=%llu interval_ns=%llu mode=%u busy_valid=%u touch_boost=%u frame_floor=%u boost_enabled=%u power_mode=%u panel_off=%u thermal_level=%u gold_shed=%u rec_mask=0x%x panel_park=%u bright_save=%u\n";
    static const char kFmtDom[] CF_RO_CONST =
        "d%u cpus=%s cores=%s mapped=%u enabled=%u ready=%u state_khz=%u vote_khz=%u vote_valid=%u busy_pm=%u lut_min_khz=%u lut_max_khz=%u min_khz=%u max_khz=%u boost_khz=%u boost_active=%u\n";
    static const char kFmtL3[] CF_RO_CONST =
        "l3 mapped=%u enabled=%u vote_khz=%u vote_valid=%u lut_min_khz=%u lut_max_khz=%u\n";
    static const char kFmtMem[] CF_RO_CONST =
        "mem_bcm enabled=%u ready=%u ddr_khz=%u llcc_khz=%u mc0_vote=%u sh0_vote=%u acv_vote=%u mc0_unit=%u mc0_width=%u sh0_unit=%u sh0_width=%u sends=%u fails=%u\n";
    static const char kFmtBusy[] CF_RO_CONST =
        "cpu_busy_pm=%u,%u,%u,%u,%u,%u,%u,%u\n";
    static const char kCpus0[] CF_RO_CONST = "0-2", kCpus1[] CF_RO_CONST = "3-6", kCpus2[] CF_RO_CONST = "7";
    static const char kCore0[] CF_RO_CONST = "A510/E", kCore1[] CF_RO_CONST = "A715+A710/M", kCore2[] CF_RO_CONST = "X3/P";
    size_t n = (size_t)snprintf(out, capacity, kFmtVer,
        s.sequence != 0, (unsigned long long)s.sequence, (unsigned long long)s.sampleNs,
        (unsigned long long)ageNs, (unsigned long long)s.intervalNs, s.mode, s.busyValid, s.flags & 1, (s.flags >> 1) & 1, gBoostEnabled ? 1u : 0u,
        s.powerMode, s.panelOff, s.thermalLevel, goldShed, recMask, __atomic_load_n(&gPanelOffParkMode, __ATOMIC_ACQUIRE), __atomic_load_n(&sheng_bright_save, __ATOMIC_ACQUIRE));
    const char *const cpus[] = {kCpus0, kCpus1, kCpus2}, *const cores[] = {kCore0, kCore1, kCore2};
    for (unsigned d = 0; d < 3 && n < capacity; ++d) {
        const DomainSnapshot &v = s.domain[d];
        n += (size_t)snprintf(out + n, capacity - n, kFmtDom,
            d, cpus[d], cores[d], v.mapped, v.enabled, v.ready, v.stateKHz, v.voteKHz, v.voteValid, v.busyPm,
            v.lutMinKHz, v.lutMaxKHz, v.minKHz, v.maxKHz, v.boostKHz, v.boostActive);
    }
    if (n < capacity) n += (size_t)snprintf(out + n, capacity - n, kFmtL3,
        s.l3.mapped, s.l3.enabled, s.l3.voteKHz, s.l3.voteValid, s.l3.lutMinKHz, s.l3.lutMaxKHz);
    if (n < capacity) n += (size_t)snprintf(out + n, capacity - n, kFmtMem,
        s.memBcm.enabled, s.memBcm.ready, s.memBcm.ddrKHz, s.memBcm.llccKHz, s.memBcm.mc0.y[0], s.memBcm.sh0.y[0], s.memBcm.acv.y[0],
        s.memBcm.mc0.unit, s.memBcm.mc0.width, s.memBcm.sh0.unit, s.memBcm.sh0.width, s.memBcm.sends, s.memBcm.fails);
    if (n < capacity) n += (size_t)snprintf(out + n, capacity - n, kFmtBusy,
        s.cpuBusyPm[0], s.cpuBusyPm[1], s.cpuBusyPm[2], s.cpuBusyPm[3],
        s.cpuBusyPm[4], s.cpuBusyPm[5], s.cpuBusyPm[6], s.cpuBusyPm[7]);
    return n < capacity ? n + 1 : capacity; // Include the NUL for CTLTYPE_STRING and size-only sysctl queries.
}

extern "C" size_t fuxi_cpufreq_snap_line(char *out, size_t capacity) {
    if (!out || !capacity) return 0;
    CpuSnapshot s = {};
    if (IOLock *lock = __atomic_load_n(&gSnapshotLock, __ATOMIC_ACQUIRE)) {
        IOLockLock(lock);
        s = gSnapshot;
        IOLockUnlock(lock);
    }
    if (!s.sequence) return 0;
    const uint32_t recMask = __atomic_load_n(&gAppliedRecMask, __ATOMIC_ACQUIRE);
    const uint32_t bq = __atomic_load_n(&gBrightQuietActive, __ATOMIC_ACQUIRE);
    static const char kFmt[] CF_RO_CONST =
        "d0=%u/%uM(%u%%) d1=%u/%uM(%u%%) d2=%u/%uM(%u%%) l3=%uM llcc=%uM ddr=%uM(mc0=%u) fl=%u bq=%u rec=%#x";
    const int n = snprintf(out, capacity, kFmt,
        s.domain[0].stateKHz / 1000u, s.domain[0].voteKHz / 1000u, s.domain[0].busyPm / 10u,
        s.domain[1].stateKHz / 1000u, s.domain[1].voteKHz / 1000u, s.domain[1].busyPm / 10u,
        s.domain[2].stateKHz / 1000u, s.domain[2].voteKHz / 1000u, s.domain[2].busyPm / 10u,
        s.l3.voteKHz / 1000u,
        s.memBcm.llccKHz / 1000u, s.memBcm.ddrKHz / 1000u, s.memBcm.mc0.y[0],
        (s.flags >> 1) & 1u, bq, recMask);
    return n > 0 ? (size_t)n : 0;
}

extern "C" size_t sheng_cpufreq_lut_snapshot_copy(void *out, size_t capacity) {
    if (!out || capacity < sizeof(sheng_cpufreq_lut_snapshot)) return 0;
    sheng_cpufreq_lut_snapshot snapshot = {};
    snapshot.version = SHENG_CPUFREQ_LUT_VERSION;
    snapshot.byte_size = sizeof(snapshot);
    snapshot.domain_count = SHENG_CPUFREQ_LUT_DOMAINS;
    snapshot.entries_per_domain = SHENG_CPUFREQ_LUT_ENTRIES;
    for (unsigned d = 0; d < SHENG_CPUFREQ_LUT_DOMAINS; ++d)
        snapshot.domain[d].duplicate_frequency_index = SHENG_CPUFREQ_LUT_NO_DUPLICATE_INDEX;
    if (IOLock *lock = __atomic_load_n(&gSnapshotLock, __ATOMIC_ACQUIRE)) {
        IOLockLock(lock);
        for (unsigned d = 0; d < SHENG_CPUFREQ_LUT_DOMAINS; ++d)
            snapshot.domain[d] = gRawLutSnapshot.domain[d];
        IOLockUnlock(lock);
    }
    memcpy(out, &snapshot, sizeof(snapshot));
    return sizeof(snapshot);
}

extern "C" void sheng_cpufreq_poll(void) {
    if (!gMode || !gLock) return;
    IOLockLock(gLock);
    for (unsigned d = 0; d < 3; ++d) {
        Window &w = gDomain[d];
        bool wanted = gMode == 3 || (gMode == 2 && d == 0);
        if (w.va && wanted && w.voted < 0 && (rd32(w.va, kRegEnable) & 1)) voteDomain(d);
    }
    if (gL3.va && gMode >= 3 && gL3.voted < 0 && (rd32(gL3.va, kRegEnable) & 1)) voteL3();
    refreshRow();
    if (gMode < 4 || !gSnapshot.sequence) {
        snapshotBegin(mach_absolute_time(), 0, nullptr, 0);
        for (unsigned d = 0; d < 3; ++d)
            snapshotDomain(d, gDomain[d].va && (rd32(gDomain[d].va, kRegEnable) & 1), false, 0);
        snapshotL3();
        snapshotMemBcm();
    }
    native_cpufreq_stage = 2;
    IOLockUnlock(gLock);
}

extern "C" void fuxi_cpufreq_display_power(bool on) {
    __atomic_store_n(&gDisplayPowered, on, __ATOMIC_RELEASE);
    if (on) {
        __atomic_fetch_add(&gGovWakeSeq, 1u, __ATOMIC_RELEASE);
        thread_wakeup((event_t)&gGovWakeSeq);
    }
}

extern "C" void fuxi_cpufreq_wake(void) {
    if (!__atomic_load_n(&gGovWantInputWake, __ATOMIC_ACQUIRE)) return;
    if (__atomic_exchange_n(&gGovWantInputWake, 0u, __ATOMIC_ACQ_REL)) {
        __atomic_fetch_add(&gGovWakeSeq, 1u, __ATOMIC_RELEASE);
        thread_wakeup((event_t)&gGovWakeSeq);
    }
}

extern "C" void sheng_cpufreq_sleep_quiesce(void) {
    quiesceForSleep();
}

extern "C" int sheng_cpufreq_panel_off_park_control(int set, int value) {
    if (gMode < 4) return -1;
    if (!set) return (int)__atomic_load_n(&gPanelOffParkMode, __ATOMIC_ACQUIRE);
    if (value < 0 || value > (int)SHENG_CPUFREQ_PANEL_PARK_MAX) return -2;
    __atomic_store_n(&gPanelOffParkMode, (uint32_t)value, __ATOMIC_RELEASE);
    return 0;
}

extern "C" int sheng_cpufreq_bright_save_control(int set, int value) {
    if (gMode < 4) return -1;
    if (!set) return (int)__atomic_load_n(&sheng_bright_save, __ATOMIC_ACQUIRE);
    if (value < 0 || value > 1) return -2;
    __atomic_store_n(&sheng_bright_save, (uint32_t)value, __ATOMIC_RELEASE);
    return 0;
}

extern "C" void sheng_cpufreq_probe(void) {
    unsigned mode = 0, capMHz = 0, minMHz = 0, eMinMHz = 768, boostMs = 1000, frameMs = 300, framePct = 60, primeFramePct = 100, hidBoost = 1;
    unsigned boostEn = 0, boostMaxC = 95, boostResumeC = 0, memBcmEn = 1, thermalLegacy = 0, eShedEn = 1, goldShedEn = 1, d2ShedTurbo = 0;
    PE_parse_boot_argn("cpufreq", &mode, sizeof(mode));
    PE_parse_boot_argn("cpufreq-cap", &capMHz, sizeof(capMHz));
    PE_parse_boot_argn("cpufreq-min", &minMHz, sizeof(minMHz));
    PE_parse_boot_argn("cpufreq-e-min", &eMinMHz, sizeof(eMinMHz));
    PE_parse_boot_argn("cpufreq-boost-ms", &boostMs, sizeof(boostMs));
    PE_parse_boot_argn("cpufreq-hid-boost", &hidBoost, sizeof(hidBoost));
    gHidBoost = (hidBoost != 0);
    unsigned d0HidBoost = 1;
    static const char kArgD0HidBoost[] CF_RO_CONST = "cpufreq-d0-hid-boost";
    PE_parse_boot_argn(kArgD0HidBoost, &d0HidBoost, sizeof(d0HidBoost));
    gD0HidBoost = (d0HidBoost != 0);
    unsigned gameKneeEn = 1;
    static const char kArgGameKnee[] CF_RO_CONST = "cpufreq-game-knee";
    PE_parse_boot_argn(kArgGameKnee, &gameKneeEn, sizeof(gameKneeEn));
    gGameKneeEnabled = (gameKneeEn != 0);
    unsigned antiLmhEn = 1;
    static const char kArgAntiLmh[] CF_RO_CONST = "cpufreq-anti-lmh";
    PE_parse_boot_argn(kArgAntiLmh, &antiLmhEn, sizeof(antiLmhEn));
    gAntiLmhEnabled = (antiLmhEn != 0);
    unsigned panelOffSave = 1;
    static const char kArgPanelOffSave[] CF_RO_CONST = "cpufreq-panel-off-save";
    PE_parse_boot_argn(kArgPanelOffSave, &panelOffSave, sizeof(panelOffSave));
    gPanelOffSave = (panelOffSave != 0);
    unsigned brightSave = 1;
    static const char kArgBrightSave[] CF_RO_CONST = "cpufreq-bright-save";
    PE_parse_boot_argn(kArgBrightSave, &brightSave, sizeof(brightSave));
    __atomic_store_n(&sheng_bright_save, brightSave != 0 ? 1u : 0u, __ATOMIC_RELEASE);
    unsigned panelOffPark = SHENG_CPUFREQ_PANEL_PARK_OFF;
    static const char kArgPanelOffPark[] CF_RO_CONST = "cpufreq-panel-off-park";
    PE_parse_boot_argn(kArgPanelOffPark, &panelOffPark, sizeof(panelOffPark));
    if (panelOffPark > SHENG_CPUFREQ_PANEL_PARK_MAX) panelOffPark = SHENG_CPUFREQ_PANEL_PARK_MAX;
    __atomic_store_n(&gPanelOffParkMode, panelOffPark, __ATOMIC_RELEASE);
    gLastAwdlPanelOff = 0u;
    PE_parse_boot_argn("cpufreq-frame-ms", &frameMs, sizeof(frameMs));
    gBoostMs = boostMs;
    PE_parse_boot_argn("cpufreq-frame-pct", &framePct, sizeof(framePct));
    unsigned framePctP = framePct;
    PE_parse_boot_argn("cpufreq-frame-p-pct", &framePctP, sizeof(framePctP));
    if (!PE_parse_boot_argn("cpufreq-prime-frame-pct", &primeFramePct, sizeof(primeFramePct))) {
        PE_parse_boot_argn("cpufreq-frame-x3-pct", &primeFramePct, sizeof(primeFramePct));
    }
    gFrameMs = frameMs;
    gFramePct = framePct > 100 ? 100 : framePct;
    gFramePctP = framePctP > 100 ? 100 : framePctP;
    gFramePctPrime = primeFramePct > 100 ? 100 : primeFramePct;
    gFloorKHz = minMHz * 1000;
    gEFloorKHz = eMinMHz * 1000;
    PE_parse_boot_argn("cpufreq-boost", &boostEn, sizeof(boostEn));
    PE_parse_boot_argn("cpufreq-boost-max-c", &boostMaxC, sizeof(boostMaxC));
    if (boostMaxC < 50) boostMaxC = 50;
    if (boostMaxC > 105) boostMaxC = 105;
    PE_parse_boot_argn("cpufreq-thermal-legacy", &thermalLegacy, sizeof(thermalLegacy));
    PE_parse_boot_argn("cpufreq-e-shed", &eShedEn, sizeof(eShedEn));
    PE_parse_boot_argn("edge-gold-lmh-shed", &goldShedEn, sizeof(goldShedEn));
    PE_parse_boot_argn("cpufreq-d2-shed-turbo", &d2ShedTurbo, sizeof(d2ShedTurbo));
    uint32_t d1LmhCapMHz = 0;
    const bool haveD1CapArg = PE_parse_boot_argn("cpufreq-d1-lmh-cap", &d1LmhCapMHz, sizeof(d1LmhCapMHz));
    gThermalLegacy = (thermalLegacy != 0);
    gEShedEnabled = (eShedEn != 0);
    gGoldShedMode = goldShedEn > 3u ? 3u : goldShedEn;
    gD2ShedTurbo = (d2ShedTurbo != 0);
    if (!haveD1CapArg) {
        gD1LmhCapKHz = 2323200u;
    } else if (d1LmhCapMHz == 0) {
        gD1LmhCapKHz = 0;
    } else {
        if (d1LmhCapMHz < 2188) d1LmhCapMHz = 2188;
        if (d1LmhCapMHz > 2803) d1LmhCapMHz = 2803;
        gD1LmhCapKHz = d1LmhCapMHz * 1000u + 999u;
    }
    gMemThermalActive = 0;
    boostResumeC = boostMaxC - (gThermalLegacy ? 7u : 3u);
    PE_parse_boot_argn("cpufreq-boost-resume-c", &boostResumeC, sizeof(boostResumeC));
    if (boostResumeC >= boostMaxC) boostResumeC = boostMaxC - 1;
    PE_parse_boot_argn("cpufreq-mem-bcm", &memBcmEn, sizeof(memBcmEn));
    gBoostEnabled = (boostEn != 0);
    gMemBcmEnabled = (memBcmEn != 0);
    gBoostMaxMc = (int32_t)boostMaxC * 1000;
    gBoostResumeMc = (int32_t)boostResumeC * 1000;
    for (unsigned d = 0; d < 3; ++d) gBoostThermalLatched[d] = false;
    if (gLock) return;
    fuxi_icc_start();
    if (!mode) return;
    gLock = IOLockAlloc();
    if (!gLock) return;
    gMemBcmLock = IOLockAlloc();
    __atomic_store_n(&gAppliedRecMask, SHENG_CPU_MASK_ALL, __ATOMIC_RELEASE);
    __atomic_store_n(&gAppliedPsciParkedMask, 0u, __ATOMIC_RELEASE);
    for (unsigned d = 0; d < SHENG_CPUFREQ_LUT_DOMAINS; ++d)
        gRawLutSnapshot.domain[d].duplicate_frequency_index = SHENG_CPUFREQ_LUT_NO_DUPLICATE_INDEX;
    native_cpufreq_stage = 1;
    gCapKHz = capMHz * 1000;
    for (unsigned d = 0; d < 3; ++d) mapWindow(gDomain[d], kDomainBase[d]);
    mapWindow(gL3, kL3Base);
    if (mode >= 4) initMemVote();
    gMode = mode;
    sheng_cpufreq_poll();
    __atomic_store_n(&gSnapshotLock, gLock, __ATOMIC_RELEASE);
    if (mode >= 4) {
        thread_t thread = nullptr;
        if (kernel_thread_start(governorThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    }
}
