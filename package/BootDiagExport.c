// SPDX-License-Identifier: BSD-2-Clause-Patent
// Xiaomi 13 (fuxi) diagnostic and UBWC scanout sysctl exports (aligned with UniXNU-sheng).
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kauth.h>
#include <sys/sysctl.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>

#define BDE_DC __attribute__((section("__DATA_CONST,__const")))

SYSCTL_DECL(_hw);
SYSCTL_DECL(_kern);

extern volatile int32_t native_dpu9_ubwc_mode __attribute__((weak_import));
extern bool native_dpu_ubwc_ready(void) __attribute__((weak_import));
extern bool fuxi_board_clock_monotonic_active(void) __attribute__((weak_import));
extern int fuxi_board_clock_monotonic_usecs(uint64_t sample[2]) __attribute__((weak_import));
extern int boot_reset_bootloader(char *text, unsigned cap) __attribute__((weak_import));
extern int boot_reset_mark_bootloader(char *text, unsigned cap) __attribute__((weak_import));
extern int fuxi_sleep_auto_control(int set, int value) __attribute__((weak_import));
extern int fuxi_sleep_after_control(int set, int value) __attribute__((weak_import));
extern int fuxi_sleep_test_control(int set, int value) __attribute__((weak_import));
extern int fuxi_sleep_modem_wake_control(int set, int value) __attribute__((weak_import));
extern int fuxi_sleep_ack(void) __attribute__((weak_import));
extern int fuxi_sleep_text(char *text, unsigned capacity) __attribute__((weak_import));
extern int fuxi_soc_sleep_text(char *text, unsigned capacity) __attribute__((weak_import));
extern volatile uint32_t sheng_wifi_sleep_off_enabled __attribute__((weak_import));
/* TMP_CAMDBG */
extern int qcom_camera_dbg_cmd(const char *cmd, char *out, uint32_t cap) __attribute__((weak_import));

static int unixnu_require_root(const struct sysctl_req *req) {
    if (!req->newptr) return 0;
    return kauth_cred_getuid(kauth_cred_get()) == 0 ? 0 : EPERM;
}

static int unixnu_dpu_ubwc_scanout SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    const bool ready = &native_dpu_ubwc_ready && native_dpu_ubwc_ready();
    int value = (ready && &native_dpu9_ubwc_mode)
        ? (int)__atomic_load_n(&native_dpu9_ubwc_mode, __ATOMIC_ACQUIRE)
        : 0;
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    const int auth = unixnu_require_root(req);
    if (auth) return auth;
    if (value < 0 || value > 2) return EINVAL;
    if (value && !ready) return ENOTSUP;
    if (!&native_dpu9_ubwc_mode) return ENOTSUP;
    __atomic_store_n(&native_dpu9_ubwc_mode, (int32_t)value, __ATOMIC_RELEASE);
    return 0;
}

static const char d_dpu_ubwc_scanout[] BDE_DC =
    "Enable DPU UBWC 4.0 direct scanout (0=off, 1=apps, 2=all)";
SYSCTL_PROC(_hw, OID_AUTO, unixnu_dpu_ubwc_scanout,
            CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            unixnu_dpu_ubwc_scanout, "I", d_dpu_ubwc_scanout);

static int unixnu_console_log SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    if (!req->newptr) return 0;
    const int auth = unixnu_require_root(req);
    if (auth) return auth;
    char buf[768];
    size_t len = req->newlen;
    if (len == 0) return 0;
    if (len >= sizeof(buf)) len = sizeof(buf) - 1;
    const int error = SYSCTL_IN(req, buf, len);
    if (error) return error;
    buf[len] = '\0';
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) {
        buf[--len] = '\0';
    }
    if (len > 0) printf("%s\n", buf);
    return 0;
}

static const char d_console_log[] BDE_DC =
    "Append root diagnostic line to kernel msgbuf";
SYSCTL_PROC(_hw, OID_AUTO, unixnu_console_log,
            CTLTYPE_STRING | CTLFLAG_WR | CTLFLAG_LOCKED, NULL, 0,
            unixnu_console_log, "A", d_console_log);

