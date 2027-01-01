<p align="center">
  <img src="assets/icon.svg" alt="Purrallax" width="96" height="96" />
</p>

<h1 align="center">Purrallax</h1>

<p align="center">
  Lightweight, zero-bloat live wallpaper & desktop widget engine with a shared pure C11 core (`core/c/purrallax_core.c`) and pure C11 <a href="https://github.com/nicbarker/clay">Clay</a> Studio UI.
</p>

<p align="center">
  <a href="https://github.com/rezhox/purrallax/releases">Releases</a> ·
  <a href="https://github.com/rezhox/purrallax-wallpapers">Community</a> ·
  <a href="#features">Features</a> ·
  <a href="#benchmarks">Benchmarks</a> ·
  <a href="#build">Build</a>
</p>

![Purrallax](design/desktop.png)

<p align="center">
  <img src="design/community.png" alt="Community" width="32%" />
  <img src="design/widgets.png" alt="Widgets" width="32%" />
  <img src="design/settings.png" alt="Settings" width="32%" />
</p>

> **Status: Active Development (Pre-1.0) — Testers & Contributors Needed!**
>
> Purrallax is under active development and still being hardened across hardware and OS configurations. We would greatly appreciate bug reports, CPU/RAM/GPU benchmarks, and pull requests from different:
> - **GPUs:** Intel (Iris Xe, Arc, UHD), AMD (Radeon/Ryzen iGPU), NVIDIA, and software/VM fallbacks
> - **Displays:** Multi-monitor, mixed-DPI (100% / 125% / 150% / 200%), ultrawide, and high-refresh panels (120–240 Hz)
> - **Windows:** Windows 10 (22H2) and Windows 11 (22H2 / 23H2 / 24H2 / 25H2)
> - **Linux distros & compositors:** GNOME Wayland (48–51), KDE Plasma 6 Wayland, Hyprland/Sway/wlroots, and X11 across Debian, Ubuntu, Fedora, Arch, etc.
> - **Android:** Different SoCs (MediaTek, Snapdragon, Exynos, Tensor) and Android 12–15 devices
>
> Please open an issue with your OS version, GPU, monitor layout, and screenshot/logs if anything looks off!

## Features

- **Shared Pure C11 Clay 0.14 Studio (`purrallax-studio`):** Identical cross-platform UI across **Linux** and **Windows** with zero GTK4/libadwaita/Electron/Qt overhead on Windows, crisp GPU hardware rendering (Direct2D + ClearType on Windows, Cairo/SDL3 on Linux), animated 3-plane Purrallax logo loaders everywhere, live modal resize repaint, and minimal borderless window controls.
- **Shared Pure C11 Core (`libpurrallax_core` / `core/c/purrallax_core.c`):** Completely migrated from Blood to pure C11 (zero Blood compiler or LLVM toolchain needed!). Unified playback state machine, per-monitor fullscreen/occlusion/battery/lock policy, and appearance mode logic shared across Linux, Windows, Android, and iOS.
- **Smart Auto-Pause & Eco Modes:**
  - Pause when fullscreen, when covered (per-monitor occlusion), on battery saver, and when locked.
  - Static wallpaper fallback underneath + deep D3D11 sleep when held.
  - Automatic GPU-accelerated **4K → 1080p** transcoding cache (`h264_vaapi` on Linux, QuickSync/NVENC/AMF via Media Foundation on Windows) to slash RAM and decode load.
  - Frame rate cap (`24` / `30` / `60` / `Auto`) that drops frames cleanly while preserving exact `1.0×` playback speed.
- **Zero-Download Community & Evolving `For You` Feed:**
  - Browse **Wallhaven** and **MotionBGs** directly inside Studio with instant streaming previews and progress-tracked downloads.
  - Local evolving taste engine (`taste.json`) tracks searches, previews, Try-on-Desktop, and downloads across 4 time-of-day buckets with daily exponential decay (`0.95^days`) and filters out random Wallhaven hash IDs so recommendations adapt naturally to what you actually like.
- **Rainmeter-Compatible Desktop Widgets (`.ini` & `.rmskin`):**
  - Built-in skins (`MinimalClock`, `NowPlaying`, `PowerNet`, `SystemStats`) plus one-click Community `.rmskin` install and safe `Remove` button for user-installed packs.
  - Private `@Resources\Fonts` loading (`Anurati`, `Quicksand`, `Aquatico`, etc. via `IDWriteFactory5` on Windows and Pango/Fontconfig on Linux), `InlineSetting=CharacterSpacing`, `Substitute`, relative `r` offsets, multi-layer `Shape`/`Shape2`/`Shape3`/`Shape4` (`Rectangle` + `Ellipse`), `Image` + `ImageTint`, `Bar`, `Roundline`, `Histogram`, and live media transport (`GlobalSystemMediaTransportControls` on Windows, MPRIS on Linux).
  - **Edit Mode** (from Studio or the system tray): draggable `HWND_TOPMOST` overlay with dashed selection box, top scale pill, right/bottom/corner resize handles, scroll-wheel zoom (`±5%`), 16 px snap grid (hold `Alt` for free positioning), and anchor-relative offset saving.
