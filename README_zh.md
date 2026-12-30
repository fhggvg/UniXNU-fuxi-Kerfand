# UniXNU fuxi

[English](README.md) | [简体中文](README_zh.md)

[UniXNU](https://github.com/UniXNU/UniXNU) 项目成员仓库，面向 **小米 13（`fuxi`，高通 SM8550 / 骁龙 8 Gen 2）**，基于 [UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common) 与 [uefi-fuxi](https://github.com/UniXNU/uefi-fuxi) 构建。

- **目标系统**：**iOS 27.0.1（`24A446`，V57AP）**
- **核心架构**：16 KiB CPU / 4 KiB GPU 混合页（`arm64e`）、`NativeMetal` V2（`Adreno 740`）、锁定 120 Hz DPU 9.0 UBWC 4.0 扫描输出、纯内核音频/马达/相机/传感器/基带驱动，以及 `AppleAuthStore`。
- **官方文档**：[UniXNU 官方文档](https://unixnu.com/zh/) · [仓库规范](https://unixnu.com/zh/contributing/repository) · [设备仓库指南](https://unixnu.com/zh/porting/device-repository) · [Agent 指南](AGENTS.md) · [移植记录](porting.toml)

---

## 硬件适配状态

各组件源码版本、主机单测与实机验证证据均记录在 [porting.toml](porting.toml) 中（已通过 `porting-record.py check` 全部 16 项结构化区域检查）。

| 子系统 | 状态 | 说明 |
| :--- | :---: | :--- |
| **SoC / CPU（`SM8550`）** | ✅ 正常 | 8 核 `1+4+3` SMP（超大核 X3 最高 `3.187 GHz`），3 档性能调度（`省电` / `均衡` / `性能`）+ 小米官方虚拟壳温曲线 |
| **内存（`LPDDR5X-8533`）** | ✅ 正常 | 12 GB 内存，按模式分档 `MemBCM` 带宽调节（空闲 Tier-0 / 负载 Tier-2 68.8 GB/s），16 KiB CPU + 4 KiB GPU 混合页 |
| **GPU（`Adreno 740`）** | ✅ 正常 | `NativeMetal` V2（`air-to-nir` + `ir3` + `pm4-a740`），WebGL2 / WebGPU 36/36，Metal 3，UBWC 4.0，已集成 `dp4acc` / FMA 归约树 / 纯 ALU 展开等 IR3 优化 |
| **显示（`三星 E6 AMOLED`）** | ✅ 正常 | `QcomDsiDcsDisplay` + `GopFramebuffer` 多层 DPU 9.0，锁定 120 Hz（`vsync=120`），UBWC 4.0，LLCC `kSsppSysCache`，虚拟画布（`1125` / `1206`） |
| **触控与按键（`FuxiFtsTouch`）** | ✅ 正常 | 意法半导体 FTS 触控、轻点唤醒（Tap-to-Wake）、音量键与电源键（`ShengHidInput`） |
| **存储（`UFS 4.0`）** | ✅ 正常 | `ShengUfs` LUN 0 `userdata`（`12+256 GB`），Auto-Hibern8 `5 ms`（顺序读 `~3.65 GB/s`、顺序写 `~2.76 GB/s`） |
| **Wi-Fi（`WCN7850` / `Ath12kWifi`）** | ✅ 正常 | 纯内核 `Ath12kWifi`，支持 PCIe ASPM L1 低功耗休眠 |
| **蓝牙（`QcaBluetooth`）** | ✅ 正常 | 纯内核高通蓝牙协议栈 |
| **USB（`QcomDwc3`）** | ✅ 正常 | USB-C 主/从模式、USB 网卡 / SSH 调试、UVC 虚拟摄像头 |
| **音频与振动马达** | ✅ 正常 | 纯内核 `NativeIOA2Audio` + `QcomCs35l41Audio` 双扬声器 + `QcomPmicHaptics` |
| **视频硬解/硬编（`QcomIris`）** | ✅ 正常 | H.264 / HEVC 硬件编解码（`QCOM_IRIS_ENABLE_ENCODER=1`） |
| **相机（`FuxiCamera`）** | ✅ 正常 | 纯内核 `FuxiCamera` + `FuxiVirtualUvc` + `QcomPmicFlash` + `CMCapture` 双摄预览修复 |
| **传感器（`QcomQshSensors`）** | ✅ 正常 | 加速度计、陀螺仪、磁力计、环境光、距离传感器 |
| **基带（`SDX70`）** | ✅ 正常 | 纯内核 `QcomSdx70Baseband` + `ModemProbe` + `CommCenter` 实体卡无 eSIM 修复 |
| **电源 / 温控 / 电池** | ✅ 正常 | `ShengBattery` BMS 遥测、MiPPS 快充、亮屏静置功耗 `-24 mA`（`~103 mW`），支持 设置 → 电池健康与充电 / 性能设置 UI |
| **认证 / 推送 / 诊断** | ✅ 正常 | `AppleAuthStore` + `AppleKeyStoreState` + APNs P12 推送，`panic-fastboot=1` 崩溃与 30 s 看门狗卡死自动进 Fastboot，`fuxi-selfcheck` |
| **光学屏下指纹（FOD）** | 🚧 适配中 | 已实现三星 E6 MIPI DCS 局部高亮打光（`hw.unixnu_fod_lhbm`）与 `AppleKeyStoreState` `BioUnlock` 接入；汇顶光学传感器 QSEE 实机联调中 |

---

## 编译与刷机教程

### 环境准备

- **主机环境**：macOS 26（Apple Silicon 或 Intel），已安装 Xcode Command Line Tools、Python 3.11+、`ninja`、`meson`、Rust nightly（`1.98.0`）以及 `fastboot`（`android-platform-tools`）。
- **设备要求**：已解锁 Bootloader 的小米 13（`fuxi`，12+256 GB）。
- **固件准备**：小米 13 官方 HyperOS 3 线刷包（`OS3.0.309.0.WMCCNXM`）以及 iOS 27.0.1（`24A446`，V57AP）IPSW。

### 方式一：通过 GitHub Actions 自动构建（推荐）

1. 在仓库 Actions 页面手动运行 `.github/workflows/package.yml`（`macos-26`，`ram=12gb`）。
   - **首次安装**请勾选 `root_image=true` 以生成 `userdata-root-sparse.img`。
   - 官方 HyperOS 固件依赖会按 `proprietary-files.txt` 自动提取。
2. 在构建产物中下载 `boot.img`（首次刷入还需下载 `userdata-root-sparse.img`）。

### 方式二：本地使用 `UniXNU` CLI 编译

1. **并列克隆 `UniXNU` 主仓库与 `UniXNU-fuxi` 设备仓库**：
   ```sh
   git clone https://github.com/UniXNU/UniXNU.git
   git clone --recursive https://github.com/Kerfand/UniXNU-fuxi.git
   ```
2. **配置本机覆盖路径**（可选，`local.toml` 已被 Git 忽略）：
   ```sh
   cp UniXNU-fuxi/local.toml.example UniXNU-fuxi/local.toml
   # 如有本地 IPSW / 固件 / 驱动目录，可编辑 UniXNU-fuxi/local.toml 填写路径
   ```
3. **解析配置、拉取依赖并验证移植记录**：
   ```sh
   cd UniXNU
   DEVICE_DIR=../UniXNU-fuxi
   ./unixnu defconfig fuxi_defconfig -D "$DEVICE_DIR"
   ./unixnu fetch -D "$DEVICE_DIR"
   ./unixnu status --json -D "$DEVICE_DIR"
   ./unixnu tree -D "$DEVICE_DIR"
   python3 scripts/porting-record.py check --device "$DEVICE_DIR"
   ```
4. **编译内核、驱动、`NativeAdrenoMetal.bundle` 并打包 `boot.img`**：
   - 参考 [UniXNU 构建指南](https://unixnu.com/zh/building) 或运行 `UniXNU-fuxi/scripts/` 下的设备打包脚本，在 `out/fuxi/ios-27.0.1-24A446-v57ap/fuxi/` 生成完整产物及 `boot.img`。
   - 若仅需增量重编 `arm64e` 版 `NativeAdrenoMetal.bundle`：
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

### 刷入与启动

1. **首次安装**（12+256 GB LUN 0 `userdata`，注意会清空原 Android 数据分区）：
   ```sh
   fastboot flash userdata userdata-root-sparse.img
   fastboot reboot bootloader
   ```
2. **临时从 RAM 启动测试（推荐）**：
   ```sh
   fastboot boot boot.img
   ```

---

## 性能设置与常用调试指令

- **系统设置界面**：**设置 → 通用 → 性能设置**（支持 `省电` / `均衡` / `性能` 三档切换及 `极限温控` / `极限性能` 开关）以及 **设置 → 电池 → 电池健康与充电**。
- **SSH 命令行实时切换（`root` 权限）**：
  ```sh
  sysctl -w kern.fuxi_power_mode=0      # 0=均衡, 1=省电, 2=性能
  sysctl -w kern.fuxi_extreme_thermal=1 # 可选：开启极限温控
  sysctl -w kern.fuxi_extreme_perf=1    # 可选：开启极限性能
  sysctl hw.unixnu_panic_fastboot       # 3 (0x3) 表示崩溃与卡死自动进 Fastboot 已就绪
  ```

---

## 更新日志

### 2026-12-30
- **Adreno 740 `ir3` / `air-to-nir` 编译器与代码生成深度优化（`NativeMetal` `fuxi/perf-ultimate` `07af2cb` + `UniXNU/patches/mesa/ir3-fuxi-tight-sy-icache-fastopt.patch`）**：
  - **Mesa `ir3` 后端（`ir3_sched.c`、`ir3_nir.c`、`ir3_nir.h`、`ir3_shader.c`、`ir3_context.c`）**：实现 `_Thread_local` `ir3_sched_set_tight_sy_cap`（将高寄存器压力模糊着色器如 `narrow_blur_27_frag_lpf` 从 `fr=16, W128×6` 提升至 `fr=12, W128×8`，+33% Waves）、`ir3_nir_cap_icache_loop_unroll`（防止 SFU/超大循环过度展开导致 I-cache 与编译爆炸）、`ir3_shader_set_skip_binning` + 零拷贝 `ir3_shader_set_single_variant`、`ir3_optimize_loop` / `ir3_nir_lower_variant` 快速路径，以及轻量 `ir3_nir_lower_imul` 后清理（避免全着色器 FMA 拆开再重融合）。
  - **`air-to-nir` 前端与 IR3 代码生成（`bitcode_reader.{hpp,cpp}`、`air_to_nir.cpp`、`air_to_nir_cabi.cpp`、`ir3_pipeline.cpp`）**：新增 64-bit 快速 `BitReader::read()` + 延迟解码 `parse_air_bitcode_for_entry()`；比特精确将打包 4×INT8 点积（含分配律因式分解）降为 Adreno 740 硬件 `dp4acc.mixed.low` 并拆分 4 路并行累加器消除全部 `(nop2)` 停顿；将长串行 FP16/FP32 FMA 与未融合 `fadd(fmul)` 归约链拆为 4 路交错累加器消除 cat3 `(nop1)` 停顿；将循环不变仿射/旋转矩阵彻底提出循环；支持纯 ALU 4×/2× 展开与嵌套常量仿射折叠；FP32 `air.tanh.*` 采用 IEEE-754 `2/(1+exp(-2x))-1` 恒等式精简 GELU；补齐 `ir3_nosalu` / `ir3_nosalu_safe` 128/384 图形常量分区修复 PR #134 链接问题；升级 `.nmir3` 缓存版本至 `air-to-nir-v40`。
  - **Host Adreno 740（`0x43050a01`）与 `arm64e` iOS 27 交叉编译验证（零 Spill、零新增单测失败）**：`bench_pso_compile_fs` **`34.60 ms → 3.50 ms`（编译 9.9×，指令 `1049 → 95`）**、`bench_int8_dp4a_cs` **4× `dp4acc.mixed.low` + 4× 展开 + 零 `(nop2)` + `W128×12 → W128×16`（~6×–8× 吞吐）**、`bench_fp16_gemm_cs` **消除 12/15 处 `(nop1)`**、`bench_raymarch_3d_fs` **11 条旋转矩阵全提出 64 步循环**、`bench_wgpu_fma_cs` **4× 展开并消除 3/4 `cov`**、`bench_fractal_fp32_fs` **2× 展开重叠 SFU 与 ALU**、`bench_attn_gelu_cs` **`426 → 387 instr`**、134 个 Apple 系统真实着色器编译 **`823.77 ms → 621.70 ms`（1.33×）**；`arm64e` `NativeAdrenoMetal.bundle` 通过 PAC 审计与 16 KiB 严格签名（`CDHash=9116f26344c175ecc70d67db4105179c82a60c25`）。

### 2026-12-28
- **崩溃/卡死自动复位至 Fastboot、合并 `UniXNU-sheng` 多层 DPU、三星 E6 光学指纹打光与 `AppleKeyStoreState` BioUnlock**：
  - 默认开启 `panic-fastboot=1`（支持 `panic-fastboot=0` 关闭），支持内核 Panic 落盘日志后直进 Fastboot 及 30 s Gunyah 硬件看门狗卡死自动复位（`hw.unixnu_panic_fastboot = 3`）。
  - 合并 `GopFramebuffer` `origin/main`（`9c23b50`）多层 DPU 与 PM 待机修复，同时完整保留 `fuxi-canvas=1125|1206` 虚拟画布缩放。
  - 实现三星 E6 MIPI DCS 局部高亮打光控制（`hw.unixnu_fod_lhbm`）并升级 `AppleKeyStoreState` 至 `25b0619`（`BioUnlock`）。
- **极限跑分、CPU/GPU/DPU 调度、`GpuPowerProbe` 唤醒频点修复与 3 档性能设置同步**：
  - 将 `NativeMetal` 变基至上游 `origin/main`（含 `fuxi/ycbcr-csc-turnip`、PR #138/#140/#144/#145）并移植 `metal-plan` O(1) 索引与缓存维护优化。
  - 修复 `GpuPowerProbe.cpp` 息屏唤醒后 `extreme_perf=1` 卡在 220 MHz 的状态失步缺陷。
  - 实机 Safari `UniXNU-Bench` 验证：综合 **`6,861 → 10,229`（+49.1%）**，CPU 单/多核 **`2,391/7,122 → 2,429/7,738`**，内存 **`3,986 → 4,536`**，GPU **`18,672 → 60,828`（+226%）**，`16-Shader PSO Compile` **`1,173 → 12,773`（10.9×）**。
- **APNs `apsd` P12 推送恢复（`patches/apple-auth-store/fuxi-prefs.patch`）**：恢复全部 4 个 `APSIdentityUtilities` 元类 hook 与 5 条 P12 搜索路径。
- **设置 → 电池健康与充电 / 通用 → 性能设置 UI 与官方 3 档温控/调度**：集成小米官方电池健康逻辑、三档药丸滑块 UI 与官方 HyperOS 3 `thermal-normal.conf` 虚拟壳温曲线（±5 °C 分档）。
- **零性能损失功耗优化**：UFS 4.0 Auto-Hibern8 调至 `5 ms`，精简空闲降频保持时间与无用后台进程，亮屏静置净功耗从 **`-1,985 mA / -8,416 mW`（`44.9 °C`）** 降至 **`-24 mA / -102.6 mW`（`32.9 °C`）** 且跑分零回归。