// Monotonic clock sysctls expected by XNU clock_initialize_calendar, PerfPowerServices, locationd, and timed.
// Matches stock AppleDialogSPMIPMURTC OIDs (0x4914140..0x4914238): CTLFLAG_KERN on all 4 OIDs,
// 4-byte IU kern.monotonicclock, 8B/16B kern.monotonicclock_usecs, and RW+ANYBODY kern.monotoniclock_offset_usecs.
// Uses PMK8550 hardware RTC when board-clock!=0 is active, otherwise the architected counter in 1-us units. The counter runs through
// system sleep (kalama.dtsi arch_timer has no arm,no-tick-in-suspend), which clock_wakeup_calendar relies on: it takes the time slept
// from this clock's advance over mach_absolute_time, so a clock derived from mach_continuous_time would measure no sleep at all.
static int fuxi_read_monotonic_clock(uint64_t sample[2]) {
    if (&fuxi_board_clock_monotonic_active && fuxi_board_clock_monotonic_active() &&
        &fuxi_board_clock_monotonic_usecs) {
        return fuxi_board_clock_monotonic_usecs(sample);
    }
    uint64_t counter = 0, hz = 0;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(hz));
    const uint64_t abs_ticks = mach_absolute_time();
    __asm__ volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(counter));
    if (hz == 0) return EIO;
    sample[0] = counter / hz * 1000000ULL + counter % hz * 1000000ULL / hz;
    sample[1] = abs_ticks;
    return 0;
}

static int fuxi_sysctl_monotonicclock SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    uint32_t secs = 0;
    if (req->oldptr != USER_ADDR_NULL) {
        uint64_t sample[2] = {0, 0};
        const int error = fuxi_read_monotonic_clock(sample);
        if (error) return error;
        secs = (uint32_t)(sample[0] / 1000000ULL);
    }
    return SYSCTL_OUT(req, &secs, sizeof(secs));
}

static int fuxi_sysctl_monotonicclock_usecs SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    uint64_t sample[2] = {0, 0};
    const size_t size = req->oldlen > sizeof(sample[0]) ? sizeof(sample) : sizeof(sample[0]);
    if (req->oldptr != USER_ADDR_NULL) {
        const int error = fuxi_read_monotonic_clock(sample);
        if (error) return error;
    }
    return SYSCTL_OUT(req, sample, size);
}

static int fuxi_sysctl_monotonicclock_rate_usecs SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    const uint64_t rate = (&fuxi_board_clock_monotonic_active && fuxi_board_clock_monotonic_active())
        ? 1000000ULL
        : 1ULL;
    return SYSCTL_OUT(req, &rate, sizeof(rate));
}

static int64_t fuxi_monotoniclock_offset_us;
static uint32_t fuxi_monotoniclock_offset_set;

static int fuxi_sysctl_monotoniclock_offset_usecs SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    int64_t offset = 0;
    if (req->oldptr != USER_ADDR_NULL) {
        if (__atomic_load_n(&fuxi_monotoniclock_offset_set, __ATOMIC_ACQUIRE)) {
            offset = __atomic_load_n(&fuxi_monotoniclock_offset_us, __ATOMIC_ACQUIRE);
        } else {
            uint64_t sample[2] = {0, 0};
            const int error = fuxi_read_monotonic_clock(sample);
            if (error) return error;
            clock_sec_t secs = 0;
            clock_usec_t usecs = 0;
            clock_get_calendar_microtime(&secs, &usecs);
            const int64_t cal_us = (int64_t)secs * 1000000LL + (int64_t)usecs;
            offset = cal_us - (int64_t)sample[0];
        }
    }
    int error = SYSCTL_OUT(req, &offset, sizeof(offset));
    if (error || req->newptr == USER_ADDR_NULL) return error;
    if (req->newlen != sizeof(offset)) return EINVAL;
    int64_t next_offset = 0;
    error = SYSCTL_IN(req, &next_offset, sizeof(next_offset));
    if (error) return error;
    __atomic_store_n(&fuxi_monotoniclock_offset_us, next_offset, __ATOMIC_RELEASE);
    __atomic_store_n(&fuxi_monotoniclock_offset_set, 1u, __ATOMIC_RELEASE);
    return 0;
}

static const char d_monotonicclock[] BDE_DC =
    "Monotonic clock seconds";
static const char d_monotonicclock_usecs[] BDE_DC =
    "Monotonic clock microseconds with optional Mach absolute time sample";
static const char d_monotonicclock_rate_usecs[] BDE_DC =
    "Monotonic clock resolution in microseconds";
static const char d_monotoniclock_offset_usecs[] BDE_DC =
    "Calendar minus monotonic clock offset in microseconds";

SYSCTL_PROC(_kern, OID_AUTO, monotonicclock,
            CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_KERN | CTLFLAG_LOCKED, NULL, 0,
            fuxi_sysctl_monotonicclock, "IU", d_monotonicclock);
