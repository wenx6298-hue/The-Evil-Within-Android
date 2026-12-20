# 本地构建与检查 · Build & verification

下列命令在 Windows x64 的 PowerShell 中执行，起始目录是本仓库根目录。建议使用较短的路径。示例中的 `python` 指向 Windows CPython，已测试 3.14。构建脚本将输出放到 `build/`，渲染器和静态重编译脚本会检查项目磁盘至少有 40 GiB 可用空间。

| 目标 | 所需输入 | 成果 |
| --- | --- | --- |
| 界面检查 | JDK 17、Android SDK | 编译资源、清单和 Java，核对中英文标签 |
| 着色器检查 | DXVK、glslangValidator、spirv-val | 验证 56 个着色器，生成桥接头文件 |
| 完整渲染器构建 | 上一行加 Windows NDK r30 | ARM64 静态库 `libdxvk_v262.a` |
| 原生宿主检查 | 渲染器构建目录、NDK、Recomp-Framework、libbink2 | 编译宿主，验证接口偏移和 Vulkan 加载器链接 |
| 静态重编译研究 | 额外需要受支持的自有 GOG 安装 | 本地 PE 报告、控制流目录或中间产物 |

## 1. Android 界面

设置 `JAVA_HOME`、`ANDROID_HOME`，分别指向 JDK 和 SDK 根目录。默认使用 `build-tools/37.0.0` 与 `platforms/android-37.0/android.jar`。实际安装目录不同可通过环境变量 `ANDROID_BUILD_TOOLS` 和 `ANDROID_PLATFORM` 指定目录名。

```powershell
python -I -B tools/check_frontend.py
```

脚本在临时目录中应用 DXVK 2.6.2 对应的启动器配置，调用 aapt2 与 javac。无需手机、密钥或游戏文件。

### 构建 dev.17 独立启动器 APK

