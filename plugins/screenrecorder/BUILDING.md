# Building the screen recorder plugin

Veyon only loads plugins which have been built for **exactly** its own version (for example a
plugin built for 4.11.7 is ignored by 4.11.8). So the plugin has to be rebuilt whenever Veyon is
updated. This document describes how.

## Windows plugin for an official Veyon release

The official Windows release of Veyon is cross-compiled on Linux with MinGW-w64, and so is this
plugin. You need a Linux system – **WSL (Ubuntu 24.04) on a Windows 11 computer works fine** –
but neither a Windows compiler nor a build of Veyon or Qt for Windows: the plugin is compiled
against the Veyon and Qt *headers* and linked directly against the DLLs taken from the official
Veyon installer.

### 1. Install the tools (once)

```bash
sudo apt-get update
```

```bash
sudo apt-get install -y --no-install-recommends git ca-certificates curl cmake ninja-build g++ \
    g++-mingw-w64-x86-64-posix binutils 7zip
```

### 2. Prepare the SDK for your Veyon version (once per Veyon version)

```bash
tools/prepare-windows-sdk.sh 4.11.7
```

This creates the directory `sdk/` (about 1 GB; about 10 minutes on a four-core computer) containing

- the unpacked official installer `veyon-<version>.0-win64-setup.exe` (downloaded from the
  Veyon releases on GitHub),
- the Veyon source code of that version,
- the source code of the Qt version used by that Veyon release (detected automatically), the
  Qt host tools `moc` and `rcc` built from it, and the Qt headers generated for Windows,
- the QCA headers,
- `sdk/env.sh` with the paths and exact Veyon version for the build.

### 3. Build

```bash
./build-windows.sh
```

The result is `dist/screenrecorder.dll`. Copy it to `C:\Program Files\Veyon\plugins\` as
described in [README.md](README.md).

To keep SDKs for several Veyon versions, give each its own directory:

```bash
tools/prepare-windows-sdk.sh 4.11.8 sdk-4.11.8
```

```bash
SDK_ENV=sdk-4.11.8/env.sh ./build-windows.sh
```

### Notes

- **Other Veyon versions:** CI currently builds and smoke-tests only Veyon 4.11.7. Add another
  exact release to the workflow matrix and verify it before treating that release as supported.
  The plugin uses Veyon 4.11's public plugin interfaces; the build uses `-Wall -Werror` and
  `--no-undefined`, so source and link incompatibilities fail the build.
- **Compiler:** the official Veyon 4.11.7 was built with GCC 14 (MinGW-w64, POSIX threads,
  msvcrt). Ubuntu 24.04 provides GCC 13 with the same configuration, which is fine: the plugin
  needs nothing from the C++ runtime that the `libstdc++-6.dll` shipped with Veyon does not
  provide. Avoid compilers *newer* than the one Veyon was built with – they may require a newer
  runtime than the one installed with Veyon.
- **What the CMake project does:** uses Veyon's own plugin build helpers and version template,
  generates `moc` and `rcc` sources, and links against the matching installer's DLLs. The exact
  source tag must match `VEYON_VERSION`; configuration fails if it does not. Paths are read from
  `sdk/env.sh` or passed as CMake cache variables by `build-windows.sh`.
- **Checking the result without Windows:** `veyon-cli.exe plugin list` and
  `veyon-cli.exe feature list` from the unpacked installer run under Wine and must list
  `ScreenRecorder` after the DLL has been copied to `sdk/veyon-win/plugins/`.

## Building as part of Veyon (Linux, or your own Windows build of Veyon)

The plugin is discovered automatically by Veyon's `plugins` directory. In-tree builds use
Veyon's own plugin build helpers:

```bash
cmake -S /path/to/veyon -B /path/to/veyon-build -G Ninja
cmake --build /path/to/veyon-build --target screenrecorder
```

On Linux the videos are written to `~/Videos/Veyon`, and `ffmpeg` is taken from the `PATH`.
The Windows standalone CMake build consumes the matching Veyon source and installer as a
read-only SDK; it does not patch or rebuild Veyon.

## Encoder test program

`tests/encoder` contains a small program for testing the FFmpeg part (`VideoEncoder`) without
Veyon. It needs the Qt 6 development packages and FFmpeg:

```bash
cmake -S tests/encoder -B build-encodertest -G Ninja
```

```bash
cmake --build build-encodertest
```

```bash
QT_QPA_PLATFORM=offscreen build-encodertest/videoencodertest /usr/bin/ffmpeg test.mp4 1920 1080 5 9 mixed
```

The arguments are: FFmpeg program, output file, width, height, frames per second, duration in
seconds and the kind of simulated screen activity (`active`, `idle` or `mixed`). The resulting
video must have the given duration.

`tests/session-user` contains a small program which prints what `SessionUserFolders` finds
out (who is logged on, which folders would be used). It only needs Qt Core; for Windows it
can be built with the same MinGW setup as the plugin, e.g.

```bash
. sdk/env.sh
x86_64-w64-mingw32-g++-posix -std=gnu++20 -O2 -DUNICODE -D_UNICODE -DQT_NO_KEYWORDS \
    -I. -I"$QT_HEADERS" -I"$QT_HEADERS/QtCore" -I"$QT_MKSPEC" \
    tests/session-user/main.cpp SessionUserFolders.cpp \
    -o session-user-test.exe -mconsole "$VEYON_WIN/Qt6Core.dll" -lwtsapi32 -ladvapi32
```

Copy the program into the Veyon folder and run it there in the same way Veyon Master is started.

## Source overview

| File | Purpose |
|---|---|
| `ScreenRecorderFeaturePlugin.*` | The plugin: toolbar/menu features, start/stop logic, messages |
| `ScreenRecordingSession.*` | One recording of one computer: own Veyon connection, frame capture, file naming |
| `VideoEncoder.*` | Pipes raw frames to an FFmpeg process (worker thread), error and stall handling |
| `SessionUserFolders.*` | Finds the personal folders of the user logged on to the desktop if Veyon Master is run by another account (Windows) |
| `ScreenRecorderConfiguration.h` | Configuration properties |
| `ScreenRecorderConfigurationPage.*` | Page in Veyon Configurator |
| `screenrecorder.qrc`, `*.png` | Icons (generated by `tools/make-icons.py`) |
