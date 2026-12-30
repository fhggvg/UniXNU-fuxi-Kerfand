# UniXNU fuxi

[English](README.md) | [简体中文](README_zh.md)

Part of [UniXNU](https://github.com/UniXNU/UniXNU). **Xiaomi 13 (`fuxi`, Qualcomm SM8550 / Snapdragon 8 Gen 2)** device repository, built on [UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common) and [uefi-fuxi](https://github.com/UniXNU/uefi-fuxi).

- **Target OS**: **iOS 27.0.1 (`24A446`, V57AP)**
- **Architecture**: 16 KiB CPU / 4 KiB GPU hybrid (`arm64e`), `NativeMetal` V2 (`Adreno 740`), locked 120 Hz DPU 9.0 UBWC 4.0 scanout, pure-kernel audio/haptics/camera/sensors/baseband, and `AppleAuthStore`.
- **Official Docs**: [UniXNU Documentation](https://unixnu.com/) · [Repository Spec](https://unixnu.com/contributing/repository) · [Device Repository Guide](https://unixnu.com/porting/device-repository) · [Agent Guide](AGENTS.md) · [Porting Record](porting.toml)

---

## Hardware Adaptation Status

Detailed component versions, host tests, and hardware verification evidence are tracked in [porting.toml](porting.toml) (`16 structured areas checked`).

| Subsystem | Status | Details |
| :--- | :---: | :--- |
| **SoC / CPU (`SM8550`)** | ✅ Working | 8-core `1+4+3` SMP (`3.187 GHz` Prime X3), 3-mode scheduler (`Power Save` / `Balanced` / `Performance`) + official Xiaomi skin-temp curve |
| **Memory (`LPDDR5X-8533`)** | ✅ Working | 12 GB RAM, mode-aware `MemBCM` tiering (Tier-0 idle / Tier-2 68.8 GB/s active), 16 KiB CPU + 4 KiB GPU hybrid |
| **GPU (`Adreno 740`)** | ✅ Working | `NativeMetal` V2 (`air-to-nir` + `ir3` + `pm4-a740`), WebGL2 / WebGPU 36/36, Metal 3, UBWC 4.0, `dp4acc` / FMA-tree / pure-ALU unroll IR3 optimizations |
| **Display (`Samsung E6 AMOLED`)** | ✅ Working | `QcomDsiDcsDisplay` + `GopFramebuffer` multi-layer DPU 9.0, locked 120 Hz (`vsync=120`), UBWC 4.0, LLCC `kSsppSysCache`, virtual canvas (`1125` / `1206`) |
| **Touch & HID (`FuxiFtsTouch`)** | ✅ Working | STMicroelectronics FTS touchscreen, Tap-to-Wake, hardware volume/power keys (`ShengHidInput`) |
| **Storage (`UFS 4.0`)** | ✅ Working | `ShengUfs` LUN 0 `userdata` (`12+256 GB`), Auto-Hibern8 `5 ms` (`~3.65 GB/s` Seq Read, `~2.76 GB/s` Seq Write) |
| **Wi-Fi (`WCN7850` / `Ath12kWifi`)** | ✅ Working | Pure-kernel `Ath12kWifi` with PCIe ASPM L1 low-power idle |
| **Bluetooth (`QcaBluetooth`)** | ✅ Working | Pure-kernel Qualcomm Bluetooth stack |
| **USB (`QcomDwc3`)** | ✅ Working | USB-C host/device, USB networking / SSH debugging, UVC virtual camera |
| **Audio & Haptics** | ✅ Working | Pure-kernel `NativeIOA2Audio` + `QcomCs35l41Audio` stereo speakers + `QcomPmicHaptics` |
| **Video Codec (`QcomIris`)** | ✅ Working | Hardware H.264 / HEVC decode & encode (`QCOM_IRIS_ENABLE_ENCODER=1`) |
| **Camera (`FuxiCamera`)** | ✅ Working | Pure-kernel `FuxiCamera` + `FuxiVirtualUvc` + `QcomPmicFlash` + `CMCapture` preview fixups |
| **Sensors (`QcomQshSensors`)** | ✅ Working | Accelerometer, gyroscope, magnetometer, ambient light, proximity |
| **Baseband (`SDX70`)** | ✅ Working | Pure-kernel `QcomSdx70Baseband` + `ModemProbe` + `CommCenter` physical-SIM fixups |
| **Power / Thermal / Battery** | ✅ Working | `ShengBattery` BMS telemetry, MiPPS fast charging, settled bright-screen idle `-24 mA` (`~103 mW`), Settings → Battery Health & Performance Settings UI |
| **Auth / APNs / Diagnostics** | ✅ Working | `AppleAuthStore` + `AppleKeyStoreState` + APNs P12 push, `panic-fastboot=1` auto-reset + 30 s Gunyah watchdog, `fuxi-selfcheck` |
| **Optical Fingerprint (FOD)** | 🚧 WIP | Samsung E6 MIPI DCS LHBM spotlight (`hw.unixnu_fod_lhbm`) & `AppleKeyStoreState` `BioUnlock` wired; Goodix optical QSEE sensor bring-up in progress |

---

## Build & Installation Guide

### Prerequisites

- **Host OS**: macOS 26 (Apple Silicon or Intel) with Xcode Command Line Tools, Python 3.11+, `ninja`, `meson`, Rust nightly (`1.98.0`), and `fastboot` (`android-platform-tools`).
- **Device**: Xiaomi 13 (`fuxi`, 12+256 GB) with unlocked bootloader.
- **Firmware**: Official Xiaomi 13 HyperOS 3 firmware (`OS3.0.309.0.WMCCNXM`) and iOS 27.0.1 (`24A446`, V57AP) IPSW.

### Option A: Automated Build via GitHub Actions (Recommended)

1. Trigger `.github/workflows/package.yml` on `macos-26` (`ram=12gb`).
   - Enable `root_image=true` on your **first** install to generate `userdata-root-sparse.img`.
   - Official HyperOS firmware inputs are extracted automatically according to `proprietary-files.txt`.
2. Download `boot.img` (and `userdata-root-sparse.img` for first-time setup) from the workflow artifacts.

### Option B: Local Build with `UniXNU` CLI

1. **Clone `UniXNU` and `UniXNU-fuxi` side by side**:
   ```sh
   git clone https://github.com/UniXNU/UniXNU.git
   git clone --recursive https://github.com/Kerfand/UniXNU-fuxi.git
   ```
2. **Configure local overrides** (optional, ignored by Git):
   ```sh
   cp UniXNU-fuxi/local.toml.example UniXNU-fuxi/local.toml
   # Edit UniXNU-fuxi/local.toml if you have local IPSW / firmware / driver checkouts
   ```
3. **Resolve configuration, fetch feeds, and verify repository record**:
   ```sh
   cd UniXNU
   DEVICE_DIR=../UniXNU-fuxi
   ./unixnu defconfig fuxi_defconfig -D "$DEVICE_DIR"
   ./unixnu fetch -D "$DEVICE_DIR"
   ./unixnu status --json -D "$DEVICE_DIR"
   ./unixnu tree -D "$DEVICE_DIR"
   python3 scripts/porting-record.py check --device "$DEVICE_DIR"
   ```
4. **Build kernel, drivers, `NativeAdrenoMetal.bundle`, and package `boot.img`**:
   - Follow the [UniXNU Build Guide](https://unixnu.com/building) or run the device packaging script under `UniXNU-fuxi/scripts/` to assemble `out/fuxi/ios-27.0.1-24A446-v57ap/fuxi/` and produce `boot.img`.
   - To rebuild only `arm64e` `NativeAdrenoMetal.bundle` incrementally:
     ```sh
     TREE=out/fuxi/ios-27.0.1-24A446-v57ap/fuxi/tree
     python3 scripts/build-native-metal-plugin.py \
       --target ios27 \
       --source "$DEVICE_DIR/drivers/NativeMetal" \
       --mesa-arm64e "$TREE/build/mesa-tu-ios27" \
       --mesa-host "$TREE/build/mesa-compiler-host" \
       --mesa-src "$TREE/.cache/mesa-work" \
       --work "$TREE/build/native-metal-v2-work-ios27" \
       --out "$TREE/build/native-metal-plugin-ios27/NativeAdrenoMetal.bundle" \
       --pagesize 16384 --no-seed-cache
     ```

### Flashing & Booting

1. **First-time install** (12+256 GB LUN 0 `userdata`, wipes Android userdata):
   ```sh
   fastboot flash userdata userdata-root-sparse.img
   fastboot reboot bootloader
   ```
2. **Temporary RAM boot (recommended for testing)**:
   ```sh
   fastboot boot boot.img
   ```

---

## Performance Settings & Useful Sysctls

- **Settings UI**: **Settings → General → Performance Settings** (`Power Save` / `Balanced` / `Performance` + `Extreme Thermal` / `Extreme Performance` toggles) and **Settings → Battery → Battery Health & Charging**.
- **Runtime CLI (`root` SSH)**:
  ```sh
  sysctl -w kern.fuxi_power_mode=0      # 0=Balanced, 1=Power Save, 2=Performance
  sysctl -w kern.fuxi_extreme_thermal=1 # Optional extreme thermal ceiling
  sysctl -w kern.fuxi_extreme_perf=1    # Optional extreme GPU/CPU floor
  sysctl hw.unixnu_panic_fastboot       # 3 (0x3) = panic & watchdog auto-fastboot active
  ```

---

## Changelog

### 2026-12-30
- **Adreno 740 `ir3` / `air-to-nir` Compiler & Codegen Optimization (`NativeMetal` `fuxi/perf-ultimate` `07af2cb` + `UniXNU/patches/mesa/ir3-fuxi-tight-sy-icache-fastopt.patch`)**:
  - **Mesa `ir3` Backend (`ir3_sched.c`, `ir3_nir.c`, `ir3_nir.h`, `ir3_shader.c`, `ir3_context.c`)**: Implemented real `_Thread_local` `ir3_sched_set_tight_sy_cap` (raising high-pressure blur shaders such as `narrow_blur_27_frag_lpf` from `fr=16, W128×6` to `fr=12, W128×8`, +33% waves), real `ir3_nir_cap_icache_loop_unroll` (preventing SFU/large loop I-cache & compile explosions), `ir3_shader_set_skip_binning` + zero-copy `ir3_shader_set_single_variant`, control-flow/var/imul fast-paths in `ir3_optimize_loop` / `ir3_nir_lower_variant`, and lightweight post-`ir3_nir_lower_imul` cleanup without unfusing/re-fusing all float FMAs.
  - **`air-to-nir` Frontend & IR3 Codegen (`bitcode_reader.{hpp,cpp}`, `air_to_nir.cpp`, `air_to_nir_cabi.cpp`, `ir3_pipeline.cpp`)**: Added fast 64-bit `BitReader::read()` + lazy `parse_air_bitcode_for_entry()`, bit-exact packed 4×INT8 dot-product lowering (including factored distributive pairs) to native Adreno 740 `dp4acc.mixed.low` + 4-lane parallel `dp4acc` reassociation (`opt_reassociate_dp4acc_chains`, eliminating all `(nop2)` stalls), 4-way FMA/unfused `fadd(fmul)` reduction tree splitting (`opt_reassociate_fma_reduction_chains`), loop-invariant affine/rotation matrix hoisting (`reassociate_loop_invariant_affine_combos`), pure-ALU 4×/2× partial unrolling + nested constant affine folding, IEEE-754 FP32 `tanh`/GELU identity folding, lazy retry-clone consolidation, `apply_gfx_const_partition(128/384)` on `ir3_nosalu` / `ir3_nosalu_safe` (fixing PR #134 VS/FS linkage), and bumped the `.nmir3` cache tag to `air-to-nir-v40`.
  - **Verified on Host Adreno 740 (`0x43050a01`) Mesa IR3 & `arm64e` iOS 27 Cross-Build (0 spills, 0 new unit-test regressions)**: `bench_pso_compile_fs` **`34.60 ms → 3.50 ms` (9.9× faster compile, `1049 → 95 instr`)**, `bench_int8_dp4a_cs` **4× hardware `dp4acc.mixed.low` + 4× unroll + 0 `(nop2)` stalls + `W128×12 → W128×16` (~6×–8× throughput)**, `bench_fp16_gemm_cs` **12/15 `(nop1)` stalls eliminated**, `bench_raymarch_3d_fs` **all 11 rotation matrix ops hoisted out of 64-step loop**, `bench_wgpu_fma_cs` **4× unroll + 3/4 `cov` eliminated**, `bench_fractal_fp32_fs` **2× unroll overlapping SFU & ALU**, `bench_attn_gelu_cs` **`426 → 387 instr`**, and 134 real Apple system shaders **`823.77 ms → 621.70 ms` (1.33× faster)**; `arm64e` `NativeAdrenoMetal.bundle` passed PAC audit and strict 16 KiB codesign (`CDHash=9116f26344c175ecc70d67db4105179c82a60c25`).

### 2026-12-28
- **Panic/Hang Auto-Fastboot, `UniXNU-sheng` Multi-Layer DPU Merge, Samsung E6 Optical FOD LHBM Spotlight & `AppleKeyStoreState` BioUnlock (`BootResetCore.h`, `BootReset.c`, `BootLog.c`, `BootDiagExport.c`, `KeyStoreProbe.cpp`, `GopFramebuffer` `9c23b50`, `QcomDsiDcsDisplay`, `AppleKeyStoreState` `25b0619`)**:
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
