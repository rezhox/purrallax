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

- Depth-map parallax and hardware-decoded video (`VA-API` → `DMA-BUF`, no EGL/Mesa/mpv)
- Stops and unloads the render worker when paused or occluded
- Native GTK 4 / libadwaita studio UI that exits independently of the daemon
- Shared core library (`libpurrallax_core`) for Linux, Windows, Android, and iOS
- Windows WorkerW/D3D11 host with tray controls, per-monitor DPI, and video drag-and-drop

![Purrallax](design/desktop.png)

## Install

Download the latest `.deb` from [Releases](https://github.com/rezhox/purrallax/releases):

```bash
sudo apt install ./purrallax_*.deb
```

On GNOME Wayland, log out and back in once so the bundled extension loads.

```bash
purrallax        # open UI
purrctl status   # daemon status
purrctl pause    # pause wallpaper
purrctl resume   # resume wallpaper
```

### Windows

Download `purrallax-<version>-windows-setup.exe` from [Releases](https://github.com/rezhox/purrallax/releases) and run it. Purrallax starts from the tray with no arguments, remembers your last video, and shows a tray icon:

- **Right-click the tray icon** → *Select wallpaper...*, *Pause/Resume*, *Reload*, *Exit*
- Drag and drop a video file onto the desktop to switch wallpapers
- Command line: `purrallax-win.exe [video.mp4] [max_fps]` or `purrallax-win.exe --select|--pause|--resume|--toggle|--reload|--quit|--status`
- Settings: `%APPDATA%\Purrallax\purrallax.cfg` (`video`, `fps`, `mode`: `0` cover, `1` contain, `2` stretch, `paused`)

Windows 10/11, a GPU with D3D11 (WARP software fallback included), and Media Foundation codecs for your video format are required. Add `--console` to print diagnostic output to the parent console.

## Build

### Linux

Requires `blood` (`0.0.27`), `clang`, `wayland-protocols`, `libwayland-dev`, `libegl-dev`, `libgles-dev`, `libva-dev`, `libdrm-dev`, `libavformat-dev`, `libavcodec-dev`, and `libavutil-dev`.

```bash
blood check
blood test
./packaging/linux/build_deb.sh 0.2.0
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
powershell -ExecutionPolicy Bypass -File scripts\build_windows.ps1 -Version 0.2.0
```

This produces `dist\windows-x86_64\purrallax-win.exe`, `dist\windows-x86_64\purrallax_core.dll`, `dist\purrallax-<version>-windows-x86_64.zip`, and `dist\purrallax-<version>-windows-setup.exe`.

## Community

Wallpapers are hosted and moderated at [rezhox/purrallax-wallpapers](https://github.com/rezhox/purrallax-wallpapers). If you own rights to a listed wallpaper and want it removed, open an issue there with the wallpaper ID and it will be taken down promptly.

## License

[MIT](LICENSE)
