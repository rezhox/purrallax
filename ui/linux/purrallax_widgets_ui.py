# SPDX-License-Identifier: MIT
"""Rainmeter-style Widgets manager tab for Purrallax Studio (GTK 4 / libadwaita)."""

from __future__ import annotations

import json
import os
import re
import shutil
import socket
import subprocess
from dataclasses import dataclass, field
from pathlib import Path

import gi

gi.require_version("Gtk", "4.0")
gi.require_version("Adw", "1")
from gi.repository import Gio, GLib, Gtk

CONFIG_PATH = Path.home() / ".config" / "purrallax" / "widgets.conf"
META_OVERRIDES_PATH = Path.home() / ".config" / "purrallax" / "widgets_meta.json"
USER_SKINS_DIR = Path.home() / ".local" / "share" / "purrallax" / "widgets" / "skins"
SYS_SKINS_DIR = Path("/usr/share/purrallax/widgets/skins")
REPO_SKINS_DIR = Path(__file__).resolve().parent.parent.parent / "widgets" / "skins"

ANCHORS = [
    ("top_left", "Top Left"),
    ("top_right", "Top Right"),
    ("bottom_left", "Bottom Left"),
    ("bottom_right", "Bottom Right"),
    ("center", "Center"),
]

REFRESH_OPTS = [
    (0, "Skin default"),
    (250, "250 ms"),
    (500, "500 ms"),
    (1000, "1 s"),
    (2000, "2 s"),
]


def _widgets_sock_path() -> str:
    xdg = os.environ.get("XDG_RUNTIME_DIR")
    return f"{xdg}/purrallax-widgets.sock" if xdg else f"/tmp/purrallax-widgets-{os.getuid()}.sock"


def _send_widget_ipc(cmd: str) -> tuple[bool, str]:
    path = _widgets_sock_path()
    if not os.path.exists(path):
        return False, "not running"
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
            s.settimeout(0.8)
            s.connect(path)
            s.sendall((cmd.strip() + "\n").encode("utf-8"))
            return True, s.recv(1024).decode("utf-8", errors="replace").strip()
    except OSError as exc:
        return False, str(exc)


def _find_widgets_bin(bin_dir: Path) -> Path | None:
    for cand in (bin_dir / "purrallax-widgets", Path("/usr/lib/purrallax/purrallax-widgets")):
        if cand.is_file():
            return cand
    return None


def _has_enabled_widgets_in_conf() -> bool:
    if not CONFIG_PATH.is_file():
        return False
    try:
        for raw in CONFIG_PATH.read_text("utf-8", errors="replace").splitlines():
            line = raw.strip()
            if not line or line.startswith("#") or line.startswith("@"):
                continue
            parts = line.split("\t")
            if len(parts) >= 12 and parts[1] == "1":
                return True
    except OSError:
        pass
    return False


def _spawn_widgets_detached(bin_dir: Path) -> tuple[bool, str]:
    wbin = _find_widgets_bin(bin_dir)
    if wbin is None:
        return False, "purrallax-widgets binary not found"
    env = dict(os.environ)
    if shutil.which("systemd-run"):
        cmd = [
            "systemd-run", "--user", "--quiet", "--collect",
            "--unit=purrallax-widgets",
        ]
        for key in (
            "WAYLAND_DISPLAY", "DISPLAY", "XDG_RUNTIME_DIR", "XDG_CURRENT_DESKTOP",
            "XDG_SESSION_TYPE", "DBUS_SESSION_BUS_ADDRESS",
            "XDG_CONFIG_HOME", "XDG_DATA_HOME", "HOME", "USER", "LANG",
        ):
            val = env.get(key)
            if val:
                cmd.append(f"--setenv={key}={val}")
        cmd.append(str(wbin))
        try:
            res = subprocess.run(
                cmd, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL, timeout=3.0,
            )
            if res.returncode == 0:
                return True, ""
        except (OSError, subprocess.SubprocessError):
            pass
    try:
        subprocess.Popen(
            [str(wbin)],
            env=env,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            start_new_session=True,
        )
        return True, ""
    except OSError as exc:
        return False, str(exc)