**玩家只需[下载发布的 APK](https://github.com/wenx6298-hue/The-Evil-Within-Android/releases/tag/v0.1.0-dev.17) 并[导入自己的 GOG 游戏](IMPORT.md)。** 下面的步骤供修改启动器和本机编译流程的开发者使用。

从发行页下载 `TEW-Launcher-0.1.0-dev.17-aot.apk`，放在仓库旁边。脚本先核对整个原包的 SHA-256，然后复用其中固定版本的 Android 原生工具、许可文件、编译器资源和宿主目标文件。它从源码重建应用清单、Android 资源、Java 和 DEX，使用仓库中的 GOG 文件清单和声明。无需准备 PC 游戏。重建时仍需使用发布包提供的原生依赖。

```powershell
$apk = '..\TEW-Launcher-0.1.0-dev.17-aot.apk'
Get-FileHash $apk -Algorithm SHA256
python -I -B tools/build_launcher.py --dev17-apk $apk
```

- 原始签名 APK 的 SHA-256 为 `3c5fc3545a8a6a669f5e961a2610bd8409f3a4cc0b55d55a0b09788afaf4e72c`。使用自行重签的 APK 作为输入会校验失败。
- 默认输出 `build/TEW-Launcher-unsigned.apk`。每次构建应指定新的输出路径。默认编译工具包 SHA-256 为 `5a43d29740ed115dafc219369a3f731dea797116289fbbe7aeee3780c32391ba`。
- 可修改 [source/mobile_aot](../source/mobile_aot) 中的手机端 Python 模块。脚本在打包时对比内容，有变化时更新 `assets/compiler.zip` 及 `MobileAot.java` 的完整性校验值。工具包变化会使用独立的运行库和编译缓存目录。
- 若要生成可安装的 APK，请使用自己的密钥库，并仅在当前进程中设置 `TEW1_SIGNING_PASSWORD`。脚本要求密钥与密钥库口令相同。请勿提交密钥或口令。使用不同签名的 APK 无法覆盖安装到本仓库发布的独立启动器上，建议使用另一台测试机。

```powershell
python -I -B tools/build_launcher.py --dev17-apk $apk --keystore ..\my-launcher.p12 --alias launcher --out build/my-launcher.apk
```

### 可选的原生工具与解码器重建

设置第 2 节的 `ANDROID_NDK_HOME`。如需替换 LGPL 解码器，修改 [third_party/libbink2/src](../third_party/libbink2/src)，加上 `--rebuild-decoder`。可单独完成这一步，无需下载下面的 Python 或 Zig 工具。

```powershell
python -I -B tools/build_launcher.py --dev17-apk $apk --rebuild-decoder --out build/decoder.apk
```

脚本使用 [Android 编译参数](../third_party/libbink2/android-flags.txt) 生成 11 个独立目标文件。内容有变化时会替换压缩包内对应文件并重新计算工具包哈希。加上前面的签名选项，安装到测试机后导入自己的游戏，手机会在最终链接时使用这些目标文件。参见[解码器来源、修改和重新链接](../third_party/libbink2)。

如需重新编译 `runner.c` 和 Capstone，以下命令会先联网下载并验证固定版本的 Zig、CPython 与 Capstone，再生成工具目录。运行下载脚本前请留出 40 GiB 可用空间。

```powershell
python -I -B source/mobile_aot/fetch.py
python -I -B source/mobile_aot/compile_native.py
python -I -B tools/build_launcher.py --dev17-apk $apk --native-dir build/mobile-aot/native --out build/native.apk
```

### 在桌面上测试导入逻辑

```powershell
New-Item -ItemType Directory -Force build/import-classes
javac --release 8 -encoding UTF-8 -d build/import-classes source/android/g3_r/GameImport.java tests/g4_r/TestGameImport.java
java -cp build/import-classes com.tew1.recomp.tew1.TestGameImport source/android/g3_r/assets/gog-files.tsv
```

基础测试无需游戏。给最后一条命令追加一个参数（自己的 GOG 安装目录）可执行真实文件测试。测试会在本项目的 `build/` 下创建临时副本，结束时清理本次临时目录，目标磁盘需要约 100 GiB 可用空间。清单只含分组、字节数、SHA-256 和相对路径。

## 2. 渲染器

需要 Git、Windows Android NDK r30（30.0.16248370，Clang 21）以及 PATH 中的 `glslangValidator` 和 `spirv-val`。验证环境用了 glslang 14.3.0 与 SPIRV-Tools 2026.4。将 `ANDROID_NDK_HOME` 指向 NDK 版本目录。

```powershell
git -c core.autocrlf=false clone --branch v2.6.2 --depth 1 --recurse-submodules https://github.com/doitsujin/dxvk.git upstream/dxvk
python -I -B tools/build_renderer.py upstream/dxvk --jobs 2
```

脚本验证主仓库和 4 个子模块的版本，把 DXVK 源码复制到新目录再打补丁。默认输出 `build/renderer/libdxvk_v262.a`。目标为 Android API 29、ARM64，启用 Armv8.2-A、RCpc 和 LSE。设备需支持相应指令集和图形功能，ABI 名称本身不足以判断兼容性。

若只想检查着色器和 D3D11 接口生成，可以跳过 NDK 编译。使用新目录避免覆盖旧结果。

```powershell
python -I -B tools/build_renderer.py upstream/dxvk --shaders-only --out build/shader-check
```

## 3. 检查原生宿主

完成第 2 节的完整构建后，取下列固定版本。Windows 端还要有系统 D3DCompiler 47 和支持拉丁字母的键盘布局。

```powershell
git -c core.autocrlf=false clone https://github.com/NightSightProductions/Recomp-Framework.git upstream/Recomp-Framework
git -C upstream/Recomp-Framework checkout --detach 6ed4f200b54deb00b8692beedc84c22438deb922
git -c core.autocrlf=false clone https://github.com/raynorpat/libbink2.git upstream/libbink2
git -C upstream/libbink2 checkout --detach dc30c1cdbd40ee6c9b19806d10c5c4899ec53576
python -I -B tools/check_host.py
```

如已持有这些版本，可用 `--dxvk`、`--framework`、`--bink`、`--renderer` 指定路径。修改桥接、Android 或 DXVK 源码后请先用新的 `--out` 重建渲染器，再将同一路径传给 `--renderer`。

检查脚本用本机 Win32 API 生成临时字符、界面度量和键盘映射表，用项目的三角形测试着色器验证探针编译。它检查 568 个 ARM64 C++ 虚函数槽位、编译原生宿主与解码器并链接 Vulkan 加载器。此项检查仅用空的游戏专属异常处理表和着色器缓存，导入表也只包含已实现的绑定。检查完毕会清理这些临时文件。

## 4. 可选的本地静态重编译

仅对自己的 GOG 安装操作。当前版本要求 `EvilWithin.exe` 大小为 38,104,064 字节，SHA-256 为 `727d19780cc40071575d42829c3ab5d96bc61fe7be90cadd635f0168ded077bb`。其他版本需要重新验证映射和接口。

准备好第 3 节中的 Recomp-Framework 和 NDK。开发环境使用 capstone 5.0.9、pefile 2024.8.26、lief 1.0.0 和 pyelftools 0.33。请将下方路径换成实际安装目录。

```powershell
python -m pip install capstone==5.0.9 pefile==2024.8.26 lief==1.0.0 pyelftools==0.33
$env:TEW1_GAME_DIR = 'D:\Games\The Evil Within'
python -I -B source/tools/audit_gog_pe.py
python -I -B source/static/recomp_driver.py --phase2 tew1_exe --stop-after catalog --jobs 2
```

第一条脚本只读扫描，写入本地 `docs/game_manifest.json`，其中包含安装路径。第二条解析 PE 并建立控制流目录。后续可研究 `lift`、`compile` 和 `link` 阶段，最终的 `libtew1_scale.so` 仅用于链接布局实验，仍保留未解析的宿主符号。请将生成的 C、目标文件、报告、缓存和游戏数据保留在本地。

## 手机端与桌面端的区别

[ImportScreen.java](../source/android/g3_r/ImportScreen.java) 在本体导入完成后检查运行库。[MobileAot.java](../source/android/g3_r/MobileAot.java) 核对 EXE 和工具包，在私有目录执行 [runner.c](../source/mobile_aot/runner.c)。[mobile.py](../source/mobile_aot/mobile.py) 负责分析、翻译、编译和最终链接。585 个单元按摘要检查，最终运行库保存在用户设备。手机路径与第 4 节的桌面研究命令分开。

仓库不包含商业游戏文件、生成的游戏源码或运行库、用户数据和发布签名材料。桌面宿主检查的空表只用于检查编译。请勿把本机生成的游戏产物提交到仓库。

**English summary.** To build the launcher, supply the original signed dev.17 APK with `--dev17-apk`. Its pinned native tools, compiler bundle and host objects are required. The app, manifest and resources are rebuilt locally. Use `--rebuild-decoder` to recompile the included LGPL decoder. Modified mobile scripts or decoder objects are repacked and linked at first import on the phone. The separate desktop research driver in section 4 does not produce a playable runtime.
