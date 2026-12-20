# 从 GOG 安装目录导入《恶灵附身》

**独立启动器需要两份本地输入。** 一份是自己合法取得的 GOG PC 安装目录，另一份是与当前版本匹配的 Android ARM64 运行库。如果只有 PC 游戏文件，可以先完成导入与校验，暂时无法启动游戏。请先确认运行库来源，避免无谓地复制几十 GB 数据。

## 第一步　准备目录和空间

先在电脑上完成 GOG 安装，按需装好三个 DLC。建议用手机可读取的大容量 USB 存储设备连接手机。也可把游戏放在手机的普通子目录，例如 `Download/TEW-GOG/`。后者会同时占用源目录和应用副本的空间。请保留目录层级和原始文件名。

```text
TEW-GOG/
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

| 选择 | 文件数 | 实际复制量（全新导入） | 建议留出的目标空间 |
| --- | ---: | ---: | ---: |
| 仅本体 · 40G | 186 | 39.10 GiB | 约 42 GiB 或更多 |
| 本体 + 3 DLC · 59G | 274 | 58.33 GiB | 约 61 GiB 或更多 |
| 已有本体，补齐全部 DLC | 88 | 19.23 GiB | 约 22 GiB 或更多 |

容量是这套 GOG 文件的实测值。启动器以文件路径、长度和哈希为准，不按总容量猜版本。某些 DLL、语言资源和零字节占位文件也在清单里。请勿选 GOG 离线安装器、压缩包、Steam 目录、上一级下载目录或应用自己的输出目录。

## 第二步　导入运行库

打开独立启动器，点下方的 **导入本地运行库 · ARM64**，用系统文件选择器选自己的 `libtew1_game.so`，核对复制量后点 **确认导入**。已有运行库时可从 **补充与检查 → 导入本地 ARM64 运行库** 重新选择。

- 支持本地 dev.15 与 dev.16 使用的同一个 ARM64 构建，大小 117,553,912 字节。
- SHA-256 为 `2ffee4943de4e71fa0fd2e626f9e8e0b61c3c2d585ba4902f097c5b695501021`。
- 文件校验通过后存入应用私有目录，按只读方式使用。启动前会再次校验。请勿将 PC 的 DLL 改名，也不要从未知来源下载可执行文件。
- 公开脚本还不能独立生成这份游戏专属运行库。公开 APK、源码包和发行页面均不提供它。

## 第三步　选择本体或完整版

1. 点 **导入游戏 · 40G / 59G**。弹窗会显示本体与三个 DLC 的检测状态。
2. 选择 **仅本体 · 40G** 或 **本体 + 3 DLC · 59G**。即便源目录含全部 DLC，也可以只取本体。再次选择仅本体会保留已导入的 DLC。
3. 进入同时包含 `EvilWithin.exe`、`base` 和 `virtualtextures` 的文件夹，点 **使用此文件夹**，允许启动器读取这个目录。
4. 确认待复制数量、已核验文件数、复制量与可用空间，点 **确认导入**。导入中请保持应用在前台、设备供电和存储连接稳定。
5. 完成后可在 **补充与检查 → 检查已导入内容 · SHA-256** 执行完整校验。只装本体时，DLC 显示缺失是正常现象。需要补 DLC 时重选完整版目录。

三个 DLC 分别是 **The Assignment**、**The Consequence** 和 **The Executioner**。部分文件共享，单个 DLC 的缺失数量不能直接相加。识别到文件不代表所有章节已实机通关验证。

## 常见问题

- **找不到“使用此文件夹”**　进入实际的游戏子目录。文件选择器需要支持 Android 系统目录授权。如果只能选单个文件，可以用“补充与检查”单独补充目录或文件。
- **提示文件缺失或大小不符**　先确认所选版本和目录层级。清单对应已安装的原版 GOG 文件。精简版、替换过的语言包或其他版本可能不匹配。
- **导入中断**　重新选择同一目录。已通过校验的文件会保留，未完成的单个文件从头复制。临时文件通过校验后才替换目标文件。
- **空间不足**　参考弹窗的实际数值。程序计算同盘临时文件所需的峰值空间，额外预留 256 MiB。存档和缓存还会增长。
- **已有另一个开发版**　独立包名为 `com.tew1.recomp.launcher`。它使用独立数据目录，不会自动读取另一个应用里的文件和存档。不要为了切换版本卸载旧应用或清空数据。

## English quick start

The standalone launcher requires both a matching, locally built ARM64 runtime and a legally obtained installed GOG game folder. The runtime is excluded from the release. Import it using **Import local runtime**. Choose **Import · 40G / 59G**, select **Base** or **Full**, then grant access to the folder containing `EvilWithin.exe`, `base` and `virtualtextures`. Check available space, confirm and keep the app open. Re-select the folder to resume at file boundaries. **Add or verify** includes SHA-256 verification.