def restore_widgets_if_enabled(bin_dir: Path) -> None:
    """Start the desktop widget overlay on login when at least one widget is enabled."""
    if not _has_enabled_widgets_in_conf():
        return
    ok, _ = _send_widget_ipc("status")
    if ok:
        _send_widget_ipc("reload")
        return
    _spawn_widgets_detached(bin_dir)


def _read_ini_text(path: Path) -> str:
    raw = path.read_bytes()
    if raw.startswith(b"\xff\xfe"):
        return raw[2:].decode("utf-16-le", errors="replace")
    if raw.startswith(b"\xfe\xff"):
        return raw[2:].decode("utf-16-be", errors="replace")
    if raw.startswith(b"\xef\xbb\xbf"):
        raw = raw[3:]
    return raw.decode("utf-8", errors="replace")


def parse_skin_meta(path: Path) -> dict:
    meta = {
        "name": path.stem,
        "author": "Unknown",
        "version": "",
        "info": "",
        "measures": 0,
        "meters": 0,
        "unsupported": [],
    }
    try:
        text = _read_ini_text(path)
    except OSError:
        return meta
    sec = ""
    unsup: set[str] = set()
    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line or line.startswith(";") or line.startswith("#"):
            continue
        if line.startswith("[") and line.endswith("]"):
            sec = line[1:-1].strip().lower()
            continue
        if "=" not in line:
            continue
        k, v = [p.strip() for p in line.split("=", 1)]
        kl = k.lower()
        vl = v.lower()
        if sec == "metadata":
            if kl == "name" and v:
                meta["name"] = v
            elif kl == "author" and v:
                meta["author"] = v
            elif kl == "version" and v:
                meta["version"] = v
            elif kl == "information" and v:
                meta["info"] = v
        elif kl == "measure":
            meta["measures"] += 1
            if vl not in {
                "time", "cpu", "physicalmemory", "swapmemory", "freediskspace",
                "uptime", "netin", "netout", "battery", "power", "calc", "string", "plugin",
            }:
                unsup.add(f"Measure={v}")
        elif kl == "plugin":
            if vl not in {"webnowplaying", "nowplaying"}:
                unsup.add(f"Plugin={v}")
        elif kl == "meter":
            meta["meters"] += 1
    meta["unsupported"] = sorted(unsup)
    return meta


@dataclass
class WidgetRowState:
    wid: str
    skin_path: str
    enabled: bool = False
    x: int = 36
    y: int = 52
    anchor: str = "top_left"
    monitor: int = -1
    opacity_pct: int = 95
    scale_pct: int = 100
    click_through: bool = True
    pause_fullscreen: bool = True
    refresh_override_ms: int = 0
    is_user: bool = False
    group: str = "Purrallax"
    meta: dict = field(default_factory=dict)


def _skin_id(path: Path) -> str:
    raw = f"{path.parent.name}_{path.stem}"
    return re.sub(r"[^A-Za-z0-9._-]+", "_", raw).strip("_").lower() or "widget"


def _default_layout_for(wid: str) -> tuple[int, int, str]:
    if "clock" in wid:
        return 42, 64, "top_left"
    if "system" in wid:
        return 42, 64, "top_right"
    if "playing" in wid:
        return 42, 64, "bottom_left"
    if "power" in wid:
        return 42, 64, "bottom_right"
    return 42, 64, "top_left"


