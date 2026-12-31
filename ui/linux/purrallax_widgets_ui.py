# SPDX-License-Identifier: MIT
"""Rainmeter-style Widgets manager tab for Purrallax Studio (GTK 4 / libadwaita)."""

from __future__ import annotations

import hashlib
import json
import os
import queue
import re
import shutil
import socket
import subprocess
import tempfile
import threading
import urllib.error
import urllib.parse
import urllib.request
import zipfile
from dataclasses import dataclass, field
from pathlib import Path

import gi

gi.require_version("Gtk", "4.0")
gi.require_version("Adw", "1")
gi.require_version("Pango", "1.0")
from gi.repository import Gio, GLib, Gtk, Pango

CONFIG_PATH = Path.home() / ".config" / "purrallax" / "widgets.conf"
META_OVERRIDES_PATH = Path.home() / ".config" / "purrallax" / "widgets_meta.json"
PREVIEW_CACHE_DIR = Path.home() / ".cache" / "purrallax" / "widget_previews"
COMMUNITY_WIDGET_CACHE_DIR = Path.home() / ".cache" / "purrallax" / "widget_community"
COMMUNITY_INSTALLED_PATH = Path.home() / ".local" / "share" / "purrallax" / "widgets" / "community_installed.json"
USER_SKINS_DIR = Path.home() / ".local" / "share" / "purrallax" / "widgets" / "skins"
USER_FONTS_DIR = Path.home() / ".local" / "share" / "fonts"
SYS_SKINS_DIR = Path("/usr/share/purrallax/widgets/skins")
REPO_SKINS_DIR = Path(__file__).resolve().parent.parent.parent / "widgets" / "skins"

DEFAULT_COMMUNITY_WIDGETS_URL = "https://raw.githubusercontent.com/rezhox/purrallax-wallpapers/main/widgets/index.json"
COMMUNITY_WIDGET_UPLOAD_URL = "https://github.com/rezhox/purrallax-wallpapers/issues/new?template=submit-widget.yml"
MAX_WIDGET_PACK_BYTES = 25 * 1024 * 1024
MAX_WIDGET_PREV_BYTES = 5 * 1024 * 1024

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


