# Third-party notices

The root [MITNC-1.0 license](LICENSE) applies to original contributions by yiyuan0729. Third-party works, including upstream portions quoted as patch context or incorporated into adaptations, retain their own terms. The dev.17 launcher contains a local compiler, dependencies and individual link inputs. Its assets/LICENSES directory contains the bundled notices. The following revisions identify the sources and modifications.

| Component | Revision and use | Terms |
| --- | --- | --- |
| [Recomp-Framework](https://github.com/NightSightProductions/Recomp-Framework/tree/6ed4f200b54deb00b8692beedc84c22438deb922) | `6ed4f200b54deb00b8692beedc84c22438deb922` · Win64 translator, shared CPU definitions and adaptation points | [MIT · NightSightProductions](LICENSES/Recomp-Framework.txt) |
| [DXVK](https://github.com/doitsujin/dxvk/tree/9d6f54a1ade20d1d27dd421024717a636f3d8c68) | `9d6f54a1ade20d1d27dd421024717a636f3d8c68` · v2.6.2 renderer and patch context | [zlib/libpng](LICENSES/DXVK.txt) |
| [DXVK Native](https://github.com/Joshua-Ashton/dxvk-native/tree/c8dc91fabd00cac11d697ccf07426e798393cd40) | `c8dc91fabd00cac11d697ccf07426e798393cd40` · earlier integration and Android WSI background | [zlib/libpng](LICENSES/DXVK-Native.txt) |
| [libbink2](https://github.com/raynorpat/libbink2/tree/dc30c1cdbd40ee6c9b19806d10c5c4899ec53576) | `dc30c1cdbd40ee6c9b19806d10c5c4899ec53576` · [Android decoder source and changes](third_party/libbink2) | [LGPL 2.1 text](LICENSES/libbink2-LGPL-2.1.txt) · [upstream credits](https://github.com/raynorpat/libbink2/blob/dc30c1cdbd40ee6c9b19806d10c5c4899ec53576/README.md) |
| [CPython](https://www.python.org/downloads/release/python-3145/) | 3.14.5 · Android ARM64 interpreter, selected standard library modules and dependencies | Python.txt |
| [Zig](https://ziglang.org/download/) | 0.15.2 · AArch64 compiler driver, Clang and LLD | Zig.txt |
| [Capstone](https://github.com/capstone-engine/capstone) | 5.0.9 · x86 decoder and Python bindings | Capstone.txt, Capstone-Python.txt and Capstone-LLVM.txt |
| [pefile](https://pypi.org/project/pefile/2024.8.26/) | 2024.8.26 · PE reader | pefile.txt |
| [Android NDK](https://developer.android.com/ndk/downloads) | r30 · selected headers, API 29 stubs, runtime and toolchain components | Android-NDK.txt and Android-NDK-toolchain.txt |

[Complete decoder sources and relinking instructions for dev.17](https://github.com/wenx6298-hue/The-Evil-Within-Android/tree/v0.1.0-dev.17/third_party/libbink2)

## Changes and external dependencies

- [DXVK patch script](source/gfx/dxvk_v262/port.py) modifies a local copy for Android WSI, presentation and recovery, Vulkan capability checks, DXBC handling and frame generation. The adapted renderer is a modified version of DXVK. The build uses the header submodules pinned by that checkout, including [MinGW DirectX headers](https://github.com/Joshua-Ashton/mingw-directx-headers/tree/9df86f2341616ef1888ae59919feaa6d4fad693d), [SPIR-V Headers](https://github.com/KhronosGroup/SPIRV-Headers/tree/8b246ff75c6615ba4532fe4fde20f1be090c3764) and [Vulkan Headers](https://github.com/KhronosGroup/Vulkan-Headers/tree/234c4b7370a8ea3239a214c9e871e4b17c89f4ab).
- [libbink2](third_party/libbink2) uses the KB2i audio adjustment described in its README and remains under LGPL-2.1-or-later. The launcher includes separate decoder objects. [Build and relink](docs/BUILD.md) with local modifications.
- The [mobile build](source/mobile_aot) adapts Recomp-Framework for a single-process discovery pass and a lightweight PE reader. The launcher links the Android host, renderer and decoder with the user's locally translated game at import time. [Pinned downloads](source/mobile_aot/fetch.py) and [native tools](source/mobile_aot/compile_native.py) describe the offline toolchain.
- No rights to the game, its assets, third-party drivers, trademarks or translated game code are conveyed by the root license.

The project is independent of the original game's developers and publishers.
