#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
mkdir -p bin include

blood build purrallax_core_abi --release --emit cdylib --emit-header include/purrallax_core.h -o bin/libpurrallax_core.so
blood build purrallax_runtime.main --release -o bin/purrallaxd
blood build purrallax_render.main --release -o bin/purrallax-render
blood build purrallax_dmabuf.main --release -o bin/purrallax-video
blood build purrallax_cli.main --release -o bin/purrctl

clang -O2 -Wall -Wextra -o bin/purrallax-x11 x11/purrallax_x11.c \
  $(pkg-config --cflags --libs x11 xrandr libavformat libavcodec libavutil libswscale)

# Optional native Qt6 Quick QML bridge plugin for KDE Plasma 6 DesktopView
if command -v cmake >/dev/null 2>&1 && [ -d /usr/lib/x86_64-linux-gnu/cmake/Qt6Quick ]; then
  cmake -S kde/qml-plugin -B kde/qml-plugin/build -G Ninja -DCMAKE_BUILD_TYPE=Release >/dev/null
  cmake --build kde/qml-plugin/build >/dev/null
fi

strip bin/purrallaxd bin/purrallax-render bin/purrallax-video bin/purrallax-x11 bin/purrctl bin/libpurrallax_core.so

cat << 'EOF' > bin/purrallax-ui
#!/usr/bin/env bash
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
exec python3 "$ROOT/ui/linux/purrallax_ui.py" "$@"
EOF
chmod 0755 bin/purrallax-ui
ls -lh bin/
