<p align="center">
  <img src="assets/icon.svg" alt="Purrallax" width="96" height="96" />
</p>

<h1 align="center">Purrallax</h1>

<p align="center">
  Lightweight live wallpaper engine written in <a href="https://github.com/anomalyco/blood">Blood</a>.
</p>

<p align="center">
  <a href="https://github.com/rezhox/purrallax/releases">Releases</a> ·
  <a href="https://github.com/rezhox/purrallax-wallpapers">Community</a> ·
  <a href="#build">Build</a>
</p>

- **Linux (Wayland & X11):** Depth-map parallax and hardware-decoded video (`VA-API` → `DMA-BUF`, no EGL/Mesa/mpv) with an X11 fallback host (`purrallax-x11`), multi-monitor span/per-display support, portrait mobile grids, aspect-ratio preview, and native GTK 4 / libadwaita UI
- **Windows:** WorkerW/D3D11/NV12 host with tray controls, per-monitor DPI, drag-and-drop video switching, and Inno Setup installer
- **Android:** `304 KB` R8-shrunk APK using zero-copy `MediaCodec` direct-to-`WallpaperService` `Surface`, proper `codec.flush()` looping, Battery Saver static frame fallback with auto-resume on charge, live `fps_cap` / `Eco frame skip (15 fps cap)` / `Low-memory mode` controls, draggable bottom-sheet previews, and floating frosted pill navigation
- **Shared Core:** `libpurrallax_core` written in Blood (`0.0.27`) across Linux, Windows, Android, and iOS; unloads decode workers when paused or occluded

![Purrallax](design/desktop.png)

## Install

### Linux

Download the latest `.deb` from [Releases](https://github.com/rezhox/purrallax/releases):

```bash
sudo apt install ./purrallax_*.deb
```

On GNOME Wayland, log out and back in once so the bundled extension (`purrallax-anchor@purrallax.local`) loads. On X11 sessions, Purrallax automatically uses `purrallax-x11`.

```bash
purrallax        # open UI
purrctl status   # daemon status
purrctl pause    # pause wallpaper
purrctl resume   # resume wallpaper
```

### Android

Download `purrallax-<version>-android-arm64-v8a.apk` from [Releases](https://github.com/rezhox/purrallax/releases) (or build locally below) and install it:

```bash
adb install -r purrallax-android-arm64-v8a.apk
```

Measured on a physical MediaTek device (`I2404`, Android 15, `Katana Forest` `720×1280` `30 fps`):

| Metric | Value |
| --- | ---: |
| APK size (R8 + resource shrinking) | `304 KB` |
| Total PSS (live video + UI open) | `60.4 MB` (`GL mtrack 4.4 MB`, `Java Heap 1.1 MB`, `EGL mtrack 23.4 MB`) |
| GPU memory | `6.0 MB` (`p50 4ms`, `p99 7ms`) |
| Steady-state CPU (8 cores, prior `v0.2.9` sample) | `~3.0%` total (`purrallax-codec 3.5%` of 1 core) |

Note: `EGL mtrack` (`~23.4 MB`) is MediaTek's hardware decoder surface floor for `720×1280` video.

### Windows

Download `purrallax-<version>-windows-setup.exe` from [Releases](https://github.com/rezhox/purrallax/releases) and run it. Purrallax starts from the tray with no arguments, remembers your last video, and shows a tray icon:

- **Right-click the tray icon** → *Select wallpaper...*, *Pause/Resume*, *Reload*, *Exit*
- Drag and drop a video file onto the desktop to switch wallpapers
- Command line: `purrallax-win.exe [video.mp4] [max_fps]` or `purrallax-win.exe --select|--pause|--resume|--toggle|--reload|--quit|--status`
- Settings: `%APPDATA%\Purrallax\purrallax.cfg` (`video`, `fps`, `mode`: `0` cover, `1` contain, `2` stretch, `paused`)

Windows 10/11, a GPU with D3D11 (WARP software fallback included), and Media Foundation codecs for your video format are required. Add `--console` to print diagnostic output to the parent console.

## Build

### Linux

Requires `blood` (`0.0.27`), `clang`, `wayland-protocols`, `libwayland-dev`, `libegl-dev`, `libgles-dev`, `libva-dev`, `libdrm-dev`, `libx11-dev`, `libxrandr-dev`, `libavformat-dev`, `libavcodec-dev`, `libavutil-dev`, and `libswscale-dev`.

```bash
blood check
blood test
./scripts/build_linux.sh
./packaging/linux/build_deb.sh 0.3.1 amd64
```

### Android

Requires `blood` (`0.0.27`), JDK 17 or 21, Android SDK (`android-35`), NDK `r28c` (`28.2.13676358`), and Gradle `8.10.2`:

```bash
JNI="android/app/src/main/jniLibs/arm64-v8a"
mkdir -p "$JNI" dist
blood build purrallax_core_abi --release --target android-arm64 --emit cdylib -o "$JNI/libpurrallax_core.so"
"$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android28-clang" \
  -O2 -shared -fPIC android/app/src/main/cpp/purrallax_jni.c \
  -L"$JNI" -lpurrallax_core -llog -Wl,-rpath,'$ORIGIN' -o "$JNI/libpurrallax_jni.so"
(cd android && gradle --no-daemon assembleRelease -PversionName="0.3.1" -PversionCode="29")
cp android/app/build/outputs/apk/release/app-release.apk dist/purrallax-android-arm64-v8a.apk
```

### Windows

Requires [Blood 0.0.27](https://github.com/anomalyco/blood/releases), **LLVM/Clang 16+** (Blood invokes `clang.exe` to lower IR), **Visual Studio Build Tools** with MSVC x64 + Windows SDK, and optionally **Inno Setup 6** for the installer:

```powershell
winget install --id Gyan.LLVM --source winget
winget install --id Microsoft.VisualStudio.2022.BuildTools --source winget `
  --override "--wait --passive --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"
winget install --id JRsoftware.InnoSetup --source winget
```

Install Blood from the releases page and put `blood.exe` on `PATH`, then run:

```powershell
blood check
blood test
powershell -ExecutionPolicy Bypass -File scripts\build_windows.ps1 -Version 0.3.1
```

This produces `dist\windows-x86_64\purrallax-win.exe`, `dist\windows-x86_64\purrallax_core.dll`, `dist\purrallax-<version>-windows-x86_64.zip`, and `dist\purrallax-<version>-windows-setup.exe`.

## Community

Wallpapers are hosted and moderated at [rezhox/purrallax-wallpapers](https://github.com/rezhox/purrallax-wallpapers). If you own rights to a listed wallpaper and want it removed, open an issue there with the wallpaper ID and it will be taken down promptly.

## License

[MIT](LICENSE)