- **Zero-Flicker Taskbar / Bar Translucency & Blur:**
  - **Windows 11 (22H2–25H2):** Tiny MIT-licensed `purrallax_tap.dll` uses Microsoft's documented `InitializeXamlDiagnosticsEx` + a custom pure-MIT **`XamlBlurBrush`** (`ICompositor3::CreateHostBackdropBrush()` → `GaussianBlurEffect` → `Composite(Flood tint)`) attached directly to Explorer's `BackgroundFill`. Zero external DLLs, zero polling, zero focus/Control-Center/fullscreen flicker, and automatic stock taskbar restore if the host exits.
  - **GNOME Wayland (48–51):** Bundled MIT `purrallax-anchor@purrallax.local` anchors worker windows behind desktop icons and emits fullscreen/covered/lock events; optional GPL-3.0 `purrallax-shell-blur` companion provides Dual Kawase blur & translucent panels.
  - **KDE Plasma 6 Wayland:** Zero-copy `DRM PRIME 2` `NV12` DMA-BUF IPC (`PURR_FRAME_SOCK` + `SCM_RIGHTS`) into the `69 KB` native Qt6 Quick bridge (`libpurrallaxbridge.so`, `EGLImage` → `GL_TEXTURE_EXTERNAL_OES`) — **zero `QtMultimedia`, zero FFmpeg, and zero CPU copies inside `plasmashell`**.
- **Android:** `304 KB` R8-shrunk APK using zero-copy `MediaCodec` direct-to-`WallpaperService` `Surface`, Battery Saver static fallback with auto-resume on charge, live `fps_cap` / eco options, and floating frosted pill navigation.

---

## Install

### Windows (`0.4.0`)

