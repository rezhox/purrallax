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

- **Linux (Wayland & X11):** Zero-EGL VA-API → `DMA-BUF` (`NV12`) video wallpapers with software `wl_shm` fallback and X11 host (`purrallax-x11`), depth-map parallax, multi-monitor span/per-display layout, GPU `h264_vaapi` 4K→1080p optimization, async Apply with animated logo states (`Optimizing…` / `Applying…` / `Applied`), in-place `pause`/`resume` (no small-window flash on fullscreen exit), PTS stall rebasing (no fast-forward after overview/app-drawer), and native GTK 4 / libadwaita UI
- **Desktop Integration (Linux):**
  - **GNOME Wayland (48–51):** Bundled `purrallax-anchor@purrallax.local` (MIT) anchors worker windows behind desktop icons, hides them in overview/workspace switches, and sends fullscreen/covered/lock IPC. Optional separate GPL-3.0 `purrallax-shell-blur` fork of `aunetx/blur-my-shell` reads `~/.config/purrallax/bars.conf` for dynamic Dual Kawase blur, translucent-only mode (with unblurred overview/app-drawer wallpaper), and system accent color consistency.
  - **KDE Plasma 6 Wayland:** Pure Blood/C `purrallax-video` exports raw zero-copy `DRM PRIME 2` `NV12` DMA-BUFs (`PURR_FRAME_SOCK` + `SCM_RIGHTS`) into a `69 KB` native Qt6 Quick QML bridge (`dev.purrallax.bridge` / `libpurrallaxbridge.so`, `EGLImage` → `GL_TEXTURE_EXTERNAL_OES`) hosted inside `dev.purrallax.transparent` — **zero `QtMultimedia`, zero FFmpeg, and zero CPU pixel copies inside `plasmashell`**, desktop icons stay visible, and live taskbar blur works. Paired with a runtime-generated `purrallax-glass` Plasma theme overlay (no LGPL assets vendored) and an event-driven KWin 6 fullscreen/covered pause watcher (`purrallax-pause` + `purrallax_kde_watch.py`).
- **Windows:** WorkerW/D3D11/NV12 host with tray controls, per-monitor DPI, drag-and-drop video switching, Inno Setup installer, and `WCA_ACCENT_POLICY` translucent/blur support for taskbar, Start, Search, Quick Settings, and menus
- **Android:** `304 KB` R8-shrunk APK using zero-copy `MediaCodec` direct-to-`WallpaperService` `Surface`, proper `codec.flush()` looping, Battery Saver static fallback with auto-resume on charge, live `fps_cap` / eco options, draggable bottom-sheet previews, and floating frosted pill navigation
- **Shared Core:** `libpurrallax_core` written in Blood (`0.0.27`) across Linux, Windows, Android, and iOS. Includes `core/appearance.blood` (`Translucent top bar and dock` + `Dynamic bar blur`, where dynamic blur requires translucent bars enabled first) and atomic `bars.conf` persistence

![Purrallax](design/desktop.png)

## Install

### Linux