SYSCTL_PROC(_kern, OID_AUTO, monotonicclock_usecs,
            CTLTYPE_QUAD | CTLFLAG_RD | CTLFLAG_KERN | CTLFLAG_LOCKED, NULL, 0,
            fuxi_sysctl_monotonicclock_usecs, "Q", d_monotonicclock_usecs);
SYSCTL_PROC(_kern, OID_AUTO, monotonicclock_rate_usecs,
            CTLTYPE_QUAD | CTLFLAG_RD | CTLFLAG_KERN | CTLFLAG_LOCKED, NULL, 0,
            fuxi_sysctl_monotonicclock_rate_usecs, "Q", d_monotonicclock_rate_usecs);
SYSCTL_PROC(_kern, OID_AUTO, monotoniclock_offset_usecs,
            CTLTYPE_QUAD | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_KERN | CTLFLAG_LOCKED,
            NULL, 0, fuxi_sysctl_monotoniclock_offset_usecs, "Q",
            d_monotoniclock_offset_usecs);

// Root-only bootloader reset control backed by BootReset.c (SM8550 PMK8550 SDAM48=0x02 + PSCI SYSTEM_RESET).
// Write 1 to mark SDAM48 and immediately reset into fastboot; write 2 to mark SDAM48 only.
static int unixnu_reboot_bootloader SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    int value = 0;
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    const int auth = unixnu_require_root(req);
    if (auth) return auth;
    char msg[128];
    msg[0] = '\0';
    if (value == 2) {
        if (!&boot_reset_mark_bootloader) return ENOTSUP;
        const int rc = boot_reset_mark_bootloader(msg, sizeof(msg));
        printf("[fuxi-reset] sysctl mark: %s (rc=%d)\n", msg, rc);
        return rc ? EIO : 0;
    }
    if (value != 1) return EINVAL;
    if (!&boot_reset_bootloader) return ENOTSUP;
    const int rc = boot_reset_bootloader(msg, sizeof(msg));
    printf("[fuxi-reset] sysctl bootloader: %s (rc=%d)\n", msg, rc);
    return rc ? EIO : 0;
}

static const char d_reboot_bootloader[] BDE_DC =
    "Reboot into fastboot via PMK8550 SDAM48 (1=mark+reset, 2=mark only)";
SYSCTL_PROC(_hw, OID_AUTO, unixnu_reboot_bootloader,
            CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            unixnu_reboot_bootloader, "I", d_reboot_bootloader);

