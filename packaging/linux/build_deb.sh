#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
VER="${1:-0.2.0}"
ARCH="${2:-amd64}"
PKG_NAME="purrallax_${VER}_${ARCH}"
STAGE="$ROOT/dist/$PKG_NAME"
OUT_DEB="$ROOT/dist/${PKG_NAME}.deb"

rm -rf "$STAGE" "$OUT_DEB"
mkdir -p \
  "$STAGE/DEBIAN" \
  "$STAGE/usr/bin" \
  "$STAGE/usr/lib/purrallax/ui" \
  "$STAGE/usr/share/applications" \
  "$STAGE/usr/share/icons/hicolor/scalable/apps" \
  "$STAGE/usr/share/gnome-shell/extensions/purrallax-anchor@purrallax.local" \
  "$STAGE/usr/share/plasma/wallpapers/dev.purrallax.transparent/contents/ui" \
  "$STAGE/usr/share/plasma/wallpapers/dev.purrallax.transparent/contents/config" \
  "$STAGE/usr/share/kwin/scripts/purrallax-pause" \
  "$STAGE/usr/lib/x86_64-linux-gnu/qt6/qml/dev/purrallax/bridge"

# Core Blood + C runtime binaries
install -m 0755 "$ROOT/bin/purrallaxd" "$STAGE/usr/lib/purrallax/purrallaxd"
install -m 0755 "$ROOT/bin/purrallax-render" "$STAGE/usr/lib/purrallax/purrallax-render"
install -m 0755 "$ROOT/bin/purrallax-video" "$STAGE/usr/lib/purrallax/purrallax-video"
install -m 0755 "$ROOT/bin/purrallax-x11" "$STAGE/usr/lib/purrallax/purrallax-x11"
install -m 0755 "$ROOT/bin/purrctl" "$STAGE/usr/lib/purrallax/purrctl"
if [ -f "$ROOT/bin/purrallax-tray" ]; then
  install -m 0755 "$ROOT/bin/purrallax-tray" "$STAGE/usr/lib/purrallax/purrallax-tray"
fi
if [ -f "$ROOT/bin/purrallax-kde-watch" ]; then
  install -m 0755 "$ROOT/bin/purrallax-kde-watch" "$STAGE/usr/lib/purrallax/purrallax-kde-watch"
fi

# Pure C11 GTK4 / libadwaita Studio UI (zero Python)
install -m 0755 "$ROOT/bin/purrallax-ui" "$STAGE/usr/lib/purrallax/purrallax-ui"

# Native Rainmeter-compatible widget engine & starter skins
if [ -f "$ROOT/bin/purrallax-widgets" ]; then
  install -m 0755 "$ROOT/bin/purrallax-widgets" "$STAGE/usr/lib/purrallax/purrallax-widgets"
fi
if [ -d "$ROOT/widgets/skins" ]; then
  mkdir -p "$STAGE/usr/share/purrallax/widgets/skins"
  cp -r "$ROOT/widgets/skins/." "$STAGE/usr/share/purrallax/widgets/skins/"
fi

# /usr/bin launchers
cat << 'EOF' > "$STAGE/usr/bin/purrallax"
#!/usr/bin/env bash
exec /usr/lib/purrallax/purrallax-ui "$@"
EOF
chmod 0755 "$STAGE/usr/bin/purrallax"
ln -s /usr/lib/purrallax/purrctl "$STAGE/usr/bin/purrctl"

# Desktop entry + icon
install -m 0644 "$ROOT/packaging/linux/dev.purrallax.studio.desktop" "$STAGE/usr/share/applications/dev.purrallax.studio.desktop"
install -m 0644 "$ROOT/packaging/linux/dev.purrallax.studio.svg" "$STAGE/usr/share/icons/hicolor/scalable/apps/dev.purrallax.studio.svg"

# Bundled GNOME Shell Wayland background anchor extension
install -m 0644 "$ROOT/gnome-ext/metadata.json" "$STAGE/usr/share/gnome-shell/extensions/purrallax-anchor@purrallax.local/metadata.json"
install -m 0644 "$ROOT/gnome-ext/extension.js" "$STAGE/usr/share/gnome-shell/extensions/purrallax-anchor@purrallax.local/extension.js"
install -m 0644 "$ROOT/gnome-ext/kawase_blur.js" "$STAGE/usr/share/gnome-shell/extensions/purrallax-anchor@purrallax.local/kawase_blur.js"
install -m 0644 "$ROOT/gnome-ext/stylesheet.css" "$STAGE/usr/share/gnome-shell/extensions/purrallax-anchor@purrallax.local/stylesheet.css"

