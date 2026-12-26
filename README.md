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

### 2026-12-26
- **Upstream sync (`UniXNU/UniXNU-fuxi@a6a2197`)**:
  - Merged all upstream 16 KiB CPU / 4 KiB GPU hybrid, `NativeMetal`, `Adreno740`, `QcomDsiDcsDisplay`, `FuxiCamera`, `QcomSdx70Baseband` (#24), `AppleAuthStore` (#10), `QcomDwc3`, `Ath12kWifi`, `QcaBluetooth`, and `uefi-fuxi` updates.
- **Baseband, SIM & Cellular Network fixes**:
  - `board.toml`: Added V57AP `CommCenter` `text_fixups` (`CommCenter,1792224` & `CommCenter,911e44`) to bypass absent eSIM/eUICC `22CellularPlanController` on physical-SIM-only `fuxi`, preventing SpringBoard `copyMobileEquipmentInfo:` and Settings → Cellular `getDeviceInfo:` hangs (supports both SIM-present 4G/5G cellular data and no-SIM boot).
  - Companion baseband fixes pushed to [Kerfand/QcomSdx70Baseband](https://github.com/Kerfand/QcomSdx70Baseband) (`1fbe43a`: reply `QMI_ERR_NO_EFFECT (0x4a)` on NAS rebind to stop `ATCS_TIMEOUT` reset loops and rate-limit `NAS 0x33` refresh).
- **Zero-power-increase CPU & GPU optimizations (SM8550 / Adreno 740)**:
  - **GPU (`NativeMetal` V2, upstream PR `UniXNU/NativeMetal#134`)**: Routed FMA-heavy Adreno 740/750 compute shaders to VALU (`ir3_nosalu`) to avoid SALU (`r48..r55`) thrashing on `mad.f32`/`mad.f16` — `GPU FP32 Compute` `563.8 → 1,066.2 GFLOPS` (**+89.1%**), `GPU FP16 Compute` `497.9 → 2,181.7 GFLOPS` (**+338.2% / 4.38×**), total compute time/energy **-55.4%**.
  - **CPU (upstream PR `UniXNU/UniXNU-fuxi#112`)**: Stripped XNU `DEVELOPMENT` sanitizer/debug overhead (`patches/xnu/fuxi-perf-strip-dev-overhead.patch`), enabled `edge-pe-spill=1` in `package/BootWatchdogPolicy.c`, allowed `BASEPRI_DEFAULT` user threads onto idle Prime X3 (CPU 7), and kept `BG` and non-backed-up `UT` background tasks globally on A510 (`VDD_APC0`) to reduce power (`FP32 8T +25.3%~38.3%`, `FP64 8T +13.7%~27.2%`, `GEMM 1T +10.6% / 8T peak +19.3%`, `L3 latency -16.8%`).
- **Camera (Titan 780 / `FuxiCamera@5d050df`)**:
  - Staged official signed `CAMERA_ICP.mbn` (`PAS_ID=0x21`) into `gpuaddon` and verified clean ICP boot (`irc=0 gp3=1 sys=1 icp=1`, zero SMMU faults), live IMX800 CSID0 streaming, and hardware 3A stats (`AEC_BE`/`AWB_BG`/`RS16`) writes; continuing IFE0 post-Demosaic bringup.