Download `purrallax-0.4.0-windows-setup.exe` (or portable zip) from [Releases](https://github.com/rezhox/purrallax/releases) and run it.

- **Zero external DLL dependencies** — pure Win32, D3D11/DXVA, Direct2D, DirectWrite (`dwrite_3`), WIC, Media Foundation, WinHTTP (TLS 1.2/1.3), BCrypt, and WinRT.
- **System tray menu** (matches Linux 1:1 with native dark popup theme): *Open Purrallax Studio*, *Pause / Resume Wallpaper*, *Edit Widgets Mode*, *Stop & Quit Purrallax*.
- **Command line:**
  - `purrallax-win.exe --tray-only` — start silently in the tray and restore the last wallpaper & widgets.
  - `purrallax-win.exe --select|--pause|--resume|--toggle|--reload|--quit|--status`
  - `purrallax-studio.exe --snapshot out.png [library|community|community_preview|widgets|widgets_comm|settings]`
- **Settings & data:**
  - Config: `%APPDATA%\Purrallax\purrallax.cfg`
  - Widgets config: `%APPDATA%\Purrallax\widgets.cfg`
  - Taste profile: `%APPDATA%\Purrallax\taste.json`
  - User skins: `%APPDATA%\Purrallax\skins\User\`
  - 1080p cache & previews: `%LOCALAPPDATA%\Purrallax\`

Requires Windows 10/11 (x64) with a D3D11 GPU (WARP software fallback included).

### Linux

Download the latest `.deb` from [Releases](https://github.com/rezhox/purrallax/releases):

```bash
sudo apt install ./purrallax_*.deb
```

- **GNOME Wayland:** Log out and back in once so `purrallax-anchor@purrallax.local` (and optional `purrallax-shell-blur@purrallax.local`) loads.
- **KDE Plasma 6 Wayland:** Uses `dev.purrallax.transparent`, the `69 KB` `dev.purrallax.bridge` Qt6 Quick plugin, `purrallax-pause`, and KWin blur automatically.
- **X11:** Automatically falls back to `purrallax-x11`.

```bash
purrallax                                 # open Studio
purrctl status                            # daemon status
purrctl pause                             # pause wallpaper
purrctl resume                            # resume wallpaper
purrctl config translucent_bars 1         # enable translucent bars
purrctl config dynamic_blur 1             # enable dynamic blur (requires translucent_bars=1)
```

Settings live under `~/.config/purrallax/` (`config.json`, `bars.conf`, `display.conf`, `taste.json`).

### Android

```bash
adb install -r purrallax-android-arm64-v8a.apk
```

---

## Settings Reference

Every toggle in **Settings** persists immediately and pushes live changes over IPC without interrupting playback:

| Setting | Behavior |
| --- | --- |
| **Arrangement mode** (`Per display` / `Span` / `Duplicate`) | Controls multi-monitor wallpaper layout and UV spanning |
| **Start on login** | Manages `HKCU\...\Run\Purrallax` (Windows) or XDG autostart (Linux) |
| **Pause when fullscreen** | Suspends decode/render per monitor (global decoder sleeps when all monitors are fullscreen) |
| **Pause when covered** | Skips rendering covered monitors and trims decoder memory |
| **Pause on battery saver** | Pauses playback when Battery Saver is active (Windows `SystemStatusFlag == 1`) |
| **Pause when locked** | Pauses playback on session lock (`WTSRegisterSessionNotification` / logind) |
| **Keep static wallpaper underneath** | Preserves original desktop image and allows D3D11 deep sleep while held |
| **Optimize 4K video for 1080p** | Hardware-transcodes 4K videos to a cached 1080p MP4 to cut RAM & decode load |
| **Frame rate cap** (`24` / `30` / `60` / `Auto`) | Caps rendered frames without altering video playback speed |
| **Translucent top bar and dock** | Makes taskbar/top bar crystal-clear translucent |
| **Dynamic bar blur** | Enables frosted glass blur (requires translucent bars enabled first; native zero-flicker `XamlBlurBrush` on Windows 11) |

---

## Benchmarks

### Linux (Intel Iris Xe TGL GT2, 8 logical cores, 1080p video)

5-second steady-state sample (`smaps_rollup` PSS, `VmRSS`, `/proc/<pid>/stat` delta CPU):

| Process | PSS | RSS | CPU (1 core) | CPU (total) |
| --- | ---: | ---: | ---: | ---: |
| `purrallaxd` | `0.4 MB` | `2.3 MB` | `0.00%` | `0.00%` |
| `purrallax-video` (`VA-API` → `DMA-BUF`, `wlr_layer_shell`) | `25.2 MB` | `50.9 MB` | `1.39%` | `0.17%` |
| `purrallax-video` (zero-copy `DMA-BUF` → KDE Plasma 6, 1080p 60 fps) | `35.4 MB` | `51.8 MB` | `2.60%` | `0.32%` |
| `purrallax_kde_watch.py` (KWin D-Bus watcher) | `18.3 MB` | `29.9 MB` | `0.00%` | `0.00%` |
| `plasmashell` (Plasma 6.7.5 + zero-copy `EGLImage`, no `QtMultimedia`) | `240.9 MB` | `344.8 MB` | `19.77%` | `2.47%` |
| *Previous:* `purrallax-video` (`memfd` CPU copy feed) | `55.2 MB` | `79.5 MB` | `49.68%` | `6.21%` |
| *Previous:* `plasmashell` (`QtMultimedia` 1080p) | `428.2 MB` | `552.9 MB` | `16.93%` | `2.12%` |

- **Purrallax-only total PSS on KDE Plasma 6:** **`54.1 MB`** (zero-copy DMA-BUF cut `purrallax-video` CPU **19×** vs `memfd` and cut `plasmashell` PSS by **`187.3 MB`** vs `QtMultimedia`).
- `h264_vaapi` 4K→1080p optimization (`minecraft-sunset.3840x2160.mp4`): **`1.27 s`** wall time (`0.46 s` user CPU).

### Windows 11 25H2 (Intel Iris Xe, 1920×1080 @ 125% DPI)

- **Headless host (`purrallax-win.exe`):** Zero-copy D3D11/DXVA `NV12` shader path with `DXGI_SWAP_EFFECT_FLIP_DISCARD`, telemetry-gated widget updates (minute-level redraws for HH:MM clocks, `GetIfTable2` only when a network widget is active, `GlobalSystemMediaTransportControls` only when a media player widget is active), and working-set trimming on startup/hold. Note that Intel's D3D11 + Media Foundation DXVA driver allocates ~70–100 MB of driver-managed surface heap in-process while a live video is actively decoding; paused/covered holds release the decoder and D3D11 device cleanly.
- **Studio (`purrallax-studio.exe`):** Exits to `0 MB` when closed; ~784 KB standalone binary with zero external DLLs. Uses `528×304` 2× supersampled bilinear BT.709 DXVA hardware preview (15 fps cap, audio disabled), `33 ms` preview pacing (`250 ms` idle, `500 ms` minimized), and direct GPU `ID2D1HwndRenderTarget` with ClearType.

### Android (MediaTek `I2404`, Android 15, `720×1280` `30 fps`)

| Metric | Value |
| --- | ---: |
| APK size (R8 + resource shrinking) | `304 KB` |
| Total PSS (live video + UI open) | `60.4 MB` (`GL mtrack 4.4 MB`, `Java Heap 1.1 MB`, `EGL mtrack 23.4 MB`) |
| GPU memory | `6.0 MB` (`p50 4ms`, `p99 7ms`) |
| Steady-state CPU (8 cores) | `~3.0%` total |

---

## Architecture

```text
core/c/                  Shared pure C11 core state machine & appearance policy (fully migrated from Blood!)
ui/clay/
  purr_clay_studio.c     Shared pure C11 Clay 0.14 Studio (Linux & Windows)
  purr_sys.h             Cross-platform backend interface
  purr_sys.c             Linux backend (GLib/GIO, libcurl, json-glib)
  win/                   Zero-dependency Windows backend (Win32, D2D, DWrite5, WIC, WinHTTP, WinRT, stb_image)
widgets/                 Full Rainmeter-compatible engine (Lua 5.4, Cairo/Pango on Linux) & built-in skins
windows/
  purrallax_win.c        Headless D3D11/DXVA/NV12 host, tray, IPC & occlusion engine
  purrallax_tap.cpp      Tiny MIT XAML Diagnostics TAP DLL (zero-flicker XamlBlurBrush)
android/                 MediaCodec zero-copy WallpaperService & Compose UI
packaging/               Debian (.deb) & Inno Setup 6 (.exe) packaging scripts
```

---

## Build

### Windows

Requires **Visual Studio Build Tools** (MSVC x64 + Windows SDK `10.0.26100.0`+), and optionally **Inno Setup 6** (zero Blood or LLVM required!):

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build_windows.ps1 -Version 0.4.0
```

Outputs `dist\windows-x86_64\` (`purrallax-win.exe`, `purrallax-studio.exe`, `purrallax_core.dll`, `purrallax_tap.dll`, built-in `skins\`), `dist\purrallax-0.4.0-windows-x86_64.zip`, and `dist\purrallax-0.4.0-windows-setup.exe`.

### Linux

Requires `clang`, `wayland-protocols`, `libwayland-dev`, `libegl-dev`, `libgles-dev`, `libva-dev`, `libdrm-dev`, `libx11-dev`, `libxrandr-dev`, `libavformat-dev`, `libavcodec-dev`, `libavutil-dev`, and `libswscale-dev` (zero Blood required!):

```bash
./scripts/build_linux.sh
./packaging/linux/build_deb.sh 0.4.0 amd64
```

### Android

Requires JDK 17 or 21, Android SDK (`android-35`), NDK `r28c`, and Gradle `8.10.2`:

```bash
JNI="android/app/src/main/jniLibs/arm64-v8a"
mkdir -p "$JNI" dist
"$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android28-clang" \
  -O2 -shared -fPIC core/c/purrallax_core.c -o "$JNI/libpurrallax_core.so"
"$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android28-clang" \
  -O2 -shared -fPIC android/app/src/main/cpp/purrallax_jni.c \
  -L"$JNI" -lpurrallax_core -llog -Wl,-rpath,'$ORIGIN' -o "$JNI/libpurrallax_jni.so"
(cd android && gradle --no-daemon assembleRelease -PversionName="0.4.0" -PversionCode="40")
cp android/app/build/outputs/apk/release/app-release.apk dist/purrallax-android-arm64-v8a.apk
```

---

## Limitations

- **KDE Plasma 6 Wayland:** `purrallax-video` exports zero-copy `NV12` DMA-BUFs (`PURR_FRAME_SOCK`, `memfd` fallback without VA-API) into `libpurrallaxbridge.so` (`EGLImage` → `GL_TEXTURE_EXTERNAL_OES`) inside `DesktopView`.
- **GNOME Wayland:** Desktop icons (`DING`) run in a separate GTK 4 process, so Shell extensions cannot blur `DING`'s right-click menu. Full bar blur uses the optional GPL-3.0 `purrallax-shell-blur` companion extension.
- **Windows:** `purrallax_tap.dll` uses Windows' documented `InitializeXamlDiagnosticsEx` + `XamlBlurBrush` specifically on the main taskbar `BackgroundControl`; on older Windows 10 builds it falls back automatically to `SetWindowCompositionAttribute`.

## Community

Wallpapers and community widgets are hosted and moderated at [rezhox/purrallax-wallpapers](https://github.com/rezhox/purrallax-wallpapers). If you own rights to a listed item and want it removed, open an issue there with its ID and it will be taken down promptly.

## License

[MIT](LICENSE)