Download the latest `.deb` from [Releases](https://github.com/rezhox/purrallax/releases):

```bash
sudo apt install ./purrallax_*.deb
```

- **GNOME Wayland:** Log out and back in once so `purrallax-anchor@purrallax.local` (and optional `purrallax-shell-blur@purrallax.local`) loads.
- **KDE Plasma 6 Wayland:** Uses `dev.purrallax.transparent` (`/usr/share/plasma/wallpapers/`), the `69 KB` `dev.purrallax.bridge` Qt6 Quick plugin (`/usr/lib/x86_64-linux-gnu/qt6/qml/dev/purrallax/bridge/`), `purrallax-pause` (`/usr/share/kwin/scripts/`), and KWin blur automatically. Zero `QtMultimedia` required.
- **X11:** Automatically falls back to `purrallax-x11`.

```bash
purrallax                                 # open UI
purrctl status                            # daemon status
purrctl pause                             # pause wallpaper
purrctl resume                            # resume wallpaper
purrctl config translucent_bars 1         # enable translucent bars
purrctl config dynamic_blur 1             # enable dynamic blur (requires translucent_bars=1)
```

Settings live under `~/.config/purrallax/` (`config.json`, `bars.conf`, `display.conf`).

#### Measured on Linux (Intel Iris Xe TGL GT2, 8 logical cores, 1080p video)

5-second steady-state sample (`smaps_rollup` PSS, `VmRSS`, `/proc/<pid>/stat` delta CPU):

| Process | PSS | RSS | CPU (1 core) | CPU (total) |
| --- | ---: | ---: | ---: | ---: |
| `purrallaxd` | `0.4 MB` | `2.3 MB` | `0.00%` | `0.00%` |
| `purrallax-video` (`VA-API` → `DMA-BUF`, `wlr_layer_shell`, standalone) | `25.2 MB` | `50.9 MB` | `1.39%` | `0.17%` |
| `purrallax-video` (zero-copy `DMA-BUF` → KDE Plasma 6, 1080p 60 fps) | `35.4 MB` | `51.8 MB` | `2.60%` | `0.32%` |
| `purrallax_kde_watch.py` (KWin D-Bus watcher) | `18.3 MB` | `29.9 MB` | `0.00%` | `0.00%` |
| `plasmashell` (Plasma 6.7.5 + zero-copy `EGLImage`, **no `QtMultimedia`**) | `240.9 MB` | `344.8 MB` | `19.77%` | `2.47%` |
| *Previous:* `purrallax-video` (`memfd` CPU copy feed) | `55.2 MB` | `79.5 MB` | `49.68%` | `6.21%` |
| *Previous:* `plasmashell` (`QtMultimedia` 1080p) | `428.2 MB` | `552.9 MB` | `16.93%` | `2.12%` |

- **Purrallax-only total PSS on KDE Plasma 6:** **`54.1 MB`** (`35.4` + `0.4` + `18.3` MB — excluding KDE's own `plasmashell` process).
- Zero-copy DMA-BUF `EGLImage` import cut `purrallax-video` CPU **19×** (`49.68%` → **`2.60%`** of 1 core; `0.32%` total) and cut `plasmashell` PSS by **`187.3 MB`** vs `QtMultimedia` (`428.2 MB` → `240.9 MB`).
- `h264_vaapi` 4K→1080p optimization (`minecraft-sunset.3840x2160.mp4`, `12 MB` → `11 MB`): **`1.27 s`** wall time (`0.46 s` user CPU).
- `intel_gpu_top` was not installed during this run, so GPU utilization % is not reported here.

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
./packaging/linux/build_deb.sh 0.3.3 amd64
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
(cd android && gradle --no-daemon assembleRelease -PversionName="0.3.3" -PversionCode="31")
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
powershell -ExecutionPolicy Bypass -File scripts\build_windows.ps1 -Version 0.3.3
```

This produces `dist\windows-x86_64\purrallax-win.exe`, `dist\windows-x86_64\purrallax_core.dll`, `dist\purrallax-<version>-windows-x86_64.zip`, and `dist\purrallax-<version>-windows-setup.exe`.

## Limitations

- **KDE Plasma 6 Wayland:** `purrallax-video` exports zero-copy `NV12` DMA-BUFs (`PURR_FRAME_SOCK`, `memfd` fallback when VA-API is absent) into `libpurrallaxbridge.so` (`EGLImage` → `GL_TEXTURE_EXTERNAL_OES`) inside `DesktopView` because Plasma's `DesktopView` is opaque on Wayland. `purrallax-glass` generates translucent panel/popup SVGs dynamically from Breeze's installed `default` theme.
- **GNOME Wayland:** Desktop icons (`DING`) run in a separate GTK 4 process, so Shell extensions cannot blur `DING`'s right-click menu. Full bar blur uses the optional GPL-3.0 `purrallax-shell-blur` companion extension.
- **Windows:** Win11 XAML owns internal `Mica`/`Acrylic` brushes on modern Start/Quick Settings/context menus; `SetWindowCompositionAttribute` is best-effort.

## Community

Wallpapers are hosted and moderated at [rezhox/purrallax-wallpapers](https://github.com/rezhox/purrallax-wallpapers). If you own rights to a listed wallpaper and want it removed, open an issue there with the wallpaper ID and it will be taken down promptly.

## License

[MIT](LICENSE)