def import_rmskin_archive(archive_path: Path) -> tuple[bool, str, Path | None]:
    """One-click safe importer for Rainmeter .rmskin / .zip skin packs.

    Extracts Skins/<Pack>/... into ~/.local/share/purrallax/widgets/skins/ (blocking zip-slip),
    installs bundled .ttf/.otf fonts into ~/.local/share/fonts/, and runs fc-cache -f.
    """
    if not archive_path.is_file():
        return False, "File not found", None
    USER_SKINS_DIR.mkdir(parents=True, exist_ok=True)
    USER_FONTS_DIR.mkdir(parents=True, exist_ok=True)
    skin_count = 0
    font_count = 0
    first_ini: Path | None = None
    pack_names: set[str] = set()

    try:
        with zipfile.ZipFile(archive_path, "r") as zf:
            names = zf.namelist()
            has_skins_prefix = any(n.replace("\\", "/").lstrip("/").lower().startswith("skins/") for n in names)
            fallback_pack = re.sub(r"[^A-Za-z0-9._-]+", "_", archive_path.stem).strip("_") or "Imported"
            for info in zf.infolist():
                if info.is_dir():
                    continue
                norm = info.filename.replace("\\", "/").lstrip("/")
                if not norm or ".." in Path(norm).parts:
                    continue
                lower = norm.lower()
                # Skip Windows executables & layout files cleanly
                if lower.endswith((".exe", ".dll", ".bat", ".ps1", ".vbs")) or lower in {"rmskin.bmp", "rmskin.ini"}:
                    continue
                if has_skins_prefix:
                    if not lower.startswith("skins/"):
                        continue
                    rel_parts = Path(norm).parts[1:]
                else:
                    rel_parts = (fallback_pack,) + Path(norm).parts
                if not rel_parts or ".." in rel_parts:
                    continue
                pack_names.add(rel_parts[0])
                dst = USER_SKINS_DIR.joinpath(*rel_parts)
                dst.parent.mkdir(parents=True, exist_ok=True)
                with zf.open(info, "r") as src_f, open(dst, "wb") as out_f:
                    shutil.copyfileobj(src_f, out_f)
                if lower.endswith(".ini"):
                    skin_count += 1
                    if first_ini is None:
                        first_ini = dst
                elif lower.endswith((".ttf", ".otf")):
                    fdst = USER_FONTS_DIR / dst.name
                    try:
                        shutil.copy2(dst, fdst)
                        font_count += 1
                    except OSError:
                        pass
    except (zipfile.BadZipFile, OSError) as exc:
        return False, f"Invalid .rmskin archive: {exc}", None

    if font_count > 0 and shutil.which("fc-cache"):
        try:
            subprocess.Popen(
                ["fc-cache", "-f", str(USER_FONTS_DIR)],
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            )
        except OSError:
            pass

    if skin_count == 0:
        return False, "No .ini skins found inside archive", None
    packs_lbl = ", ".join(sorted(pack_names)) if pack_names else archive_path.stem
    font_lbl = f", {font_count} font{'s' if font_count != 1 else ''}" if font_count else ""
    return True, f"Imported {packs_lbl} ({skin_count} skin{'s' if skin_count != 1 else ''}{font_lbl})", first_ini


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
                "uptime", "netin", "netout", "battery", "power", "calc", "string",
                "loop", "script", "recyclemanager", "sysinfo", "webparser", "plugin",
            }:
                unsup.add(f"Measure={v}")
        elif kl == "plugin":
            if vl not in {
                "webnowplaying", "nowplaying", "audiolevel", "webparser",
                "recyclemanager", "sysinfo", "coretemp", "hwinfo", "speedfan",
                "msiafterburner", "folderinfo", "fileview", "actiontimer",
                "ping", "pingplugin", "quote", "quoteplugin", "chameleon", "wallpapercolor",
            }:
                unsup.add(f"Plugin={v}")
        elif kl == "meter":
            meta["meters"] += 1
    meta["unsupported"] = sorted(unsup)
    total_m = max(1, meta["measures"])
    meta["compat_pct"] = max(0, min(100, int(round((total_m - len(unsup)) * 100 / total_m)))) if meta["measures"] else 100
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
    scale_x_pct: int = 100
    scale_y_pct: int = 100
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
        self._thumb_refs: dict[str, Gtk.Picture] = {}
        self._preview_paths: dict[str, Path] = {}
        self._preview_queue: queue.Queue[tuple[str, Path, Path]] = queue.Queue()
        self._preview_inflight: set[str] = set()
        self._preview_worker_started = False
        self._sel_aspect = 1.0  # scale_y_pct / scale_x_pct for drift-free uniform scaling
        self.selected_id: str | None = None
        self._active_view = "installed"
        self._comm_items: list[dict] = []
        self._comm_query = ""
        self._comm_loading = False
        self._comm_loaded_once = False
        self._comm_selected_id: str | None = None
        self._comm_card_refs: dict[str, Gtk.Box] = {}
        self._comm_thumb_refs: dict[str, Gtk.Picture] = {}
        self._comm_installing: set[str] = set()
        self._comm_preview_inflight: set[str] = set()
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
                sc_uniform = max(50, min(400, int(parts[7])))
                sc_x = max(50, min(400, int(parts[12]))) if len(parts) >= 13 and parts[12] else sc_uniform
                sc_y = max(50, min(400, int(parts[13]))) if len(parts) >= 14 and parts[13] else sc_uniform
                saved[wid] = WidgetRowState(
                    wid=wid,
                    enabled=parts[1] == "1",
                    x=int(parts[2]),
                    y=int(parts[3]),
                    anchor=parts[4] or "top_left",
                    monitor=int(parts[5]),
                    opacity_pct=max(10, min(100, int(parts[6]))),
                    scale_pct=sc_uniform,
                    scale_x_pct=sc_x,
                    scale_y_pct=sc_y,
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
                f"{w.refresh_override_ms}\t{w.skin_path}\t{w.scale_x_pct}\t{w.scale_y_pct}"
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

        seg = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=2)
        seg.add_css_class("purr-seg")
        seg.set_valign(Gtk.Align.CENTER)
        self._tab_inst_btn = Gtk.Button(label="Installed")
        self._tab_inst_btn.add_css_class("purr-seg-btn")
        self._tab_inst_btn.add_css_class("active")
        self._tab_inst_btn.connect("clicked", lambda _b: self._switch_view("installed"))
        self._tab_comm_btn = Gtk.Button(label="Community")
        self._tab_comm_btn.add_css_class("purr-seg-btn")
        self._tab_comm_btn.connect("clicked", lambda _b: self._switch_view("community"))
        seg.append(self._tab_inst_btn)
        seg.append(self._tab_comm_btn)
        hdr.append(seg)

        # Installed actions
        self._inst_actions = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        self._inst_actions.set_valign(Gtk.Align.CENTER)
        self._inst_actions.append(self.edit_switch_btn)

        imp_btn = Gtk.Button(label="Import Skin")
        imp_btn.add_css_class("purr-primary")
        imp_btn.set_valign(Gtk.Align.CENTER)
        imp_btn.set_tooltip_text("One-click import for Rainmeter .rmskin packs or single .ini files")
        imp_btn.connect("clicked", self._on_import_skin)
        self._inst_actions.append(imp_btn)

        folder_btn = Gtk.Button(label="Folder")
        folder_btn.add_css_class("purr-secondary")
        folder_btn.set_valign(Gtk.Align.CENTER)
        folder_btn.connect("clicked", self._on_open_folder)
        self._inst_actions.append(folder_btn)

        rel_btn = Gtk.Button(label="Reload")
        rel_btn.add_css_class("purr-secondary")
        rel_btn.set_valign(Gtk.Align.CENTER)
        rel_btn.connect("clicked", lambda _b: self._reload_all())
        self._inst_actions.append(rel_btn)
        hdr.append(self._inst_actions)

        # Community actions
        self._comm_actions = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        self._comm_actions.set_valign(Gtk.Align.CENTER)
        self._comm_actions.set_visible(False)

        self._comm_search_entry = Gtk.Entry(placeholder_text="Search widgets")
        self._comm_search_entry.add_css_class("purr-input")
        self._comm_search_entry.set_size_request(160, -1)
        self._comm_search_entry.connect("changed", self._on_comm_search)
        self._comm_actions.append(self._comm_search_entry)

        sub_btn = Gtk.Button(label="Submit")
        sub_btn.add_css_class("purr-primary")
        sub_btn.set_valign(Gtk.Align.CENTER)
        sub_btn.set_tooltip_text("Submit a Rainmeter widget (.rmskin or .ini) to the community catalog")
        sub_btn.connect("clicked", self._on_submit_community_widget)
        self._comm_actions.append(sub_btn)

        comm_ref_btn = Gtk.Button(label="Refresh")
        comm_ref_btn.add_css_class("purr-secondary")
        comm_ref_btn.set_valign(Gtk.Align.CENTER)
        comm_ref_btn.connect("clicked", lambda _b: self.refresh_community(force=True))
        self._comm_actions.append(comm_ref_btn)
        hdr.append(self._comm_actions)

        center.append(hdr)

        # Compatibility note
        note = Gtk.Label(
            label="Full native .ini engine: Time, CPU, RAM, Disk, Swap, Uptime, Network, Battery, Calc, Loop, Trash, SysInfo, WebParser, AudioLevel FFT, HWMon/GPU, FolderInfo, Ping, Quote, Chameleon, MPRIS & sandboxed Lua 5.4.",
            xalign=0,
            wrap=True,
        )
        note.add_css_class("purr-brand-sub")
        center.append(note)

        # View stack: Installed vs Community
        self._view_stack = Gtk.Stack()
        self._view_stack.set_transition_type(Gtk.StackTransitionType.CROSSFADE)
        self._view_stack.set_transition_duration(150)
        self._view_stack.set_vexpand(True)
        self._view_stack.set_hexpand(True)

        scroll = Gtk.ScrolledWindow()
        scroll.set_policy(Gtk.PolicyType.NEVER, Gtk.PolicyType.AUTOMATIC)
        scroll.set_vexpand(True)
        self.list_box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8)
        scroll.set_child(self.list_box)
        self._view_stack.add_named(scroll, "installed")

        comm_col = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10)
        self._comm_status = Gtk.Label(label="", xalign=0, wrap=True)
        self._comm_status.add_css_class("purr-muted")
        comm_col.append(self._comm_status)

        comm_scroll = Gtk.ScrolledWindow()
        comm_scroll.set_policy(Gtk.PolicyType.NEVER, Gtk.PolicyType.AUTOMATIC)
        comm_scroll.set_vexpand(True)
        self._comm_box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8)
        comm_scroll.set_child(self._comm_box)
        comm_col.append(comm_scroll)
        self._view_stack.add_named(comm_col, "community")

        self._view_stack.set_visible_child_name("installed")
        center.append(self._view_stack)

        root.append(center)

        # Right inspector panel (switches cleanly between Installed and Community)
        insp = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=0)
        insp.set_size_request(300, -1)
        insp.set_hexpand(False)
        insp.add_css_class("purr-inspector")

        self._insp_stack = Gtk.Stack()
        self._insp_stack.set_transition_type(Gtk.StackTransitionType.CROSSFADE)
        self._insp_stack.set_transition_duration(140)
        self._insp_stack.set_vexpand(True)

        in_scroll = Gtk.ScrolledWindow()
        in_scroll.set_policy(Gtk.PolicyType.NEVER, Gtk.PolicyType.AUTOMATIC)
        in_scroll.set_vexpand(True)
        in_pad = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=12)
        in_pad.set_margin_top(20)
        in_pad.set_margin_bottom(20)
        in_pad.set_margin_start(18)
        in_pad.set_margin_end(18)
        in_scroll.set_child(in_pad)
        self._insp_stack.add_named(in_scroll, "installed")
        self._insp_stack.add_named(self._build_community_inspector(), "community")
        self._insp_stack.set_visible_child_name("installed")
        insp.append(self._insp_stack)

        self.insp_name = Gtk.Label(label="Select a widget", xalign=0, wrap=True)
        self.insp_name.add_css_class("purr-brand")
        self.insp_meta = Gtk.Label(label="", xalign=0, wrap=True)
        self.insp_meta.add_css_class("purr-brand-sub")
        self.insp_unsup = Gtk.Label(label="", xalign=0, wrap=True)
        self.insp_unsup.add_css_class("purr-brand-sub")
        in_pad.append(self.insp_name)

        # Transparent live preview banner (rendered natively by C Cairo/Pango)
        insp_prev_frame = Gtk.Box(orientation=Gtk.Orientation.VERTICAL)
        insp_prev_frame.add_css_class("purr-checker")
        insp_prev_frame.set_size_request(-1, 132)
        insp_prev_frame.set_overflow(Gtk.Overflow.HIDDEN)
        self.insp_preview = Gtk.Picture()
        self.insp_preview.set_content_fit(Gtk.ContentFit.CONTAIN)
        self.insp_preview.set_can_shrink(True)
        self.insp_preview.set_hexpand(True)
        self.insp_preview.set_vexpand(True)
        self.insp_preview.set_margin_top(10)
        self.insp_preview.set_margin_bottom(10)
        self.insp_preview.set_margin_start(10)
        self.insp_preview.set_margin_end(10)
        insp_prev_frame.append(self.insp_preview)
        in_pad.append(insp_prev_frame)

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

        # Scale (uniform + independent W/H stretch for aspect ratio)
        sc_hdr = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=6)
        sc_lbl = self._lbl("Scale (%)")
        sc_lbl.set_hexpand(True)
        sc_hdr.append(sc_lbl)
        self.ratio_pill = Gtk.Label(label="100%")
        self.ratio_pill.add_css_class("purr-w-ratio-pill")
        sc_hdr.append(self.ratio_pill)
        in_pad.append(sc_hdr)

        self.scale_size = Gtk.Scale.new_with_range(Gtk.Orientation.HORIZONTAL, 50, 300, 5)
        self.scale_size.set_draw_value(False)
        self.scale_size.set_margin_top(0)
        self.scale_size.set_margin_bottom(0)
        self.scale_size.connect("value-changed", self._on_uniform_scale_changed)
        in_pad.append(self.scale_size)

        wh_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        wcol = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=4)
        wcol.set_hexpand(True)
        wcol.append(self._lbl("Width (%)"))
        self.spin_sx = Gtk.SpinButton.new_with_range(50, 400, 5)
        self.spin_sx.connect("value-changed", self._on_stretch_changed)
        wcol.append(self.spin_sx)
        hcol = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=4)
        hcol.set_hexpand(True)
        hcol.append(self._lbl("Height (%)"))
        self.spin_sy = Gtk.SpinButton.new_with_range(50, 400, 5)
        self.spin_sy.connect("value-changed", self._on_stretch_changed)
        hcol.append(self.spin_sy)
        wh_row.append(wcol)
        wh_row.append(hcol)
        in_pad.append(wh_row)

        self.reset_ratio_btn = Gtk.Button(label="Reset Aspect Ratio")
        self.reset_ratio_btn.add_css_class("purr-secondary")
        self.reset_ratio_btn.connect("clicked", self._on_reset_ratio)
        in_pad.append(self.reset_ratio_btn)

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

    def _preview_cache_path(self, skin_path: str) -> Path:
        p = Path(skin_path)
        try:
            st = p.stat()
            sig = f"v1:{p.resolve()}:{st.st_mtime_ns}:{st.st_size}"
        except OSError:
            sig = f"v1:{skin_path}"
        digest = hashlib.sha1(sig.encode("utf-8", errors="replace")).hexdigest()[:20]
        PREVIEW_CACHE_DIR.mkdir(parents=True, exist_ok=True)
        return PREVIEW_CACHE_DIR / f"{digest}.png"

    def _ensure_preview_worker(self) -> None:
        if self._preview_worker_started:
            return
        self._preview_worker_started = True

        def worker() -> None:
            wbin = _find_widgets_bin(self.bin_dir)
            while True:
                wid, skin_p, out_p = self._preview_queue.get()
                try:
                    if wbin is None:
                        continue
                    tmp_p = out_p.with_suffix(".tmp.png")
                    res = subprocess.run(
                        [str(wbin), "--preview", str(skin_p), str(tmp_p)],
                        stdin=subprocess.DEVNULL,
                        stdout=subprocess.DEVNULL,
                        stderr=subprocess.DEVNULL,
                        timeout=6.0,
                    )
                    if res.returncode == 0 and tmp_p.is_file() and tmp_p.stat().st_size > 0:
                        os.replace(tmp_p, out_p)
                        GLib.idle_add(self._on_preview_ready, wid, str(out_p))
                    else:
                        tmp_p.unlink(missing_ok=True)
                except (OSError, subprocess.SubprocessError):
                    pass
                finally:
                    self._preview_inflight.discard(str(out_p))
                    self._preview_queue.task_done()

        t = threading.Thread(target=worker, daemon=True, name="purr-widget-previews")
        t.start()

    def _on_preview_ready(self, wid: str, out_path_str: str) -> bool:
        p = Path(out_path_str)
        if not p.is_file():
            return False
        self._preview_paths[wid] = p
        pic = self._thumb_refs.get(wid)
        if pic is not None:
            pic.set_filename(out_path_str)
        if wid == self.selected_id:
            self.insp_preview.set_filename(out_path_str)
        return False

    def _request_preview(self, w: WidgetRowState, target_pic: Gtk.Picture | None = None) -> None:
        cache_p = self._preview_cache_path(w.skin_path)
        if cache_p.is_file() and cache_p.stat().st_size > 0:
            self._preview_paths[w.wid] = cache_p
            if target_pic is not None:
                target_pic.set_filename(str(cache_p))
            return
        key = str(cache_p)
        if key in self._preview_inflight:
            return
        self._preview_inflight.add(key)
        self._ensure_preview_worker()
        self._preview_queue.put((w.wid, Path(w.skin_path), cache_p))

    def _rebuild_list(self) -> None:
        self._card_refs.clear()
        self._thumb_refs.clear()
        while (ch := self.list_box.get_first_child()) is not None:
            self.list_box.remove(ch)

        if not self.rows:
            empty = Gtk.Label(label="No skins found. Click Import Skin to add any Rainmeter .rmskin or .ini skin.", xalign=0)
            empty.add_css_class("purr-brand-sub")
            self.list_box.append(empty)
            return

        groups: dict[str, list[WidgetRowState]] = {}
        for w in self.rows.values():
            groups.setdefault(w.group, []).append(w)

        for gname, items in groups.items():
            gl = Gtk.Label(label=f"{gname.upper()} · {len(items)}", xalign=0)
            gl.add_css_class("purr-brand-sub")
            gl.set_margin_top(8)
            gl.set_margin_bottom(2)
            self.list_box.append(gl)

            grid = Gtk.FlowBox()
            grid.set_selection_mode(Gtk.SelectionMode.NONE)
            grid.set_homogeneous(True)
            grid.set_row_spacing(12)
            grid.set_column_spacing(12)
            grid.set_min_children_per_line(2)
            grid.set_max_children_per_line(4)
            grid.set_valign(Gtk.Align.START)

            for w in items:
                card = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=0)
                card.add_css_class("purr-w-grid-card")
                if w.wid == self.selected_id:
                    card.add_css_class("selected")
                card.set_size_request(210, -1)

                # Transparent preview stage (clickable to select card)
                hit = Gtk.Button()
                hit.add_css_class("purr-row-hit")
                hit.set_hexpand(True)

                prev_wrap = Gtk.Box(orientation=Gtk.Orientation.VERTICAL)
                prev_wrap.add_css_class("purr-checker")
                prev_wrap.set_size_request(-1, 112)
                prev_wrap.set_margin_top(10)
                prev_wrap.set_margin_start(10)
                prev_wrap.set_margin_end(10)
                prev_wrap.set_overflow(Gtk.Overflow.HIDDEN)

                pic = Gtk.Picture()
                pic.set_content_fit(Gtk.ContentFit.CONTAIN)
                pic.set_can_shrink(True)
                pic.set_hexpand(True)
                pic.set_vexpand(True)
                pic.set_margin_top(8)
                pic.set_margin_bottom(8)
                pic.set_margin_start(8)
                pic.set_margin_end(8)
                prev_wrap.append(pic)
                hit.set_child(prev_wrap)
                hit.connect("clicked", lambda _b, wid=w.wid: self._select(wid))
                card.append(hit)

                # Bottom info + toggle row
                foot = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
                foot.set_margin_top(10)
                foot.set_margin_bottom(10)
                foot.set_margin_start(12)
                foot.set_margin_end(12)

                info_hit = Gtk.Button()
                info_hit.add_css_class("purr-row-hit")
                info_hit.set_hexpand(True)
                info_col = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=2)
                name_lbl = Gtk.Label(label=w.meta.get("name", w.wid), xalign=0)
                name_lbl.add_css_class("purr-item-title")
                name_lbl.set_ellipsize(Pango.EllipsizeMode.END)
                sub_parts = [w.meta.get("author") or "Purrallax"]
                if w.scale_x_pct != w.scale_y_pct:
                    sub_parts.append(f"{w.scale_x_pct}×{w.scale_y_pct}%")
                elif w.meta.get("unsupported"):
                    sub_parts.append(f"{len(w.meta['unsupported'])} skipped")
                else:
                    sub_parts.append(f"{w.meta.get('meters', 0)} meters")
                sub_lbl = Gtk.Label(label=" · ".join(sub_parts), xalign=0)
                sub_lbl.add_css_class("purr-brand-sub")
                sub_lbl.set_ellipsize(Pango.EllipsizeMode.END)
                info_col.append(name_lbl)
                info_col.append(sub_lbl)
                info_hit.set_child(info_col)
                info_hit.connect("clicked", lambda _b, wid=w.wid: self._select(wid))
                foot.append(info_hit)

                sw = Gtk.Switch()
                sw.set_active(w.enabled)
                sw.set_valign(Gtk.Align.CENTER)
                sw.connect("state-set", lambda _s, val, wid=w.wid: self._on_toggle_widget(wid, val))
                foot.append(sw)

                card.append(foot)
                grid.append(card)
                self._card_refs[w.wid] = card
                self._thumb_refs[w.wid] = pic
                self._request_preview(w, pic)

            self.list_box.append(grid)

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
            self.scale_size, self.spin_sx, self.spin_sy, self.reset_ratio_btn,
            self.refresh_dd, self.sw_click, self.sw_pause_fs,
            self.edit_ini_btn, self.remove_btn,
        ):
            wg.set_sensitive(enabled)

        if not w:
            self.insp_name.set_label("Select a widget")
            self.insp_meta.set_label("")
            self.insp_unsup.set_label("")
            self.insp_preview.set_filename(None)
            self.ratio_pill.set_label("—")
            self.title_entry.set_text("")
            self.group_entry.set_text("")
            self._suppress_sync = False
            return

        ver = f" v{w.meta['version']}" if w.meta.get("version") else ""
        self.insp_name.set_label(f"{w.meta.get('name', w.wid)}{ver}")
        self.title_entry.set_text(w.meta.get("name", w.wid))
        self.group_entry.set_text(w.group)
        self.insp_preview.set_filename(None)
        self._request_preview(w, self.insp_preview)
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
        self.scale_size.set_value(max(50, min(300, w.scale_pct)))
        self.spin_sx.set_value(w.scale_x_pct)
        self.spin_sy.set_value(w.scale_y_pct)
        self._sel_aspect = float(w.scale_y_pct) / max(1.0, float(w.scale_x_pct))
        self._update_ratio_pill(w)
        ridx = next((i for i, (ms, _) in enumerate(REFRESH_OPTS) if ms == w.refresh_override_ms), 0)
        self.refresh_dd.set_selected(ridx)
        self.sw_click.set_active(w.click_through)
        self.sw_pause_fs.set_active(w.pause_fullscreen)
        self.remove_btn.set_sensitive(w.is_user)
        self._suppress_sync = False

    def _update_ratio_pill(self, w: WidgetRowState) -> None:
        if w.scale_x_pct == w.scale_y_pct:
            self.ratio_pill.set_label(f"{w.scale_x_pct}%")
        else:
            self.ratio_pill.set_label(f"{w.scale_x_pct}% × {w.scale_y_pct}%")
        self.reset_ratio_btn.set_sensitive(w.scale_x_pct != w.scale_y_pct)

    def _on_uniform_scale_changed(self, _scale) -> None:
        if self._suppress_sync:
            return
        w = self.rows.get(self.selected_id or "")
        if not w:
            return
        val = max(50, min(400, int(self.scale_size.get_value())))
        # Preserve exact stretch ratio (drift-free across repeated slider ticks)
        r = self._sel_aspect if self._sel_aspect > 0 else 1.0
        if abs(r - 1.0) < 1e-4:
            nx = val
            ny = val
        else:
            # Solve so (nx + ny) / 2 ~= val and ny / nx ~= r
            nx_f = (2.0 * val) / (1.0 + r)
            ny_f = nx_f * r
            clamp_r = min(1.0, 400.0 / max(nx_f, ny_f, 1.0))
            if min(nx_f, ny_f) * clamp_r < 50.0:
                scale_up = 50.0 / max(min(nx_f, ny_f), 1.0)
                nx_f *= scale_up
                ny_f *= scale_up
            else:
                nx_f *= clamp_r
                ny_f *= clamp_r
            nx = max(50, min(400, int(round(nx_f))))
            ny = max(50, min(400, int(round(ny_f))))
        w.scale_pct = val
        w.scale_x_pct = nx
        w.scale_y_pct = ny
        self._suppress_sync = True
        self.spin_sx.set_value(nx)
        self.spin_sy.set_value(ny)
        self._update_ratio_pill(w)
        self._suppress_sync = False
        self._save_conf()
        if w.enabled:
            self._ensure_daemon_state()

    def _on_stretch_changed(self, _spin) -> None:
        if self._suppress_sync:
            return
        w = self.rows.get(self.selected_id or "")
        if not w:
            return
        w.scale_x_pct = max(50, min(400, int(self.spin_sx.get_value())))
        w.scale_y_pct = max(50, min(400, int(self.spin_sy.get_value())))
        w.scale_pct = max(50, min(400, int((w.scale_x_pct + w.scale_y_pct) / 2)))
        self._sel_aspect = float(w.scale_y_pct) / max(1.0, float(w.scale_x_pct))
        self._suppress_sync = True
        self.scale_size.set_value(max(50, min(300, w.scale_pct)))
        self._update_ratio_pill(w)
        self._suppress_sync = False
        self._save_conf()
        if w.enabled:
            self._ensure_daemon_state()

    def _on_reset_ratio(self, _btn) -> None:
        w = self.rows.get(self.selected_id or "")
        if not w:
            return
        avg = max(50, min(400, int(round((w.scale_x_pct + w.scale_y_pct) / 2.0))))
        w.scale_pct = avg
        w.scale_x_pct = avg
        w.scale_y_pct = avg
        self._sel_aspect = 1.0
        self._suppress_sync = True
        self.scale_size.set_value(max(50, min(300, avg)))
        self.spin_sx.set_value(avg)
        self.spin_sy.set_value(avg)
        self._update_ratio_pill(w)
        self._suppress_sync = False
        self._save_conf()
        if w.enabled:
            self._ensure_daemon_state()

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
        new_anchor = ANCHORS[self.anchor_dd.get_selected()][0]
        if new_anchor != w.anchor:
            w.anchor = new_anchor
            # Switching to Center snaps straight to dead-center (0, 0) instead of keeping corner offsets
            if new_anchor == "center":
                w.x = 0
                w.y = 0
                self._suppress_sync = True
                self.spin_x.set_value(0)
                self.spin_y.set_value(0)
                self._suppress_sync = False
        w.x = int(self.spin_x.get_value())
        w.y = int(self.spin_y.get_value())
        w.opacity_pct = int(self.scale_opacity.get_value())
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
        self.toast("Edit Mode ON — drag widgets, right/bottom edges stretch, corner scales" if self.edit_mode else "Edit Mode OFF — positions locked")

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
        dlg = Gtk.FileDialog(title="Import Rainmeter Skin (.rmskin or .ini)")
        flt_all = Gtk.FileFilter()
        flt_all.set_name("Rainmeter Skins (*.rmskin, *.ini)")
        flt_all.add_pattern("*.rmskin")
        flt_all.add_pattern("*.RMSKIN")
        flt_all.add_pattern("*.ini")
        flt_all.add_pattern("*.INI")
        flt_rm = Gtk.FileFilter()
        flt_rm.set_name("Rainmeter Package (*.rmskin)")
        flt_rm.add_pattern("*.rmskin")
        flt_rm.add_pattern("*.RMSKIN")
        flt_ini = Gtk.FileFilter()
        flt_ini.set_name("Rainmeter Skin (*.ini)")
        flt_ini.add_pattern("*.ini")
        flt_ini.add_pattern("*.INI")
        store = Gio.ListStore.new(Gtk.FileFilter)
        store.append(flt_all)
        store.append(flt_rm)
        store.append(flt_ini)
        dlg.set_filters(store)

        def on_done(source: Gtk.FileDialog, res) -> None:
            try:
                gf = source.open_finish(res)
            except GLib.Error:
                return
            src = Path(gf.get_path() or "")
            if not src.is_file():
                return
            if src.suffix.lower() == ".rmskin":
                ok, msg, first_ini = import_rmskin_archive(src)
                if not ok:
                    self.toast(msg)
                    return
                self.refresh()
                if first_ini is not None:
                    self.selected_id = _skin_id(first_ini)
                    self._sync_inspector()
                self.toast(msg)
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

    # ------------------------------------------------------------------
    # Community Widgets (GitHub static catalog + safe .rmskin/.ini install)
    # ------------------------------------------------------------------
    def _community_widgets_url(self) -> str:
        override = os.environ.get("PURR_COMMUNITY_WIDGETS_URL", "").strip()
        if override:
            return override
        base = os.environ.get("PURR_COMMUNITY_URL", "").strip()
        if base.endswith("/index.json"):
            return base[:-len("/index.json")] + "/widgets/index.json"
        return DEFAULT_COMMUNITY_WIDGETS_URL

    def _safe_https(self, url: str | None) -> bool:
        if not url:
            return False
        p = urllib.parse.urlparse(url)
        return p.scheme == "https" and bool(p.hostname)

    def _http_get_bytes(self, url: str, max_bytes: int, timeout: float = 12.0) -> bytes:
        if not self._safe_https(url):
            raise ValueError("Only HTTPS URLs are allowed")
        req = urllib.request.Request(url, headers={"User-Agent": "Purrallax-Studio/0.3"})
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            chunks: list[bytes] = []
            total = 0
            while True:
                buf = resp.read(65536)
                if not buf:
                    break
                total += len(buf)
                if total > max_bytes:
                    raise ValueError("Download exceeds allowed size limit")
                chunks.append(buf)
            return b"".join(chunks)

    def _load_comm_installed(self) -> dict[str, dict]:
        if not COMMUNITY_INSTALLED_PATH.is_file():
            return {}
        try:
            data = json.loads(COMMUNITY_INSTALLED_PATH.read_text("utf-8"))
            return data if isinstance(data, dict) else {}
        except (OSError, json.JSONDecodeError):
            return {}

    def _save_comm_installed(self, data: dict[str, dict]) -> None:
        COMMUNITY_INSTALLED_PATH.parent.mkdir(parents=True, exist_ok=True)
        tmp = COMMUNITY_INSTALLED_PATH.with_suffix(".json.tmp")
        tmp.write_text(json.dumps(data, indent=2) + "\n", "utf-8")
        tmp.replace(COMMUNITY_INSTALLED_PATH)

    def _matched_local_wid(self, item: dict) -> str | None:
        cid = str(item.get("id") or "")
        inst_map = self._load_comm_installed()
        rec = inst_map.get(cid)
        if isinstance(rec, dict):
            wid = str(rec.get("wid") or "")
            if wid in self.rows:
                return wid
        # Match built-in/existing skins by pack + name so Purrallax defaults show as Installed
        name = str(item.get("name") or "").strip().lower()
        pack = str(item.get("pack") or "").strip().lower()
        for wid, row in self.rows.items():
            r_name = str(row.meta.get("default_name") or row.meta.get("name") or "").strip().lower()
            r_pack = str(row.meta.get("default_group") or row.group or "").strip().lower()
            if name and r_name == name and (not pack or r_pack == pack):
                return wid
        return None

    def _switch_view(self, view: str) -> None:
        self._active_view = view
        is_comm = view == "community"
        if is_comm:
            self._tab_inst_btn.remove_css_class("active")
            self._tab_comm_btn.add_css_class("active")
        else:
            self._tab_comm_btn.remove_css_class("active")
            self._tab_inst_btn.add_css_class("active")
        self._inst_actions.set_visible(not is_comm)
        self._comm_actions.set_visible(is_comm)
        self._view_stack.set_visible_child_name(view)
        self._insp_stack.set_visible_child_name(view)
        if is_comm:
            if not self._comm_loaded_once:
                self.refresh_community(force=False)
            else:
                self._rebuild_community_grid()
                self._sync_community_inspector()

    def _build_community_inspector(self) -> Gtk.Widget:
        scroll = Gtk.ScrolledWindow()
        scroll.set_policy(Gtk.PolicyType.NEVER, Gtk.PolicyType.AUTOMATIC)
        scroll.set_vexpand(True)
        pad = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=12)
        pad.set_margin_top(20)
        pad.set_margin_bottom(20)
        pad.set_margin_start(18)
        pad.set_margin_end(18)
        scroll.set_child(pad)

        self._ci_name = Gtk.Label(label="Select a widget", xalign=0, wrap=True)
        self._ci_name.add_css_class("purr-brand")
        pad.append(self._ci_name)

        prev_frame = Gtk.Box(orientation=Gtk.Orientation.VERTICAL)
        prev_frame.add_css_class("purr-checker")
        prev_frame.set_size_request(-1, 140)
        prev_frame.set_overflow(Gtk.Overflow.HIDDEN)
        self._ci_preview = Gtk.Picture()
        self._ci_preview.set_content_fit(Gtk.ContentFit.CONTAIN)
        self._ci_preview.set_can_shrink(True)
        self._ci_preview.set_hexpand(True)
        self._ci_preview.set_vexpand(True)
        self._ci_preview.set_margin_top(10)
        self._ci_preview.set_margin_bottom(10)
        self._ci_preview.set_margin_start(10)
        self._ci_preview.set_margin_end(10)
        prev_frame.append(self._ci_preview)
        pad.append(prev_frame)

        self._ci_desc = Gtk.Label(label="", xalign=0, wrap=True)
        self._ci_desc.add_css_class("purr-muted")
        pad.append(self._ci_desc)

        self._ci_meta = Gtk.Label(label="", xalign=0, wrap=True)
        self._ci_meta.add_css_class("purr-brand-sub")
        pad.append(self._ci_meta)

        self._ci_action_btn = Gtk.Button(label="Install")
        self._ci_action_btn.add_css_class("purr-primary")
        self._ci_action_btn.connect("clicked", self._on_ci_action)
        pad.append(self._ci_action_btn)

        self._ci_open_btn = Gtk.Button(label="Configure in Installed")
        self._ci_open_btn.add_css_class("purr-secondary")
        self._ci_open_btn.set_visible(False)
        self._ci_open_btn.connect("clicked", self._on_ci_configure)
        pad.append(self._ci_open_btn)

        return scroll

    def _on_submit_community_widget(self, _btn) -> None:
        try:
            Gio.AppInfo.launch_default_for_uri(COMMUNITY_WIDGET_UPLOAD_URL, None)
        except GLib.Error:
            self.toast(COMMUNITY_WIDGET_UPLOAD_URL)

    def _on_comm_search(self, entry: Gtk.Entry) -> None:
        self._comm_query = entry.get_text().strip().lower()
        self._rebuild_community_grid()

    def refresh_community(self, force: bool = False) -> None:
        if self._comm_loading:
            return
        self._comm_loading = True
        self._comm_status.set_label("Loading community widgets…")
        url = self._community_widgets_url()

        def worker() -> None:
            try:
                raw = self._http_get_bytes(url, 2 * 1024 * 1024, timeout=10.0)
                payload = json.loads(raw.decode("utf-8"))
                items = payload.get("widgets") if isinstance(payload, dict) else []
                if not isinstance(items, list):
                    items = []
                GLib.idle_add(self._on_community_loaded, items, None)
            except Exception as exc:
                GLib.idle_add(self._on_community_loaded, [], f"Community widgets unavailable ({exc})")

        threading.Thread(target=worker, daemon=True, name="purr-widget-comm-fetch").start()

    def _on_community_loaded(self, items: list[dict], err: str | None) -> bool:
        self._comm_loading = False
        self._comm_loaded_once = True
        if err:
            self._comm_items = []
            self._comm_status.set_label(err)
        else:
            self._comm_items = items
            self._comm_status.set_label(f"{len(items)} community widget{'s' if len(items) != 1 else ''} available")
            if self._comm_selected_id not in {str(it.get("id") or "") for it in items}:
                self._comm_selected_id = str(items[0].get("id") or "") if items else None
        self._rebuild_community_grid()
        self._sync_community_inspector()
        return False

    def _comm_preview_cache(self, item: dict) -> Path:
        cid = re.sub(r"[^A-Za-z0-9._-]+", "_", str(item.get("id") or "widget"))
        COMMUNITY_WIDGET_CACHE_DIR.mkdir(parents=True, exist_ok=True)
        return COMMUNITY_WIDGET_CACHE_DIR / f"{cid}.png"

    def _request_comm_preview(self, item: dict, target_pic: Gtk.Picture | None = None) -> None:
        cid = str(item.get("id") or "")
        url = str(item.get("preview_url") or "")
        if not cid or not self._safe_https(url):
            return
        cache_p = self._comm_preview_cache(item)
        if cache_p.is_file() and cache_p.stat().st_size > 0:
            if target_pic is not None:
                target_pic.set_filename(str(cache_p))
            return
        if cid in self._comm_preview_inflight:
            return
        self._comm_preview_inflight.add(cid)

        def worker() -> None:
            try:
                data = self._http_get_bytes(url, MAX_WIDGET_PREV_BYTES, timeout=10.0)
                if not data.startswith(b"\x89PNG\r\n\x1a\n"):
                    return
                tmp = cache_p.with_suffix(".tmp.png")
                tmp.write_bytes(data)
                os.replace(tmp, cache_p)
                GLib.idle_add(self._on_comm_preview_ready, cid, str(cache_p))
            except Exception:
                pass
            finally:
                self._comm_preview_inflight.discard(cid)

        threading.Thread(target=worker, daemon=True, name="purr-widget-comm-prev").start()

    def _on_comm_preview_ready(self, cid: str, path_str: str) -> bool:
        pic = self._comm_thumb_refs.get(cid)
        if pic is not None:
            pic.set_filename(path_str)
        if cid == self._comm_selected_id:
            self._ci_preview.set_filename(path_str)
        return False

    def _rebuild_community_grid(self) -> None:
        self._comm_card_refs.clear()
        self._comm_thumb_refs.clear()
        while (ch := self._comm_box.get_first_child()) is not None:
            self._comm_box.remove(ch)

        q = self._comm_query
        items = [
            it for it in self._comm_items
            if not q or q in f"{it.get('name','')} {it.get('author','')} {it.get('description','')} {it.get('pack','')}".lower()
        ]
        if not items:
            empty = Gtk.Label(
                label="No community widgets match your search." if q else "No community widgets loaded yet.",
                xalign=0,
            )
            empty.add_css_class("purr-brand-sub")
            self._comm_box.append(empty)
            return

        grid = Gtk.FlowBox()
        grid.set_selection_mode(Gtk.SelectionMode.NONE)
        grid.set_homogeneous(True)
        grid.set_row_spacing(12)
        grid.set_column_spacing(12)
        grid.set_min_children_per_line(2)
        grid.set_max_children_per_line(4)
        grid.set_valign(Gtk.Align.START)

        for it in items:
            cid = str(it.get("id") or "")
            local_wid = self._matched_local_wid(it)
            card = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=0)
            card.add_css_class("purr-w-grid-card")
            if cid == self._comm_selected_id:
                card.add_css_class("selected")
            card.set_size_request(210, -1)

            hit = Gtk.Button()
            hit.add_css_class("purr-row-hit")
            hit.set_hexpand(True)
            prev_wrap = Gtk.Box(orientation=Gtk.Orientation.VERTICAL)
            prev_wrap.add_css_class("purr-checker")
            prev_wrap.set_size_request(-1, 112)
            prev_wrap.set_margin_top(10)
            prev_wrap.set_margin_start(10)
            prev_wrap.set_margin_end(10)
            prev_wrap.set_overflow(Gtk.Overflow.HIDDEN)

            pic = Gtk.Picture()
            pic.set_content_fit(Gtk.ContentFit.CONTAIN)
            pic.set_can_shrink(True)
            pic.set_hexpand(True)
            pic.set_vexpand(True)
            pic.set_margin_top(8)
            pic.set_margin_bottom(8)
            pic.set_margin_start(8)
            pic.set_margin_end(8)
            prev_wrap.append(pic)
            hit.set_child(prev_wrap)
            hit.connect("clicked", lambda _b, k=cid: self._select_comm(k))
            card.append(hit)

            foot = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
            foot.set_margin_top(10)
            foot.set_margin_bottom(10)
            foot.set_margin_start(12)
            foot.set_margin_end(12)

            info_hit = Gtk.Button()
            info_hit.add_css_class("purr-row-hit")
            info_hit.set_hexpand(True)
            info_col = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=2)
            name_lbl = Gtk.Label(label=str(it.get("name") or cid), xalign=0)
            name_lbl.add_css_class("purr-item-title")
            name_lbl.set_ellipsize(Pango.EllipsizeMode.END)
            sub_lbl = Gtk.Label(
                label=f"{it.get('author') or 'Community'} · {it.get('license') or 'OSS'} · {it.get('meters') or 0} meters",
                xalign=0,
            )
            sub_lbl.add_css_class("purr-brand-sub")
            sub_lbl.set_ellipsize(Pango.EllipsizeMode.END)
            info_col.append(name_lbl)
            info_col.append(sub_lbl)
            info_hit.set_child(info_col)
            info_hit.connect("clicked", lambda _b, k=cid: self._select_comm(k))
            foot.append(info_hit)

            if cid in self._comm_installing:
                act = Gtk.Button(label="…")
                act.add_css_class("purr-secondary")
                act.set_sensitive(False)
            elif local_wid is not None:
                act = Gtk.Button(label="Installed")
                act.add_css_class("purr-secondary")
                act.connect("clicked", lambda _b, wid=local_wid: self._jump_to_installed(wid))
            else:
                act = Gtk.Button(label="Install")
                act.add_css_class("purr-primary")
                act.connect("clicked", lambda _b, item=it: self._install_community_widget(item))
            act.set_valign(Gtk.Align.CENTER)
            foot.append(act)

            card.append(foot)
            grid.append(card)
            self._comm_card_refs[cid] = card
            self._comm_thumb_refs[cid] = pic
            self._request_comm_preview(it, pic)

        self._comm_box.append(grid)

    def _select_comm(self, cid: str) -> None:
        self._comm_selected_id = cid
        for k, card in self._comm_card_refs.items():
            if k == cid:
                card.add_css_class("selected")
            else:
                card.remove_css_class("selected")
        self._sync_community_inspector()

    def _find_comm_item(self, cid: str | None) -> dict | None:
        if not cid:
            return None
        return next((it for it in self._comm_items if str(it.get("id") or "") == cid), None)

    def _sync_community_inspector(self) -> None:
        it = self._find_comm_item(self._comm_selected_id)
        if not it:
            self._ci_name.set_label("Select a widget")
            self._ci_desc.set_label("Pick a community widget to inspect and install in one click.")
            self._ci_meta.set_label("")
            self._ci_preview.set_filename(None)
            self._ci_action_btn.set_sensitive(False)
            self._ci_action_btn.set_label("Install")
            self._ci_open_btn.set_visible(False)
            return

        cid = str(it.get("id") or "")
        ver = f" v{it['version']}" if it.get("version") else ""
        self._ci_name.set_label(f"{it.get('name') or cid}{ver}")
        self._ci_desc.set_label(str(it.get("description") or ""))
        size_b = int(it.get("size") or 0)
        size_lbl = f"{size_b / 1024:.1f} KB" if size_b >= 1024 else f"{size_b} B"
        sha = str(it.get("sha256") or "")
        meta_lines = [
            f"Author: {it.get('author') or 'Community'}",
            f"License: {it.get('license') or 'Unknown'}",
            f"Pack: {it.get('pack') or 'Community'} · {it.get('measures') or 0} measures · {it.get('meters') or 0} meters",
            f"Size: {size_lbl} · Format: .{it.get('format') or 'rmskin'}",
        ]
        if sha:
            meta_lines.append(f"SHA-256: {sha[:16]}…")
        self._ci_meta.set_label("\n".join(meta_lines))

        self._ci_preview.set_filename(None)
        self._request_comm_preview(it, self._ci_preview)

        local_wid = self._matched_local_wid(it)
        if cid in self._comm_installing:
            self._ci_action_btn.set_label("Installing…")
            self._ci_action_btn.set_sensitive(False)
            self._ci_open_btn.set_visible(False)
        elif local_wid is not None:
            is_builtin = not self.rows[local_wid].is_user
            self._ci_action_btn.set_label("Reinstall" if not is_builtin else "Install Copy")
            self._ci_action_btn.set_sensitive(True)
            self._ci_open_btn.set_visible(True)
        else:
            self._ci_action_btn.set_label("Install Widget")
            self._ci_action_btn.set_sensitive(True)
            self._ci_open_btn.set_visible(False)

    def _on_ci_action(self, _btn) -> None:
        it = self._find_comm_item(self._comm_selected_id)
        if it:
            self._install_community_widget(it)

    def _on_ci_configure(self, _btn) -> None:
        it = self._find_comm_item(self._comm_selected_id)
        if not it:
            return
        local_wid = self._matched_local_wid(it)
        if local_wid is not None:
            self._jump_to_installed(local_wid)

    def _jump_to_installed(self, wid: str) -> None:
        self.selected_id = wid
        self._switch_view("installed")
        self._select(wid)

    def _install_community_widget(self, item: dict) -> None:
        cid = str(item.get("id") or "")
        url = str(item.get("download_url") or "")
        expected_sha = str(item.get("sha256") or "").strip().lower()
        fmt = str(item.get("format") or "rmskin").lower().lstrip(".")
        if not cid or not self._safe_https(url) or cid in self._comm_installing:
            self.toast("Invalid community widget download URL")
            return
        self._comm_installing.add(cid)
        self._rebuild_community_grid()
        self._sync_community_inspector()

        def worker() -> None:
            tmp_path: Path | None = None
            try:
                data = self._http_get_bytes(url, MAX_WIDGET_PACK_BYTES, timeout=20.0)
                if expected_sha:
                    actual_sha = hashlib.sha256(data).hexdigest().lower()
                    if actual_sha != expected_sha:
                        raise ValueError("SHA-256 verification failed")
                suffix = ".rmskin" if fmt in ("rmskin", "zip") else ".ini"
                fd, tmp_name = tempfile.mkstemp(prefix="purr-w-", suffix=suffix)
                os.close(fd)
                tmp_path = Path(tmp_name)
                tmp_path.write_bytes(data)

                if suffix == ".rmskin":
                    ok, msg, first_ini = import_rmskin_archive(tmp_path)
                    if not ok:
                        raise ValueError(msg)
                else:
                    pack = re.sub(r"[^A-Za-z0-9._-]+", "_", str(item.get("pack") or "Community"))
                    fname = re.sub(r"[^A-Za-z0-9._-]+", "_", str(item.get("filename") or f"{cid}.ini"))
                    if not fname.lower().endswith(".ini"):
                        fname += ".ini"
                    dst_dir = USER_SKINS_DIR / pack
                    dst_dir.mkdir(parents=True, exist_ok=True)
                    first_ini = dst_dir / fname
                    first_ini.write_bytes(data)
                    msg = f"Installed {item.get('name') or cid}"

                wid = _skin_id(first_ini) if first_ini is not None else ""
                GLib.idle_add(self._on_comm_install_done, cid, wid, str(first_ini or ""), msg, True)
            except Exception as exc:
                GLib.idle_add(self._on_comm_install_done, cid, "", "", f"Install failed: {exc}", False)
            finally:
                if tmp_path is not None:
                    tmp_path.unlink(missing_ok=True)

        threading.Thread(target=worker, daemon=True, name="purr-widget-comm-install").start()

    def _on_comm_install_done(self, cid: str, wid: str, skin_path: str, msg: str, ok: bool) -> bool:
        self._comm_installing.discard(cid)
        if ok:
            inst_map = self._load_comm_installed()
            inst_map[cid] = {"wid": wid, "skin_path": skin_path}
            self._save_comm_installed(inst_map)
            self.refresh()
        self._rebuild_community_grid()
        self._sync_community_inspector()
        self.toast(msg)
        return False
