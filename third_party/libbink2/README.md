# libbink2 for Android ARM64

The decoder source and headers in `src/` correspond to the eleven separate
`link/bink2*.c.o` objects in the dev.17 launcher’s `assets/compiler.zip`.
The upstream project is [libbink2 by Pat Raynor](https://github.com/raynorpat/libbink2/tree/dc30c1cdbd40ee6c9b19806d10c5c4899ec53576).
This directory uses [LGPL-2.1-or-later](LICENSE). The repository's MITNC
terms do not apply to this library or its modifications.

On 2026-12-20 yiyuan0729 changed `bink2.c` to set the `version_2` parameter
to zero for KB2i audio. The ARM64 build uses NEON and signed char.
The encoder, SSE2 implementation, applications and sample media are unused.

[Upstream attribution](https://github.com/raynorpat/libbink2/blob/dc30c1cdbd40ee6c9b19806d10c5c4899ec53576/docs/bink2.md#attribution) includes

- FFmpeg video decoder, copyright © 2014 Konstantin Shishkov and © 2019 Paul B Mahol.
- FFmpeg audio decoder, copyright © 2007–2011 Peter Ross and © 2009 Daniel Verkamp.

## Modify, rebuild and relink

See the [build instructions](../../docs/BUILD.md) for Windows and the dev.17
bootstrap APK. Edit the decoder sources here as needed. Set `ANDROID_NDK_HOME`
to NDK r30 and use `tools/build_launcher.py --dev17-apk <path> --rebuild-decoder`.
The script compiles the files using [android-flags.txt](android-flags.txt), replaces
the decoder objects in a copy of the compiler archive and updates its integrity key.
Sign the new APK with your own key and use a separate test device or profile.
With a fresh import of your own compatible GOG installation, the launcher links
the objects locally using [mobile.py](../../source/mobile_aot/mobile.py).
The integration permits modification for your own use and reverse engineering
for debugging those modifications as provided under the LGPL.
