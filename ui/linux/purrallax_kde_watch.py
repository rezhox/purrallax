#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Lightweight event-driven KDE Plasma 6 fullscreen/covered watcher for Purrallax."""

from __future__ import annotations

import json
import os
import shutil
import socket
import subprocess
import sys
from pathlib import Path

import gi

gi.require_version("Gio", "2.0")
gi.require_version("GLib", "2.0")
from gi.repository import Gio, GLib

CONFIG_PATH = Path.home() / ".config" / "purrallax" / "config.json"
SCRIPT_NAME = "purrallax-pause"
BUS_NAME = "dev.purrallax.KdeWatch"
OBJ_PATH = "/Control"

INTROSPECTION_XML = f"""
<node>
  <interface name="{BUS_NAME}">
    <method name="SetCover">
      <arg type="b" name="fullscreen" direction="in"/>
      <arg type="b" name="occluded" direction="in"/>
    </method>
  </interface>
</node>
"""


def _load_cfg() -> dict:
    try:
        if CONFIG_PATH.is_file():
            data = json.loads(CONFIG_PATH.read_text("utf-8"))
            if isinstance(data, dict):
                return data
    except (OSError, json.JSONDecodeError):
        pass
    return {}


def _send_ipc(cmd: str) -> None:
    xdg = os.environ.get("XDG_RUNTIME_DIR")
    sock_path = f"{xdg}/purrallax.sock" if xdg else f"/tmp/purrallax-{os.getuid()}.sock"
    if not os.path.exists(sock_path):
        return
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
            s.settimeout(1.0)
            s.connect(sock_path)
            s.sendall((cmd + "\n").encode("utf-8"))
    except OSError:
        pass


def _set_plasma_paused(paused: bool) -> None:
    if not shutil.which("qdbus6"):
        return
    val = "true" if paused else "false"
    script = (
        'var d = desktops();'
        'for (var i = 0; i < d.length; i++) {'
        '  if (d[i].wallpaperPlugin === "dev.purrallax.transparent") {'
        '    d[i].currentConfigGroup = ["Wallpaper", "dev.purrallax.transparent", "General"];'
        f'    d[i].writeConfig("Paused", {val});'
        '  }'
        '}'
    )
    try:
        subprocess.run(
            ["qdbus6", "org.kde.plasmashell", "/PlasmaShell",
             "org.kde.PlasmaShell.evaluateScript", script],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=2.0,
        )
    except (OSError, subprocess.SubprocessError):
        pass


def _find_script_path() -> Path | None:
    here = Path(__file__).resolve().parent.parent.parent
    for cand in (
        Path("/usr/share/kwin/scripts/purrallax-pause/main.js"),
        here / "kde" / "kwin-script" / "purrallax-pause" / "main.js",
    ):
        if cand.is_file():
            return cand
    return None


def _install_kwin_script() -> bool:
    script = _find_script_path()
    if script is None or not shutil.which("qdbus6"):
        return False
    try:
        subprocess.run(
            ["qdbus6", "org.kde.KWin", "/Scripting",
             "org.kde.kwin.Scripting.unloadScript", SCRIPT_NAME],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=2.0,
        )
        res = subprocess.run(
            ["qdbus6", "org.kde.KWin", "/Scripting",
             "org.kde.kwin.Scripting.loadScript", str(script), SCRIPT_NAME],
            capture_output=True, text=True, timeout=2.0,
        )
        if res.returncode != 0:
            return False
        subprocess.run(
            ["qdbus6", "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting.start"],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=2.0,
        )
        return True
    except (OSError, subprocess.SubprocessError):
        return False


def main() -> int:
    if "kde" not in os.environ.get("XDG_CURRENT_DESKTOP", "").lower():
        return 0
    last_paused: bool | None = None
    last_fs: bool | None = None
    last_occ: bool | None = None

    node_info = Gio.DBusNodeInfo.new_for_xml(INTROSPECTION_XML)
    iface_info = node_info.lookup_interface(BUS_NAME)

    def on_method_call(_conn, _sender, _path, _iface, method, params, inv) -> None:
        nonlocal last_paused, last_fs, last_occ
        if method == "SetCover":
            fs, occ = params.unpack()
            fs = bool(fs)
            occ = bool(occ)
            cfg = _load_cfg()
            pol_fs = bool(cfg.get("pause_fullscreen", True))
            pol_occ = bool(cfg.get("pause_covered", True))
            user_paused = bool(cfg.get("kde_user_paused", False))
            want_paused = user_paused or (fs and pol_fs) or (occ and pol_occ)
            if fs != last_fs:
                last_fs = fs
                _send_ipc(f"fullscreen {'on' if fs else 'off'}")
            if occ != last_occ:
                last_occ = occ
                _send_ipc(f"occluded {'on' if occ else 'off'}")
            if want_paused != last_paused:
                last_paused = want_paused
                # Forward to purrallaxd (Blood purrallax-video pauses in-place at 0% CPU/GPU).
                _send_ipc("pause" if want_paused else "resume")
        inv.return_value(None)

    def on_bus_acquired(conn: Gio.DBusConnection, _name: str) -> None:
        conn.register_object(OBJ_PATH, iface_info, on_method_call, None, None)
        _install_kwin_script()

    loop = GLib.MainLoop()

    def on_name_lost(_conn, _name: str) -> None:
        loop.quit()

    Gio.bus_own_name(
        Gio.BusType.SESSION,
        BUS_NAME,
        Gio.BusNameOwnerFlags.NONE,
        on_bus_acquired,
        None,
        on_name_lost,
    )
    try:
        loop.run()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
