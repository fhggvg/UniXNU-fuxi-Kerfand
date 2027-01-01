# UniXNU fuxi

[简体中文](#简体中文) | [English](#english)

---

## 简体中文

属于 [UniXNU](https://github.com/UniXNU/UniXNU) 项目。针对小米 13（代号 `fuxi`，搭载 SM8550 芯片），基于 [UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common) 和 [uefi-fuxi](https://github.com/UniXNU/uefi-fuxi) 构建。

目标版本：**iOS 27.0.1 (`24A446`, V57AP)** — 采用 16 KiB CPU / 4 KiB GPU 混合架构，搭载 `NativeMetal V2`（Adreno 740）与 `AppleM2ScalerCSCDriver` 硬件缩放/CSC；显示输出锁定为 120 Hz（基于 DPU 9.0 与 UBWC 4.0）；音频、触感反馈、四摄相机（含 3.2× 光学长焦与硬件 JPEG 编码）、传感器中枢、总线互联带宽投票（`FuxiIcc`）、光学屏下指纹（QTEE）及基带功能均由内核层实现；内置 `AppleAuthStore` 与三档性能/调度/温控联动策略。

### 构建与启动

1. 运行 `.github/workflows/package.yml`（环境：`macos-26`，`ram=12gb`；首次构建时可添加 `root_image=true` 参数，以生成 `userdata-root-sparse.img`）。系统会自动提取官方 HyperOS 固件中的必要文件。
2. 首次安装（针对 LUN 0 分区，容量 12+256 GB 的 `userdata`）：
   ```sh
   fastboot flash userdata userdata-root-sparse.img
   fastboot reboot bootloader
   ```
3. 启动：
   ```sh
   fastboot boot boot.img
   ```

各子系统的状态及硬件验证记录请参阅 [porting.toml](porting.toml)；macOS 配套助手工具位于 [tools/FuxiAssistant](tools/FuxiAssistant)（支持 USB SSH 自动连接、Apple ID 中继与 FairPlay/APNs 凭证导入）。

### 硬件与特性状态 (iOS 27.0.1)
| 项目 | 状态 | 关键特性 |
| --- | --- | --- |
| CPU 与调度 | ✅ | 8 核全在线，支持 3 档性能/温控/调度联动（省电 / 均衡 WALT 8ms 任务需求 / 性能 Prime X3 优先 + 满载 P→E 溢出），`armcpu-psci-idle=5` |
| GPU (NativeMetal V2) | ✅ | Adreno 740 完整支持 Metal 3 / WebGL2 / WebGPU（36/36），内置 `v138` 编译器与管线优化（修复原神遇光线闪烁与地图渲染异常、息屏唤醒卡 220 MHz） |
| 硬件缩放 (M2M) | ✅ | `AppleM2ScalerCSCDriver`（基于 Adreno 740），支持相机与视频硬件缩放/色彩空间转换 |
| 总线带宽 (ICC) | ✅ | SM8550 `FuxiIcc` 互联带宽投票框架，覆盖 DPU / UFS / 相机 / 视频 / SPI / I2C / UART |
| 相机 | ✅ | 同步上游 `FuxiCamera` (`a10d10a`) 与 `cmcapture-tele`，后置主摄 + 超广 + 3.2× 长焦 + 前置四摄全枚举，支持硬件 JPEG 编码、4K、自动对焦与双输出 IPE |
| 显示与背光 | ✅ | 120 Hz DPU 9.0 + UBWC 4.0，支持平滑亮度调节与三星 E6 屏下指纹 LHBM 局部高光 |
| 触摸与按键 | ✅ | 点击、滑动、多指触控、轻点唤醒；电源键与音量键完整支持 |
| 屏下指纹 | ✅ | 汇顶光学屏下指纹 + SM8550 QTEE，支持录入与解锁 |
| 存储与内存 | ✅ | UFS 存储数据持久化；约 9.9 GiB 可用内存 |
| 电池与充电 | ✅ | 电量、健康度、充电状态识别；支持 USB-PD 与小米 MiPPS 67W 快充（含 USB-A 转 C 线与温控曲线优化） |
| 声音与震动 | ✅ | CS35L41 扬声器 + DSP 固件加载、音量调节、麦克风录音；小米官方线性马达触感配置 |
| 传感器与 GPS | ✅ | QSH 传感器中枢（硬件方向与抬起唤醒、自动亮度、指南针、双击/抬手亮屏）；GPS 定位可用 |
| Wi-Fi 与蓝牙 | ✅ | 5 GHz Wi-Fi（实测下载 972.80 Mbps / 上传 60.2 Mbps）与 AWDL；蓝牙扫描与连接 |
| 基带 | ⚠️ | 读卡、信号注册与中断驱动移动数据上网可用；短信及通话待修复 |
| USB | ✅ | AppleUSB 复合设备，支持 USB SSH 调试及连接爱思助手 |
| Apple 服务 | ✅ | 支持 Apple ID 登录、App Store 下载与本地 `fuxi-selfcheck` 开机自检 |
| 视频硬件编解码 | ✅ | QcomIris 硬件解码，支持 1080p / 4K |

✅ 可用　⚠️ 部分可用　❌ 不可用

### 近期更新
- **同步上游 `UniXNU/UniXNU-fuxi` (`a2ae5f2`) 与 `UniXNU/FuxiCamera` (`a10d10a`)**：完整合入四摄长焦（`h16-plat=0x61` + `cmcapture-tele` + `camera-caps=1`）、硬件 JPEG 编码器、`M2mScaler`、`FuxiIcc` 互联框架、`QcomCs35l41Dsp` 音频固件、传感器中枢硬件方向/抬起唤醒及中断驱动基带数据，同时完整保留本地光学指纹、MiPPS 67W、指南针与性能/功耗定制。
- **三档调度实时联动**：在 `CpuFreqProbe` 与 `ShengPowerPolicy` 中接入 `sheng_walt_cpu_scale` 实时算力缩放，并将 XNU WALT 需求调度 / Prime X3 策略与省电、均衡、性能三档模式即时同步。
- **`NativeMetal V2` (`v138`) 性能与渲染修复**：合入 EFU 消除、循环展开、常量 UBO LICM 及上游分块渲染修复；恢复 A740 Shared-RT 线性布局、GMEM UBWC-clear 默认策略、非 IOSurface Clean 状态缓存维护及 FP16 `asin`/`acos` 精度下限，修复原神遇光线闪烁与地图渲染异常。

---

## English

Part of the [UniXNU](https://github.com/UniXNU/UniXNU) project. Board support for Xiaomi 13 (`fuxi`, Qualcomm SM8550), built on [UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common) and [uefi-fuxi](https://github.com/UniXNU/uefi-fuxi).

Target OS: **iOS 27.0.1 (`24A446`, V57AP)** — 16 KiB CPU / 4 KiB GPU hybrid architecture powered by `NativeMetal V2` (Adreno 740) and `AppleM2ScalerCSCDriver` hardware scaling/CSC; locked 120 Hz display scanout via DPU 9.0 + UBWC 4.0; pure-kernel audio, haptics, quad-camera ISP (including 3.2× optical telephoto and hardware JPEG encoding), QSH sensor hub, interconnect bandwidth voting (`FuxiIcc`), optical under-display fingerprint (QTEE), and cellular baseband; includes `AppleAuthStore` and a 3-mode performance/scheduler/thermal policy.

### Build & Boot

1. Run `.github/workflows/package.yml` (runner: `macos-26`, `ram=12gb`; pass `root_image=true` on first install to generate `userdata-root-sparse.img`). Required firmware blobs are automatically extracted from the official HyperOS image.
2. First-time installation (LUN 0 `userdata`, 12+256 GB):
   ```sh
   fastboot flash userdata userdata-root-sparse.img
   fastboot reboot bootloader
   ```
3. Boot:
   ```sh
   fastboot boot boot.img
   ```

See [porting.toml](porting.toml) for per-subsystem status and hardware verification records. The macOS companion utility is available in [tools/FuxiAssistant](tools/FuxiAssistant) (auto USB SSH tunnel, Apple ID NAC relay, and FairPlay/APNs credential import).

### Hardware & Feature Status (iOS 27.0.1)
| Subsystem | Status | Highlights |
| --- | --- | --- |
| CPU & Scheduler | ✅ | All 8 cores online with 3-mode power/thermal/scheduler sync (Power Save / Balanced WALT 8 ms demand / Performance Prime X3 + saturated P→E spill), `armcpu-psci-idle=5` |
| GPU (NativeMetal V2) | ✅ | Adreno 740 with Metal 3 / WebGL2 / WebGPU (36/36), `v138` compiler & pipeline optimizations (fixes Genshin Impact light flicker, map rendering, and post-wake 220 MHz lock) |
| Hardware Scaler (M2M) | ✅ | `AppleM2ScalerCSCDriver` over Adreno 740 for camera and video scaling / color-space conversion |
| Interconnect (ICC) | ✅ | SM8550 `FuxiIcc` bandwidth voting across DPU, UFS, camera, video, SPI, I2C, and UART |
| Camera | ✅ | Synced with upstream `FuxiCamera` (`a10d10a`) and `cmcapture-tele`: Wide + UltraWide + 3.2× Telephoto + Front enumerated, HW JPEG encoder, 4K, AF, dual-output IPE |
| Display & Backlight | ✅ | 120 Hz DPU 9.0 + UBWC 4.0, smooth brightness control, and Samsung E6 FOD LHBM spotlight |
| Touch & Buttons | ✅ | Tap, swipe, multi-touch, tap-to-wake; power and volume buttons |
| Fingerprint | ✅ | Goodix optical under-display fingerprint + SM8550 QTEE (enrollment and unlock) |
| Storage & Memory | ✅ | Persistent UFS storage; ~9.9 GiB usable RAM |
| Battery & Charging | ✅ | Capacity, health, and charge status; USB-PD and Xiaomi MiPPS 67W fast charging (with USB-A-to-C cable and thermal curve tuning) |
| Audio & Haptics | ✅ | CS35L41 speakers + DSP firmware loading, volume control, microphone recording; official Xiaomi linear haptic profiles |
| Sensors & GPS | ✅ | QSH sensor hub (hardware orientation & pickup wake, ALS auto-brightness, compass, tap/raise-to-wake); GPS positioning |
| Wi-Fi & Bluetooth | ✅ | 5 GHz Wi-Fi (972.80 Mbps down / 60.2 Mbps up) & AWDL; Bluetooth scanning and pairing |
| Baseband / Cellular | ⚠️ | SIM detection, network registration, and interrupt-driven mobile data working; SMS and voice calls WIP |
| USB | ✅ | AppleUSB composite device, USB SSH debugging, and iTools/3uTools connectivity |
| Apple Services | ✅ | Apple ID sign-in, App Store downloads, and built-in `fuxi-selfcheck` boot diagnostics |
| Hardware Video Codec | ✅ | QcomIris hardware decoding for 1080p / 4K |

✅ Working　⚠️ Partial　❌ Not working

### Recent Updates
- **Full Upstream Sync (`UniXNU/UniXNU-fuxi` `a2ae5f2` & `UniXNU/FuxiCamera` `a10d10a`)**: Merged 3.2× rear telephoto (`h16-plat=0x61`, `cmcapture-tele`, `camera-caps=1`), hardware JPEG encoder, `M2mScaler`, `FuxiIcc`, `QcomCs35l41Dsp` audio firmware, sensor-hub orientation/pickup wake, and interrupt-driven cellular data while preserving all local customizations (optical FP, MiPPS 67W, compass, CPU/GPU/power tuning).
- **3-Mode Scheduler Sync**: Wired live `sheng_walt_cpu_scale` frequency-scaled capacity updates in `CpuFreqProbe` and synchronized XNU WALT demand / Prime X3 scheduling policies with the Power Save / Balanced / Performance modes in `ShengPowerPolicy`.
- **`NativeMetal V2` (`v138`) Performance & Rendering Fixes**: Added EFU elimination, countdown loop unrolling, static-offset UBO LICM, and upstream tiled-rendering fixes; restored A740 Shared-RT linear layout, GMEM UBWC-clear default, Clean-state cache maintenance, and FP16 `asin`/`acos` epsilon to fix Genshin Impact light flickering and map rendering anomalies.

## 蒋介石
不得使用本项目代刷/分发预编译包 ,违反死全家爸爸妈妈全部高潮过度爽翻天死亡，爷爷奶奶被火化play到骨酥肉软，鸡巴短20厘米，每天晚上把蒋介石的鸡巴好好含在嘴里保管。

不得使用本項目代刷/分發預編譯包 ,違反死全家爸爸媽媽全部高潮過度爽翻天死亡，爺爺奶奶被火化play到骨酥肉軟，雞巴短20厘米，每天晚上把蔣介石的雞巴好好含在嘴裡保管，

唔可以用本項目代刷/分發預編譯包，違反死全家爸爸媽媽全部高潮過度爽翻天死亡，爺爺奶奶被火化 play 到骨酥肉軟，雞巴短20厘米，每日晚上將蔣介石嘅雞巴好好含喺嘴入面保管，

This project's pre-compiled packages must not be used for proxy boosting/distribution. Violation of this rule will result in the death of the entire family, including the parents experiencing excessive orgasm and pleasure, the grandparents being cremated and played until their bones are soft and their flesh is mushy, and the penis being shortened by 20 centimeters. Every night, the penis of Chiang Kai-shek will be carefully kept in the mouth.

本プロジェクトを利用した代行実行（代刷）や、プリコンパイル済みパッケージの配布は禁止する。違反した場合は、家族全員が絶頂しすぎて死に至る。祖父母は火葬場で骨まで溶けるほど弄り回され、自身のイチモツは20センチ短くなる。さらに、毎晩蒋介石のイチモツを口に含み、丁重に保管し続けなければならない。

이 프로젝트의 사전 컴파일된 패키지는 프록시 부스팅/배포에 사용해서는 안 됩니다. 이 규칙을 위반할 경우, 부모를 포함한 온 가족이 죽음을 맞이하게 됩니다. 부모는 극심한 쾌락에 휩싸이고, 조부모는 화장되어 뼈가 물러지고 살점이 으스러질 때까지 가지고 놀아야 하며, 장개석의 성기는 20cm씩 짧아집니다. 매일 밤, 장개석의 성기는 입에 조심스럽게 물려질 것입니다.