# Bundled KDE Plasma 6 transparent wallpaper plugin (reveals wlr-layer-shell live wallpapers under icons)
install -m 0644 "$ROOT/kde/wallpaper/dev.purrallax.transparent/metadata.json" "$STAGE/usr/share/plasma/wallpapers/dev.purrallax.transparent/metadata.json"
install -m 0644 "$ROOT/kde/wallpaper/dev.purrallax.transparent/contents/config/main.xml" "$STAGE/usr/share/plasma/wallpapers/dev.purrallax.transparent/contents/config/main.xml"
install -m 0644 "$ROOT/kde/wallpaper/dev.purrallax.transparent/contents/ui/main.qml" "$STAGE/usr/share/plasma/wallpapers/dev.purrallax.transparent/contents/ui/main.qml"

# Bundled KWin 6 fullscreen/covered pause watcher script
install -m 0644 "$ROOT/kde/kwin-script/purrallax-pause/main.js" "$STAGE/usr/share/kwin/scripts/purrallax-pause/main.js"

# Optional native Qt6 Quick QML bridge (bridges Blood purrallax-video into Plasma 6 DesktopView)
if [ -f "$ROOT/kde/qml-plugin/build/libpurrallaxbridge.so" ]; then
  install -m 0755 "$ROOT/kde/qml-plugin/build/libpurrallaxbridge.so" "$STAGE/usr/lib/x86_64-linux-gnu/qt6/qml/dev/purrallax/bridge/libpurrallaxbridge.so"
  install -m 0644 "$ROOT/kde/qml-plugin/qmldir" "$STAGE/usr/lib/x86_64-linux-gnu/qt6/qml/dev/purrallax/bridge/qmldir"
fi

# Debian control metadata
cat << EOF > "$STAGE/DEBIAN/control"
Package: purrallax
Version: ${VER}
Section: utils
Priority: optional
Architecture: ${ARCH}
Maintainer: rezhox <rezhox@users.noreply.github.com>
Depends: libgtk-4-1, libadwaita-1-0, libgdk-pixbuf-2.0-0, libcurl4t64 | libcurl4, libjson-glib-1.0-0, ffmpeg, libglib2.0-bin, libsystemd0, libwayland-client0, libwayland-egl1, libegl1, libgles2, libva2, libva-drm2, libx11-6, libxrandr2, libcairo2, libpango-1.0-0, libpangocairo-1.0-0, libavformat62 | libavformat61 | libavformat60, libavcodec62 | libavcodec61 | libavcodec60, libavutil60 | libavutil59 | libavutil58, libswscale9 | libswscale8 | libswscale7
Recommends: intel-media-va-driver | mesa-va-drivers, unzip
Description: Lightweight live wallpaper & widget engine written in pure C11
 Depth-map parallax, zero-EGL VA-API DMA-BUF video wallpapers on Wayland,
 Rainmeter-compatible widget engine with sandboxed Lua 5.4.7, native
 sd-bus system tray, and GTK4/libadwaita Studio — zero Python at runtime.
EOF

# Post-install script (updates desktop/icon caches + pre-enables GNOME extension when available)
cat << 'EOF' > "$STAGE/DEBIAN/postinst"
#!/bin/sh
set -e
if command -v update-desktop-database >/dev/null 2>&1; then
  update-desktop-database -q /usr/share/applications || true
fi
if command -v gtk-update-icon-cache >/dev/null 2>&1; then
  gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor || true
fi
if command -v glib-compile-schemas >/dev/null 2>&1 && [ -d /usr/share/glib-2.0/schemas ]; then
  glib-compile-schemas /usr/share/glib-2.0/schemas || true
fi
echo "Purrallax installed. On GNOME Wayland, log out/in once and open Purrallax from your app grid."
exit 0
EOF
chmod 0755 "$STAGE/DEBIAN/postinst"

dpkg-deb --build --root-owner-group "$STAGE" "$OUT_DEB"
echo "BUILT: $OUT_DEB"
ls -lh "$OUT_DEB"
dpkg-deb --info "$OUT_DEB"
echo "=== CONTENTS ==="
dpkg-deb --contents "$OUT_DEB"
