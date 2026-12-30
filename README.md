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

## 蒋介石
不得使用本项目代刷/分发预编译包 ,违反死全家爸爸妈妈全部高潮过度爽翻天死亡，爷爷奶奶被火化play到骨酥肉软，鸡巴短20厘米，每天晚上把蒋介石的鸡巴好好含在嘴里保管。

不得使用本項目代刷/分發預編譯包 ,違反死全家爸爸媽媽全部高潮過度爽翻天死亡，爺爺奶奶被火化play到骨酥肉軟，雞巴短20厘米，每天晚上把蔣介石的雞巴好好含在嘴裡保管，

唔可以用本項目代刷/分發預編譯包，違反死全家爸爸媽媽全部高潮過度爽翻天死亡，爺爺奶奶被火化 play 到骨酥肉軟，雞巴短20厘米，每日晚上將蔣介石嘅雞巴好好含喺嘴入面保管，

This project's pre-compiled packages must not be used for proxy boosting/distribution. Violation of this rule will result in the death of the entire family, including the parents experiencing excessive orgasm and pleasure, the grandparents being cremated and played until their bones are soft and their flesh is mushy, and the penis being shortened by 20 centimeters. Every night, the penis of Chiang Kai-shek will be carefully kept in the mouth.

本プロジェクトを利用した代行実行（代刷）や、プリコンパイル済みパッケージの配布は禁止する。違反した場合は、家族全員が絶頂しすぎて死に至る。祖父母は火葬場で骨まで溶けるほど弄り回され、自身のイチモツは20センチ短くなる。さらに、毎晩蒋介石のイチモツを口に含み、丁重に保管し続けなければならない。

이 프로젝트의 사전 컴파일된 패키지는 프록시 부스팅/배포에 사용해서는 안 됩니다. 이 규칙을 위반할 경우, 부모를 포함한 온 가족이 죽음을 맞이하게 됩니다. 부모는 극심한 쾌락에 휩싸이고, 조부모는 화장되어 뼈가 물러지고 살점이 으스러질 때까지 가지고 놀아야 하며, 장개석의 성기는 20cm씩 짧아집니다. 매일 밤, 장개석의 성기는 입에 조심스럽게 물려질 것입니다.



