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

### 构建独立启动器 APK

额外设置第 2 节所述的 `ANDROID_NDK_HOME`，用于编译小型 Vulkan 辅助库。无需下载 DXVK 或准备游戏。

```powershell
python -I -B tools/build_launcher.py
```

默认输出 `build/TEW-Launcher-unsigned.apk`。若要生成可安装的包，使用自己的本地密钥库，并通过仅在当前进程可用的 `TEW1_SIGNING_PASSWORD` 提供口令。脚本要求密钥与密钥库口令相同。请勿将口令或密钥库写入源码。

```powershell
python -I -B tools/build_launcher.py --keystore ..\my-launcher.p12 --alias launcher --out build/my-launcher.apk
```

使用不同密钥签名的包不能直接更新已有同名应用。不要为此删除已有数据。见[导入步骤与运行库要求](IMPORT.md)。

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

## 公开范围

本快照不含开发机上的特定游戏代码修补步骤、生成的异常处理入口、游戏着色器缓存、完整游戏链接和签名流水线，也没有开发版安装包。不能用测试用空表或布局实验库替代实际游戏运行所需的数据。设备测试记录来自本地开发版，详见[帧生成测试](FRAME_GENERATION.md)。

**English summary.** The first three sections are independent of game data. Use a fresh output directory for each renderer build. The host test compiles the handwritten code against temporary fixtures. The optional static driver requires your own matching GOG executable and produces local research artifacts. Building a playable APK is outside the current public build scripts.