class WidgetsManager:
    """Clean Rainmeter-compatible Widgets tab inside Purrallax Studio."""

    def __init__(self, win: Gtk.Window, bin_dir: Path, toast_cb) -> None:
        self.win = win
        self.bin_dir = bin_dir
        self.toast = toast_cb
        self.edit_mode = False
        self.rows: dict[str, WidgetRowState] = {}
        self._card_refs: dict[str, Gtk.Box] = {}
        self.selected_id: str | None = None
        self._suppress_sync = False
        self._page = self._build_page()
        self.refresh()

    @property
    def widget(self) -> Gtk.Widget:
        return self._page

    def _skins_roots(self) -> list[tuple[Path, bool]]:
        roots: list[tuple[Path, bool]] = []
        if SYS_SKINS_DIR.is_dir():
            roots.append((SYS_SKINS_DIR, False))
        elif REPO_SKINS_DIR.is_dir():
            roots.append((REPO_SKINS_DIR, False))
        USER_SKINS_DIR.mkdir(parents=True, exist_ok=True)
        roots.append((USER_SKINS_DIR, True))
        return roots

    def _load_conf(self) -> dict[str, WidgetRowState]:
        saved: dict[str, WidgetRowState] = {}
        self.edit_mode = False
        if not CONFIG_PATH.is_file():
            return saved
        try:
            for raw in CONFIG_PATH.read_text("utf-8", errors="replace").splitlines():
                line = raw.strip()
                if not line or line.startswith("#"):
                    continue
                if line.startswith("@edit "):
                    self.edit_mode = line[6:].strip() == "1"
                    continue
                parts = line.split("\t")
                if len(parts) < 12:
                    continue
                wid = parts[0]
                saved[wid] = WidgetRowState(
                    wid=wid,
                    enabled=parts[1] == "1",
                    x=int(parts[2]),
                    y=int(parts[3]),
                    anchor=parts[4] or "top_left",
                    monitor=int(parts[5]),
                    opacity_pct=max(10, min(100, int(parts[6]))),
                    scale_pct=max(50, min(200, int(parts[7]))),
                    click_through=parts[8] == "1",
                    pause_fullscreen=parts[9] == "1",
                    refresh_override_ms=int(parts[10]),
                    skin_path=parts[11],
                )
        except (OSError, ValueError):
            pass
        return saved

    def _save_conf(self) -> None:
        CONFIG_PATH.parent.mkdir(parents=True, exist_ok=True)
        lines = [
            "# Purrallax widgets config (tab-separated)",
            f"@edit {1 if self.edit_mode else 0}",
        ]
        for w in self.rows.values():
            lines.append(
                f"{w.wid}\t{1 if w.enabled else 0}\t{w.x}\t{w.y}\t{w.anchor}\t"
                f"{w.monitor}\t{w.opacity_pct}\t{w.scale_pct}\t"
                f"{1 if w.click_through else 0}\t{1 if w.pause_fullscreen else 0}\t"
                f"{w.refresh_override_ms}\t{w.skin_path}"
            )
        tmp = CONFIG_PATH.with_suffix(".conf.tmp")
        tmp.write_text("\n".join(lines) + "\n", "utf-8")
        tmp.replace(CONFIG_PATH)

    def _ensure_daemon_state(self) -> None:
        any_enabled = any(w.enabled for w in self.rows.values())
        if not any_enabled:
            _send_widget_ipc("quit")
            return
        ok, _ = _send_widget_ipc("status")
        if ok:
            _send_widget_ipc("reload")
            _send_widget_ipc("edit on" if self.edit_mode else "edit off")
            return
        ok_sp, err = _spawn_widgets_detached(self.bin_dir)
        if not ok_sp:
            self.toast(f"Could not start widgets: {err}")

    def _load_meta_overrides(self) -> dict[str, dict]:
        if not META_OVERRIDES_PATH.is_file():
            return {}
        try:
            data = json.loads(META_OVERRIDES_PATH.read_text("utf-8"))
            return data if isinstance(data, dict) else {}
        except (OSError, json.JSONDecodeError):
            return {}

    def _save_meta_overrides(self, data: dict[str, dict]) -> None:
        META_OVERRIDES_PATH.parent.mkdir(parents=True, exist_ok=True)
        tmp = META_OVERRIDES_PATH.with_suffix(".json.tmp")
        tmp.write_text(json.dumps(data, indent=2) + "\n", "utf-8")
        tmp.replace(META_OVERRIDES_PATH)

    def _build_page(self) -> Gtk.Widget:
        root = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=0)

        center = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=16)
        center.set_hexpand(True)
        center.set_margin_top(6)
        center.set_margin_bottom(24)
        center.set_margin_start(28)
        center.set_margin_end(28)

        # Header
        hdr = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=10)
        title_col = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=2)
        title_col.set_hexpand(True)
        t = Gtk.Label(label="Widgets", xalign=0)
        t.add_css_class("purr-page-title")
        sub = Gtk.Label(label="Rainmeter-compatible desktop widgets (.ini)", xalign=0)
        sub.add_css_class("purr-brand-sub")
        title_col.append(t)
        title_col.append(sub)
        hdr.append(title_col)

        self.edit_switch_btn = Gtk.ToggleButton(label="Edit Mode")
        self.edit_switch_btn.add_css_class("purr-secondary")
        self.edit_switch_btn.set_valign(Gtk.Align.CENTER)
        self.edit_switch_btn.set_tooltip_text("Drag widgets directly on your desktop (16px snap)")
        self.edit_switch_btn.connect("toggled", self._on_edit_toggled)
        hdr.append(self.edit_switch_btn)

        imp_btn = Gtk.Button(label="Import Skin")
        imp_btn.add_css_class("purr-primary")
        imp_btn.set_valign(Gtk.Align.CENTER)
        imp_btn.connect("clicked", self._on_import_skin)
        hdr.append(imp_btn)

        folder_btn = Gtk.Button(label="Folder")
        folder_btn.add_css_class("purr-secondary")
        folder_btn.set_valign(Gtk.Align.CENTER)
        folder_btn.connect("clicked", self._on_open_folder)
        hdr.append(folder_btn)

        rel_btn = Gtk.Button(label="Reload")
        rel_btn.add_css_class("purr-secondary")
        rel_btn.set_valign(Gtk.Align.CENTER)
        rel_btn.connect("clicked", lambda _b: self._reload_all())
        hdr.append(rel_btn)

        center.append(hdr)

        # Compatibility note
        note = Gtk.Label(
            label="Direct .ini support: Time, CPU, RAM, Disk, Swap, Uptime, Network, Battery, Calc, MPRIS media, Bar, Roundline, Histogram, Shape & PNG Image. Windows DLL plugins and Lua scripts are skipped safely.",
            xalign=0,
            wrap=True,
        )
        note.add_css_class("purr-brand-sub")
        center.append(note)

        # Clean scrolled skin list
        scroll = Gtk.ScrolledWindow()
        scroll.set_policy(Gtk.PolicyType.NEVER, Gtk.PolicyType.AUTOMATIC)
        scroll.set_vexpand(True)
        self.list_box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8)
        scroll.set_child(self.list_box)
        center.append(scroll)

        root.append(center)

        # Right inspector panel
        insp = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=12)
        insp.set_size_request(300, -1)
        insp.set_hexpand(False)
        insp.add_css_class("purr-inspector")

        in_scroll = Gtk.ScrolledWindow()
        in_scroll.set_policy(Gtk.PolicyType.NEVER, Gtk.PolicyType.AUTOMATIC)
        in_scroll.set_vexpand(True)
        in_pad = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=12)
        in_pad.set_margin_top(20)
        in_pad.set_margin_bottom(20)
        in_pad.set_margin_start(18)
        in_pad.set_margin_end(18)
        in_scroll.set_child(in_pad)
        insp.append(in_scroll)

        self.insp_name = Gtk.Label(label="Select a widget", xalign=0, wrap=True)
        self.insp_name.add_css_class("purr-brand")
        self.insp_meta = Gtk.Label(label="", xalign=0, wrap=True)
        self.insp_meta.add_css_class("purr-brand-sub")
        self.insp_unsup = Gtk.Label(label="", xalign=0, wrap=True)
        self.insp_unsup.add_css_class("purr-brand-sub")
        in_pad.append(self.insp_name)
        in_pad.append(self.insp_meta)
        in_pad.append(self.insp_unsup)

        # Title & Group editing (persists in widgets_meta.json; works for built-in & imported skins)
        in_pad.append(self._lbl("Title"))
        self.title_entry = Gtk.Entry()
        self.title_entry.add_css_class("purr-input")
        self.title_entry.set_placeholder_text("Widget display title")
        self.title_entry.connect("activate", lambda _e: self._on_save_meta())
        in_pad.append(self.title_entry)

        in_pad.append(self._lbl("Group"))
        grp_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=6)
        self.group_entry = Gtk.Entry()
        self.group_entry.add_css_class("purr-input")
        self.group_entry.set_hexpand(True)
        self.group_entry.set_placeholder_text("Purrallax")
        self.group_entry.connect("activate", lambda _e: self._on_save_meta())
        self.save_meta_btn = Gtk.Button(label="Save")
        self.save_meta_btn.add_css_class("purr-secondary")
        self.save_meta_btn.connect("clicked", lambda _b: self._on_save_meta())
        grp_row.append(self.group_entry)
        grp_row.append(self.save_meta_btn)
        in_pad.append(grp_row)

        # Anchor
        in_pad.append(self._lbl("Anchor"))
        self.anchor_dd = Gtk.DropDown.new_from_strings([label for _, label in ANCHORS])
        self.anchor_dd.connect("notify::selected", self._on_insp_changed)
        in_pad.append(self.anchor_dd)

        # X / Y
        pos_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        xcol = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=4)
        xcol.set_hexpand(True)
        xcol.append(self._lbl("X offset (px)"))
        self.spin_x = Gtk.SpinButton.new_with_range(-4096, 8192, 4)
        self.spin_x.connect("value-changed", self._on_insp_changed)
        xcol.append(self.spin_x)
        ycol = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=4)
        ycol.set_hexpand(True)
        ycol.append(self._lbl("Y offset (px)"))
        self.spin_y = Gtk.SpinButton.new_with_range(-4096, 8192, 4)
        self.spin_y.connect("value-changed", self._on_insp_changed)
        ycol.append(self.spin_y)
        pos_row.append(xcol)
        pos_row.append(ycol)
        in_pad.append(pos_row)

        # Opacity
        in_pad.append(self._lbl("Opacity"))
        self.scale_opacity = Gtk.Scale.new_with_range(Gtk.Orientation.HORIZONTAL, 10, 100, 5)
        self.scale_opacity.set_draw_value(True)
        self.scale_opacity.connect("value-changed", self._on_insp_changed)
        in_pad.append(self.scale_opacity)

        # Scale
        in_pad.append(self._lbl("Scale (%)"))
        self.scale_size = Gtk.Scale.new_with_range(Gtk.Orientation.HORIZONTAL, 50, 200, 5)
        self.scale_size.set_draw_value(True)
        self.scale_size.connect("value-changed", self._on_insp_changed)
        in_pad.append(self.scale_size)

        # Refresh
        in_pad.append(self._lbl("Refresh interval"))
        self.refresh_dd = Gtk.DropDown.new_from_strings([label for _, label in REFRESH_OPTS])
        self.refresh_dd.connect("notify::selected", self._on_insp_changed)
        in_pad.append(self.refresh_dd)

        # Toggles
        ct_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL)
        ct_lbl = Gtk.Label(label="Click-through", xalign=0)
        ct_lbl.set_hexpand(True)
        self.sw_click = Gtk.Switch()
        self.sw_click.connect("state-set", lambda _s, _v: self._on_insp_changed())
        ct_row.append(ct_lbl)
        ct_row.append(self.sw_click)
        in_pad.append(ct_row)

        pf_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL)
        pf_lbl = Gtk.Label(label="Pause in fullscreen", xalign=0)
        pf_lbl.set_hexpand(True)
        self.sw_pause_fs = Gtk.Switch()
        self.sw_pause_fs.connect("state-set", lambda _s, _v: self._on_insp_changed())
        pf_row.append(pf_lbl)
        pf_row.append(self.sw_pause_fs)
        in_pad.append(pf_row)

        # Action buttons
        self.edit_ini_btn = Gtk.Button(label="Edit .ini")
        self.edit_ini_btn.add_css_class("purr-secondary")
        self.edit_ini_btn.connect("clicked", self._on_edit_ini)
        in_pad.append(self.edit_ini_btn)

        self.remove_btn = Gtk.Button(label="Remove Skin")
        self.remove_btn.add_css_class("purr-secondary")
        self.remove_btn.connect("clicked", self._on_remove_skin)
        in_pad.append(self.remove_btn)

        root.append(insp)
        return root

    def _lbl(self, text: str) -> Gtk.Label:
        l = Gtk.Label(label=text, xalign=0)
        l.add_css_class("purr-section-title")
        return l

    def refresh(self) -> None:
        saved = self._load_conf()
        overrides = self._load_meta_overrides()
        discovered: dict[str, WidgetRowState] = {}
        for root, is_user in self._skins_roots():
            if not root.is_dir():
                continue
            for ini in sorted(root.rglob("*.ini")):
                rel = ini.relative_to(root)
                default_group = rel.parts[0] if len(rel.parts) > 1 else ("Imported" if is_user else "Purrallax")
                wid = _skin_id(ini)
                if wid in discovered:
                    continue
                if wid in saved:
                    row = saved[wid]
                    row.skin_path = str(ini)
                else:
                    dx, dy, da = _default_layout_for(wid)
                    row = WidgetRowState(wid=wid, skin_path=str(ini), x=dx, y=dy, anchor=da)
                row.is_user = is_user
                row.meta = parse_skin_meta(ini)
                row.meta["default_name"] = row.meta.get("name", wid)
                row.meta["default_group"] = default_group
                ov = overrides.get(wid) if isinstance(overrides.get(wid), dict) else {}
                custom_title = str(ov.get("title") or "").strip()
                custom_group = str(ov.get("group") or "").strip()
                if custom_title:
                    row.meta["name"] = custom_title
                row.group = custom_group or default_group
                discovered[wid] = row

        self.rows = discovered
        if self.selected_id not in self.rows:
            self.selected_id = next(iter(self.rows.keys()), None)

        self._suppress_sync = True
        self.edit_switch_btn.set_active(self.edit_mode)
        self._sync_edit_btn()
        self._suppress_sync = False

        self._rebuild_list()
        self._sync_inspector()

    def _rebuild_list(self) -> None:
        self._card_refs.clear()
        while (ch := self.list_box.get_first_child()) is not None:
            self.list_box.remove(ch)

        if not self.rows:
            empty = Gtk.Label(label="No skins found. Click Import Skin to add any Rainmeter .ini skin.", xalign=0)
            empty.add_css_class("purr-brand-sub")
            self.list_box.append(empty)
            return

        groups: dict[str, list[WidgetRowState]] = {}
        for w in self.rows.values():
            groups.setdefault(w.group, []).append(w)

        for gname, items in groups.items():
            gl = Gtk.Label(label=f"{gname.upper()} · {len(items)}", xalign=0)
            gl.add_css_class("purr-brand-sub")
            gl.set_margin_top(6)
            self.list_box.append(gl)
            for w in items:
                card = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=12)
                card.add_css_class("purr-card")
                card.add_css_class("purr-widget-row")
                if w.wid == self.selected_id:
                    card.add_css_class("selected")
                card.set_margin_bottom(2)

                btn = Gtk.Button()
                btn.add_css_class("purr-row-hit")
                btn.set_hexpand(True)
                inner = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=2)
                inner.set_margin_top(10)
                inner.set_margin_bottom(10)
                inner.set_margin_start(14)
                name_lbl = Gtk.Label(label=w.meta.get("name", w.wid), xalign=0)
                name_lbl.add_css_class("purr-item-title")
                sub_parts = [
                    w.meta.get("author") or "Purrallax",
                    f"{w.meta.get('measures', 0)} measures · {w.meta.get('meters', 0)} meters",
                ]
                if w.meta.get("unsupported"):
                    sub_parts.append(f"{len(w.meta['unsupported'])} skipped DLL/plugin")
                sub_lbl = Gtk.Label(label=" · ".join(sub_parts), xalign=0)
                sub_lbl.add_css_class("purr-brand-sub")
                inner.append(name_lbl)
                inner.append(sub_lbl)
                btn.set_child(inner)
                btn.connect("clicked", lambda _b, wid=w.wid: self._select(wid))
                card.append(btn)

                sw = Gtk.Switch()
                sw.set_active(w.enabled)
                sw.set_valign(Gtk.Align.CENTER)
                sw.set_margin_end(12)
                sw.connect("state-set", lambda _s, val, wid=w.wid: self._on_toggle_widget(wid, val))
                card.append(sw)

                self.list_box.append(card)
                self._card_refs[w.wid] = card

    def _select(self, wid: str) -> None:
        self.selected_id = wid
        for cid, card in self._card_refs.items():
            if cid == wid:
                card.add_css_class("selected")
            else:
                card.remove_css_class("selected")
        self._sync_inspector()

    def _sync_inspector(self) -> None:
        self._suppress_sync = True
        w = self.rows.get(self.selected_id or "")
        enabled = w is not None
        for wg in (
            self.title_entry, self.group_entry, self.save_meta_btn,
            self.anchor_dd, self.spin_x, self.spin_y, self.scale_opacity,
            self.scale_size, self.refresh_dd, self.sw_click, self.sw_pause_fs,
            self.edit_ini_btn, self.remove_btn,
        ):
            wg.set_sensitive(enabled)

        if not w:
            self.insp_name.set_label("Select a widget")
            self.insp_meta.set_label("")
            self.insp_unsup.set_label("")
            self.title_entry.set_text("")
            self.group_entry.set_text("")
            self._suppress_sync = False
            return

        ver = f" v{w.meta['version']}" if w.meta.get("version") else ""
        self.insp_name.set_label(f"{w.meta.get('name', w.wid)}{ver}")
        self.title_entry.set_text(w.meta.get("name", w.wid))
        self.group_entry.set_text(w.group)
        info_lines = [f"Author: {w.meta.get('author', 'Unknown')}"]
        if w.meta.get("info"):
            info_lines.append(w.meta["info"])
        info_lines.append(w.skin_path)
        self.insp_meta.set_label("\n".join(info_lines))
        unsup = w.meta.get("unsupported") or []
        self.insp_unsup.set_label(
            f"Skipped (Windows-only): {', '.join(unsup)}" if unsup else ""
        )

        aidx = next((i for i, (k, _) in enumerate(ANCHORS) if k == w.anchor), 0)
        self.anchor_dd.set_selected(aidx)
        self.spin_x.set_value(w.x)
        self.spin_y.set_value(w.y)
        self.scale_opacity.set_value(w.opacity_pct)
        self.scale_size.set_value(w.scale_pct)
        ridx = next((i for i, (ms, _) in enumerate(REFRESH_OPTS) if ms == w.refresh_override_ms), 0)
        self.refresh_dd.set_selected(ridx)
        self.sw_click.set_active(w.click_through)
        self.sw_pause_fs.set_active(w.pause_fullscreen)
        self.remove_btn.set_sensitive(w.is_user)
        self._suppress_sync = False

    def _on_save_meta(self) -> None:
        w = self.rows.get(self.selected_id or "")
        if not w:
            return
        new_title = self.title_entry.get_text().strip()
        new_group = self.group_entry.get_text().strip()
        overrides = self._load_meta_overrides()
        entry: dict[str, str] = {}
        if new_title and new_title != w.meta.get("default_name"):
            entry["title"] = new_title
        if new_group and new_group != w.meta.get("default_group"):
            entry["group"] = new_group
        if entry:
            overrides[w.wid] = entry
        else:
            overrides.pop(w.wid, None)
        self._save_meta_overrides(overrides)
        w.meta["name"] = new_title or w.meta.get("default_name", w.wid)
        w.group = new_group or w.meta.get("default_group", "Purrallax")
        self._rebuild_list()
        self._sync_inspector()
        self.toast(f"Saved: {w.meta['name']} ({w.group})")

    def _on_toggle_widget(self, wid: str, val: bool) -> bool:
        w = self.rows.get(wid)
        if not w:
            return False
        w.enabled = bool(val)
        self._save_conf()
        self._ensure_daemon_state()
        self.toast(f"{w.meta.get('name', wid)} {'loaded' if val else 'unloaded'}")
        return False

    def _on_insp_changed(self, *_args) -> bool:
        if self._suppress_sync:
            return False
        w = self.rows.get(self.selected_id or "")
        if not w:
            return False
        w.anchor = ANCHORS[self.anchor_dd.get_selected()][0]
        w.x = int(self.spin_x.get_value())
        w.y = int(self.spin_y.get_value())
        w.opacity_pct = int(self.scale_opacity.get_value())
        w.scale_pct = int(self.scale_size.get_value())
        w.refresh_override_ms = REFRESH_OPTS[self.refresh_dd.get_selected()][0]
        w.click_through = bool(self.sw_click.get_active())
        w.pause_fullscreen = bool(self.sw_pause_fs.get_active())
        self._save_conf()
        if w.enabled:
            self._ensure_daemon_state()
        return False

    def _sync_edit_btn(self) -> None:
        if self.edit_mode:
            self.edit_switch_btn.set_label("Editing · Done")
            self.edit_switch_btn.add_css_class("active")
        else:
            self.edit_switch_btn.set_label("Edit Mode")
            self.edit_switch_btn.remove_css_class("active")

    def _on_edit_toggled(self, btn: Gtk.ToggleButton) -> None:
        if self._suppress_sync:
            return
        self.edit_mode = bool(btn.get_active())
        self._sync_edit_btn()
        self._save_conf()
        ok, _ = _send_widget_ipc("edit on" if self.edit_mode else "edit off")
        if not ok and any(w.enabled for w in self.rows.values()):
            self._ensure_daemon_state()
        self.toast("Edit Mode ON — drag widgets on your desktop" if self.edit_mode else "Edit Mode OFF — positions locked")

    def _reload_all(self) -> None:
        self.refresh()
        self._ensure_daemon_state()
        self.toast("Widgets reloaded")

    def _on_edit_ini(self, _btn) -> None:
        w = self.rows.get(self.selected_id or "")
        if not w:
            return
        try:
            Gio.AppInfo.launch_default_for_uri(Path(w.skin_path).as_uri(), None)
        except GLib.Error:
            self.toast(f"Open manually: {w.skin_path}")

    def _on_open_folder(self, _btn) -> None:
        USER_SKINS_DIR.mkdir(parents=True, exist_ok=True)
        try:
            Gio.AppInfo.launch_default_for_uri(USER_SKINS_DIR.as_uri(), None)
        except GLib.Error:
            self.toast(str(USER_SKINS_DIR))

    def _on_remove_skin(self, _btn) -> None:
        w = self.rows.get(self.selected_id or "")
        if not w or not w.is_user:
            return
        p = Path(w.skin_path)
        try:
            p.unlink(missing_ok=True)
            if p.parent != USER_SKINS_DIR and not any(p.parent.iterdir()):
                p.parent.rmdir()
        except OSError as exc:
            self.toast(f"Remove failed: {exc}")
            return
        self.refresh()
        self._save_conf()
        self._ensure_daemon_state()
        self.toast("Removed imported skin")

    def _on_import_skin(self, _btn) -> None:
        dlg = Gtk.FileDialog(title="Import Rainmeter Skin (.ini)")
        flt = Gtk.FileFilter()
        flt.set_name("Rainmeter Skin (*.ini)")
        flt.add_pattern("*.ini")
        flt.add_pattern("*.INI")
        store = Gio.ListStore.new(Gtk.FileFilter)
        store.append(flt)
        dlg.set_filters(store)

        def on_done(source: Gtk.FileDialog, res) -> None:
            try:
                gf = source.open_finish(res)
            except GLib.Error:
                return
            src = Path(gf.get_path() or "")
            if not src.is_file():
                return
            USER_SKINS_DIR.mkdir(parents=True, exist_ok=True)
            pack_name = src.parent.name if src.parent.name else src.stem
            dst_dir = USER_SKINS_DIR / re.sub(r"[^A-Za-z0-9._-]+", "_", pack_name)
            dst_dir.mkdir(parents=True, exist_ok=True)
            dst_ini = dst_dir / src.name
            try:
                shutil.copy2(src, dst_ini)
                for sib in src.parent.iterdir():
                    if sib.is_file() and sib.suffix.lower() in {".png", ".inc"}:
                        shutil.copy2(sib, dst_dir / sib.name)
            except OSError as exc:
                self.toast(f"Import failed: {exc}")
                return
            self.refresh()
            self.selected_id = _skin_id(dst_ini)
            self._sync_inspector()
            self.toast(f"Imported {src.name}")

        dlg.open(self.win, None, on_done)
