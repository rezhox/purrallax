#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
mkdir -p bin include

cp core/c/purrallax_core.h include/purrallax_core.h

# Shared zero-malloc C11 core library
clang -std=c11 -O2 -shared -fPIC -Wall -Wextra -Werror \
  core/c/purrallax_core.c -lm -o bin/libpurrallax_core.so

# Daemon (purrallaxd)
clang -std=gnu11 -O2 -Wall -Wextra -Iruntime/protocols -o bin/purrallaxd \
  runtime/main.c \
  runtime/ipc_shim.c \
  runtime/wl_shm_shim.c \
  runtime/protocols/xdg-shell-protocol.c \
  runtime/protocols/wlr-layer-shell-unstable-v1-protocol.c \
  runtime/protocols/viewporter-protocol.c \
  core/c/purrallax_core.c \
  -lwayland-client -lm

# Parallax / EGL+GLES renderer (purrallax-render)
clang -std=gnu11 -O2 -Wall -Wextra -Irender/protocols -o bin/purrallax-render \
  render/main.c \
  render/wl_egl_shim.c \
  render/vaapi_decode.c \
  render/protocols/xdg-shell-protocol.c \
  render/protocols/wlr-layer-shell-unstable-v1-protocol.c \
  core/c/purrallax_core.c \
  $(pkg-config --cflags --libs libavformat libavcodec libavutil libva-drm libva libdrm wayland-egl wayland-client egl glesv2) -lm

# Zero-EGL VA-API DMA-BUF video worker (purrallax-video)
clang -std=gnu11 -O2 -Wall -Wextra -Ivideo_dmabuf/protocols -o bin/purrallax-video \
  video_dmabuf/main.c \
  video_dmabuf/dmabuf_video.c \
  video_dmabuf/protocols/linux-dmabuf-v1-protocol.c \
  video_dmabuf/protocols/viewporter-protocol.c \
  video_dmabuf/protocols/xdg-shell-protocol.c \
  video_dmabuf/protocols/wlr-layer-shell-unstable-v1-protocol.c \
  $(pkg-config --cflags --libs libavformat libavcodec libavutil libswscale libva-drm libva libdrm wayland-client) -lm

# IPC CLI (purrctl)
clang -std=gnu11 -O2 -Wall -Wextra -o bin/purrctl \
  cli/main.c \
  cli/ipc_client_shim.c

# X11 fallback backend (purrallax-x11)
clang -std=gnu11 -O2 -Wall -Wextra -o bin/purrallax-x11 x11/purrallax_x11.c \
  $(pkg-config --cflags --libs x11 xrandr libavformat libavcodec libavutil libswscale)

# Pure C11 StatusNotifierItem system tray & process control daemon (purrallax-tray)
if pkg-config --exists libsystemd 2>/dev/null; then
  clang -std=gnu11 -O2 -Wall -Wextra -Werror -o bin/purrallax-tray tray/purrallax_tray.c \
    $(pkg-config --cflags --libs libsystemd)
  clang -std=gnu11 -O2 -Wall -Wextra -Werror -o bin/purrallax-kde-watch kde/purrallax_kde_watch.c \
    $(pkg-config --cflags --libs libsystemd)
fi

# Native Rainmeter-compatible desktop widget overlay (Cairo + Pango + Wayland + MPRIS + Lua 5.4.7)
if pkg-config --exists wayland-client cairo pangocairo glib-2.0 gio-2.0 2>/dev/null; then
  clang -O2 -Wall -Wno-unused-parameter -o bin/purrallax-widgets \
    widgets/purrallax_widgets.c \
    widgets/rainmeter_ini.c \
    widgets/conky_ini.c \
    widgets/conky_cairo_lua.c \
    widgets/rm_lua.c \
    widgets/lua/*.c \
    video_dmabuf/protocols/wlr-layer-shell-unstable-v1-protocol.c \
    video_dmabuf/protocols/xdg-shell-protocol.c \
    $(pkg-config --cflags --libs wayland-client wayland-cursor cairo pangocairo fontconfig glib-2.0 gio-2.0) -lm -pthread
  strip bin/purrallax-widgets
fi

# Optional native Qt6 Quick QML bridge plugin for KDE Plasma 6 DesktopView
if command -v cmake >/dev/null 2>&1 && [ -d /usr/lib/x86_64-linux-gnu/cmake/Qt6Quick ]; then
  cmake -S kde/qml-plugin -B kde/qml-plugin/build -G Ninja -DCMAKE_BUILD_TYPE=Release >/dev/null
  cmake --build kde/qml-plugin/build >/dev/null
fi

strip bin/purrallaxd bin/purrallax-render bin/purrallax-video bin/purrallax-x11 bin/purrctl bin/libpurrallax_core.so
[ -f bin/purrallax-tray ] && strip bin/purrallax-tray
[ -f bin/purrallax-kde-watch ] && strip bin/purrallax-kde-watch

# Pure C11 + Clay 0.14 + SDL3 + Cairo/Pango Studio UI (zero GTK, zero Qt, zero Python!)
if pkg-config --exists sdl3 cairo pangocairo gio-2.0 glib-2.0 libcurl json-glib-1.0 2>/dev/null; then
  clang -std=gnu11 -O2 -Wall -Wextra -Wno-missing-field-initializers -Wno-unused-parameter -Iui/clay \
    ui/clay/purr_clay_studio.c \
    ui/clay/purr_sys.c \
    $(pkg-config --cflags --libs sdl3 cairo pangocairo gio-2.0 glib-2.0 libcurl json-glib-1.0) -lm \
    -o bin/purrallax-ui
  strip bin/purrallax-ui
else
  cat << 'EOF' > bin/purrallax-ui
#!/usr/bin/env bash
echo "purrallax-ui requires sdl3, cairo, pangocairo, libcurl, and json-glib-1.0 dev packages" >&2
exit 1
EOF
  chmod +x bin/purrallax-ui
fi
