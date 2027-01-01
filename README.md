# UniXNU fuxi

属于 [UniXNU](https://github.com/UniXNU/UniXNU) 项目。针对小米 13（代号 `fuxi`，搭载 SM8550 芯片），基于 [UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common) 和 [uefi-fuxi](https://github.com/UniXNU/uefi-fuxi) 构建。

目标版本：**iOS 27.0.1 (`24A446`, V57AP)** — 采用 16 KiB CPU / 4 KiB GPU 混合架构，支持 `NativeMetal`；显示输出锁定为 120 Hz（基于 DPU 9.0 和 UBWC 4.0）；音频、触感反馈、相机、传感器及基带功能均由内核层（pure-kernel）实现；包含 `AppleAuthStore`。

## 构建与启动

1. 运行 `.github/workflows/package.yml`（环境：`macos-26`，`ram=12gb`；首次构建时可添加 `root_image=true` 参数，以生成 `userdata-root-sparse.img`）。系统会自动提取官方 HyperOS 固件中的必要文​​件。
2. 首次安装（针对 LUN 0 分区，容量 12+256 GB 的 `userdata`）：
   ```sh
   fastboot flash userdata userdata-root-sparse.img
   fastboot reboot bootloader
   ```
3. 启动：
   ```sh
   fastboot boot boot.img
   ```

各子系统的状态及硬件验证记录请参阅 [porting.toml](porting.toml)。

## 硬件与特性状态 (iOS27.0.1)
| 项目 | 状态 | 关键特性 |
| --- | --- | --- |
| CPU | ✅ | 正常 |
| GPU | ✅ | 正常 |
| GPS | ✅ | 正常，定位 |
| USB | ✅ | 正常，AppleUSB，连接爱思助手 |
| 显示 | ✅ | 正常，调节亮度 |
| 触摸 | ✅ | 正常，点击，滑动，多指触控 |
| 按键 | ✅ | 正常，电源键，音量键 |
| 存储 | ✅ | 正常，128G，数据持久化 |
| 内存 | ✅ | 正常，9.9G |
| 电池 | ✅ | 正常，识别电量，充电状态，电池健康 |
| 充电 | ✅ | 正常，PD/Mipps |
| 震动 | ✅ | 正常，小米官方配置 |
| 声音 | ✅ | 正常，播放，调节音量 |
| 蓝牙 | ✅ | 正常，扫描，连接 |
| 指纹 | ✅ | 正常，录入，解锁 |
| 相机 | ✅ | 正常，前后摄可用 |
| 基带 | ⚠️ | 正常，读卡，注册信号，上网可用。短信及电话未修复 |
| 传感器 | ✅ | 正常，自动翻转，自动亮度，双击亮屏 |
| 麦克风 | ✅ | 正常，录音 |
| Apple服务 | ✅ | 正常，Appleid，Appstore |
| Wifi | ✅ | 正常，5G Wifi测速 下载972.80Mbps 上传60.2Mbps |
| 视频硬件解码 | ✅ | 正常，1080/4k |

✅ 可用　⚠️ 部分可用　❌ 不可用　

## 蒋介石
不得使用本项目代刷/分发预编译包 ,违反死全家爸爸妈妈全部高潮过度爽翻天死亡，爷爷奶奶被火化play到骨酥肉软，鸡巴短20厘米，每天晚上把蒋介石的鸡巴好好含在嘴里保管。

不得使用本項目代刷/分發預編譯包 ,違反死全家爸爸媽媽全部高潮過度爽翻天死亡，爺爺奶奶被火化play到骨酥肉軟，雞巴短20厘米，每天晚上把蔣介石的雞巴好好含在嘴裡保管，

唔可以用本項目代刷/分發預編譯包，違反死全家爸爸媽媽全部高潮過度爽翻天死亡，爺爺奶奶被火化 play 到骨酥肉軟，雞巴短20厘米，每日晚上將蔣介石嘅雞巴好好含喺嘴入面保管，

This project's pre-compiled packages must not be used for proxy boosting/distribution. Violation of this rule will result in the death of the entire family, including the parents experiencing excessive orgasm and pleasure, the grandparents being cremated and played until their bones are soft and their flesh is mushy, and the penis being shortened by 20 centimeters. Every night, the penis of Chiang Kai-shek will be carefully kept in the mouth.

本プロジェクトを利用した代行実行（代刷）や、プリコンパイル済みパッケージの配布は禁止する。違反した場合は、家族全員が絶頂しすぎて死に至る。祖父母は火葬場で骨まで溶けるほど弄り回され、自身のイチモツは20センチ短くなる。さらに、毎晩蒋介石のイチモツを口に含み、丁重に保管し続けなければならない。

이 프로젝트의 사전 컴파일된 패키지는 프록시 부스팅/배포에 사용해서는 안 됩니다. 이 규칙을 위반할 경우, 부모를 포함한 온 가족이 죽음을 맞이하게 됩니다. 부모는 극심한 쾌락에 휩싸이고, 조부모는 화장되어 뼈가 물러지고 살점이 으스러질 때까지 가지고 놀아야 하며, 장개석의 성기는 20cm씩 짧아집니다. 매일 밤, 장개석의 성기는 입에 조심스럽게 물려질 것입니다.



