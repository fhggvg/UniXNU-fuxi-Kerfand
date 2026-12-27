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

## Changelog

### 2026-12-27
- **CPU / Memory / GPU Benchmark Optimization (>30% CPU & >35% GPU) & `UniXNU-Bench` Full GPU Effects Compatibility**:
  - **CPU & LPDDR5X-8533 (`package/CpuFreqProbe.cpp`, `package/ThermalPolicy.h`)**: Tuned `sheng_cpufreq_mem_tier()` to engage full LPDDR5X-8533 (`tier 2`, 68.8 GB/s + ACV perfmode) earlier on 1T/MT compute & memory bursts (and under heavy offscreen compute while keeping idle panel-off at `tier 0`), and lowered CPU `effMax` jump (`600`) and turbo `boostBusyMin` (`650/750`) thresholds — verified on Xiaomi 13 (`fuxi-bench`): `INT32 1T/8T +55.8%/+50.2%`, `FP32 1T/8T +51.6%/+60.4%`, `NEON 1T/8T +53.1%/+39.1%`, `GEMM 8T +31.3%`, `zlib Decompress 8T +81.9%`, `Memory Triad BW 1T/8T +103.2%/+57.0%`, `L1/L2/L3/DRAM latency -33.6%/-39.8%/-29.8%/-52.6%`.
  - **GPU DCVS & NativeMetal V2 (`package/GpuDcvsPolicy.h`, `NativeMetal` `air_to_nir_cabi.cpp` & `pm4-a740/emitter.cpp`)**: Preserved 220 MHz idle floor on `panel_off` while removing the 348 MHz cap during active offscreen GPU workloads (`gpu_dcvs_policy_host` PASS); extended Adreno 740/750 VALU (`ir3_nosalu`) routing to loop-based FMA compute kernels and ALU-heavy fragment shaders; enabled default Adreno 740 on-chip GMEM promotion for multi-draw (`>= 12`) non-linear tiled/UBWC render passes — verified on Xiaomi 13: `GPU FP32 +89.3% (1,066.1 GFLOPS)`, `GPU FP16 +338.0% (2,180.1 GFLOPS)`, `1080P/1440P Offscreen +33.2%/+31.5%`, `UniXNU-Bench` native GPU composite `3,335 → 5,274 (+58.1%)`, `IOSurface Blit 16.5 → 30.5 GB/s (+84.8%)`, and **11 / 11** `UniXNU-Bench` GPU effects (including `CoreImage CIGaussianBlur`, 3D SDF raymarching, 150K-triangle depth-tested mesh, trilinear mipmap overdraw, 256-iter burn-in, and 112-step soft-shadow + AO) verified PASS.
- **MiPPS 67W Fast Charging (Mac/PC USB-safe)**:
  - Updated `package/ShengChargeAuth.c` to allow `SET_UOR(DFP)` on both PPS APDO and `>5V` Fixed PDOs, and updated `package/ShengBattery.cpp` (`observeCable()`) to exclude USB hosts (`SDP=1` / `CDP=3`) so Mac/PC USB-C & SSH connections never drop.
- **Compass (`IOHIDEventService`) & Wake Sysctls**:
  - Added `IOHIDEvent::vendorDefinedEvent` binding (`0xfffffe000a0e61dc`) in `scripts/hid-event-service-24A446-v57ap.json` and wired `package/HidInputProbe.cpp` + `QcomQshCompassHidService` (`0xff0c/8` & `0xff0c/4`), verified live on Xiaomi 13.
  - Exported `kern.fuxi_ttw` and `kern.fuxi_rtw` (`CTLFLAG_ANYBODY`) in `package/BootDiagExport.c`.
- **Status Bar & `1125×2436` Virtual Canvas DPI (DPU 9.0 QSEED4)**:
  - Restored `"artwork-device-subtype" = 2436` in `board.toml` and `os-profiles/ios-27.0.1-24A446-v57ap/profile.toml`, enabled `fuxi-canvas=1125` (`dot-pitch=431 ppi`, DPU 9.0 QSEED4 hardware scaling to physical `1080×2400`), and relaxed virtual-canvas checks in `package/LegacyDisplayProbe.cpp`.
