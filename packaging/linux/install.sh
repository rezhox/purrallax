#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
"$ROOT/packaging/linux/build_deb.sh"
DEB="$(ls -t "$ROOT"/dist/purrallax_*.deb | head -n 1)"
sudo apt install -y "$DEB"
echo "Done. Launch 'Purrallax' from your app grid or run: purrallax"
