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

## Build

Requires `blood` (`0.0.27`), `clang`, `wayland-protocols`, `libwayland-dev`, `libegl-dev`, `libgles-dev`, `libva-dev`, `libdrm-dev`, `libavformat-dev`, `libavcodec-dev`, and `libavutil-dev`.

```bash
blood check
blood test
./packaging/linux/build_deb.sh 0.2.0
```

## Community

Wallpapers are hosted and moderated at [rezhox/purrallax-wallpapers](https://github.com/rezhox/purrallax-wallpapers). If you own rights to a listed wallpaper and want it removed, open an issue there with the wallpaper ID and it will be taken down promptly.

## License

[MIT](LICENSE)
