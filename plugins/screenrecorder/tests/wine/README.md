# Testing the Windows build under Wine

These helpers were used to test the Windows DLL without a Windows computer: the official
Windows programs of Veyon (taken from the unpacked installer, see `tools/prepare-windows-sdk.sh`)
run under Wine and connect to a Veyon Server running natively on Linux.

They are test tools only and not part of the plugin.

| File | Purpose |
|---|---|
| `mscms_stub.c` | Wine 9 lacks one function of `mscms.dll` which the Windows platform plugin of Qt 6.12 imports. This stub is built as `mscms.dll`, placed next to the Veyon programs and enabled with `WINEDLLOVERRIDES=mscms=n`. |
| `ffmpeg-standin.c` | Built as `ffmpeg.exe` and placed in the Veyon program directory. Wine cannot connect a Windows pipe to a native Linux process, so this program forwards its arguments and its standard input over TCP (127.0.0.1:17999) to the bridge. |
| `ffmpeg-bridge.py` | Runs natively, receives the data of the stand-in and feeds it to the Linux `ffmpeg`. Output paths on Wine's `Z:` drive are converted to Linux paths. Usage: `python3 ffmpeg-bridge.py bridge.log` |

Build commands:

```bash
x86_64-w64-mingw32-gcc-posix -shared -O2 -o mscms.dll mscms_stub.c -Wl,--kill-at
```

```bash
x86_64-w64-mingw32-gcc-posix -O2 -Wall -o ffmpeg.exe ffmpeg-standin.c -lws2_32 -static
```

Veyon is configured in the Wine prefix with `veyon-cli.exe` (`config set Authentication/Method 1`,
`authkeys import`, `networkobjects add`, `config set ScreenRecorder/OutputDirectory 'Z:\some\dir'`),
then `veyon-master.exe` is started and operated like on Windows. With this setup everything in
the plugin runs as on Windows (process start, argument passing, pipe handling, file names); only
the encoder itself is the Linux FFmpeg.