// Platform sleep (FuxiSleep.cpp; its header lists the test stages) and the SoC's own sleep counters (FuxiSleepStats.cpp).
static int unixnu_sleep_int(struct sysctl_oid *oidp, struct sysctl_req *req, int (*control)(int, int)) {
    int value = control(0, 0);
    const int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    const int auth = unixnu_require_root(req);
    if (auth) return auth;
    switch (control(1, value)) {
    case 0: return 0;
    case -1: return ENOTSUP;
    case -2: return EINVAL;
    case -3: return EBUSY;
    case -4: return EAGAIN;    // the test stage before this one has not passed
    default: return EIO;
    }
}
static int unixnu_sleep_ack_control(int set, int value) {
    if (!set) return 0;
    return value == 1 ? fuxi_sleep_ack() : -2;
}
static int unixnu_sleep_auto SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    return &fuxi_sleep_auto_control ? unixnu_sleep_int(oidp, req, fuxi_sleep_auto_control) : ENOTSUP;
}
static int unixnu_sleep_after SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    return &fuxi_sleep_after_control ? unixnu_sleep_int(oidp, req, fuxi_sleep_after_control) : ENOTSUP;
}
static int unixnu_sleep_test SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    return &fuxi_sleep_test_control ? unixnu_sleep_int(oidp, req, fuxi_sleep_test_control) : ENOTSUP;
}
static int unixnu_sleep_modem_wake SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    return &fuxi_sleep_modem_wake_control ? unixnu_sleep_int(oidp, req, fuxi_sleep_modem_wake_control) : ENOTSUP;
}
static int unixnu_sleep_ack SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    return &fuxi_sleep_ack ? unixnu_sleep_int(oidp, req, unixnu_sleep_ack_control) : ENOTSUP;
}
static int unixnu_sleep_string(struct sysctl_req *req, int (*text)(char *, unsigned)) {
    char out[1280];
    out[0] = '\0';
    if (!req->oldptr) {
        req->oldidx = sizeof(out);
        return 0;
    }
    const int error = text(out, (unsigned)sizeof(out));
    return error ? error : SYSCTL_OUT(req, out, strlen(out) + 1);
}
static int unixnu_sleep_stat SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    return &fuxi_sleep_text ? unixnu_sleep_string(req, fuxi_sleep_text) : ENOTSUP;
}
static int unixnu_soc_sleep SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    return &fuxi_soc_sleep_text ? unixnu_sleep_string(req, fuxi_soc_sleep_text) : ENOTSUP;
}
static int unixnu_wifi_sleep_control(int set, int value) {
    if (!set) return (int)__atomic_load_n(&sheng_wifi_sleep_off_enabled, __ATOMIC_ACQUIRE);
    if (value < 0 || value > 2) return -2;
    __atomic_store_n(&sheng_wifi_sleep_off_enabled, (uint32_t)value, __ATOMIC_RELEASE);
    return 0;
}
static int unixnu_wifi_sleep_off SYSCTL_HANDLER_ARGS {
#pragma unused(arg1, arg2)
    return &sheng_wifi_sleep_off_enabled ? unixnu_sleep_int(oidp, req, unixnu_wifi_sleep_control) : ENOTSUP;
}
static const char d_wifi_sleep_off[] BDE_DC = "Wi-Fi across system sleep (0 stay associated, 1 radio off, 2 also MHI M3)";
SYSCTL_PROC(_kern, OID_AUTO, unixnu_wifi_sleep_off, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, unixnu_wifi_sleep_off, "I", d_wifi_sleep_off);
static const char d_sleep_auto[] BDE_DC = "Automatic system sleep (0 held awake, 1 iOS sleeps by itself)";
static const char d_sleep_after[] BDE_DC = "Seconds a sleep test lasts (5 to 20)";
static const char d_sleep_test[] BDE_DC = "Write a sleep test stage 1 to 6; read the last result";
static const char d_sleep_modem_wake[] BDE_DC = "The modem's doorbells end a system sleep (0 no, 1 yes)";
SYSCTL_PROC(_kern, OID_AUTO, unixnu_sleep_modem_wake, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, unixnu_sleep_modem_wake, "I", d_sleep_modem_wake);
static const char d_sleep_ack[] BDE_DC = "Write 1 within 180 s of a sleep test or the phone is reset";
static const char d_sleep_stat[] BDE_DC = "Platform sleep state";
static const char d_soc_sleep[] BDE_DC = "AOSS, CX, DDR and subsystem sleep counters";
SYSCTL_PROC(_kern, OID_AUTO, unixnu_sleep_auto, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, unixnu_sleep_auto, "I", d_sleep_auto);
SYSCTL_PROC(_kern, OID_AUTO, unixnu_sleep_after, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, unixnu_sleep_after, "I", d_sleep_after);
SYSCTL_PROC(_kern, OID_AUTO, unixnu_sleep_test, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, unixnu_sleep_test, "I", d_sleep_test);
SYSCTL_PROC(_kern, OID_AUTO, unixnu_sleep_ack, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0, unixnu_sleep_ack, "I", d_sleep_ack);
SYSCTL_PROC(_kern, OID_AUTO, unixnu_sleep_stat, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, unixnu_sleep_stat, "A", d_sleep_stat);
SYSCTL_PROC(_kern, OID_AUTO, unixnu_soc_sleep, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, unixnu_soc_sleep, "A", d_soc_sleep);

/* TMP_CAMDBG: temporary live camera MMIO/bisect debug sysctl (removed after bring-up) */
static int unixnu_fuxi_cam_dbg SYSCTL_HANDLER_ARGS {
#pragma unused(oidp, arg1, arg2)
    const int auth = unixnu_require_root(req);
    if (auth) return auth;
    if (!&qcom_camera_dbg_cmd) return ENOTSUP;
    char in[512];
    in[0] = '\0';
    if (req->newptr && req->newlen > 0) {
        size_t n = req->newlen;
        if (n >= sizeof(in)) n = sizeof(in) - 1;
        const int err = SYSCTL_IN(req, in, n);
        if (err) return err;
        in[n] = '\0';
    }
    char out[1536];
    out[0] = '\0';
    (void)qcom_camera_dbg_cmd(in, out, (uint32_t)sizeof(out));
    const size_t olen = strlen(out) + 1;
    if (!req->oldptr) {
        req->oldidx = olen;
        return 0;
    }
    const size_t copy = olen < req->oldlen ? olen : req->oldlen;
    return SYSCTL_OUT(req, out, copy);
}

static const char d_fuxi_cam_dbg[] BDE_DC =
    "TMP_CAMDBG live camera MMIO/PERF/bisect debug command";
SYSCTL_PROC(_hw, OID_AUTO, fuxi_cam_dbg,
            CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, 0,
            unixnu_fuxi_cam_dbg, "A", d_fuxi_cam_dbg);
