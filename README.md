# UniXNU fuxi

Part of [UniXNU](https://github.com/UniXNU/UniXNU). Xiaomi 13 (`fuxi`, SM8550), built on [UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common) and [uefi-fuxi](https://github.com/UniXNU/uefi-fuxi).

Target: **iOS 27.0.1 (`24A446`, V57AP)** — 16 KiB CPU / 4 KiB GPU hybrid, `NativeMetal`, locked 120 Hz DPU 9.0 UBWC 4.0 scanout, pure-kernel audio/haptics/camera/sensors/baseband, and `AppleAuthStore`.

## Build & Boot

1. Run `.github/workflows/package.yml` (`macos-26`, `ram=12gb`; optional `root_image=true` for first-time `userdata-root-sparse.img` generation). Official HyperOS firmware inputs are extracted automatically.
2. First install (12+256 GB LUN 0 `userdata`):
   ```sh
   fastboot flash userdata userdata-root-sparse.img
   fastboot reboot bootloader
   ```
3. Boot:
   ```sh
   fastboot boot boot.img
   ```

Subsystem status and hardware verification records are maintained in [porting.toml](porting.toml).
rt.c`, `KeyStoreProbe.cpp`, `GopFramebuffer` `9c23b50`, `QcomDsiDcsDisplay`, `AppleKeyStoreState` `25b0619`)**:
  - **Panic & Hang Auto-Reset to Fastboot**: Enabled `panic-fastboot=1` by default (overridable via `panic-fastboot=0`): `EARLY_BOOT` pre-marks PMK8550 SPMI v7 `SDAM48=0x02`, hooks `PE_halt_restart` so any kernel panic flushes UFS panic logs and immediately issues `PSCI_SYSTEM_RESET` straight into fastboot, and arms the 30 s Gunyah hypervisor hardware watchdog (pinged every 10 s, suspended/resumed cleanly across sleep) so hard hangs also auto-reset into fastboot; normal `kPERestartCPU`/`kPEHaltCPU` clears `SDAM48` via `br_clear_bootloader()`. Exported status bitmask via `hw.unixnu_panic_fastboot` (verified `3 = 0x3` on device).
  - **Multi-Layer DPU Merge from `UniXNU-sheng`**: Merged `GopFramebuffer` `origin/main` (`9c23b50`, including `feat/sheng-dpu4-latest`, PR #32 PM standby lock-DAG + off-gate `wait_awake()` serialization + `NativeGOPPresenter` copy protection, and PR #33 no-HW-rotation + standby sleep swap) while preserving `fuxi-canvas=1125|1206` virtual canvas scaling (all 4 host test suites + 22 PM standby scenarios passing).
  - **Xiaomi 13 Optical Fingerprint Spotlight (LHBM) & BioUnlock Foundation**: Implemented official Samsung E6 (`dsi_m3_38_0c_0a_dsc_cmd`) MIPI DCS Local HBM spotlight control (`qcom_e6_set_lhbm` / `qcom_dsi_backlight_set_lhbm`, exposed via root sysctl `hw.unixnu_fod_lhbm`: `0=off, 1=white-1000nit, 2=green-500nit, 3=hbm-fod`, auto-restoring saved DBV & dimming; 21 host suites passing and verified live on device) and updated `AppleKeyStoreState` to `25b0619` (PR #13 `BioUnlock` + per-user keybag state) with `KeyStoreProbe.cpp` hooks.
- **Ultimate Benchmark / CPU / GPU / DPU Scheduling, `GpuPowerProbe` Wake-Clock Fix & 3-Mode Performance Settings Sync (`ThermalPolicy.h`, `CpuFreqProbe.cpp`, `GpuDcvsPolicy.h`, `GpuPowerProbe.cpp`, `NativeMetal` `fuxi/perf-ultimate`, `QcomDpu9FuxiScanout.cpp`)**:
  - Rebased `NativeMetal` onto `UniXNU/NativeMetal` `origin/main` (including `fuxi/ycbcr-csc-turnip`, PR #138 A740 VSC GMEM, PR #140, PR #144 direct GPU ring IB1 / O(1) `batch_builder` / RO GlobalAddr `ACCESS_CAN_REORDER` / fast static-init prologue, and PR #145 `_hasIosurfaceBacking` fastpath) with all fuxi perf/WebGPU fixes, ported `metal-plan` O(1) pass-hoist first-slot indexing & narrowed Clean-state cache maintenance (50/50 Rust tests passing), fixed Fragment `ir3_nosalu` routing, prioritized prebuilt `/System/Library/Extensions/msl-modules`, added bounded in-memory `NMV2AirMemCache` (512 entries / 16 MiB) + `NMV2MslMemCache` parsed `NMV2Library` shallow-copy reuse, and raised client `_pipelineCache` from 128 to 256.
  - Fixed a hidden `GpuPowerProbe.cpp` screen-off/wake desync bug where `fuxi_gpu_display_power(false)` → `sheng_gpu_sleep_quiesce()` voted GMU to L1 (220 MHz) without updating `gpuDcvsLoop()`'s local `cur`, leaving `extreme_perf=1` stuck at 220 MHz after wake; also gated `extreme_perf` L8 floor off while `panelOff` is true to eliminate screen-off power draw.
  - Synced 3-mode Performance Settings (`Power Save` / `Balanced` / `Performance`) with mode-aware LPDDR5X `MemBCM` tiering (`sheng_cpufreq_mem_tier_ex` fixing 1T Gold memory starvation while preserving Tier-0 idle), 3-mode `fastRampBusy` / `boostBusyMin` / Prime X3 3.187 GHz burst ceiling under Xiaomi official skin-temp protection, and 3-mode GPU DCVS active/idle floors.
  - Preserved bootloader `VIG_0` LLCC `kSsppSysCache` configuration across all active DPU 9.0 SSPP pipes in `QcomDpu9FuxiScanout.cpp` (14/14 DPU host suites passing).
  - Hardware verified on Xiaomi 13 (`fuxi`, SM8550, Safari `UniXNU-Bench`): Overall **`6,861 → 10,229` (+49.1%)**, CPU 1T/NT **`2,391/7,122 → 2,429/7,738`** (99% sustained), Memory **`3,986 (170.8 ns) → 4,536 (138.7 ns)`**, GPU **`18,672 → 60,828` (+226%)**, `16-Shader PSO Compile` **`1,173 (81.0 ms/PSO) → 12,773 (7.44 ms/PSO)` (10.9×)**.
- **APNs `apsd` P12 Push Restoration (`patches/apple-auth-store/fuxi-prefs.patch`)**:
  - Merged `backup/pre-upstream-4k` APNs fixes into `AppleAuthStoreCompat.mm`: added metaclass (`+`) fallback hooks for all 4 `APSIdentityUtilities` methods (`baaPushIdentityEnabled`, `useMultiIdentityProvider`, `deviceIdentitySupported`, `albertIdentitySupported`), restored all 5 P12/pass search paths (`/private/var/db/unixnu-auth`, `/usr/lib`, `/private/var/ngpu/fp-engines`, `/private/var/hakios_sapd`, `/private/var/mobile/Library/ApplePushService`), and relaxed `0644`/`0640` stat checks so imported P12 identities load cleanly in `apsd`.
- **Xiaomi Official Battery Health in Settings → Battery → Battery Health & Charging (`package/jb/FuxiDisplayWake.m`)**:
  - Wired Xiaomi 13 HyperOS 3 (`com.miui.securitycenter.apk`) official battery health logic into **Settings → Battery → Battery Health & Charging** via `libfuxi-display-wake.dylib` using live `IOKit` `AppleSmartBattery` BMS telemetry (`FullChargeCapacity / DesignCapacity`, 4-tier health/temperature status, and `SpringBoard` per-day `IsCharging` rising-edge counter).
- **iOS Settings → General → Performance Settings UI & Official 3-Mode Thermal/Scheduler (`package/jb/FuxiDisplayWake.m`, `package/{ThermalPolicy.h,GpuDcvsPolicy.h,CpuFreqProbe.cpp,GpuPowerProbe.cpp,BootDiagExport.c}`)**:
  - Injected **Performance Settings** into **Settings → General** with a 3-stop pill slider (`kern.fuxi_power_mode`: `1 / 0 / 2`) and `Extreme Thermal` / `Extreme Performance` toggles, backed by the decrypted Xiaomi 13 HyperOS 3 (`OS3.0.309.0`) `thermal-normal.conf` virtual-skin curve (`±5 °C` per mode).
- **Zero-Performance-Loss Power Optimization (`package/BootWatchdogPolicy.c`, `package/CpuFreqProbe.cpp`)**:
  - Tuned UFS 4.0 Auto-Hibern8 to `5 ms` (`native-ufs-ah8=5`), gated unused daemons (`intelligenceflowd`, `cameracaptured` when `cam=0`), and tightened idle step-down holds, cutting settled bright-screen idle net battery draw from **`-1,985 mA / -8,416 mW` (`44.9 °C`)** to **`-24 mA / -102.6 mW` (`32.9 °C`)** with zero benchmark regression.
