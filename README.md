# The Evil Within · Android ARM64

**《恶灵附身》GOG PC 版的非官方 Android 移植项目**　|　`0.1.0-dev.16`　|　© yiyuan0729

[独立启动器发行页](https://github.com/wenx6298-hue/The-Evil-Within-Android/releases) · [游戏导入指南](docs/IMPORT.md) · [源码构建](docs/BUILD.md) · [许可](LICENSE)

本仓库提供静态重编译工具、Android 启动器、Win64 运行时适配层和 DXVK 渲染器改动。想研究图形或输入的开发者可以直接从[本地构建与检查](docs/BUILD.md)开始，这些组件的测试无需游戏文件。

**下载前请注意**　独立启动器可导入并校验 GOG 文件。运行游戏还需要自己在本地生成的、与 dev.15/16 匹配的 ARM64 运行库 `libtew1_game.so`。发行包不含该库和游戏本体。公开脚本尚不能独立生成这份运行库。仅导入 PC 文件无法启动游戏。

> Unofficial Android ARM64 port of the GOG PC version of *The Evil Within*. The standalone APK imports and verifies game data. Playing requires your own compatible ARM64 runtime, which is neither bundled nor reproducible with the current public tools alone. [Import guide](docs/IMPORT.md) · [Build & verification](docs/BUILD.md)

## dev.16 游戏导入

| 选择 | 内容 | 实测大小 |
| --- | --- | ---: |
| 仅本体 · 40G | 186 个文件 | 39.10 GiB |
| 本体 + 3 DLC · 59G | 本体与 The Assignment、The Consequence、The Executioner | 58.33 GiB |

在 **导入游戏** 中选择版本和 GOG 安装根目录。启动器先核对清单和可用空间，再逐个复制与校验。已有本体时只需补 88 个文件。中断后重选原目录可保留已完成的文件。

## 目前的实机进展

dev.16 在电脑端使用完整 GOG 安装测试了本体导入、补齐三个 DLC 和重复导入。独立启动器在 iQOO Z9 Turbo 验证了界面、文件选择和运行库导入。dev.15 本地可玩版曾在此设备使用系统 Adreno 驱动进入第一章，针对 1280×720、引擎限帧 30 FPS 的测试覆盖了静止画面和转动镜头。完整数据的手机端导入、全章节和三个 DLC 的游玩仍需验证。

- 启动器支持中英文、游戏目录导入、触控布局和手柄输入。
- 渲染器将 D3D11 调用接到 DXVK 2.6.2，在 Android 的 Vulkan 表面上显示画面。
- **帧生成（实验型）**可选关闭、30、45 或 60。真实帧和生成帧共用输出变换，修复了已复现的明暗交替。快速转动时仍可能有重影。[查看测量方法与对比结果](docs/FRAME_GENERATION.md)

## 源码导航

| 模块 | 从这里开始 |
| --- | --- |
| Android 界面、输入、资源导入和 JNI | [source/android/g3_r](source/android/g3_r) |
| PE 检查和静态重编译 | [audit_gog_pe.py](source/tools/audit_gog_pe.py) · [recomp_driver.py](source/static/recomp_driver.py) |
| 内存、回调、异常处理、文件、音频和视频 | [source/runtime](source/runtime) · [win64](source/runtime/win64) |
| D3D11 接口生成和调用转接 | [source/gfx/d3d11_bridge](source/gfx/d3d11_bridge) |
| Android 窗口适配、Vulkan 交换链和插帧 | [dxvk_android](source/gfx/dxvk_android) · [dxvk_v262](source/gfx/dxvk_v262) |
| 可独立使用的检查与构建工具 | [tools](tools) · [tests](tests) |

游戏 CPU 代码在电脑端离线转换为 C，再由 NDK 编译为 ARM64。手机端按已生成的入口表分派调用。遇到未知目标时会记录 `RECOMP_MISS`，便于复现和补充覆盖。

## 反馈问题

请注明设备、Android 版本、GPU 和驱动、游戏章节、分辨率、限帧与帧生成设置，附上最短复现步骤。只粘贴必要且已脱敏的日志片段。请勿上传游戏文件、存档、生成的游戏代码、驱动包、签名材料或包含账号和设备标识的日志。

## 许可与权利

Copyright © 2026 yiyuan0729

原创移植代码和文档采用 [MIT + NO CLAUDE License，MITNC-1.0](LICENSE)（`LicenseRef-MITNC-1.0`）。第 2 节排除 Anthropic 等指定主体，其他获许可方可按条款使用、修改、分发和商用。再分发须保留相应声明及限制。此许可限制特定主体，项目按源码公开（source-available）发布。[许可原文来源](https://github.com/the-shop/mitnc)

第三方代码及相关片段保留各自的许可，详见[第三方声明](THIRD_PARTY_NOTICES.md)。游戏程序、数据、美术、音乐和商标归各自权利人所有，本仓库的许可不授予这些内容的使用或分发权。本项目与原作开发商及发行商无隶属关系。
