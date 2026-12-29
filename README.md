<p align="center">
  <img src=".github/agency-banner.png" alt="Agency" width="640">
</p>

<p align="center">
  <em>Crackdown</em> (Xbox 360) running natively on Android.
</p>

Agency turns your own copy of the game into native ARM64 code, directly on your device. It is based on
[crackdown-xbox360-recompiled](https://github.com/saulob/crackdown-xbox360-recompiled) by SauloB.

> [!NOTE]
> Agency is in early development and has only been tested on an AYN Odin 3. No game files are included.

## Features

- **Graphics profiles**: 720p, 1080p or 1440p, up to 60 fps.
- **Quick menu** while playing: brightness, volume, resolution and frame limit.
- **Cheats** and field of view.
- **Achievements**.

## Requirements

- Android 13 or later (arm64) with Vulkan 1.1
- 9 GB of free space
- A controller
- Your own copy of the game, as an ISO file

## Installation

1. Download the APK from the [latest release](https://github.com/RickyTr99/agency/releases/latest) and install it.
2. Tap **Install game** and choose your copy.
3. Wait for the game to be built, about two minutes on an Odin 3, then press **Play**.

While playing, **Back** or **L3 + R3** opens the quick menu.

## How it works

- **Game**: the ReXGlue recompiler translates the game's executable to C++, then clang compiles it on the device.
- **Engine**: the ReXGlue runtime, derived from Xenia, with a Vulkan renderer written for this game.
- **App**: Java and Android views.

## Building

Requires JDK 17, Python 3, Ninja and the Android SDK with platform 36, NDK 29.0.14206865 and CMake 3.31.6.

```sh
git clone https://github.com/RickyTr99/agency.git
cd agency
ANDROID_HOME=/path/to/sdk ./build.sh
```

The APK is written to `android/app/build/outputs/apk/debug/`. On Windows, use Git Bash.

## Credits

- [crackdown-xbox360-recompiled](https://github.com/saulob/crackdown-xbox360-recompiled) by SauloB (GPL-2.0)
- ReXGlue SDK by Tom Clay, derived from [Xenia](https://xenia.jp) ([license](engine/LICENSE))
- [LLVM](https://llvm.org) (Apache-2.0 with LLVM exceptions), packaged by [Termux](https://github.com/termux/termux-packages)
- [SDL](https://github.com/libsdl-org/SDL), [FFmpeg](https://ffmpeg.org) and the other libraries in `engine/thirdparty`
- [Liberation Sans](https://github.com/liberationfonts/liberation-fonts) and
  [Noto Sans CJK](https://github.com/notofonts/noto-cjk) (OFL), used in the game
- [Outfit](https://github.com/Outfitio/Outfit-Fonts) (OFL), used in the banner

Agency is not affiliated with Microsoft or the developers of the game.

## License

[GPL-2.0](LICENSE)
