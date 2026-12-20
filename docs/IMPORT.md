# 在手机上导入《恶灵附身》GOG 版

[下载 dev.17 独立启动器](https://github.com/wenx6298-hue/The-Evil-Within-Android/releases/tag/v0.1.0-dev.17) · [中断后继续](#resume) · [排查问题](#help) · [English](#english)

**新用户只需要独立启动器 APK 和自己合法取得的、匹配的 GOG PC 安装目录。** 手机会从你导入的 `EvilWithin.exe` 自动生成 `libtew1_game.so`，无需另找运行库。游戏和三个 DLC 均需自行准备。

> [!IMPORTANT]
> **首次在手机上编译需要约半小时，文件传输、复制和校验另计。** iQOO Z9 Turbo 测试包实测 32 分 23 秒。处理器、散热和后台负载都会影响耗时，其他设备可能更久。请留出连续使用手机的时间，保持启动器在前台、供电稳定、通风散热。

## 1. 安装启动器，选择导入方式

在发布页的 **Assets** 下下载 `TEW-Launcher-0.1.0-dev.17-aot.apk` 并安装。`SHA256SUMS.txt` 用于核对 APK，两个 Source code 文件是开发者使用的源码。设备需要 Android 10 及以上、ARM64、Armv8.2-A + RCpc + LSE 和 Vulkan 支持。仅凭系统版本和 ABI 名称无法保证兼容。

- **第一次导入**　从第 2 步准备目录。
- **已安装 dev.16 独立启动器**　直接覆盖升级。已导入本体，主页显示 **生成运行库并启动** 时，点它再选 **开始编译**。已有兼容运行库时可直接点 **开始游戏**。
- **只补 DLC**　准备带全部 DLC 的 GOG 目录，直接看第 3 步。已完成校验的本体文件可复用。有效的本机运行库也可复用。
- **已有其他包名的开发版**　独立启动器包名为 `com.tew1.recomp.launcher`，数据目录相互独立。请保留原应用和存档，独立启动器不会自动读取它们。

## 2. 选对 GOG 目录，留足空间

先在电脑上安装 GOG PC 版，按需装好三个 DLC。保留安装目录的层级、原始文件名和零字节占位文件。把整个目录复制到手机可访问的位置，例如 `Download/TEW-GOG/`，或连接手机能读取的大容量 USB 存储设备。使用外接存储可以减少手机上源文件占用的空间。

```text
TEW-GOG/                      ← 在系统文件选择器中选这一层
├── EvilWithin.exe
├── Galaxy64.dll
├── bink2w64.dll
├── common64.dll
├── cudart64_40_17.dll
├── base/
│   ├── bink/
│   ├── generated/
│   └── …  .streamed、.tangoresource、配置和区域文件
└── virtualtextures/
    └── …  .pages 和 .vmtr
```

**选中根目录时，应能同时看到 `EvilWithin.exe`、`base`、`virtualtextures`。** 只选 `base`、选择上一级目录、GOG 离线安装器、压缩包、Steam 安装目录或应用自己的输出目录都无法完成整套导入。

| 选择 | 待导入文件 | 全新复制量 | 建议导入前手机剩余空间 |
| --- | ---: | ---: | ---: |
| 仅本体 · 40G | 186 | 39.10 GiB | 至少 42 GiB |
| 本体 + 3 DLC · 59G | 274 | 58.33 GiB | 至少 61 GiB |
| 已装本体，补齐三个 DLC | 88 | 19.23 GiB | 至少 22 GiB |

- 表中空间从**源文件已放好、APK 已安装**时算起。若源目录也在手机上，本体建议一开始留约 82 GiB，完整版约 120 GiB，另算源目录中的多余文件和后续存档、缓存。
- 启动器会根据实际待复制文件和临时副本核算峰值，额外留出 256 MiB。首次编译还需至少 **1.5 GiB 内部存储空间**。以确认窗口显示的实际数值为准。
- 完整版包括 **The Assignment**、**The Consequence** 和 **The Executioner**。部分文件共享，不能把三个 DLC 分别显示的缺失数直接相加。

## 3. 复制与校验

1. 打开启动器，点 **导入游戏 · 40G / 59G**。
2. 选 **仅本体 · 40G** 或 **本体 + 3 DLC · 59G**。即使源目录包含三个 DLC，也可以先只装本体。再次选仅本体不会移除已导入的 DLC。
3. 在系统文件选择器中进入上图所示根目录，点 **使用此文件夹** 并允许访问。部分系统按钮名称略有不同。
4. 核对待复制数、已核验数、复制量和可用空间，点 **确认导入**。保持存储连接稳定。启动器按清单校验文件，临时副本通过检查后才替换目标文件。
5. 本体完整且缺少运行库时会接着编译。已有兼容运行库时可跳过编译。只装本体时，DLC 状态显示缺失属正常现象。

## 4. 等待首次编译，开始游戏

出现 **首次准备 · 本机编译** 说明已经进入本地处理阶段。无需连接电脑或联网下载编译工具。

| 进度提示 | 此时在做什么 |
| --- | --- |
| 准备离线工具、核对 GOG 主程序 | 解压并核对工具包，检查主程序版本。 |
| 读取程序入口、分析代码分支、生成异常处理表 | 分析本地 EXE。这些阶段可能暂时没有数字进度。 |
| 编译 ARM64 代码 | 逐批生成并编译代码，共 585 个单元。不同单元耗时不同。 |
| 链接并校验运行库 | 在应用私有目录生成只读运行库，等待完成提示。 |

导入完成并提示已生成运行库后，点 **开始游戏**。从主页选择 **生成运行库并启动** 的流程会在成功后继续启动。运行库会在启动前校验，正常退出后下次可以直接复用。

<a id="resume"></a>
## 中断后如何继续

| 中断位置 | 操作 |
| --- | --- |
| 复制或校验文件时 | 重新连接存储，选择相同版本和原目录。已完成的文件会保留，未完成的单个文件会重新复制。 |
| 编译时主动取消或应用退出 | 本体已完整时从主页点 **生成运行库并启动 → 开始编译**。同一工具包中已完成且校验通过的编译单元可以复用。 |
| 提示“设备较热，降温后自动继续” | 保持通风，等待设备降温。当前批次可能先运行完，系统温度状态恢复后会继续。 |

请保留应用数据和原始 GOG 文件，避免为重试而卸载应用或清空存储。续编为设计行为，各机型强制退出后的恢复情况仍需验证。

<a id="help"></a>
## 检查游戏版本与常见错误

- **找不到“使用此文件夹”**　进入实际的游戏子目录，使用支持目录授权的系统文件选择器。不要直接选存储设备根目录或整个 Download 目录。
- **缺文件、大小不符或 SHA-256 不一致**　先核对目录层级与版本选择。用 **补充与检查 → 检查已导入内容 · SHA-256** 检查副本。精简包、替换过的语言包和其他版本可能不匹配。可恢复原始 GOG 文件后再导入。
- **提示 `EvilWithin.exe SHA-256 mismatch`**　当前支持的主程序大小为 `38,104,064` 字节，SHA-256 为 `727d19780cc40071575d42829c3ab5d96bc61fe7be90cadd635f0168ded077bb`。在电脑的游戏根目录运行 PowerShell 命令 `Get-FileHash .\EvilWithin.exe -Algorithm SHA256` 可以核对。
- **页面仍要求导入本地运行库**　确认安装的是 `0.1.0-dev.17-aot`、游戏本体完整且使用原始 APK。**补充与检查** 内的手动导入选项为旧版兼容入口。不要重命名 DLL 或从陌生来源下载运行库。
- **编译或启动失败**　请记录手机型号、Android 版本、GPU、导入选项、阶段、进度数字、可用空间和错误文字，在 [Issues](https://github.com/wenx6298-hue/The-Evil-Within-Android/issues) 反馈。请隐去个人信息，不要上传游戏文件、存档、生成的代码或运行库。

本版已在独立测试包中验证本机编译并进入主菜单。发布包在手机上从整目录导入到运行的完整流程、全章节及 DLC 游玩尚未验证。[查看实测范围](../README.md)

<a id="english"></a>
## English quick start

1. Install the [dev.17 APK](https://github.com/wenx6298-hue/The-Evil-Within-Android/releases/tag/v0.1.0-dev.17) on a compatible ARM64 Android 10+ device with Vulkan. Prepare your own supported GOG PC installation.
2. Choose **Import · 40G / 59G** and select **Base** or **Full**. Allow at least 42 or 61 GiB free respectively, excluding the source folder. Adding all three DLC to an existing base installation needs about 22 GiB free.
3. Grant access to the folder containing `EvilWithin.exe`, `base` and `virtualtextures`. Check the copy plan and tap **Import**. Keep the source connected until verification finishes.
4. **Allow about half an hour for the first offline build** (32 min 23 s on the test phone), in addition to transfer and verification. Keep the app open, powered and ventilated. Tap **Start Game** once it finishes. No separate runtime download is required.
5. If interrupted during copying, select the same folder again. If the base game is already installed, use **Build & Play** to resume compilation. Completed valid units can be reused. The test app reached the main menu. Full on-device import and campaign or DLC gameplay remain unverified.
