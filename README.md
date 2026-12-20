# The Evil Within · Android ARM64

《恶灵附身》GOG PC 版的非官方 Android 移植项目　·　**dev.17 预发布版**　·　© yiyuan0729

**[下载独立启动器 APK（79.44 MiB）](https://github.com/wenx6298-hue/The-Evil-Within-Android/releases/download/v0.1.0-dev.17/TEW-Launcher-0.1.0-dev.17-aot.apk)**　·　[版本说明与校验文件](https://github.com/wenx6298-hue/The-Evil-Within-Android/releases/tag/v0.1.0-dev.17)　·　[目录示例与导入步骤](docs/IMPORT.md)　·　[源码构建](docs/BUILD.md)

dev.17 的独立启动器可以在手机上生成 ARM64 运行库。准备好**自己合法取得、版本匹配的 GOG 游戏安装目录**，安装 APK 并导入即可。手机上无需另外安装编译器、Termux 或下载 `libtew1_game.so`。发行包不含游戏本体、DLC 或已生成的游戏运行库。

> [!IMPORTANT]
> **首次需要在手机上离线编译约半小时。** iQOO Z9 Turbo 实测 **32 分 23 秒**，另计游戏文件的传输、复制与校验时间。不同机型和温度下可能更久。编译时请保持启动器在前台、供电稳定并注意散热。生成成功后，同一版本通常只需编译一次。

## 从安装到启动

1. 使用 Android 10 或更高版本的 ARM64 设备。运行库面向 Armv8.2-A、RCpc 和 LSE，图形需要 Vulkan。设备兼容性仍在验证。
2. 在电脑上完成 GOG 版安装。把包含 `EvilWithin.exe`、`base/` 和 `virtualtextures/` 的完整根目录放在手机可读取的存储上。保留原始文件名与层级。
3. 打开启动器，点 **导入游戏 · 40G / 59G**，选版本，授权访问上述根目录。核对复制量与可用空间后点 **确认导入**。
4. 等待复制和校验完成。没有兼容运行库时，启动器会自动进入 **首次准备 · 本机编译**。看到生成成功提示后点 **开始游戏**。

| 导入选项 | 文件数 | 新增游戏数据 | 建议手机可用空间¹ |
| --- | ---: | ---: | ---: |
| 仅本体 · 40G | 186 | 39.10 GiB | ≥ 42 GiB |
| 本体 + 3 DLC · 59G | 274 | 58.33 GiB | ≥ 61 GiB |
| 已有本体，补齐 3 个 DLC | 88 | 19.23 GiB | ≥ 22 GiB |

¹ 以已安装启动器、已放好源目录为起点。源目录如果也放在手机内，还会单独占用一份空间。三个 DLC 分别是 *The Assignment*、*The Consequence* 和 *The Executioner*。

**从 dev.16 独立启动器升级**　可直接覆盖安装，保留应用数据。已经导入本体的玩家可点 **生成运行库并启动**，已有兼容运行库时直接点 **开始游戏**。其他包名的开发版使用各自的数据目录。请保留原应用和存档。

[查看完整导入教程](docs/IMPORT.md) · [导入或编译中断怎么办](docs/IMPORT.md#resume) · [检查游戏版本与常见错误](docs/IMPORT.md#help)

## 本版验证范围

| 检查 | 结果 |
| --- | --- |
| 桌面导入 | 用真实 GOG 文件完成本体导入、补齐三个 DLC、重复导入与校验。 |
| 手机编译 | iQOO Z9 Turbo，Android 16，系统 Adreno 735 驱动。独立测试包完成 585 个编译单元，生成运行库并通过 JNI 调用。 |
| 手机启动 | 使用手机生成的运行库和 43 个启动测试文件，在 1280×720、限帧 30 FPS 下进入游戏主菜单并正常退出。 |
| 尚未验证 | 签名发布包在手机上从 40G / 59G 整目录导入到启动的完整流程、跨设备兼容性、各章节与 DLC 游玩。 |

实机测试使用与发布包相同的编译工具包。43 个文件仅用于开发测试，玩家请按上表准备完整本体或完整版。

**帧生成（实验型）** 可选关闭、30、45 或 60。已修复复现过的明暗交替，快速转动时仍可能有重影。[测量方法与对比结果](docs/FRAME_GENERATION.md)

## English quick start

Install the [dev.17 standalone launcher](https://github.com/wenx6298-hue/The-Evil-Within-Android/releases/tag/v0.1.0-dev.17) and import your own supported GOG installation. **The first offline build takes about half an hour on the phone** (32 min 23 s on the test device), plus file transfer and verification. Keep the app open and allow for cooling. No separate game runtime is needed. The test build reached the main menu. Full mobile import and campaign/DLC gameplay remain unverified. [Import guide in English](docs/IMPORT.md#english)

## 源码导航

| 模块 | 从这里开始 |
| --- | --- |
| Android 界面、输入、资源导入和 JNI | [source/android/g3_r](source/android/g3_r) |
| 手机离线编译和运行库校验 | [source/mobile_aot](source/mobile_aot) · [MobileAot.java](source/android/g3_r/MobileAot.java) |
| PE 检查和静态重编译 | [audit_gog_pe.py](source/tools/audit_gog_pe.py) · [recomp_driver.py](source/static/recomp_driver.py) |
| 内存、回调、异常处理、文件、音频和视频 | [source/runtime](source/runtime) · [win64](source/runtime/win64) |
| D3D11 接口生成和调用转接 | [source/gfx/d3d11_bridge](source/gfx/d3d11_bridge) |
| Android 窗口适配、Vulkan 交换链和插帧 | [dxvk_android](source/gfx/dxvk_android) · [dxvk_v262](source/gfx/dxvk_v262) |
| 可独立使用的检查与构建工具 | [tools](tools) · [tests](tests) |

手机从本地 GOG 主程序分析入口、生成 C 代码，再编译和链接为 ARM64 运行库。游戏启动前会校验本地运行库。公开构建脚本复用 dev.17 APK 中固定版本的工具和宿主目标文件，详见[构建范围与依赖](docs/BUILD.md)。

## 反馈问题

请注明设备、Android 版本、GPU 和驱动、游戏章节、分辨率、限帧与帧生成设置，附上最短复现步骤。只粘贴必要且已脱敏的日志片段。请勿上传游戏文件、存档、生成的游戏代码、驱动包、签名材料或包含账号和设备标识的日志。

## 许可与权利

Copyright © 2026 yiyuan0729

原创移植代码和文档采用 [MIT + NO CLAUDE License，MITNC-1.0](LICENSE)（`LicenseRef-MITNC-1.0`）。第 2 节排除 Anthropic 等指定主体，其他获许可方可按条款使用、修改、分发和商用。再分发须保留相应声明及限制。此许可限制特定主体，项目按源码公开（source-available）发布。[许可原文来源](https://github.com/the-shop/mitnc)

第三方代码及相关片段保留各自的许可，详见[第三方声明](THIRD_PARTY_NOTICES.md)。游戏程序、数据、美术、音乐和商标归各自权利人所有，本仓库的许可不授予这些内容的使用或分发权。本项目与原作开发商及发行商无隶属关系。
