# PitahayaDS

<img src="PitahayaDS-logo.png" width="128" alt="PitahayaDS dragon fruit icon">

PitahayaDS is an unofficial fork of [melonDS Android](https://github.com/rafaelvcaetano/melonDS-android), built for fun on a Redmi Pad 2. It uses the [melonDS core](https://github.com/melonDS-emu/melonDS) via the [upstream Android core](https://github.com/rafaelvcaetano/melonDS-android-lib).

[Download the signed ARM64 APK](https://github.com/ZachyTemp/PitahayaDS/releases/download/v1.1/PitahayaDS-1.1-arm64.apk) · [Release notes and source archive](https://github.com/ZachyTemp/PitahayaDS/releases/tag/v1.1)

## What’s in 1.1

- **Potato mode** in Settings → Video. It redraws 3D on alternate frames and uses 1× internal resolution in OpenGL. Game timing, audio, and 2D graphics keep their usual update rates. 3D motion can look less smooth. The mode is off by default.
- **Controller-to-touch mapping** for games like Dementium II. Configure a right-stick aim area and map buttons to touchscreen targets.
- **Renderer changes** that reduce redundant OpenGL texture uploads and skip irrelevant polygons in the software renderer.

In one short uncapped Mario Kart DS replay on a Redmi Pad 2, Potato mode raised the median from 81 to 97 emulated FPS in OpenGL and from 81 to 107 in software. These are fast-forward measurements within PitahayaDS. The regular 4× OpenGL run held about 60 presented FPS, with no clear gain over the previous build of the fork.

PitahayaDS installs beside official melonDS. Its settings and controller mappings are separate. For saves in shared storage, choose the corresponding folder and grant PitahayaDS access.

AI assisted with the implementation and generated the app icon. Device testing covered Mario Kart DS and loading a Dementium II save. If you report a problem, please include your device, game, renderer, and whether Potato mode was on.

## Credits

- The melonDS and melonDS Android contributors built the emulator and Android port that PitahayaDS is based on. [melonDS](https://github.com/melonDS-emu/melonDS) · [melonDS Android](https://github.com/rafaelvcaetano/melonDS-android)
- Gilead Kutnick (Exophase), the developer of DraStic, wrote the replacement Nintendo DS BIOS for the ARM7 and ARM9 processors that PitahayaDS includes through melonDS. [BIOS copyright and license notice](https://github.com/ZachyTemp/PitahayaDS/blob/pitahaya-core/freebios/drastic_bios_readme.txt)

## Building

```sh
git clone --recursive https://github.com/ZachyTemp/PitahayaDS.git
cd PitahayaDS
```

To build a specific release, add its tag to the clone command with `--branch`, for example `--branch v1.1`.

Use JDK 21, Android SDK 36, Android Build Tools 36.0.0, Android NDK 28.0.13004108, and CMake 3.22.1. The source archive in the release includes the local signing configuration instructions. Build the ARM64 release with `./gradlew :app:assemblePlayStoreProdRelease` (use `gradlew.bat` on Windows). The APK is written to `app/build/outputs/apk/playStoreProd/release/`.

See [UPSTREAM.md](UPSTREAM.md) for the original documentation, and [LICENSE](LICENSE) and the [native core license](https://github.com/ZachyTemp/PitahayaDS/blob/pitahaya-core/LICENSE) for licensing.
