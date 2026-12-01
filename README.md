# PitahayaDS

<img src="PitahayaDS-logo.png" width="128" alt="PitahayaDS dragon fruit icon">

PitahayaDS is an unofficial fork of [melonDS Android](https://github.com/rafaelvcaetano/melonDS-android), built for fun on a Redmi Pad 2. It uses the [melonDS core](https://github.com/melonDS-emu/melonDS) via the [upstream Android core](https://github.com/rafaelvcaetano/melonDS-android-lib).

[Download the signed v1.2 ARM64 APK](https://github.com/ZachyTemp/PitahayaDS/releases/download/v1.2/PitahayaDS-1.2-arm64.apk) · [Release notes and source archive](https://github.com/ZachyTemp/PitahayaDS/releases/tag/v1.2)

## What’s new in v1.2

- **Online multiplayer for two players.** Host an **Online room** and share its six-letter code. Both players need PitahayaDS v1.2 and the same ROM. Online rooms use a direct connection, so some network configurations can prevent a join. A room join was verified with a Redmi Pad 2 on Wi-Fi and a Redmi Note 12 on mobile data.
- **Same Wi-Fi or hotspot.** Host a room and share the displayed IP address. On the other device, choose **Join by IP address**. After connecting in either mode, select **Start NetSync** on both devices, then open multiplayer inside the game.
- **Temporary multiplayer saves.** Each player brings a copy of their own save, including unlocked characters and karts in Mario Kart DS. When the session ends, the emulator returns to the original solo save.
- **Lower graphics load in multiplayer.** NetSync uses software rendering at native resolution. Supported two-player VS races in Mario Kart DS USA can use a faster path that runs one emulated DS per device once the race is synchronized.
- **Simpler multiplayer menus.** The top-level menu has **Exit**. Submenus and errors use **Back**, so a failed join returns you to the relevant multiplayer menu.

## Solo play and controls introduced in v1.1

- **Potato mode** in Settings → Video. It redraws 3D on alternate frames and uses 1× internal resolution in OpenGL. Game timing, audio, and 2D graphics keep their usual update rates. 3D motion can look less smooth. The mode is off by default.
- **Controller-to-touch mapping** for games like Dementium II. Configure a right-stick aim area and map buttons to touchscreen targets.
- **Renderer changes** that reduce redundant OpenGL texture uploads and skip irrelevant polygons in the software renderer.

In one short uncapped Mario Kart DS replay on a Redmi Pad 2, Potato mode raised the median from 81 to 97 emulated FPS in OpenGL and from 81 to 107 in software. These are fast-forward measurements within PitahayaDS. The regular 4× OpenGL run held about 60 presented FPS, with no clear gain over the previous build of the fork.

PitahayaDS installs beside official melonDS. Its settings and controller mappings are separate. For saves in shared storage, choose the corresponding folder and grant PitahayaDS access.

AI assisted with the implementation and generated the app icon. Device testing covered Mario Kart DS and loading a Dementium II save. If you report a problem, please include your device, game, renderer, and whether Potato mode was on.

## Credits

- The melonDS and melonDS Android contributors built the emulator and Android port that PitahayaDS is based on. [melonDS](https://github.com/melonDS-emu/melonDS) · [melonDS Android](https://github.com/rafaelvcaetano/melonDS-android)
- SapphireRhodonite and the WatermelonDS contributors for the Android DS local multiplayer work that informed this fork. [WatermelonDS](https://github.com/SapphireRhodonite/WatermelonDS)
- hydr0fx and the melonDS-Multiplayer contributors for the desktop multiplayer and NetSync work that PitahayaDS adapted for Android. [melonDS-Multiplayer](https://github.com/hydr0fx/melonDS-Multiplayer)
- NeytotheNey for sharing melonadeDS as an OpenGL and Compute reference and pointing out further display-capture optimizations. [melonadeDS](https://github.com/NeytotheNey/melonadeDS)
- Gilead Kutnick (Exophase), the developer of DraStic, wrote the replacement Nintendo DS BIOS for the ARM7 and ARM9 processors that PitahayaDS includes through melonDS. [BIOS copyright and license notice](https://github.com/ZachyTemp/PitahayaDS/blob/pitahaya-core/freebios/drastic_bios_readme.txt)
- The ENet contributors for the networking library used by multiplayer rooms. [ENet](https://github.com/lsalzman/enet)
- Zachy (ZachyTemp) maintains PitahayaDS. Thanks to the players who tried early builds and shared feedback.

## Building

```sh
git clone --recursive https://github.com/ZachyTemp/PitahayaDS.git
cd PitahayaDS
```

To build a specific release, add its tag to the clone command with `--branch`, for example `--branch v1.2`.

Use JDK 21, Android SDK 36, Android Build Tools 36.0.0, Android NDK 28.0.13004108, and CMake 3.22.1. The source archive in the release includes the local signing configuration instructions. Build the ARM64 release with `./gradlew :app:assemblePlayStoreProdRelease` (use `gradlew.bat` on Windows). The APK is written to `app/build/outputs/apk/playStoreProd/release/`.

See [UPSTREAM.md](UPSTREAM.md) for the original documentation, and [LICENSE](LICENSE) and the [native core license](https://github.com/ZachyTemp/PitahayaDS/blob/pitahaya-core/LICENSE) for licensing.