- **Boot Self-Check Tool (`fuxi-selfcheck`)**:
  - Added `package/fuxi-selfcheck.m` and `package/org.unixnu.fuxi-selfcheck.plist` to verify shader cache integrity (auto-skipping warmup when intact) plus CPU, GPU, RAM bandwidth (`16.6 GB/s`), UFS sequential read/write (`1.17 / 1.23 GB/s`), GPS, baseband, touch, buttons, audio/mic, sensors, display, and backlight (verified 13/13 PASS in `0.14 s` on hardware).
- **Apple ID (`AppleAuthStore`)**:
  - Aligned `drivers/AppleAuthStore` to clean upstream `UniXNU/AppleAuthStore@6721554`.

### 2026-12-26
- **Upstream sync (`UniXNU/UniXNU-fuxi@a6a2197`)**:
  - Merged all upstream 16 KiB CPU / 4 KiB GPU hybrid, `NativeMetal`, `Adreno740`, `QcomDsiDcsDisplay`, `FuxiCamera`, `QcomSdx70Baseband` (#24), `AppleAuthStore` (#10), `QcomDwc3`, `Ath12kWifi`, `QcaBluetooth`, and `uefi-fuxi` updates.
- **Baseband, SIM & Cellular Network fixes**:
  - `board.toml`: Added V57AP `CommCenter` `text_fixups` (`CommCenter,1792224` & `CommCenter,911e44`) to bypass absent eSIM/eUICC `22CellularPlanController` on physical-SIM-only `fuxi`, preventing SpringBoard `copyMobileEquipmentInfo:` and Settings → Cellular `getDeviceInfo:` hangs (supports both SIM-present 4G/5G cellular data and no-SIM boot).
  - Companion baseband fixes pushed to [Kerfand/QcomSdx70Baseband](https://github.com/Kerfand/QcomSdx70Baseband) (`1fbe43a`: reply `QMI_ERR_NO_EFFECT (0x4a)` on NAS rebind to stop `ATCS_TIMEOUT` reset loops and rate-limit `NAS 0x33` refresh).
- **Zero-power-increase CPU & GPU optimizations (SM8550 / Adreno 740)**:
  - **GPU (`NativeMetal` V2, upstream PR `UniXNU/NativeMetal#134`)**: Routed FMA-heavy Adreno 740/750 compute shaders to VALU (`ir3_nosalu`) to avoid SALU (`r48..r55`) thrashing on `mad.f32`/`mad.f16` — `GPU FP32 Compute` `563.8 → 1,066.2 GFLOPS` (**+89.1%**), `GPU FP16 Compute` `497.9 → 2,181.7 GFLOPS` (**+338.2% / 4.38×**), total compute time/energy **-55.4%**.
  - **CPU (upstream PR `UniXNU/UniXNU-fuxi#112`)**: Stripped XNU `DEVELOPMENT` sanitizer/debug overhead (`patches/xnu/fuxi-perf-strip-dev-overhead.patch`), enabled `edge-pe-spill=1` in `package/BootWatchdogPolicy.c`, allowed `BASEPRI_DEFAULT` user threads onto idle Prime X3 (CPU 7), and kept `BG` and non-backed-up `UT` background tasks globally on A510 (`VDD_APC0`) to reduce power (`FP32 8T +25.3%~38.3%`, `FP64 8T +13.7%~27.2%`, `GEMM 1T +10.6% / 8T peak +19.3%`, `L3 latency -16.8%`).
- **Camera (Titan 780 / `FuxiCamera@b7038c9`)**:
  - Staged official signed `CAMERA_ICP.mbn` (`PAS_ID=0x21`) into `gpuaddon` and verified clean ICP boot (`irc=0 gp3=1 sys=1 icp=1`, zero SMMU faults), live IMX800 CSID0 streaming, and hardware 3A stats (`AEC_BE`/`AWB_BG`/`RS16`) writes; synced `FuxiCamera` to upstream `b7038c9` (PR #62–#67).
