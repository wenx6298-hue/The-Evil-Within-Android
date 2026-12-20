# Third-party notices

The root [MITNC-1.0 license](LICENSE) applies to original contributions by yiyuan0729. Third-party works, including upstream portions quoted as patch context or incorporated into adaptations, retain their own terms. This snapshot distributes the project's integration code, patch scripts and notices. Obtain dependency source separately at the revisions below.

| Component | Revision and use | Terms |
| --- | --- | --- |
| [Recomp-Framework](https://github.com/NightSightProductions/Recomp-Framework/tree/6ed4f200b54deb00b8692beedc84c22438deb922) | `6ed4f200b54deb00b8692beedc84c22438deb922` · Win64 translator, shared CPU definitions and adaptation points | [MIT · NightSightProductions](LICENSES/Recomp-Framework.txt) |
| [DXVK](https://github.com/doitsujin/dxvk/tree/9d6f54a1ade20d1d27dd421024717a636f3d8c68) | `9d6f54a1ade20d1d27dd421024717a636f3d8c68` · v2.6.2 renderer and patch context | [zlib/libpng](LICENSES/DXVK.txt) |
| [DXVK Native](https://github.com/Joshua-Ashton/dxvk-native/tree/c8dc91fabd00cac11d697ccf07426e798393cd40) | `c8dc91fabd00cac11d697ccf07426e798393cd40` · earlier integration and Android WSI background | [zlib/libpng](LICENSES/DXVK-Native.txt) |
| [libbink2](https://github.com/raynorpat/libbink2/tree/dc30c1cdbd40ee6c9b19806d10c5c4899ec53576) | `dc30c1cdbd40ee6c9b19806d10c5c4899ec53576` · external decoder for video and audio | [LGPL 2.1 text](LICENSES/libbink2-LGPL-2.1.txt) · [upstream credits](https://github.com/raynorpat/libbink2/blob/dc30c1cdbd40ee6c9b19806d10c5c4899ec53576/README.md) |

## Changes and external dependencies

- [DXVK patch script](source/gfx/dxvk_v262/port.py) modifies a local copy for Android WSI, presentation and recovery, Vulkan capability checks, DXBC handling and frame generation. The adapted renderer is a modified version of DXVK. The build uses the header submodules pinned by that checkout, including [MinGW DirectX headers](https://github.com/Joshua-Ashton/mingw-directx-headers/tree/9df86f2341616ef1888ae59919feaa6d4fad693d), [SPIR-V Headers](https://github.com/KhronosGroup/SPIRV-Headers/tree/8b246ff75c6615ba4532fe4fde20f1be090c3764) and [Vulkan Headers](https://github.com/KhronosGroup/Vulkan-Headers/tree/234c4b7370a8ea3239a214c9e871e4b17c89f4ab).
- [Host check](tools/check_host.py) adjusts the KB2i audio format flag in a temporary copy of libbink2. The decoder and changes to its source remain under the applicable upstream terms. No decoder binary is provided here.
- Packaging or distributing a combined build requires a separate review of the components, modifications and corresponding source obligations. The root license does not convey rights to proprietary game code, assets, third-party drivers, trademarks or generated game translations.

The project is independent of the original game's developers and publishers.
