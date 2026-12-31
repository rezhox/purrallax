#!/usr/bin/env python3
"""Purrallax desktop studio (GTK 4 / libadwaita)."""

from __future__ import annotations

import base64
import gzip
import hashlib
import json
import math
import os
import re
import shutil
import signal
import socket
import subprocess
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

import gi

gi.require_version("Gtk", "4.0")
gi.require_version("Adw", "1")
gi.require_version("GdkPixbuf", "2.0")
gi.require_version("Pango", "1.0")
gi.require_version("Graphene", "1.0")
from gi.repository import Adw, Gdk, GdkPixbuf, Gio, GLib, Graphene, Gtk, Pango

REPO_ROOT = Path(__file__).resolve().parent.parent.parent
SYS_LIB_DIR = Path("/usr/lib/purrallax")
if (SYS_LIB_DIR / "purrallaxd").is_file() and not (REPO_ROOT / "bin" / "purrallaxd").is_file():
    BIN_DIR = SYS_LIB_DIR
    DAEMON_CWD = Path.home() / ".local" / "share" / "purrallax"
else:
    BIN_DIR = REPO_ROOT / "bin"
    DAEMON_CWD = REPO_ROOT
CONFIG_PATH = Path.home() / ".config" / "purrallax" / "config.json"
AUTOSTART_PATH = Path.home() / ".config" / "autostart" / "purrallax.desktop"
THUMB_DIR = Path.home() / ".cache" / "purrallax" / "thumbs"
DEFAULT_WALL_DIR = Path.home() / "Pictures" / "Purrallax"
DEFAULT_COMMUNITY_URL = "https://raw.githubusercontent.com/rezhox/purrallax-wallpapers/main/index.json"

VIDEO_EXTS = {".mp4", ".mkv", ".webm", ".mov", ".avi"}
IMAGE_EXTS = {".ppm", ".png", ".jpg", ".jpeg", ".webp"}

ICONS = {
    "library": '<path d="M4 5a2 2 0 0 1 2-2h12a2 2 0 0 1 2 2v14a2 2 0 0 1-2 2H6a2 2 0 0 1-2-2V5Z" stroke="currentColor" stroke-width="1.6" fill="none"/><circle cx="9" cy="9" r="1.5" fill="currentColor"/><path d="m20 15-4.5-4.5L7 19" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round" fill="none"/>',
    "community": '<circle cx="12" cy="12" r="9" stroke="currentColor" stroke-width="1.6" fill="none"/><path d="M3 12h18M12 3a14 14 0 0 1 0 18M12 3a14 14 0 0 0 0 18" stroke="currentColor" stroke-width="1.5" fill="none"/>',
    "settings": '<circle cx="12" cy="12" r="3" stroke="currentColor" stroke-width="1.6" fill="none"/><path d="M19.4 15a1.65 1.65 0 0 0 .33 1.82l.06.06a2 2 0 1 1-2.83 2.83l-.06-.06a1.65 1.65 0 0 0-1.82-.33 1.65 1.65 0 0 0-1 1.51V21a2 2 0 1 1-4 0v-.09a1.65 1.65 0 0 0-1-1.51 1.65 1.65 0 0 0-1.82.33l-.06.06a2 2 0 1 1-2.83-2.83l.06-.06a1.65 1.65 0 0 0 .33-1.82 1.65 1.65 0 0 0-1.51-1H3a2 2 0 1 1 0-4h.09a1.65 1.65 0 0 0 1.51-1 1.65 1.65 0 0 0-.33-1.82l-.06-.06a2 2 0 1 1 2.83-2.83l.06.06a1.65 1.65 0 0 0 1.82.33h.01a1.65 1.65 0 0 0 1-1.51V3a2 2 0 1 1 4 0v.09a1.65 1.65 0 0 0 1 1.51 1.65 1.65 0 0 0 1.82-.33l.06-.06a2 2 0 1 1 2.83 2.83l-.06.06a1.65 1.65 0 0 0-.33 1.82v.01a1.65 1.65 0 0 0 1.51 1H21a2 2 0 1 1 0 4h-.09a1.65 1.65 0 0 0-1.51 1Z" stroke="currentColor" stroke-width="1.4" fill="none"/>',
    "widgets": '<rect x="3" y="3" width="8" height="8" rx="2" stroke="currentColor" stroke-width="1.6" fill="none"/><rect x="13" y="3" width="8" height="5" rx="1.5" stroke="currentColor" stroke-width="1.6" fill="none"/><rect x="13" y="10" width="8" height="11" rx="2" stroke="currentColor" stroke-width="1.6" fill="none"/><rect x="3" y="13" width="8" height="8" rx="2" stroke="currentColor" stroke-width="1.6" fill="none"/>',
    "plus": '<path d="M12 5v14M5 12h14" stroke="currentColor" stroke-width="1.7" stroke-linecap="round" fill="none"/>',
    "search": '<circle cx="11" cy="11" r="7" stroke="currentColor" stroke-width="1.6" fill="none"/><path d="m20 20-3.5-3.5" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" fill="none"/>',
}

CSS = b"""
window, .purr-canvas {
    background-color: #131315;
    color: #e5e1e4;
    font-family: Inter, "Adwaita Sans", sans-serif;
    font-size: 13px;
}

headerbar.purr-header {
    background-color: #131315;
    border-bottom: none;
    box-shadow: none;
    min-height: 36px;
}

.purr-sidebar {
    background-color: #1b1b1d;
    border-right: 1px solid #2a2a2c;
}

.purr-inspector {
    background-color: #1b1b1d;
    border-left: 1px solid #2a2a2c;
}

.purr-splash {
    background-color: #131315;
    opacity: 1;
    transition: opacity 220ms cubic-bezier(0.2, 0.8, 0.2, 1);
}

.purr-splash.hidden {
    opacity: 0;
}

.purr-brand {
    font-size: 16px;
    font-weight: 500;
    color: #e5e1e4;
    letter-spacing: -0.01em;
}

.purr-brand-sub {
    font-size: 11px;
    color: #8e9193;
}

.purr-page-title {
    font-size: 20px;
    font-weight: 500;
    color: #e5e1e4;
    letter-spacing: -0.015em;
}

.purr-section-title {
    font-size: 13px;
    font-weight: 500;
    color: #c4c7c9;
}

.purr-muted {
    font-size: 12px;
    color: #8e9193;
}

.purr-item-title {
    font-size: 13px;
    font-weight: 500;
    color: #e5e1e4;
}

.purr-item-meta {
    font-size: 12px;
    color: #8e9193;
}

button.purr-nav {
    all: unset;
    padding: 8px 10px;
    border-radius: 6px;
    color: #8e9193;
    font-size: 13px;
    font-weight: 400;
    transition: background-color 150ms cubic-bezier(0.2, 0.8, 0.2, 1), color 150ms cubic-bezier(0.2, 0.8, 0.2, 1), transform 120ms cubic-bezier(0.2, 0.8, 0.2, 1);
}

button.purr-nav:hover {
    background-color: #242427;
    color: #e5e1e4;
}

button.purr-nav:active {
    transform: scale(0.98);
}

button.purr-nav.active {
    background-color: #2a2a2c;
    color: #ffffff;
    font-weight: 500;
}

button.purr-primary {
    all: unset;
    background-color: #ffffff;
    color: #2f3132;
    border-radius: 6px;
    padding: 8px 16px;
    font-size: 13px;
    font-weight: 500;
    transition: background-color 140ms cubic-bezier(0.2, 0.8, 0.2, 1), transform 110ms cubic-bezier(0.2, 0.8, 0.2, 1);
}

button.purr-primary:hover {
    background-color: #e2e2e3;
}

button.purr-primary:active {
    background-color: #c6c6c7;
    transform: scale(0.98);
}

button.purr-primary:disabled {
    background-color: #2b2b2f;
    color: #9e9fa4;
}

button.purr-primary.purr-busy:disabled {
    background-color: #252529;
    color: #f5f5f7;
    border: 1px solid #3a3a40;
}

button.purr-secondary {
    all: unset;
    background-color: #201f21;
    color: #e5e1e4;
    border: 1px solid #353437;
    border-radius: 6px;
    padding: 7px 14px;
    font-size: 12px;
    font-weight: 500;
    transition: background-color 140ms cubic-bezier(0.2, 0.8, 0.2, 1), border-color 140ms ease, transform 110ms cubic-bezier(0.2, 0.8, 0.2, 1);
}

button.purr-secondary:hover {
    background-color: #2a2a2c;
    border-color: #444749;
}

button.purr-secondary:active {
    background-color: #353437;
    transform: scale(0.98);
}

button.purr-secondary:disabled {
    background-color: #131315;
    color: #8e9193;
    border-color: #2a2a2c;
    opacity: 0.72;
}

button.purr-secondary:checked,
button.purr-secondary.active {
    background-color: #ffffff;
    color: #131315;
    border-color: #ffffff;
    font-weight: 600;
}

button.purr-secondary:checked:hover,
button.purr-secondary.active:hover {
    background-color: #e6e6e8;
    color: #131315;
    border-color: #e6e6e8;
}

button.purr-danger {
    all: unset;
    background-color: transparent;
    color: #8e9193;
    border: 1px solid #353437;
    border-radius: 5px;
    padding: 3px 10px;
    font-size: 12px;
    font-weight: 500;
    transition: background-color 140ms ease, border-color 140ms ease, color 140ms ease;
}

button.purr-danger:hover {
    background-color: #3b2326;
    border-color: #b45c63;
    color: #ffa6ab;
}

button.purr-add {
    all: unset;
    background-color: transparent;
    color: #c4c7c9;
    border: 1px solid #353437;
    border-radius: 6px;
    padding: 7px 12px;
    font-size: 13px;
    font-weight: 500;
    transition: background-color 140ms cubic-bezier(0.2, 0.8, 0.2, 1), color 140ms ease, border-color 140ms ease, transform 110ms cubic-bezier(0.2, 0.8, 0.2, 1);
}

button.purr-add:hover {
    background-color: #2a2a2c;
    color: #ffffff;
    border-color: #444749;
}

button.purr-add:active {
    transform: scale(0.98);
}

.purr-seg {
    background-color: #131315;
    border: 1px solid #2a2a2c;
    border-radius: 6px;
    padding: 2px;
}

button.purr-upvote {
    all: unset;
    padding: 5px 10px;
    border-radius: 6px;
    border: 1px solid #2a2a2c;
    background-color: transparent;
    color: #b4b7ba;
    font-size: 12px;
    font-weight: 500;
    transition: border-color 140ms ease, color 140ms ease, background-color 140ms ease;
}

button.purr-upvote:hover {
    border-color: #5d5e60;
    color: #ffffff;
}

button.purr-upvote.active {
    border-color: #e5e1e4;
    background-color: #2a2a2c;
    color: #ffffff;
}

button.purr-seg-btn {
    all: unset;
    padding: 5px 12px;
    border-radius: 4px;
    color: #8e9193;
    font-size: 12px;
    font-weight: 500;
    transition: background-color 150ms cubic-bezier(0.2, 0.8, 0.2, 1), color 150ms ease, transform 100ms ease;
}

button.purr-seg-btn:hover {
    color: #e5e1e4;
}

button.purr-seg-btn:active {
    transform: scale(0.97);
}

button.purr-seg-btn.active {
    background-color: #2a2a2c;
    color: #ffffff;
}

entry.purr-input {
    background-color: #1b1b1d;
    color: #e5e1e4;
    border: 1px solid #2a2a2c;
    border-radius: 6px;
    padding: 6px 10px;
    font-size: 13px;
    box-shadow: none;
    outline: none;
    min-height: 20px;
}

entry.purr-input:focus {
    border-color: #5d5e60;
}

.purr-thumb-frame {
    border-radius: 8px;
    background-color: #201f21;
    border: 1px solid #2a2a2c;
    transition: border-color 140ms ease;
}

.purr-thumb-frame.hover {
    border-color: #5d5e60;
}

.purr-thumb-frame.selected {
    border: 1px solid #e5e1e4;
}

.purr-tile-reveal {
    opacity: 0;
    transition: opacity 180ms cubic-bezier(0.2, 0.8, 0.2, 1);
}

.purr-tile-reveal.shown {
    opacity: 1;
}

.purr-card {
    background-color: #1b1b1d;
    border: 1px solid #2a2a2c;
    border-radius: 8px;
}

.purr-card.purr-widget-row {
    transition: background-color 140ms ease, border-color 140ms ease;
}

.purr-card.purr-widget-row:hover {
    background-color: #222226;
    border-color: #444749;
}

.purr-card.selected,
.purr-card.purr-widget-row.selected {
    border-color: #e5e1e4;
}

.purr-checker {
    background-color: #141417;
    background-image:
        linear-gradient(45deg, #1f1f24 25%, transparent 25%),
        linear-gradient(-45deg, #1f1f24 25%, transparent 25%),
        linear-gradient(45deg, transparent 75%, #1f1f24 75%),
        linear-gradient(-45deg, transparent 75%, #1f1f24 75%);
    background-size: 16px 16px;
    background-position: 0 0, 0 8px, 8px -8px, -8px 0;
    border-radius: 7px;
    border: 1px solid #26262b;
}

.purr-w-grid-card {
    background-color: #1b1b1d;
    border: 1px solid #2a2a2c;
    border-radius: 10px;
    transition: background-color 140ms ease, border-color 140ms ease;
}

.purr-w-grid-card:hover {
    background-color: #222226;
    border-color: #444749;
}

.purr-w-grid-card.selected {
    border-color: #e5e1e4;
    background-color: #202024;
}

.purr-w-ratio-pill {
    background-color: #232328;
    color: #c4c7c9;
    border-radius: 5px;
    padding: 2px 7px;
    font-size: 11px;
    font-weight: 500;
}

button.purr-row-hit,
button.purr-row-hit:hover,
button.purr-row-hit:active,
button.purr-row-hit:focus {
    all: unset;
    background-color: transparent;
    background-image: none;
    box-shadow: none;
    outline: none;
    border: none;
}

.purr-row-sep {
    border-bottom: 1px solid #2a2a2c;
}

.purr-monitor {
    background-color: #201f21;
    border: 1px solid #444749;
    border-radius: 6px;
    color: #c4c7c9;
    font-size: 12px;
    font-weight: 500;
}

.purr-dropdown {
    background-color: #131315;
    color: #e5e1e4;
    border: 1px solid #2a2a2c;
    border-radius: 6px;
    padding: 6px 10px;
    box-shadow: none;
}

/* Widgets Manager */
.purr-w-card {
    background-color: #1b1b1d;
    border: 1px solid #2a2a2c;
    border-radius: 10px;
    transition: border-color 140ms ease, background-color 140ms ease;
}

.purr-w-card:hover {
    border-color: #444749;
}

.purr-w-card.selected {
    border-color: #e5e1e4;
    background-color: #202024;
}

.purr-w-preview {
    background-color: #131316;
    border: 1px solid #26262a;
    border-radius: 8px;
}

.purr-w-dot {
    min-width: 7px;
    min-height: 7px;
    border-radius: 99px;
    background-color: #444749;
}

.purr-w-dot.on {
    background-color: #7ee787;
}

.purr-w-chip {
    background-color: #232327;
    color: #c4c7c9;
    border-radius: 5px;
    padding: 2px 7px;
    font-size: 11px;
    font-weight: 500;
}

.purr-w-chip.warn {
    background-color: #362919;
    color: #f6c478;
}

button.purr-w-edit {
    all: unset;
    background-color: #201f21;
    color: #e5e1e4;
    border: 1px solid #353437;
    border-radius: 6px;
    padding: 7px 14px;
    font-size: 12px;
    font-weight: 500;
    transition: background-color 140ms ease, color 140ms ease, border-color 140ms ease;
}

button.purr-w-edit:hover {
    background-color: #2a2a2c;
    border-color: #4d4f52;
}

button.purr-w-edit:checked,
button.purr-w-edit.active {
    background-color: #7ab8ff;
    color: #0e1116;
    border-color: #7ab8ff;
}

.purr-w-anchor-pad {
    background-color: #131315;
    border: 1px solid #2a2a2c;
    border-radius: 8px;
    padding: 6px;
}

button.purr-w-anchor {
    all: unset;
    min-width: 28px;
    min-height: 22px;
    border-radius: 4px;
    background-color: #1d1d21;
    border: 1px solid #2d2d33;
    color: #8e9193;
    font-size: 10px;
    font-weight: 600;
    transition: background-color 120ms ease, border-color 120ms ease, color 120ms ease;
}

button.purr-w-anchor:hover {
    background-color: #26262c;
    color: #e5e1e4;
}

button.purr-w-anchor.active {
    background-color: #ffffff;
    border-color: #ffffff;
    color: #131315;
}

.purr-w-val {
    font-size: 12px;
    font-weight: 500;
    color: #c4c7c9;
    font-variant-numeric: tabular-nums;
}

.purr-w-spin {
    background-color: #131315;
    color: #e5e1e4;
    border: 1px solid #2a2a2c;
    border-radius: 6px;
    min-height: 30px;
}

.purr-w-spin entry {
    background-color: transparent;
    color: #e5e1e4;
    border: none;
    box-shadow: none;
}

.purr-w-spin button {
    color: #9e9fa4;
}

.purr-w-scale trough {
    background-color: #2a2a2e;
    min-height: 4px;
    border-radius: 99px;
}

.purr-w-scale highlight {
    background-color: #e5e1e4;
    min-height: 4px;
    border-radius: 99px;
}

.purr-w-scale slider {
    background-color: #ffffff;
    min-width: 14px;
    min-height: 14px;
    margin: 0;
    border-radius: 99px;
    box-shadow: 0 1px 3px rgba(0, 0, 0, 0.45);
}

button.purr-w-icon {
    all: unset;
    padding: 7px 10px;
    border-radius: 6px;
    background-color: #201f21;
    border: 1px solid #353437;
    color: #c4c7c9;
    font-size: 12px;
    font-weight: 500;
    transition: background-color 140ms ease, border-color 140ms ease, color 140ms ease;
}

button.purr-w-icon:hover {
    background-color: #2a2a2c;
    border-color: #4a4c50;
    color: #ffffff;
}

.purr-dropdown > button {
    all: unset;
    padding: 4px 6px;
    color: #e5e1e4;
    font-size: 13px;
}

/* Studio slider */
scale.purr-slider {
    padding: 6px 0;
}

scale.purr-slider trough {
    background-color: #444749;
    min-height: 2px;
    border-radius: 9999px;
    border: none;
    box-shadow: none;
}

scale.purr-slider highlight {
    background-color: #e5e1e4;
    min-height: 2px;
    border-radius: 9999px;
    border: none;
}

scale.purr-slider slider {
    min-width: 12px;
    min-height: 12px;
    margin: -5px;
    border-radius: 9999px;
    background-color: #ffffff;
    border: 1px solid #2f3132;
    box-shadow: none;
    transition: transform 120ms cubic-bezier(0.2, 0.8, 0.2, 1);
}

scale.purr-slider:hover slider {
    transform: scale(1.12);
}

scale.purr-slider:active slider {
    transform: scale(1.04);
}

/* Exact monochrome pill switch matching settings.png */
switch.purr-switch {
    min-width: 36px;
    min-height: 20px;
    border-radius: 9999px;
    background-color: #353437;
    border: none;
    box-shadow: none;
    padding: 0;
    transition: background-color 150ms cubic-bezier(0.2, 0.8, 0.2, 1);
}

switch.purr-switch:checked {
    background-color: #e5e1e4;
}

switch.purr-switch slider {
    min-width: 14px;
    min-height: 14px;
    margin: 3px;
    border-radius: 9999px;
    background-color: #ffffff;
    border: none;
    box-shadow: none;
    transition: background-color 150ms ease, margin 150ms cubic-bezier(0.2, 0.8, 0.2, 1);
}

switch.purr-switch:checked slider {
    background-color: #131315;
}

scrollbar slider {
    background-color: #353437;
    border-radius: 9999px;
    min-width: 6px;
}

scrollbar trough {
    background-color: transparent;
}
"""


def find_brand_icon_path() -> Path | None:
    for p in (
        REPO_ROOT / "assets" / "icon.svg",
        REPO_ROOT / "packaging" / "linux" / "dev.purrallax.studio.svg",
        Path("/usr/share/icons/hicolor/scalable/apps/dev.purrallax.studio.svg"),
    ):
        if p.is_file():
            return p
    return None


def brand_logo_image(size: int = 28) -> Gtk.Widget:
    p = find_brand_icon_path()
    if p is not None:
        try:
            pb = GdkPixbuf.Pixbuf.new_from_file_at_scale(str(p), size, size, True)
            fmt = Gdk.MemoryFormat.R8G8B8A8 if pb.get_has_alpha() else Gdk.MemoryFormat.R8G8B8
            tex = Gdk.MemoryTexture.new(pb.get_width(), pb.get_height(), fmt, pb.read_pixel_bytes(), pb.get_rowstride())
            pic = Gtk.Picture.new_for_paintable(tex)
            pic.set_size_request(size, size)
            pic.set_can_shrink(True)
            pic.set_halign(Gtk.Align.CENTER)
            pic.set_valign(Gtk.Align.CENTER)
            return pic
        except Exception:
            pass
    return PurrallaxLogoLoader(size=size, animate=False)


class PurrallaxLogoLoader(Gtk.Widget):
    """Animated 3-layer geometric Purrallax mark via pure GTK 4 GPU snapshot (zero Cairo)."""

    _PATH_D = (
        "M 0 30 C 0 11 10 3 24 12 L 58 34 C 76 31 112 31 130 34 "
        "L 164 12 C 178 3 188 11 188 30 L 188 158 C 188 194 166 212 134 212 "
        "L 54 212 C 22 212 0 194 0 158 Z"
    )
    _PLANE_SPECS = (
        (186, 130, "#3d3d45", "0.92"),  # back
        (162, 150, "#757582", "0.96"),  # middle
        (138, 170, "#f5f5f7", "1.0"),   # front
    )

    def __init__(self, size: int = 48, animate: bool = True) -> None:
        super().__init__()
        self._size = int(size)
        self.set_size_request(self._size, self._size)
        self.set_halign(Gtk.Align.CENTER)
        self.set_valign(Gtk.Align.CENTER)
        self._phase: float = 0.0
        self._last_us: int = 0
        self._tick_id: int = 0
        self._animate_enabled = animate
        px = max(self._size * 2, 128)
        self._planes: list[Gdk.Texture] = [
            self._render_plane(ox, oy, fill, opacity, px)
            for ox, oy, fill, opacity in self._PLANE_SPECS
        ]
        self.connect("destroy", lambda _w: self.stop())

    def _render_plane(self, ox: int, oy: int, fill: str, opacity: str, px: int) -> Gdk.Texture:
        svg = (
            f'<svg xmlns="http://www.w3.org/2000/svg" width="{px}" height="{px}" viewBox="0 0 512 512">'
            f'<path transform="translate({ox},{oy})" d="{self._PATH_D}" fill="{fill}" fill-opacity="{opacity}"/>'
            f"</svg>"
        )
        loader = GdkPixbuf.PixbufLoader.new_with_type("svg")
        loader.set_size(px, px)
        loader.write(svg.encode("utf-8"))
        loader.close()
        pb = loader.get_pixbuf()
        fmt = Gdk.MemoryFormat.R8G8B8A8 if pb.get_has_alpha() else Gdk.MemoryFormat.R8G8B8
        return Gdk.MemoryTexture.new(pb.get_width(), pb.get_height(), fmt, pb.read_pixel_bytes(), pb.get_rowstride())

    def do_measure(self, _orientation: Gtk.Orientation, _for_size: int) -> tuple[int, int, int, int]:
        return (self._size, self._size, -1, -1)

    def do_snapshot(self, snapshot: Gtk.Snapshot) -> None:
        w = self.get_width()
        h = self.get_height()
        if w <= 0 or h <= 0:
            return
        side = float(min(w, h))
        ox = (w - side) * 0.5
        oy = (h - side) * 0.5
        s = side / 512.0
        # Back-to-front staggered parallax float matching windows/studio_d2d.cpp
        offsets = (
            math.sin(self._phase - 1.70) * 14.0,
            math.sin(self._phase - 0.85) * 14.0,
            math.sin(self._phase) * 14.0,
        )
        for tex, dy in zip(self._planes, offsets):
            rect = Graphene.Rect().init(ox, oy + dy * s, side, side)
            snapshot.append_texture(tex, rect)

    def _on_tick(self, _widget: Gtk.Widget, clock: Gdk.FrameClock) -> bool:
        now_us = clock.get_frame_time()
        if self._last_us > 0:
            dt = min(0.05, max(0.0, (now_us - self._last_us) / 1_000_000.0))
            self._phase += dt * 8.4  # matches 0.14 rad / 16.6ms on Windows
        self._last_us = now_us
        self.queue_draw()
        return GLib.SOURCE_CONTINUE

    def start(self) -> None:
        settings = Gtk.Settings.get_default()
        allow = bool(settings.get_property("gtk-enable-animations")) if settings else True
        if self._tick_id or not self._animate_enabled or not allow:
            self.queue_draw()
            return
        self._last_us = 0
        self._tick_id = self.add_tick_callback(self._on_tick)

    def stop(self) -> None:
        if self._tick_id:
            self.remove_tick_callback(self._tick_id)
            self._tick_id = 0


def svg_texture(name: str, color: str = "#8e9193", size: int = 16) -> Gdk.MemoryTexture:
    body = ICONS[name].replace("currentColor", color)
    svg = f'<svg xmlns="http://www.w3.org/2000/svg" width="{size}" height="{size}" viewBox="0 0 24 24">{body}</svg>'
    loader = GdkPixbuf.PixbufLoader.new_with_type("svg")
    loader.set_size(size, size)
    loader.write(svg.encode("utf-8"))
    loader.close()
    pb = loader.get_pixbuf()
    fmt = Gdk.MemoryFormat.R8G8B8A8 if pb.get_has_alpha() else Gdk.MemoryFormat.R8G8B8
    return Gdk.MemoryTexture.new(pb.get_width(), pb.get_height(), fmt, pb.read_pixel_bytes(), pb.get_rowstride())


def svg_icon(name: str, color: str = "#8e9193", size: int = 16) -> Gtk.Image:
    img = Gtk.Image.new_from_paintable(svg_texture(name, color, size))
    img.set_pixel_size(size)
    return img


_PORTRAIT_CACHE: dict[str, bool] = {}


def is_media_portrait(media: Path) -> bool:
    """Return True if local image or video has portrait aspect ratio (h > w)."""
    try:
        st = media.stat()
        ck = f"{media}:{st.st_size}:{st.st_mtime_ns}"
    except OSError:
        return False
    if ck in _PORTRAIT_CACHE:
        return _PORTRAIT_CACHE[ck]
    res = False
    ext = media.suffix.lower()
    if ext in (".png", ".jpg", ".jpeg", ".webp", ".ppm"):
        try:
            _fmt, w, h = GdkPixbuf.Pixbuf.get_file_info(str(media))
            res = bool(w and h and h > w * 1.15)
        except Exception:
            res = False
    elif ext in VIDEO_EXTS:
        try:
            out = subprocess.check_output(
                [
                    "ffprobe", "-v", "error", "-select_streams", "v:0",
                    "-show_entries", "stream=width,height:stream_side_data=rotation",
                    "-of", "json", str(media),
                ],
                timeout=3,
                stderr=subprocess.DEVNULL,
            )
            data = json.loads(out.decode("utf-8", errors="ignore"))
            streams = data.get("streams") or []
            if streams:
                s0 = streams[0]
                w = int(s0.get("width") or 0)
                h = int(s0.get("height") or 0)
                rot = 0
                for sd in (s0.get("side_data_list") or []):
                    if "rotation" in sd:
                        rot = abs(int(round(float(sd["rotation"]))))
                        break
                if rot in (90, 270):
                    w, h = h, w
                res = bool(w and h and h > w * 1.15)
        except Exception:
            res = False
    _PORTRAIT_CACHE[ck] = res
    return res


def get_thumb_path(media: Path, portrait: bool | None = None) -> Path | None:
    ext = media.suffix.lower()
    if ext in (".png", ".jpg", ".jpeg", ".webp"):
        return media
    if ext not in VIDEO_EXTS and ext != ".ppm":
        return None
    if portrait is None:
        portrait = is_media_portrait(media)
    THUMB_DIR.mkdir(parents=True, exist_ok=True)
    stat = media.stat()
    key = hashlib.sha256(f"{media}:{stat.st_size}:{stat.st_mtime_ns}".encode()).hexdigest()[:16]
    out = THUMB_DIR / (f"p_{key}.jpg" if portrait else f"{key}.jpg")
    if out.is_file():
        return out
    cmd = ["ffmpeg", "-y", "-loglevel", "error", "-i", str(media)]
    if ext in VIDEO_EXTS:
        cmd += ["-ss", "00:00:00.5"]
    vf = (
        "scale=360:640:force_original_aspect_ratio=increase,crop=360:640"
        if portrait
        else "scale=640:400:force_original_aspect_ratio=increase,crop=640:400"
    )
    cmd += ["-frames:v", "1", "-vf", vf, str(out)]
    try:
        subprocess.run(cmd, timeout=5, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        return out if out.is_file() else None
    except (subprocess.SubprocessError, OSError):
        return None


class StreamingVideoPreview:
    """Single-thread live 30 fps streaming video preview (mirrors windows/studio_preview.cpp).
    Zero disk writes, zero GStreamer crashes, instant cancel on selection/page change."""

    W = 260
    H = 152
    STRIDE = 260 * 4
    FRAME_BYTES = 260 * 152 * 4

    def __init__(self, on_frame) -> None:
        self._on_frame = on_frame
        self._lock = threading.Lock()
        self._evt = threading.Event()
        self._stop = False
        self._gen = 0
        self._target: tuple[Path, bool] | None = None
        self._proc: subprocess.Popen | None = None
        self._pending_frame: tuple[int, bytes] | None = None
        self._ui_scheduled = False
        self._drm_node = self._probe_drm_node()
        self._thread = threading.Thread(target=self._run, daemon=True)
        self._thread.start()

    @staticmethod
    def _probe_drm_node() -> str | None:
        override = os.environ.get("PURR_DRM_DEVICE")
        if override and os.path.exists(override):
            return override
        for i in range(128, 144):
            cand = f"/dev/dri/renderD{i}"
            if os.path.exists(cand):
                return cand
        return None

    def set_target(self, media: Path | None, portrait: bool = False) -> int:
        next_target = (media, portrait) if media is not None else None
        with self._lock:
            if next_target == self._target:
                return self._gen
            self._target = next_target
            self._gen += 1
            gen = self._gen
            self._pending_frame = None
            proc = self._proc
        if proc is not None:
            try:
                proc.kill()
            except OSError:
                pass
        self._evt.set()
        return gen

    def gen(self) -> int:
        with self._lock:
            return self._gen

    def shutdown(self) -> None:
        with self._lock:
            self._stop = True
            self._target = None
            self._gen += 1
            self._pending_frame = None
            proc = self._proc
        if proc is not None:
            try:
                proc.kill()
            except OSError:
                pass
        self._evt.set()
        self._thread.join(timeout=1.5)

    def _build_cmd(self, media: Path, portrait: bool, use_vaapi: bool) -> list[str]:
        base = ["ffmpeg", "-loglevel", "error", "-stream_loop", "-1", "-re"]
        if use_vaapi and self._drm_node and not portrait:
            return [
                *base,
                "-hwaccel", "vaapi",
                "-hwaccel_device", self._drm_node,
                "-hwaccel_output_format", "vaapi",
                "-i", str(media),
                "-vf", f"fps=30,scale_vaapi=w={self.W}:h={self.H}:force_original_aspect_ratio=increase,hwdownload,format=nv12,crop={self.W}:{self.H}",
                "-pix_fmt", "rgba",
                "-f", "rawvideo",
                "pipe:1",
            ]
        vf = (
            f"fps=30,scale={self.W}:{self.H}:force_original_aspect_ratio=decrease,"
            f"pad={self.W}:{self.H}:(ow-iw)/2:(oh-ih)/2:color=0x201f21"
            if portrait
            else f"fps=30,scale={self.W}:{self.H}:force_original_aspect_ratio=increase,crop={self.W}:{self.H}"
        )
        return [
            *base,
            "-threads", "1",
            "-i", str(media),
            "-vf", vf,
            "-pix_fmt", "rgba",
            "-f", "rawvideo",
            "pipe:1",
        ]

    @staticmethod
    def _read_exact(stream, size: int) -> bytes | None:
        buf = bytearray()
        while len(buf) < size:
            chunk = stream.read(size - len(buf))
            if not chunk:
                return None
            buf.extend(chunk)
        return bytes(buf)

    def _flush_to_ui(self) -> bool:
        with self._lock:
            item = self._pending_frame
            self._pending_frame = None
            self._ui_scheduled = False
            cur_gen = self._gen
        if item is not None:
            gen, raw = item
            if gen == cur_gen:
                tex = Gdk.MemoryTexture.new(
                    self.W, self.H, Gdk.MemoryFormat.R8G8B8A8,
                    GLib.Bytes.new(raw), self.STRIDE,
                )
                self._on_frame(gen, tex)
        return False

    def _stream_once(self, media: Path, portrait: bool, gen: int, use_vaapi: bool) -> bool:
        cmd = self._build_cmd(media, portrait, use_vaapi)
        try:
            proc = subprocess.Popen(
                cmd,
                stdout=subprocess.PIPE,
                stderr=subprocess.DEVNULL,
                bufsize=self.FRAME_BYTES,
            )
        except OSError:
            return False
        with self._lock:
            if self._stop or self._gen != gen:
                try:
                    proc.kill()
                except OSError:
                    pass
                proc.wait()
                return False
            self._proc = proc
        got_any = False
        try:
            assert proc.stdout is not None
            while True:
                raw = self._read_exact(proc.stdout, self.FRAME_BYTES)
                if raw is None:
                    break
                got_any = True
                schedule = False
                with self._lock:
                    if self._stop or self._gen != gen:
                        break
                    self._pending_frame = (gen, raw)
                    if not self._ui_scheduled:
                        self._ui_scheduled = True
                        schedule = True
                if schedule:
                    GLib.idle_add(self._flush_to_ui)
        finally:
            with self._lock:
                if self._proc is proc:
                    self._proc = None
            try:
                proc.kill()
            except OSError:
                pass
            if proc.stdout is not None:
                try:
                    proc.stdout.close()
                except OSError:
                    pass
            try:
                proc.wait(timeout=1.0)
            except subprocess.SubprocessError:
                pass
        return got_any

    def _run(self) -> None:
        while True:
            with self._lock:
                if self._stop:
                    return
                target = self._target
                gen = self._gen
            if target is None:
                self._evt.wait()
                self._evt.clear()
                continue
            media, portrait = target
            if not media.is_file():
                self._evt.wait()
                self._evt.clear()
                continue
            # Prefer VA-API GPU scale on landscape videos; fall back cleanly to 1-thread CPU decode.
            used_vaapi = bool(self._drm_node and not portrait)
            ok = self._stream_once(media, portrait, gen, use_vaapi=used_vaapi)
            if not ok and used_vaapi:
                with self._lock:
                    if self._stop or self._gen != gen:
                        continue
                ok = self._stream_once(media, portrait, gen, use_vaapi=False)
            # If unchanged target ended/failed unexpectedly, park until target changes.
            with self._lock:
                if not self._stop and self._gen == gen:
                    self._evt.wait(0.25 if ok else 3600.0)
                    self._evt.clear()


def load_cover_texture(path: Path, width: int, height: int) -> Gdk.Texture | None:
    """Center-crop to EXACT (width, height) so Gtk.Picture never resizes or jumps layouts."""
    try:
        pb = GdkPixbuf.Pixbuf.new_from_file(str(path))
        sw, sh = pb.get_width(), pb.get_height()
        if sw <= 0 or sh <= 0:
            return None
        scale = max(width / sw, height / sh)
        nw = max(width, int(round(sw * scale)))
        nh = max(height, int(round(sh * scale)))
        scaled = pb.scale_simple(nw, nh, GdkPixbuf.InterpType.BILINEAR)
        if scaled is None:
            return None
        ox = max(0, (nw - width) // 2)
        oy = max(0, (nh - height) // 2)
        cropped = scaled.new_subpixbuf(ox, oy, width, height)
        fmt = Gdk.MemoryFormat.R8G8B8A8 if cropped.get_has_alpha() else Gdk.MemoryFormat.R8G8B8
        return Gdk.MemoryTexture.new(cropped.get_width(), cropped.get_height(), fmt, cropped.read_pixel_bytes(), cropped.get_rowstride())
    except Exception:
        return None


def load_contain_texture(path: Path, max_width: int, max_height: int) -> Gdk.Texture | None:
    """Scale proportionally to fit inside (max_width, max_height) without cropping."""
    try:
        pb = GdkPixbuf.Pixbuf.new_from_file_at_scale(str(path), max_width, max_height, True)
        fmt = Gdk.MemoryFormat.R8G8B8A8 if pb.get_has_alpha() else Gdk.MemoryFormat.R8G8B8
        return Gdk.MemoryTexture.new(pb.get_width(), pb.get_height(), fmt, pb.read_pixel_bytes(), pb.get_rowstride())
    except Exception:
        return None


def make_rounded_picture(path: Path | None, width: int, height: int, fallback_text: str = "") -> Gtk.Frame:
    frame = Gtk.Frame()
    frame.add_css_class("purr-thumb-frame")
    frame.set_size_request(width, height)
    frame.set_hexpand(False)
    frame.set_vexpand(False)
    frame.set_halign(Gtk.Align.START)
    frame.set_valign(Gtk.Align.START)
    frame.set_overflow(Gtk.Overflow.HIDDEN)
    tex = load_cover_texture(path, width, height) if (path and path.is_file()) else None
    if tex is not None:
        pic = Gtk.Picture.new_for_paintable(tex)
        pic.set_size_request(width, height)
        pic.set_content_fit(Gtk.ContentFit.COVER)
        pic.set_can_shrink(True)
        pic.set_hexpand(False)
        pic.set_vexpand(False)
        frame.set_child(pic)
    else:
        lbl = Gtk.Label(label=fallback_text)
        lbl.add_css_class("purr-muted")
        lbl.set_size_request(width, height)
        frame.set_child(lbl)
    return frame


class SegmentedControl(Gtk.Box):
    def __init__(self, options: list[str], active: str, on_change) -> None:
        super().__init__(orientation=Gtk.Orientation.HORIZONTAL, spacing=2)
        self.add_css_class("purr-seg")
        self._btns: dict[str, Gtk.Button] = {}
        self._active = active
        self._on_change = on_change
        for opt in options:
            b = Gtk.Button(label=opt)
            b.add_css_class("purr-seg-btn")
            b.set_hexpand(True)
            b.get_child().set_halign(Gtk.Align.CENTER)
            if opt == active:
                b.add_css_class("active")
            b.connect("clicked", lambda _btn, val=opt: self.set_active(val, notify=True))
            self.append(b)
            self._btns[opt] = b

    def set_active(self, value: str, notify: bool = False) -> None:
        self._active = value
        for opt, b in self._btns.items():
            if opt == value:
                b.add_css_class("active")
            else:
                b.remove_css_class("active")
        if notify:
            self._on_change(value)


def load_config() -> dict:
    defaults = {
        "wallpaper_dir": str(DEFAULT_WALL_DIR),
        "author": os.environ.get("USER", "local"),
        "fit": "Fill",
        "arrangement": "Per display",
        "display_idx": -1,
        "display_connector": "",
        "fps_cap": "Auto",
        "pause_fullscreen": True,
        "pause_covered": True,
        "pause_battery": True,
        "pause_locked": True,
        "static_fallback": True,
        "downscale_1080p": False,
        "translucent_bars": False,
        "dynamic_blur": False,
        "autostart": False,
        "display_assignments": {},
        "last_media": "",
        "last_depth": "",
        "last_kind": "",
        "depth": 45,
        "speed": 30,
        "upvoted_ids": [],
    }
    if CONFIG_PATH.is_file():
        try:
            saved = json.loads(CONFIG_PATH.read_text("utf-8"))
            if isinstance(saved, dict):
                defaults.update(saved)
        except (OSError, json.JSONDecodeError):
            pass
    return defaults


def save_config(cfg: dict) -> None:
    CONFIG_PATH.parent.mkdir(parents=True, exist_ok=True)
    CONFIG_PATH.write_text(json.dumps(cfg, indent=2), "utf-8")


def daemon_socket_path(target: int | str = -1) -> str:
    xdg = os.environ.get("XDG_RUNTIME_DIR")
    base = xdg if xdg else "/tmp"
    prefix = "purrallax" if xdg else f"purrallax-{os.getuid()}"
    if isinstance(target, str) and target:
        safe = re.sub(r"[^A-Za-z0-9._-]+", "_", target)
        return f"{base}/{prefix}-m-{safe}.sock"
    if isinstance(target, int) and target >= 0:
        return f"{base}/{prefix}-m{target}.sock"
    return f"{base}/{prefix}.sock"


def kde_frame_socket_path() -> str:
    xdg = os.environ.get("XDG_RUNTIME_DIR")
    return f"{xdg}/purrallax-frame.sock" if xdg else f"/tmp/purrallax-frame-{os.getuid()}.sock"


def _active_daemon_indices() -> list[int | str]:
    out: list[int | str] = []
    if os.path.exists(daemon_socket_path(-1)):
        ok, _ = send_ipc("status", -1)
        if ok:
            out.append(-1)
    rt = os.environ.get("XDG_RUNTIME_DIR") or "/tmp"
    try:
        for fn in sorted(os.listdir(rt)):
            if not fn.endswith(".sock"):
                continue
            if fn.startswith("purrallax-m-"):
                conn = fn[len("purrallax-m-"):-len(".sock")]
                ok, _ = send_ipc("status", conn)
                if ok:
                    out.append(conn)
            elif re.match(r"^purrallax-m\d+\.sock$", fn):
                idx = int(fn[len("purrallax-m"):-len(".sock")])
                ok, _ = send_ipc("status", idx)
                if ok:
                    out.append(idx)
    except OSError:
        pass
    return out


def _stop_daemon(target: int | str = -1) -> None:
    sp = daemon_socket_path(target)
    if not os.path.exists(sp):
        return
    send_ipc("quit", target)
    for _ in range(20):
        time.sleep(0.05)
        if not os.path.exists(sp):
            break
        ok, _ = send_ipc("status", target)
        if not ok:
            break


def _spawn_daemon_detached(daemon_bin: Path, render_bin: Path, target: int | str = -1) -> None:
    """Start a daemon outside the Studio app scope so closing Studio keeps wallpapers alive."""
    DAEMON_CWD.mkdir(parents=True, exist_ok=True)
    is_kde = "kde" in os.environ.get("XDG_CURRENT_DESKTOP", "").lower()
    extra_env = dict(os.environ)
    if is_kde:
        extra_env["PURR_FRAME_SOCK"] = kde_frame_socket_path()
    if isinstance(target, str) and target:
        safe = re.sub(r"[^A-Za-z0-9._-]+", "_", target)
        extra_env["PURR_SOCK"] = daemon_socket_path(target)
        extra_env["PURR_CONNECTOR"] = target
        extra_env.pop("PURR_MONITOR", None)
        extra_env["PURR_ARRANGE"] = "duplicate"
        unit = f"purrallaxd-m-{safe}"
    elif isinstance(target, int) and target >= 0:
        extra_env["PURR_SOCK"] = daemon_socket_path(target)
        extra_env["PURR_MONITOR"] = str(target)
        extra_env.pop("PURR_CONNECTOR", None)
        extra_env["PURR_ARRANGE"] = "duplicate"
        unit = f"purrallaxd-m{target}"
    else:
        extra_env.pop("PURR_SOCK", None)
        extra_env.pop("PURR_MONITOR", None)
        extra_env.pop("PURR_CONNECTOR", None)
        unit = f"purrallaxd-{os.getpid()}"
    if shutil.which("systemd-run"):
        cmd = [
            "systemd-run", "--user", "--quiet", "--collect",
            f"--unit={unit}",
            f"--working-directory={DAEMON_CWD}",
        ]
        for key in (
            "WAYLAND_DISPLAY", "DISPLAY", "XDG_RUNTIME_DIR", "XDG_CURRENT_DESKTOP",
            "XDG_SESSION_TYPE", "XDG_SESSION_DESKTOP", "DBUS_SESSION_BUS_ADDRESS",
            "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "HOME", "USER",
            "LANG", "LC_ALL", "PURR_HEADLESS", "PURR_ALLOW_UNANCHORED",
            "LIBVA_DRIVER_NAME", "PURR_FRAME_SOCK", "PURR_SOCK", "PURR_MONITOR",
            "PURR_CONNECTOR", "PURR_ARRANGE",
        ):
            val = extra_env.get(key)
            if val:
                cmd.append(f"--setenv={key}={val}")
        cmd += [str(daemon_bin), str(render_bin)]
        try:
            res = subprocess.run(
                cmd, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL, timeout=5.0,
            )
            if res.returncode == 0:
                return
        except (subprocess.SubprocessError, OSError):
            pass
    subprocess.Popen(
        [str(daemon_bin), str(render_bin)],
        cwd=str(DAEMON_CWD),
        env=extra_env,
        stdin=subprocess.DEVNULL,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        start_new_session=True,
    )


def _running_daemon_matches_session(target: int | str = -1) -> bool:
    """Return False if a live purrallaxd for target belongs to a different desktop mode."""
    want_kde = "kde" in os.environ.get("XDG_CURRENT_DESKTOP", "").lower()
    is_shared = (isinstance(target, int) and target < 0) or (target == "")
    target_sock = None if is_shared else daemon_socket_path(target).encode("utf-8")
    uid = os.getuid()
    try:
        for entry in os.scandir("/proc"):
            if not entry.name.isdigit():
                continue
            try:
                if os.stat(entry.path).st_uid != uid:
                    continue
                comm = Path(entry.path, "comm").read_text("utf-8", errors="ignore").strip()
                if comm != "purrallaxd":
                    continue
                parts = Path(entry.path, "environ").read_bytes().split(b"\0")
                sock_env = next((p[10:] for p in parts if p.startswith(b"PURR_SOCK=")), None)
                if sock_env != target_sock:
                    continue
                has_feed = any(p.startswith(b"PURR_FRAME_SOCK=") for p in parts)
                if has_feed != want_kde:
                    return False
            except OSError:
                continue
    except OSError:
        pass
    return True


def ensure_daemon_running(target: int | str = -1) -> tuple[bool, str]:
    sock_path = daemon_socket_path(target)
    if os.path.exists(sock_path):
        ok, _ = send_ipc("status", target)
        if ok:
            if _running_daemon_matches_session(target):
                return True, ""
            _stop_daemon(target)
    daemon_bin = BIN_DIR / "purrallaxd"
    render_bin = BIN_DIR / "purrallax-render"
    if not daemon_bin.is_file() or not render_bin.is_file():
        return False, f"Missing daemon binaries in {BIN_DIR}"
    try:
        _spawn_daemon_detached(daemon_bin, render_bin, target)
    except OSError as exc:
        return False, f"Could not start purrallaxd: {exc}"
    for _ in range(25):
        time.sleep(0.06)
        if os.path.exists(sock_path):
            ok, _ = send_ipc("status", target)
            if ok:
                return True, ""
    return False, "purrallaxd failed to open socket"


def send_ipc(cmd: str, target: int | str = -1) -> tuple[bool, str]:
    sock_path = daemon_socket_path(target)
    if not os.path.exists(sock_path):
        return False, "purrallaxd is not running"
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
            s.settimeout(2.0)
            s.connect(sock_path)
            s.sendall((cmd.strip() + "\n").encode("utf-8"))
            return True, s.recv(4096).decode("utf-8", errors="replace").strip()
    except OSError as exc:
        return False, str(exc)


def broadcast_ipc(cmd: str) -> tuple[bool, str]:
    idxs = _active_daemon_indices()
    if not idxs:
        return send_ipc(cmd, -1)
    ok_any = False
    last_msg = ""
    for i in idxs:
        ok, msg = send_ipc(cmd, i)
        if ok:
            ok_any = True
            last_msg = msg
    return ok_any, last_msg


def scan_library(root: Path) -> list[dict]:
    if not root.is_dir():
        return []
    entries: list[dict] = []
    for path in sorted(root.rglob("*")):
        if not path.is_file():
            continue
        ext = path.suffix.lower()
        if ext == ".pgm":
            continue
        if ext in VIDEO_EXTS:
            entries.append({"title": path.stem, "kind": "video", "media": path, "depth": None})
        elif ext in IMAGE_EXTS:
            depth = path.with_suffix(".pgm")
            entries.append({
                "title": path.stem,
                "kind": "parallax" if depth.is_file() else "static",
                "media": path,
                "depth": depth if depth.is_file() else None,
            })
    return entries


class PurrallaxApp(Adw.Application):
    def __init__(self) -> None:
        super().__init__(application_id="dev.purrallax.studio", flags=Gio.ApplicationFlags.FLAGS_NONE)
        self.cfg = load_config()
        self.items: list[dict] = []
        self.selected: dict | None = None
        self.tile_frames: dict[str, Gtk.Frame] = {}
        self._insp_tex_cache: dict[str, Gdk.Texture] = {}
        self._preview = StreamingVideoPreview(self._on_preview_frame)
        self._preview_gen: int = 0
        self.paused: bool = False
        self.community_filter = "all"
        self.community_query = ""
        self.community_compat = "compatible"
        self._comm_items_raw: list[dict] = []
        self._comm_tex_cache: dict[str, Gdk.Texture] = {}
        self._comm_preview_cache: dict[str, list[Gdk.Texture]] = {}
        self._comm_hover_timer: int = 0
        self._comm_hover_gen: int = 0
        self._comm_hover_idx: int = 0
        self._comm_hover_frames: list[Gdk.Texture] = []
        self._comm_hover_pic: Gtk.Picture | None = None
        self._switches: dict[str, Gtk.Switch] = {}
        self._busy_1080p = False
        self.win: Adw.ApplicationWindow | None = None
        self.toasts: Adw.ToastOverlay | None = None

    def do_activate(self) -> None:
        Adw.StyleManager.get_default().set_color_scheme(Adw.ColorScheme.FORCE_DARK)
        provider = Gtk.CssProvider()
        provider.load_from_string(CSS.decode("utf-8"))
        Gtk.StyleContext.add_provider_for_display(
            Gdk.Display.get_default(), provider, Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION
        )

        self.win = Adw.ApplicationWindow(application=self, title="Purrallax")
        self.win.set_default_size(1200, 760)
        self.win.add_css_class("purr-canvas")
        self.win.connect("close-request", self._on_window_close)
        self.win.connect("notify::suspended", self._on_window_suspended)

        self.toasts = Adw.ToastOverlay()
        self.win.set_content(self.toasts)

        overlay = Gtk.Overlay()
        self.toasts.set_child(overlay)

        outer = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=0)
        overlay.set_child(outer)

        outer.append(self._build_sidebar())

        right = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=0)
        right.set_hexpand(True)
        right.set_vexpand(True)

        header = Adw.HeaderBar()
        header.set_show_title(False)
        header.add_css_class("purr-header")
        right.append(header)

        self.stack = Gtk.Stack()
        self.stack.set_transition_type(
            Gtk.StackTransitionType.CROSSFADE if self._animations_enabled() else Gtk.StackTransitionType.NONE
        )
        self.stack.set_transition_duration(180 if self._animations_enabled() else 0)
        self.stack.set_hexpand(True)
        self.stack.set_vexpand(True)
        right.append(self.stack)

        self.stack.add_named(self._build_library_page(), "library")
        self.stack.add_named(self._build_community_page(), "community")
        from purrallax_widgets_ui import WidgetsManager
        self._widgets_mgr = WidgetsManager(self.win, BIN_DIR, self.toast)
        self.stack.add_named(self._widgets_mgr.widget, "widgets")
        self.stack.add_named(self._build_settings_page(), "settings")

        outer.append(right)

        # Compact non-blocking background-task pill (e.g. 4K -> 1080p transcode)
        self.busy_pill = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=10)
        self.busy_pill.add_css_class("purr-card")
        self.busy_pill.set_halign(Gtk.Align.CENTER)
        self.busy_pill.set_valign(Gtk.Align.END)
        self.busy_pill.set_margin_bottom(24)
        self.busy_pill.set_can_target(False)
        busy_in = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=10)
        busy_in.set_margin_top(10)
        busy_in.set_margin_bottom(10)
        busy_in.set_margin_start(14)
        busy_in.set_margin_end(16)
        self.busy_loader = PurrallaxLogoLoader(size=22, animate=True)
        self.busy_label = Gtk.Label(label="Processing…")
        self.busy_label.add_css_class("purr-item-title")
        busy_in.append(self.busy_loader)
        busy_in.append(self.busy_label)
        self.busy_pill.append(busy_in)
        self.busy_pill.set_visible(False)
        overlay.add_overlay(self.busy_pill)

        # Brief animated logo splash on app launch (fades out cleanly once Library loads)
        self.launch_splash = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=12)
        self.launch_splash.add_css_class("purr-splash")
        self.launch_splash.set_hexpand(True)
        self.launch_splash.set_vexpand(True)
        self.launch_splash.set_halign(Gtk.Align.FILL)
        self.launch_splash.set_valign(Gtk.Align.FILL)
        splash_center = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10)
        splash_center.set_halign(Gtk.Align.CENTER)
        splash_center.set_valign(Gtk.Align.CENTER)
        splash_center.set_vexpand(True)
        self.launch_loader = PurrallaxLogoLoader(size=72, animate=True)
        splash_lbl = Gtk.Label(label="Purrallax")
        splash_lbl.add_css_class("purr-brand")
        splash_center.append(self.launch_loader)
        splash_center.append(splash_lbl)
        self.launch_splash.append(splash_center)
        overlay.add_overlay(self.launch_splash)
        self.launch_loader.start()

        self.switch_page("library")
        self.win.present()

        def finish_launch() -> bool:
            self.refresh_library()
            if self._animations_enabled():
                self.launch_splash.add_css_class("hidden")
                self.launch_splash.set_can_target(False)

                def hide_splash() -> bool:
                    self.launch_loader.stop()
                    self.launch_splash.set_visible(False)
                    return False

                GLib.timeout_add(260, hide_splash)
            else:
                self.launch_loader.stop()
                self.launch_splash.set_visible(False)
            return False

        GLib.timeout_add(280, finish_launch)

    def _set_busy_status(self, active: bool, text: str = "Processing…") -> None:
        if not hasattr(self, "busy_pill"):
            return
        self.busy_label.set_label(text)
        self.busy_pill.set_visible(active)
        if active:
            self.busy_loader.start()
        else:
            self.busy_loader.stop()

    def _active_wallpaper_item(self) -> dict | None:
        lm = self.cfg.get("last_media", "")
        if lm:
            mp = Path(lm)
            if mp.is_file():
                ld = self.cfg.get("last_depth", "")
                lk = self.cfg.get("last_kind") or ("video" if mp.suffix.lower() in VIDEO_EXTS else "static")
                return {
                    "title": mp.stem,
                    "media": mp,
                    "depth": Path(ld) if ld and Path(ld).is_file() else None,
                    "kind": lk,
                }
        return None

    def _sync_apply_btn(self) -> None:
        btn = getattr(self, "apply_btn", None)
        lbl = getattr(self, "apply_btn_label", None)
        ldr = getattr(self, "apply_btn_loader", None)
        if btn is None or lbl is None or ldr is None:
            return
        if getattr(self, "_busy_1080p", False):
            lbl.set_label(getattr(self, "_apply_busy_label", "Processing…"))
            btn.add_css_class("purr-busy")
            btn.set_sensitive(False)
            ldr.set_visible(True)
            ldr.start()
            return
        btn.remove_css_class("purr-busy")
        ldr.stop()
        ldr.set_visible(False)
        sel = getattr(self, "selected", None)
        if sel is None:
            lbl.set_label("Apply")
            btn.set_sensitive(False)
            return
        lm = str(self.cfg.get("last_media", ""))
        if lm and str(sel.get("media", "")) == lm:
            lbl.set_label("Applied")
            btn.set_sensitive(False)
        else:
            lbl.set_label("Apply")
            btn.set_sensitive(True)

    def _reapply_active_async(self, label: str, done_toast: str) -> None:
        item = self._active_wallpaper_item()
        if not item:
            return
        if self._busy_1080p:
            return
        self._busy_1080p = True
        self._apply_busy_label = "Optimizing…" if self.cfg.get("downscale_1080p", False) else "Applying…"
        sw = self._switches.get("downscale_1080p")
        if sw is not None:
            sw.set_sensitive(False)
        self._set_busy_status(True, label)
        self._sync_apply_btn()
        max_h = self._max_monitor_height()

        def on_stage(stage_text: str) -> None:
            def upd() -> bool:
                if self._busy_1080p:
                    self._apply_busy_label = stage_text
                    self._set_busy_status(True, stage_text)
                    self._sync_apply_btn()
                return False
            GLib.idle_add(upd)

        def worker() -> None:
            ok, msg = self._apply_item_headless(item, max_h=max_h, on_stage=on_stage)

            def finish() -> bool:
                self._busy_1080p = False
                if sw is not None:
                    sw.set_sensitive(True)
                self._set_busy_status(False)
                self._sync_apply_btn()
                if ok and not msg.startswith("err"):
                    self.toast(done_toast)
                elif msg:
                    self.toast(msg)
                return False

            GLib.idle_add(finish)

        threading.Thread(target=worker, daemon=True).start()

    def _on_window_close(self, _win: Adw.ApplicationWindow) -> bool:
        self._preview.shutdown()
        if hasattr(self, "apply_btn_loader"):
            self.apply_btn_loader.stop()
        if hasattr(self, "busy_loader"):
            self.busy_loader.stop()
        if hasattr(self, "launch_loader"):
            self.launch_loader.stop()
        if hasattr(self, "comm_loader"):
            self.comm_loader.stop()
        return False

    def _on_window_suspended(self, win: Adw.ApplicationWindow, _pspec) -> None:
        if win.is_suspended():
            self._stop_preview_media()
        elif self.stack.get_visible_child_name() == "library" and self.selected and self.selected.get("kind") == "video":
            portrait = is_media_portrait(self.selected["media"])
            self._preview_gen = self._preview.set_target(self.selected["media"], portrait)

    def _animations_enabled(self) -> bool:
        settings = Gtk.Settings.get_default()
        return bool(settings.get_property("gtk-enable-animations")) if settings else True

    def _reveal_card(self, widget: Gtk.Widget, index: int) -> None:
        if not self._animations_enabled():
            widget.add_css_class("purr-tile-reveal")
            widget.add_css_class("shown")
            return
        widget.add_css_class("purr-tile-reveal")
        delay = min(index, 6) * 28

        def show() -> bool:
            widget.add_css_class("shown")
            return False

        GLib.timeout_add(max(12, delay), show)

    def toast(self, text: str) -> None:
        if self.toasts:
            t = Adw.Toast.new(text)
            t.set_timeout(2)
            self.toasts.add_toast(t)

    def _build_sidebar(self) -> Gtk.Widget:
        sb = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=4)
        sb.set_size_request(216, -1)
        sb.set_hexpand(False)
        sb.add_css_class("purr-sidebar")

        # Draggable sidebar header with Purrallax logo
        head = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=10)
        head.set_margin_top(20)
        head.set_margin_bottom(22)
        head.set_margin_start(16)
        head.set_margin_end(16)
        head.set_valign(Gtk.Align.CENTER)
        head.append(brand_logo_image(30))
        brand_col = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=1)
        brand_col.set_valign(Gtk.Align.CENTER)
        b = Gtk.Label(label="Purrallax", xalign=0)
        b.add_css_class("purr-brand")
        s = Gtk.Label(label="Wallpaper Studio", xalign=0)
        s.add_css_class("purr-brand-sub")
        brand_col.append(b)
        brand_col.append(s)
        head.append(brand_col)
        sb.append(head)

        nav_wrap = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=3)
        nav_wrap.set_margin_start(12)
        nav_wrap.set_margin_end(12)
        self.nav_btns: dict[str, tuple[Gtk.Button, Gtk.Image, str]] = {}
        for key, label in [("library", "Library"), ("community", "Community"), ("widgets", "Widgets"), ("settings", "Settings")]:
            btn = Gtk.Button()
            btn.add_css_class("purr-nav")
            row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=10)
            ico = svg_icon(key, "#8e9193", 16)
            lbl = Gtk.Label(label=label, xalign=0)
            row.append(ico)
            row.append(lbl)
            btn.set_child(row)
            btn.connect("clicked", lambda _b, k=key: self.switch_page(k))
            nav_wrap.append(btn)
            self.nav_btns[key] = (btn, ico, label)
        sb.append(nav_wrap)

        sp = Gtk.Box()
        sp.set_vexpand(True)
        sb.append(sp)

        add_wrap = Gtk.Box(orientation=Gtk.Orientation.VERTICAL)
        add_wrap.set_margin_start(12)
        add_wrap.set_margin_end(12)
        add_wrap.set_margin_bottom(14)
        add_btn = Gtk.Button()
        add_btn.add_css_class("purr-add")
        arow = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        arow.set_halign(Gtk.Align.CENTER)
        arow.append(svg_icon("plus", "#c4c7c9", 15))
        arow.append(Gtk.Label(label="Add"))
        add_btn.set_child(arow)
        add_btn.connect("clicked", self.on_add_local)
        add_wrap.append(add_btn)
        sb.append(add_wrap)
        return sb

    def switch_page(self, page: str) -> None:
        self.stack.set_visible_child_name(page)
        for key, (btn, ico, _lbl) in self.nav_btns.items():
            if key == page:
                btn.add_css_class("active")
                ico.set_from_paintable(svg_texture(key, "#ffffff", 16))
            else:
                btn.remove_css_class("active")
                ico.set_from_paintable(svg_texture(key, "#8e9193", 16))
        if page == "community":
            self._stop_preview_media()
            self.refresh_community()
        elif page == "widgets":
            self._stop_preview_media()
            self._widgets_mgr.refresh()
        elif page == "settings":
            self._stop_preview_media()

    def _build_library_page(self) -> Gtk.Widget:
        root = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=0)

        center = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=18)
        center.set_hexpand(True)
        center.set_margin_top(6)
        center.set_margin_bottom(24)
        center.set_margin_start(28)
        center.set_margin_end(28)

        hdr = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL)
        t = Gtk.Label(label="Library", xalign=0)
        t.add_css_class("purr-page-title")
        t.set_hexpand(True)
        self.lib_count = Gtk.Label(label="0 items")
        self.lib_count.add_css_class("purr-muted")
        hdr.append(t)
        hdr.append(self.lib_count)
        center.append(hdr)

        scroll = Gtk.ScrolledWindow()
        scroll.set_vexpand(True)
        scroll.set_propagate_natural_width(False)
        scroll.set_propagate_natural_height(False)
        scroll.set_policy(Gtk.PolicyType.NEVER, Gtk.PolicyType.AUTOMATIC)
        self.lib_sections = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=20)
        self.lib_sections.set_hexpand(True)
        self.lib_sections.set_valign(Gtk.Align.START)
        scroll.set_child(self.lib_sections)
        center.append(scroll)

        self.lib_empty = Gtk.Label(label="No wallpapers yet. Click Add or browse Community.")
        self.lib_empty.add_css_class("purr-muted")
        self.lib_empty.set_vexpand(True)
        center.append(self.lib_empty)

        root.append(center)

        # Right inspector (strictly locked 300px width — never dances on selection)
        insp = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=18)
        insp.set_size_request(300, -1)
        insp.set_hexpand(False)
        insp.add_css_class("purr-inspector")
        insp_in = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=16)
        insp_in.set_size_request(260, -1)
        insp_in.set_hexpand(False)
        insp_in.set_margin_top(18)
        insp_in.set_margin_bottom(20)
        insp_in.set_margin_start(20)
        insp_in.set_margin_end(20)
        insp_in.set_vexpand(True)

        # Single persistent preview Picture — zero widget teardown, zero flicker, zero dancing!
        self.insp_preview_frame = Gtk.Frame()
        self.insp_preview_frame.add_css_class("purr-thumb-frame")
        self.insp_preview_frame.set_size_request(260, 152)
        self.insp_preview_frame.set_hexpand(False)
        self.insp_preview_frame.set_vexpand(False)
        self.insp_preview_frame.set_halign(Gtk.Align.CENTER)
        self.insp_preview_frame.set_valign(Gtk.Align.START)
        self.insp_preview_frame.set_overflow(Gtk.Overflow.HIDDEN)
        self.insp_pic = Gtk.Picture()
        self.insp_pic.set_size_request(260, 152)
        self.insp_pic.set_content_fit(Gtk.ContentFit.COVER)
        self.insp_pic.set_can_shrink(True)
        self.insp_pic.set_hexpand(False)
        self.insp_pic.set_vexpand(False)
        self.insp_preview_frame.set_child(self.insp_pic)
        insp_in.append(self.insp_preview_frame)

        meta = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=2)
        meta.set_size_request(260, -1)
        title_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        self.insp_title = Gtk.Label(label="Select a wallpaper", xalign=0)
        self.insp_title.set_ellipsize(Pango.EllipsizeMode.END)
        self.insp_title.set_max_width_chars(20)
        self.insp_title.set_hexpand(True)
        self.insp_title.set_css_classes(["purr-brand"])
        self.remove_btn = Gtk.Button(label="Remove")
        self.remove_btn.add_css_class("purr-danger")
        self.remove_btn.set_valign(Gtk.Align.CENTER)
        self.remove_btn.set_sensitive(False)
        self.remove_btn.connect("clicked", self.on_remove_selected)
        title_row.append(self.insp_title)
        title_row.append(self.remove_btn)
        self.insp_kind = Gtk.Label(label="", xalign=0)
        self.insp_kind.add_css_class("purr-muted")
        meta.append(title_row)
        meta.append(self.insp_kind)
        insp_in.append(meta)

        self.depth_scale, self.depth_val = self._slider_block("Depth", int(self.cfg["depth"]), "depth")
        self.speed_scale, self.speed_val = self._slider_block("Speed", int(self.cfg["speed"]), "speed")
        self.parallax_note = Gtk.Label(
            label="Depth and Speed apply to Parallax wallpapers.",
            xalign=0,
            wrap=True,
        )
        self.parallax_note.add_css_class("purr-muted")
        insp_in.append(self.depth_scale)
        insp_in.append(self.speed_scale)
        insp_in.append(self.parallax_note)

        fit_wrap = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8)
        fit_lbl = Gtk.Label(label="Fit", xalign=0)
        fit_lbl.add_css_class("purr-muted")
        fit_wrap.append(fit_lbl)
        fit_wrap.append(SegmentedControl(["Fill", "Fit", "Center"], self.cfg["fit"], self._on_fit))
        insp_in.append(fit_wrap)

        disp_wrap = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8)
        disp_lbl = Gtk.Label(label="Display", xalign=0)
        disp_lbl.add_css_class("purr-muted")
        disp_dd = Gtk.DropDown.new_from_strings(self._monitor_names())
        disp_dd.add_css_class("purr-dropdown")
        self._disp_list = self._display_list()
        saved_conn = str(self.cfg.get("display_connector") or "")
        want_sel = 0
        if saved_conn:
            for i, dinfo in enumerate(self._disp_list):
                if dinfo["connector"] == saved_conn:
                    want_sel = i + 1
                    break
        disp_dd.set_selected(want_sel)
        disp_dd.connect("notify::selected", self._on_display_selected)
        disp_wrap.append(disp_lbl)
        disp_wrap.append(disp_dd)
        insp_in.append(disp_wrap)

        sp = Gtk.Box()
        sp.set_vexpand(True)
        insp_in.append(sp)

        btn_row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        self.pause_btn = Gtk.Button(label="Pause")
        self.pause_btn.add_css_class("purr-secondary")
        self.pause_btn.set_size_request(86, -1)
        self.pause_btn.get_child().set_halign(Gtk.Align.CENTER)
        self.pause_btn.connect("clicked", self.on_toggle_pause)
        self.apply_btn = Gtk.Button()
        self.apply_btn.add_css_class("purr-primary")
        self.apply_btn.set_hexpand(True)
        apply_inner = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        apply_inner.set_halign(Gtk.Align.CENTER)
        apply_inner.set_valign(Gtk.Align.CENTER)
        self.apply_btn_loader = PurrallaxLogoLoader(size=16, animate=True)
        self.apply_btn_loader.set_visible(False)
        self.apply_btn_label = Gtk.Label(label="Apply")
        apply_inner.append(self.apply_btn_loader)
        apply_inner.append(self.apply_btn_label)
        self.apply_btn.set_child(apply_inner)
        self.apply_btn.connect("clicked", self.on_apply_selected)
        btn_row.append(self.pause_btn)
        btn_row.append(self.apply_btn)
        self._sync_apply_btn()
        insp_in.append(btn_row)

        insp.append(insp_in)
        root.append(insp)
        return root

    def _slider_block(self, label: str, initial: int, cfg_key: str) -> tuple[Gtk.Box, Gtk.Label]:
        wrap = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=4)
        top = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL)
        l = Gtk.Label(label=label, xalign=0)
        l.add_css_class("purr-muted")
        l.set_hexpand(True)
        v = Gtk.Label(label=f"{initial}%")
        v.add_css_class("purr-muted")
        top.append(l)
        top.append(v)

        sc = Gtk.Scale.new_with_range(Gtk.Orientation.HORIZONTAL, 0, 100, 1)
        sc.set_draw_value(False)
        sc.set_value(initial)
        sc.add_css_class("purr-slider")

        def changed(s: Gtk.Scale) -> None:
            iv = int(round(s.get_value()))
            v.set_label(f"{iv}%")
            self.cfg[cfg_key] = iv
            save_config(self.cfg)
            broadcast_ipc(f"config {cfg_key} {iv}")

        sc.connect("value-changed", changed)
        wrap.append(top)
        wrap.append(sc)
        return wrap, v

    def _display_list(self) -> list[dict]:
        """Return connected displays sorted Primary-first, then left-to-right by logical position."""
        # Prefer GNOME Mutter DisplayConfig so primary flag and connector names are 100% exact.
        try:
            bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
            res = bus.call_sync(
                "org.gnome.Mutter.DisplayConfig",
                "/org/gnome/Mutter/DisplayConfig",
                "org.gnome.Mutter.DisplayConfig",
                "GetCurrentState",
                None, None, Gio.DBusCallFlags.NONE, 1500, None,
            )
            _serial, raw_mons, logical, _props = res.unpack()
            mode_by_conn: dict[str, tuple[int, int]] = {}
            for m in raw_mons:
                (conn, _vendor, _prod, _ser), modes, _mp = m
                cur = next((md for md in modes if md[6].get("is-current")), None)
                if cur:
                    mode_by_conn[conn] = (int(cur[1]), int(cur[2]))
            items: list[dict] = []
            for lm in logical:
                x, y, scale, _tr, primary, mon_list, _p = lm
                if not mon_list:
                    continue
                conn = str(mon_list[0][0])
                pw, ph = mode_by_conn.get(conn, (1920, 1080))
                lw = int(round(pw / float(scale))) if scale else pw
                lh = int(round(ph / float(scale))) if scale else ph
                items.append({
                    "connector": conn,
                    "primary": bool(primary),
                    "x": int(x),
                    "y": int(y),
                    "w": lw,
                    "h": lh,
                })
            if items:
                items.sort(key=lambda d: (not d["primary"], d["x"], d["y"], d["connector"]))
                return items
        except Exception:
            pass

        # Fallback: GDK monitors sorted left-to-right.
        items = []
        dpy = Gdk.Display.get_default()
        if dpy:
            mons = dpy.get_monitors()
            for i in range(mons.get_n_items()):
                m = mons.get_item(i)
                g = m.get_geometry()
                conn = m.get_connector() or f"Display-{i + 1}"
                items.append({
                    "connector": str(conn),
                    "primary": (g.x == 0 and g.y == 0),
                    "x": int(g.x),
                    "y": int(g.y),
                    "w": int(g.width),
                    "h": int(g.height),
                })
            items.sort(key=lambda d: (not d["primary"], d["x"], d["y"], d["connector"]))
        return items

    def _monitor_names(self) -> list[str]:
        names = ["All displays"]
        for i, d in enumerate(self._display_list()):
            tag = "Primary · " if d["primary"] else ""
            names.append(f"Display {i + 1} ({tag}{d['connector']} · {d['w']}×{d['h']})")
        return names

    def _arrange_key(self) -> str:
        a = str(self.cfg.get("arrangement", "Per display")).lower()
        if a == "span":
            return "span"
        if a == "duplicate":
            return "duplicate"
        return "per"

    def _write_bars_conf(self) -> None:
        trans = bool(self.cfg.get("translucent_bars", False))
        blur = bool(self.cfg.get("dynamic_blur", False)) if trans else False
        mode = "blur" if blur else ("translucent" if trans else "disabled")
        conf_dir = CONFIG_PATH.parent
        conf_dir.mkdir(parents=True, exist_ok=True)
        tmp = conf_dir / f"bars.conf.tmp.{os.getpid()}"
        tmp.write_text(
            f"translucent_bars={'1' if trans else '0'}\n"
            f"dynamic_blur={'1' if blur else '0'}\n"
            f"mode={mode}\n",
            "utf-8",
        )
        tmp.replace(conf_dir / "bars.conf")

    def _is_kde_session(self) -> bool:
        return "kde" in os.environ.get("XDG_CURRENT_DESKTOP", "").lower()

    def _kde_eval(self, script: str) -> str | None:
        if not shutil.which("qdbus6"):
            return None
        try:
            res = subprocess.run(
                ["qdbus6", "org.kde.plasmashell", "/PlasmaShell",
                 "org.kde.PlasmaShell.evaluateScript", script],
                capture_output=True, text=True, timeout=3.0,
            )
            if res.returncode == 0:
                return res.stdout.strip()
        except (OSError, subprocess.SubprocessError):
            pass
        return None

    def _is_kde_dark_scheme(self) -> bool:
        if not shutil.which("kreadconfig6"):
            return True
        try:
            scheme = subprocess.check_output(
                ["kreadconfig6", "--file", "kdeglobals", "--group", "General", "--key", "ColorScheme"],
                text=True, timeout=2.0,
            ).strip().lower()
            return ("dark" in scheme) if scheme else True
        except (OSError, subprocess.SubprocessError):
            return True

    def _ensure_kde_glass_theme(self, blur: bool) -> bool:
        """Build a minimal ~/.local/share/plasma/desktoptheme/purrallax-glass overlay
        from the user's installed Breeze theme (keeps Purrallax repo 100% MIT).
        - blur=False (Translucent): completely transparent panel (0.0 fill, no border/shadow),
          readable tinted dialogs/popups.
        - blur=True (Dynamic blur): Blur-my-Shell style frosted glass with readable contrast
          in both BreezeLight and BreezeDark."""
        base = Path("/usr/share/plasma/desktoptheme/default")
        if not base.is_dir():
            return False
        is_dark = self._is_kde_dark_scheme()
        dst = Path.home() / ".local" / "share" / "plasma" / "desktoptheme" / "purrallax-glass"
        dst.mkdir(parents=True, exist_ok=True)
        meta = {
            "KPlugin": {
                "Authors": [{"Name": "rezhox"}],
                "Description": "Translucent glass panel and popup overlay generated by Purrallax.",
                "EnabledByDefault": True,
                "Id": "purrallax-glass",
                "License": "MIT",
                "Name": "Purrallax Glass",
                "Version": "1.1",
            },
            "X-Plasma-API": "5.0",
        }
        (dst / "metadata.json").write_text(json.dumps(meta, indent=2), "utf-8")
        blur_flag = "true" if blur else "false"
        # Inherit all icons/widgets/colors from default; only tune panel/dialog fill opacity.
        (dst / "plasmarc").write_text(
            "[Settings]\n"
            "FallbackTheme=default\n\n"
            "[AdaptiveTransparency]\n"
            "enabled=false\n\n"
            "[BlurBehindEffect]\n"
            f"enabled={blur_flag}\n",
            "utf-8",
        )
        if blur:
            # Frosted glass tuned for text contrast in Light vs Dark mode.
            panel_alpha = "0.28" if is_dark else "0.52"
            dialog_alpha = "0.42" if is_dark else "0.66"
            border_alpha = "0.14" if is_dark else "0.24"
        else:
            # Translucent-only = completely transparent taskbar (zero fill, zero border, zero shadow).
            panel_alpha = "0"
            dialog_alpha = "0.62" if is_dark else "0.74"
            border_alpha = "0"

        specs = [
            ("widgets/panel-background.svgz", panel_alpha, True),
            ("translucent/widgets/panel-background.svgz", panel_alpha, True),
            ("dialogs/background.svgz", dialog_alpha, False),
            ("translucent/dialogs/background.svgz", dialog_alpha, False),
        ]
        try:
            for rel, alpha, is_panel in specs:
                src_svg = base / rel
                if not src_svg.is_file():
                    continue
                out_svg = dst / rel
                out_svg.parent.mkdir(parents=True, exist_ok=True)
                raw = gzip.open(src_svg, "rt", encoding="utf-8", errors="ignore").read()
                patched = raw.replace("opacity:0.85;fill:currentColor", f"opacity:{alpha};fill:currentColor")
                patched = patched.replace("opacity:0.85;fill:", f"opacity:{alpha};fill:")
                if is_panel:
                    # Tune or remove the 1px panel border edge line.
                    patched = patched.replace('style="opacity:0.5"', f'style="opacity:{border_alpha}"')
                    if not blur:
                        # Remove panel drop shadow in completely transparent mode.
                        for sh in ("opacity:.2", "opacity:.1", "opacity:.05", "opacity:.025", "opacity:0.2", "opacity:0.1"):
                            patched = patched.replace(sh, "opacity:0")
                with gzip.open(out_svg, "wt", encoding="utf-8") as gf:
                    gf.write(patched)
            # Drop Plasma's cached SVG theme pixmaps so changes take effect immediately.
            cache_dir = Path.home() / ".cache"
            if cache_dir.is_dir():
                for kc in cache_dir.glob("plasma_theme_purrallax-glass*.kcache"):
                    kc.unlink(missing_ok=True)
            return True
        except OSError:
            return False

    def _apply_kde_bars(self, trans: bool, blur: bool) -> None:
        if not self._is_kde_session():
            return
        # Save the user's original Plasma desktop theme once before switching.
        if trans and "orig_kde_theme" not in self.cfg and shutil.which("kreadconfig6"):
            try:
                cur = subprocess.check_output(
                    ["kreadconfig6", "--file", "plasmarc", "--group", "Theme", "--key", "name"],
                    text=True, timeout=2.0,
                ).strip()
                if cur != "purrallax-glass":
                    self.cfg["orig_kde_theme"] = cur or "default"
                    save_config(self.cfg)
            except (OSError, subprocess.SubprocessError):
                pass
        # Switch Plasma desktop theme live (gives true glassy ~0.28 panel / ~0.38 popup opacity).
        if shutil.which("plasma-apply-desktoptheme"):
            try:
                if trans and self._ensure_kde_glass_theme(blur):
                    # Toggle away briefly if already active so plasmashell reloads the updated SVG/plasmarc.
                    cur_theme = ""
                    if shutil.which("kreadconfig6"):
                        cur_theme = subprocess.check_output(
                            ["kreadconfig6", "--file", "plasmarc", "--group", "Theme", "--key", "name"],
                            text=True, timeout=2.0,
                        ).strip()
                    if cur_theme == "purrallax-glass":
                        subprocess.run(
                            ["plasma-apply-desktoptheme", "default"],
                            timeout=4.0, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                        )
                    subprocess.run(
                        ["plasma-apply-desktoptheme", "purrallax-glass"],
                        timeout=4.0, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                    )
                else:
                    orig_t = str(self.cfg.get("orig_kde_theme") or "default")
                    subprocess.run(
                        ["plasma-apply-desktoptheme", orig_t],
                        timeout=4.0, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                    )
            except (OSError, subprocess.SubprocessError):
                pass
        # Plasma 6 panel opacity: opaque / translucent
        opacity = "translucent" if trans else "opaque"
        self._kde_eval(
            'var p = panels();'
            f'for (var i = 0; i < p.length; i++) {{ p[i].opacity = "{opacity}"; p[i].reloadConfig(); }}'
        )
        # KWin blur effect (dynamic blur behind translucent panels, popups, menus)
        if shutil.which("kwriteconfig6"):
            try:
                subprocess.run(
                    ["kwriteconfig6", "--file", "kwinrc", "--group", "Plugins",
                     "--key", "blurEnabled", "true" if blur else "false"],
                    timeout=2.0, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                )
                if blur:
                    subprocess.run(
                        ["kwriteconfig6", "--file", "kwinrc", "--group", "Effect-blur",
                         "--key", "BlurStrength", "15"],
                        timeout=2.0, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                    )
                    subprocess.run(
                        ["kwriteconfig6", "--file", "kwinrc", "--group", "Effect-blur",
                         "--key", "NoiseStrength", "0"],
                        timeout=2.0, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                    )
            except (OSError, subprocess.SubprocessError):
                pass
        if shutil.which("qdbus6"):
            try:
                if blur:
                    subprocess.run(
                        ["qdbus6", "org.kde.KWin", "/Effects",
                         "org.kde.kwin.Effects.loadEffect", "blur"],
                        timeout=2.0, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                    )
                    subprocess.run(
                        ["qdbus6", "org.kde.KWin", "/Effects",
                         "org.kde.kwin.Effects.reconfigureEffect", "blur"],
                        timeout=2.0, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                    )
                else:
                    subprocess.run(
                        ["qdbus6", "org.kde.KWin", "/Effects",
                         "org.kde.kwin.Effects.unloadEffect", "blur"],
                        timeout=2.0, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                    )
            except (OSError, subprocess.SubprocessError):
                pass

    def _ensure_kde_transparent_plugin(self) -> bool:
        user_dir = Path.home() / ".local" / "share" / "plasma" / "wallpapers" / "dev.purrallax.transparent"
        sys_dir = Path("/usr/share/plasma/wallpapers/dev.purrallax.transparent")
        if (user_dir / "metadata.json").is_file() or (sys_dir / "metadata.json").is_file():
            return True
        src = REPO_ROOT / "kde" / "wallpaper" / "dev.purrallax.transparent"
        if src.is_dir() and shutil.which("kpackagetool6"):
            try:
                res = subprocess.run(
                    ["kpackagetool6", "--type=Plasma/Wallpaper", "-i", str(src)],
                    timeout=5.0, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                )
                return res.returncode == 0
            except (OSError, subprocess.SubprocessError):
                pass
        return False

    def _save_orig_kde_background(self) -> None:
        if "orig_kde_wallpaper" in self.cfg:
            return
        out = self._kde_eval(
            'var d = desktops(); if (d.length > 0) {'
            '  var p = d[0].wallpaperPlugin;'
            '  d[0].currentConfigGroup = ["Wallpaper", p, "General"];'
            '  print(p + "|" + d[0].readConfig("Image", ""));'
            '}'
        )
        if out and "|" in out:
            plugin, img = out.split("|", 1)
            if plugin and plugin != "dev.purrallax.transparent":
                self.cfg["orig_kde_wallpaper"] = {"plugin": plugin, "image": img}
                save_config(self.cfg)

    def _set_kde_wallpaper_video(self, video_path: Path, poster_path: Path | None, fill_mode: str, paused: bool) -> None:
        if not self._is_kde_session():
            return
        self._save_orig_kde_background()
        if not self._ensure_kde_transparent_plugin():
            return
        try:
            v_uri = Gio.File.new_for_path(str(video_path.resolve())).get_uri()
            p_uri = Gio.File.new_for_path(str(poster_path.resolve())).get_uri() if (poster_path and poster_path.is_file()) else ""
        except Exception:
            return
        js_v = json.dumps(v_uri)
        js_p = json.dumps(p_uri)
        js_f = json.dumps(fill_mode.lower())
        js_paused = "true" if paused else "false"
        self._kde_eval(
            'var d = desktops();'
            'for (var i = 0; i < d.length; i++) {'
            '  d[i].wallpaperPlugin = "dev.purrallax.transparent";'
            '  d[i].currentConfigGroup = ["Wallpaper", "dev.purrallax.transparent", "General"];'
            f'  d[i].writeConfig("Source", {js_v});'
            f'  d[i].writeConfig("Poster", {js_p});'
            f'  d[i].writeConfig("FillMode", {js_f});'
            f'  d[i].writeConfig("Paused", {js_paused});'
            '}'
        )

    def _set_kde_wallpaper_prop(self, key: str, value: str | bool) -> None:
        if not self._is_kde_session():
            return
        js_k = json.dumps(key)
        js_v = ("true" if value else "false") if isinstance(value, bool) else json.dumps(str(value))
        self._kde_eval(
            'var d = desktops();'
            'for (var i = 0; i < d.length; i++) {'
            '  if (d[i].wallpaperPlugin === "dev.purrallax.transparent") {'
            '    d[i].currentConfigGroup = ["Wallpaper", "dev.purrallax.transparent", "General"];'
            f'    d[i].writeConfig({js_k}, {js_v});'
            '  }'
            '}'
        )

    def _ensure_kde_watcher(self) -> None:
        if not self._is_kde_session():
            return
        watch_py = Path(__file__).resolve().parent / "purrallax_kde_watch.py"
        if not watch_py.is_file():
            return
        try:
            res = subprocess.run(
                ["pgrep", "-f", "purrallax_kde_watch.py"],
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=1.0,
            )
            if res.returncode == 0:
                return
        except (OSError, subprocess.SubprocessError):
            pass
        try:
            subprocess.Popen(
                ["python3", str(watch_py)],
                stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL, start_new_session=True,
            )
        except OSError:
            pass

    def _apply_item_kde(self, item: dict, max_h: int | None = None, on_stage=None) -> tuple[bool, str]:
        media: Path = item["media"]
        if not media.is_file():
            return False, f"File not found: {media}"
        kind = item["kind"]
        local_dir = DAEMON_CWD / "active_pack"
        local_dir.mkdir(parents=True, exist_ok=True)
        try:
            if kind == "video":
                media_arg = self._stage_worker_file(media, local_dir, None, max_h=max_h, on_stage=on_stage)
                poster_ppm, poster_png = self._video_poster_paths(media, local_dir)
                poster_arg = str(poster_ppm.relative_to(DAEMON_CWD))
                fit_val = str(self.cfg.get("fit", "Fill")).lower()
                self.cfg["kde_user_paused"] = False
                # Ensure Plasma 6 QML bridge (dev.purrallax.bridge) is active first so
                # Blood purrallax-video connects straight into DesktopView (zero QtMultimedia).
                self._set_kde_wallpaper_video(media, poster_png, fit_val, False)
                ok_d, err_d = ensure_daemon_running()
                if not ok_d:
                    return False, err_d
                send_ipc("resume")
                fps_num = "0" if self.cfg.get("fps_cap") == "Auto" else str(self.cfg.get("fps_cap", "0"))
                send_ipc(f"config fit {fit_val}")
                send_ipc(f"config fps {fps_num}")
                for ck, pk in [
                    ("pause_fullscreen", "fullscreen"),
                    ("pause_covered", "occluded"),
                    ("pause_battery", "battery"),
                    ("pause_locked", "locked"),
                ]:
                    send_ipc(f"policy {pk} {'on' if self.cfg.get(ck, True) else 'off'}")
                ok, msg = send_ipc(f"set video {media_arg} {poster_arg}")
                if not ok or msg.startswith("err"):
                    return ok, msg
            else:
                send_ipc("quit")
                bg_path = self._image_background_path(media, local_dir)
                self._set_kde_wallpaper_image(bg_path)
        except (subprocess.SubprocessError, OSError) as exc:
            return False, f"Could not prepare wallpaper: {exc}"
        self.cfg["last_media"] = str(media)
        self.cfg["last_depth"] = str(item["depth"]) if item.get("depth") else ""
        self.cfg["last_kind"] = kind
        save_config(self.cfg)
        self._push_bars_ipc()
        self._ensure_kde_watcher()
        return True, "ok"

    def _set_kde_wallpaper_image(self, image_path: Path) -> None:
        if not self._is_kde_session():
            return
        self._save_orig_kde_background()
        try:
            uri = Gio.File.new_for_path(str(image_path.resolve())).get_uri()
        except Exception:
            return
        safe_uri = json.dumps(uri)
        self._kde_eval(
            'var d = desktops();'
            'for (var i = 0; i < d.length; i++) {'
            '  d[i].wallpaperPlugin = "org.kde.image";'
            '  d[i].currentConfigGroup = ["Wallpaper", "org.kde.image", "General"];'
            f'  d[i].writeConfig("Image", {safe_uri});'
            '}'
        )

    def _push_bars_ipc(self) -> None:
        trans = bool(self.cfg.get("translucent_bars", False))
        blur = bool(self.cfg.get("dynamic_blur", False)) if trans else False
        tb = "1" if trans else "0"
        db = "1" if blur else "0"
        ok1, r1 = broadcast_ipc(f"config translucent_bars {tb}")
        ok2, r2 = broadcast_ipc(f"config dynamic_blur {db}")
        if not (ok1 and ok2 and "translucent_bars=" in r1 and "dynamic_blur=" in r2):
            self._write_bars_conf()
        if self._is_kde_session():
            self._apply_kde_bars(trans, blur)

    def _write_display_conf(self) -> None:
        CONF_DIR = CONFIG_PATH.parent
        CONF_DIR.mkdir(parents=True, exist_ok=True)
        mon_idx = int(self.cfg.get("display_idx", -1))
        (CONF_DIR / "display.conf").write_text(
            f"arrange={self._arrange_key()}\nmonitor={mon_idx}\n",
            "utf-8",
        )

    def _on_display_selected(self, dd: Gtk.DropDown, _pspec) -> None:
        idx = int(dd.get_selected())
        dlist = self._display_list()
        if idx <= 0 or idx - 1 >= len(dlist):
            self.cfg["display_idx"] = -1
            self.cfg["display_connector"] = ""
        else:
            self.cfg["display_idx"] = idx - 1
            self.cfg["display_connector"] = dlist[idx - 1]["connector"]
        save_config(self.cfg)
        self._write_display_conf()

    def _on_fit(self, val: str) -> None:
        self.cfg["fit"] = val
        save_config(self.cfg)
        if self._is_kde_session():
            self._set_kde_wallpaper_prop("FillMode", val.lower())
            self.toast(f"Fit: {val}")
            return
        ok, _ = broadcast_ipc(f"config fit {val.lower()}")
        if ok:
            self.toast(f"Fit: {val}")

    def _build_lib_card(self, it: dict, portrait: bool) -> Gtk.Widget:
        card = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8)
        card.set_valign(Gtk.Align.START)
        card.set_vexpand(False)
        card.set_halign(Gtk.Align.FILL)
        card.set_hexpand(True)
        card.set_focusable(False)
        thumb_path = get_thumb_path(it["media"], portrait=portrait)
        aspect = Gtk.AspectFrame(xalign=0.5, yalign=0.5, ratio=(0.5625 if portrait else 1.6), obey_child=False)
        aspect.set_hexpand(True)
        aspect.set_halign(Gtk.Align.FILL)
        frame = Gtk.Frame()
        frame.add_css_class("purr-thumb-frame")
        frame.set_overflow(Gtk.Overflow.HIDDEN)
        frame.set_hexpand(True)
        frame.set_vexpand(True)
        tw, th = (360, 640) if portrait else (480, 300)
        tex = load_cover_texture(thumb_path, tw, th) if (thumb_path and thumb_path.is_file()) else None
        if tex is not None:
            frame.set_child(self._make_cover_pic(tex))
        else:
            lbl = Gtk.Label(label=it["kind"].capitalize())
            lbl.add_css_class("purr-muted")
            frame.set_child(lbl)
        aspect.set_child(frame)
        card.append(aspect)

        text = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=2)
        text.set_valign(Gtk.Align.START)
        t = Gtk.Label(label=it["title"], xalign=0)
        t.set_ellipsize(Pango.EllipsizeMode.END)
        t.add_css_class("purr-item-title")
        k = Gtk.Label(label=it["kind"].capitalize(), xalign=0)
        k.add_css_class("purr-item-meta")
        text.append(t)
        text.append(k)
        card.append(text)

        motion = Gtk.EventControllerMotion.new()
        motion.connect("enter", lambda _m, _x, _y, fr=frame: fr.add_css_class("hover"))
        motion.connect("leave", lambda _m, fr=frame: fr.remove_css_class("hover"))
        card.add_controller(motion)

        click = Gtk.GestureClick.new()
        click.connect("released", lambda _g, _n, _x, _y, item=it: self.select_item(item))
        card.add_controller(click)
        card.set_cursor_from_name("pointer")

        self.tile_frames[str(it["media"])] = frame
        return card

    def refresh_library(self) -> None:
        while (ch := self.lib_sections.get_first_child()) is not None:
            self.lib_sections.remove(ch)
        self.tile_frames.clear()
        self.items = scan_library(Path(self.cfg["wallpaper_dir"]))
        n = len(self.items)
        self.lib_count.set_label(f"{n} item" + ("" if n == 1 else "s"))
        self.lib_empty.set_visible(n == 0)

        desktop_items = [it for it in self.items if not is_media_portrait(it["media"])]
        mobile_items = [it for it in self.items if is_media_portrait(it["media"])]
        show_headers = bool(desktop_items and mobile_items)

        def attach_section(title: str, group: list[dict], cols: int, portrait: bool) -> None:
            if not group:
                return
            if show_headers:
                hdr = Gtk.Label(label=title, xalign=0)
                hdr.add_css_class("purr-section-title")
                self.lib_sections.append(hdr)
            grid = Gtk.Grid()
            grid.set_row_spacing(18)
            grid.set_column_spacing(16)
            grid.set_column_homogeneous(True)
            grid.set_row_homogeneous(False)
            grid.set_hexpand(True)
            grid.set_valign(Gtk.Align.START)
            grid.set_halign(Gtk.Align.FILL)
            for idx, it in enumerate(group):
                card = self._build_lib_card(it, portrait)
                self._reveal_card(card, idx)
                grid.attach(card, idx % cols, idx // cols, 1, 1)
            self.lib_sections.append(grid)

        attach_section("Desktop", desktop_items, 3, False)
        attach_section("Mobile", mobile_items, 5, True)

        if self.items and not self.selected:
            self.select_item(self.items[0])

    def _on_preview_frame(self, gen: int, tex: Gdk.MemoryTexture) -> None:
        if gen != self._preview_gen:
            return
        pic = getattr(self, "insp_pic", None)
        if pic is not None and pic.get_root() is not None:
            pic.set_content_fit(Gtk.ContentFit.COVER)
            pic.set_paintable(tex)

    def _stop_preview_media(self, replace_paintable: Gdk.Paintable | None = None) -> None:
        self._preview_gen = self._preview.set_target(None)
        if hasattr(self, "insp_pic") and self.insp_pic is not None and replace_paintable is not None:
            self.insp_pic.set_paintable(replace_paintable)

    def select_item(self, item: dict) -> None:
        self.selected = item
        key = str(item["media"])
        for p, fr in self.tile_frames.items():
            if p == key:
                fr.add_css_class("selected")
            else:
                fr.remove_css_class("selected")

        portrait = is_media_portrait(item["media"])
        self.insp_pic.set_content_fit(Gtk.ContentFit.CONTAIN if portrait else Gtk.ContentFit.COVER)

        # Instant cached still texture swap — zero disk stall, zero flicker, zero dancing!
        cache_key = f"{key}:{'p' if portrait else 'l'}"
        tex = self._insp_tex_cache.get(cache_key)
        if tex is None:
            thumb = get_thumb_path(item["media"], portrait=portrait)
            if thumb:
                tex = load_contain_texture(thumb, 260, 152) if portrait else load_cover_texture(thumb, 260, 152)
            if tex is not None:
                self._insp_tex_cache[cache_key] = tex
        self._stop_preview_media(tex)

        self.insp_title.set_label(item["title"])
        self.insp_kind.set_label(item["kind"].capitalize())
        if hasattr(self, "remove_btn"):
            self.remove_btn.set_sensitive(True)
        is_parallax = item["kind"] == "parallax"
        self.depth_scale.set_visible(is_parallax)
        self.speed_scale.set_visible(is_parallax)
        self.parallax_note.set_visible(not is_parallax)

        # Live 30 fps streaming preview (matches Windows studio_preview.cpp).
        if item["kind"] == "video":
            self._preview_gen = self._preview.set_target(item["media"], portrait)
        self._sync_apply_btn()

    def _is_x11_session(self) -> bool:
        st = os.environ.get("XDG_SESSION_TYPE", "").strip().lower()
        if st == "x11":
            return True
        if not os.environ.get("WAYLAND_DISPLAY") and os.environ.get("DISPLAY"):
            return True
        return False

    def _x11_pid_path(self) -> Path:
        return DAEMON_CWD / "x11.pid"

    def _read_x11_pid(self) -> int | None:
        pf = self._x11_pid_path()
        try:
            pid = int(pf.read_text("utf-8").strip())
            os.kill(pid, 0)
            return pid
        except (OSError, ValueError):
            return None

    def _stop_x11_host(self) -> None:
        pid = self._read_x11_pid()
        if pid is not None:
            try:
                os.kill(pid, signal.SIGTERM)
            except OSError:
                pass
        try:
            self._x11_pid_path().unlink(missing_ok=True)
        except OSError:
            pass

    def _apply_item_x11(self, item: dict, max_h: int | None = None, on_stage=None) -> tuple[bool, str]:
        x11_bin = BIN_DIR / "purrallax-x11"
        if not x11_bin.is_file():
            return False, "purrallax-x11 binary not found (rebuild Linux package)"
        media: Path = item["media"]
        if not media.is_file():
            return False, f"File not found: {media}"
        kind = item["kind"]
        local_dir = DAEMON_CWD / "active_pack"
        local_dir.mkdir(parents=True, exist_ok=True)
        play_path = self._maybe_downscale_1080p(media, local_dir, max_h=max_h, on_stage=on_stage) if kind == "video" else media
        fps_num = "0" if self.cfg.get("fps_cap") == "Auto" else str(self.cfg.get("fps_cap", "0"))
        fit_val = str(self.cfg.get("fit", "Fill")).lower()
        disp_idx = int(self.cfg.get("display_idx", -1))
        arr = self._arrange_key()
        self._stop_x11_host()
        try:
            proc = subprocess.Popen(
                [str(x11_bin), str(play_path),
                 "--fit", fit_val, "--fps", fps_num,
                 "--display", str(disp_idx), "--arrange", arr],
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                start_new_session=True,
            )
            self._x11_pid_path().write_text(str(proc.pid), "utf-8")
            self.cfg["last_media"] = str(media)
            self.cfg["last_depth"] = str(item["depth"]) if item.get("depth") else ""
            self.cfg["last_kind"] = kind
            save_config(self.cfg)
            return True, "ok"
        except OSError as exc:
            return False, f"Failed to launch purrallax-x11: {exc}"

    def _gnome_anchor_state(self) -> str:
        """Returns 'active', 'disabled', 'error', 'needs_relogin', 'missing', or 'not_gnome'."""
        if self._is_x11_session():
            return "not_gnome"
        if "gnome" not in os.environ.get("XDG_CURRENT_DESKTOP", "").lower():
            return "not_gnome"
        if os.environ.get("PURR_ALLOW_UNANCHORED") == "1":
            return "active"
        try:
            out = subprocess.run(
                ["gnome-extensions", "info", "purrallax-anchor@purrallax.local"],
                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, timeout=1.5,
            ).stdout
            if ("State: ENABLED" in out) or ("State: ACTIVE" in out):
                return "active"
            if "State: ERROR" in out:
                return "error"
            if "Enabled: Yes" in out:
                return "needs_relogin"
            if "purrallax-anchor@purrallax.local" in out:
                return "disabled"
            return "missing"
        except (subprocess.SubprocessError, OSError):
            return "missing"

    def _gnome_anchor_active(self) -> bool:
        return self._gnome_anchor_state() in ("active", "not_gnome")

    def _show_gnome_anchor_dialog(self, state: str) -> None:
        if state == "disabled":
            dlg = Adw.AlertDialog(
                heading="Enable desktop background",
                body="Enable the bundled Purrallax GNOME extension to render wallpapers behind desktop icons.",
            )
            dlg.add_response("close", "Cancel")
            dlg.add_response("action", "Enable")
            dlg.set_response_appearance("action", Adw.ResponseAppearance.SUGGESTED)
            dlg.set_default_response("action")

            def on_resp(_d: Adw.AlertDialog, resp: str) -> None:
                if resp == "action":
                    subprocess.run(
                        ["gnome-extensions", "enable", "purrallax-anchor@purrallax.local"],
                        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                    )
                    self.toast("Extension enabled")
        elif state == "error":
            dlg = Adw.AlertDialog(
                heading="Desktop extension failed to load",
                body=(
                    "The Purrallax GNOME extension is enabled but reported an error. "
                    "Install the latest update and log out and back in once to reload it."
                ),
            )
            dlg.add_response("close", "OK")
            dlg.set_default_response("close")

            def on_resp(_d: Adw.AlertDialog, _resp: str) -> None:
                pass
        else:
            dlg = Adw.AlertDialog(
                heading="Finish one-time GNOME setup",
                body=(
                    "Purrallax's GNOME background extension is installed. "
                    "Log out and back in once so GNOME Wayland loads it — after that, "
                    "wallpapers run behind your desktop icons automatically."
                ),
            )
            dlg.add_response("close", "Later")
            dlg.add_response("action", "Log out now")
            dlg.set_response_appearance("action", Adw.ResponseAppearance.SUGGESTED)
            dlg.set_default_response("action")

            def on_resp(_d: Adw.AlertDialog, resp: str) -> None:
                if resp == "action":
                    subprocess.Popen(["gnome-session-quit", "--logout"])

        dlg.connect("response", on_resp)
        dlg.present(self.win)

    def on_toggle_pause(self, _btn: Gtk.Button) -> None:
        if self._is_x11_session():
            pid = self._read_x11_pid()
            if pid is None:
                self.toast("Apply a wallpaper first")
                return
            try:
                os.kill(pid, signal.SIGUSR1)
                self.paused = not self.paused
                self.pause_btn.set_label("Resume" if self.paused else "Pause")
                self.toast("Wallpaper paused" if self.paused else "Wallpaper resumed")
            except OSError as exc:
                self.toast(str(exc))
            return
        ok_d, err_d = ensure_daemon_running()
        if not ok_d:
            self.toast(err_d)
            return
        self.paused = not self.paused
        cmd = "pause" if self.paused else "resume"
        self._write_display_conf()
        ok, msg = send_ipc(cmd)
        if ok:
            self.pause_btn.set_label("Resume" if self.paused else "Pause")
            self.toast("Wallpaper paused" if self.paused else "Wallpaper resumed")
        else:
            self.paused = not self.paused
            self.toast(msg)

    def _max_monitor_height(self) -> int:
        dpy = Gdk.Display.get_default()
        best = 0
        if dpy:
            mons = dpy.get_monitors()
            for i in range(mons.get_n_items()):
                g = mons.get_item(i).get_geometry()
                if g.height > best:
                    best = g.height
        return best

    def _maybe_downscale_1080p(self, src: Path, local_dir: Path, max_h: int | None = None, on_stage=None) -> Path:
        if not self.cfg.get("downscale_1080p", False):
            return src
        mh = self._max_monitor_height() if max_h is None else int(max_h)
        if mh <= 0 or mh > 1200:
            return src
        try:
            probe = subprocess.run(
                ["ffprobe", "-v", "error", "-select_streams", "v:0",
                 "-show_entries", "stream=width", "-of", "csv=p=0", str(src)],
                capture_output=True, text=True, timeout=5,
            )
            vw = int(probe.stdout.strip()) if probe.returncode == 0 and probe.stdout.strip().isdigit() else 0
        except (subprocess.SubprocessError, OSError, ValueError):
            vw = 0
        if vw <= 2000:
            return src
        safe_stem = re.sub(r"[^A-Za-z0-9._-]+", "_", src.stem).strip("._") or "media"
        tag = hashlib.sha256(str(src.resolve()).encode()).hexdigest()[:8]
        out = local_dir / f"{safe_stem}_{tag}_1080p_v3.mp4"
        if out.is_file() and out.stat().st_mtime_ns >= src.stat().st_mtime_ns:
            return out
        if on_stage is not None:
            on_stage("Optimizing…")
        tmp = out.with_name(out.name + ".tmp.mp4")
        drm = StreamingVideoPreview._probe_drm_node()
        # Prefer hardware VA-API encode on Intel/AMD iGPU (fast, low CPU, UI stays smooth).
        cmds = []
        if drm:
            cmds.append([
                "ffmpeg", "-y", "-loglevel", "error",
                "-hwaccel", "vaapi", "-hwaccel_device", drm, "-hwaccel_output_format", "vaapi",
                "-i", str(src),
                "-vf", "scale_vaapi=w=1920:h=-2:format=nv12",
                "-c:v", "h264_vaapi", "-qp", "23", "-bf", "0", "-an", str(tmp),
            ])
        cmds.append([
            "ffmpeg", "-y", "-loglevel", "error", "-i", str(src),
            "-vf", "scale='min(1920,iw)':-2", "-c:v", "libx264",
            "-preset", "veryfast", "-threads", "2", "-crf", "21",
            "-bf", "0", "-refs", "1", "-pix_fmt", "yuv420p", "-an", str(tmp),
        ])
        for cmd in cmds:
            try:
                subprocess.run(cmd, timeout=180, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                if tmp.is_file() and tmp.stat().st_size > 0:
                    tmp.replace(out)
                    if on_stage is not None:
                        on_stage("Applying…")
                    return out
            except (subprocess.SubprocessError, OSError):
                tmp.unlink(missing_ok=True)
        return src

    def _stage_worker_file(self, src: Path, local_dir: Path, target_ext: str | None, max_h: int | None = None, on_stage=None) -> str:
        """Return a daemon-cwd-relative path for src, copying or converting to PPM/PGM as needed."""
        src_ext = src.suffix.lower()
        if target_ext is None and src_ext in VIDEO_EXTS:
            src = self._maybe_downscale_1080p(src, local_dir, max_h=max_h, on_stage=on_stage)
            src_ext = src.suffix.lower()
        want_ext = target_ext or src_ext
        safe_stem = re.sub(r"[^A-Za-z0-9._-]+", "_", src.stem).strip("._") or "media"
        path_tag = hashlib.sha256(str(src.resolve()).encode()).hexdigest()[:8]
        dst_name = f"{safe_stem}_{path_tag}{want_ext}"
        dst = local_dir / dst_name
        if src_ext == want_ext:
            try:
                rel = str(src.resolve().relative_to(DAEMON_CWD.resolve()))
                if not any(ch.isspace() for ch in rel):
                    return rel
            except ValueError:
                pass
        if target_ext in (".ppm", ".pgm") and src_ext != target_ext:
            if not dst.is_file() or dst.stat().st_mtime_ns < src.stat().st_mtime_ns:
                pix = "rgb24" if target_ext == ".ppm" else "gray"
                subprocess.run(
                    ["ffmpeg", "-y", "-loglevel", "error", "-i", str(src),
                     "-frames:v", "1", "-pix_fmt", pix, str(dst)],
                    timeout=20, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                )
            if not dst.is_file():
                raise OSError(f"could not convert {src.name}")
        else:
            if (not dst.is_file() or dst.stat().st_size != src.stat().st_size
                    or dst.stat().st_mtime_ns < src.stat().st_mtime_ns):
                tmp = dst.with_name(dst.name + ".tmp")
                shutil.copy2(src, tmp)
                tmp.replace(dst)
        return str(dst.relative_to(DAEMON_CWD))

    def _gsettings_get(self, schema: str, key: str) -> str | None:
        try:
            res = subprocess.run(["gsettings", "get", schema, key],
                                 capture_output=True, text=True, timeout=5)
            if res.returncode == 0:
                return res.stdout.strip()
        except (OSError, subprocess.SubprocessError):
            pass
        return None

    def _gsettings_set(self, schema: str, key: str, value: str) -> None:
        try:
            subprocess.run(["gsettings", "set", schema, key, value], timeout=5,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        except (OSError, subprocess.SubprocessError):
            pass

    def _save_original_background(self) -> None:
        if "orig_background" in self.cfg:
            return
        orig = {}
        for schema, key in (
            ("org.gnome.desktop.background", "picture-uri"),
            ("org.gnome.desktop.background", "picture-uri-dark"),
            ("org.gnome.desktop.screensaver", "picture-uri"),
        ):
            val = self._gsettings_get(schema, key)
            if val is not None:
                orig[f"{schema}|{key}"] = val
        if orig:
            self.cfg["orig_background"] = orig
            save_config(self.cfg)

    def _restore_original_background(self) -> None:
        if self._is_kde_session():
            orig_k = self.cfg.get("orig_kde_wallpaper")
            if isinstance(orig_k, dict) and orig_k.get("plugin"):
                pl = json.dumps(orig_k["plugin"])
                im = json.dumps(orig_k.get("image", ""))
                self._kde_eval(
                    'var d = desktops();'
                    'for (var i = 0; i < d.length; i++) {'
                    f'  d[i].wallpaperPlugin = {pl};'
                    f'  d[i].currentConfigGroup = ["Wallpaper", {pl}, "General"];'
                    f'  d[i].writeConfig("Image", {im});'
                    '}'
                )
            return
        orig = self.cfg.get("orig_background")
        if not isinstance(orig, dict) or not orig:
            return
        for k, val in orig.items():
            try:
                schema, key = k.split("|", 1)
            except ValueError:
                continue
            self._gsettings_set(schema, key, val)

    def _set_gnome_background(self, image_path: Path) -> None:
        if self._is_kde_session():
            self._set_kde_wallpaper_image(image_path)
            return
        try:
            uri = Gio.File.new_for_path(str(image_path.resolve())).get_uri()
        except Exception:
            return
        self._save_original_background()
        for schema, key in (
            ("org.gnome.desktop.background", "picture-uri"),
            ("org.gnome.desktop.background", "picture-uri-dark"),
            ("org.gnome.desktop.screensaver", "picture-uri"),
        ):
            self._gsettings_set(schema, key, uri)
        opt = "spanned" if (self._arrange_key() == "span" and int(self.cfg.get("display_idx", -1)) < 0) else "zoom"
        self._gsettings_set("org.gnome.desktop.background", "picture-options", opt)
        self._gsettings_set("org.gnome.desktop.screensaver", "picture-options", opt)

    def _video_poster_paths(self, src: Path, local_dir: Path) -> tuple[Path, Path]:
        safe_stem = re.sub(r"[^A-Za-z0-9._-]+", "_", src.stem).strip("._") or "media"
        tag = hashlib.sha256(str(src.resolve()).encode()).hexdigest()[:8]
        ppm = local_dir / f"{safe_stem}_{tag}_poster_f0.ppm"
        png = local_dir / f"{safe_stem}_{tag}_poster_f0.png"
        src_mtime = src.stat().st_mtime_ns if src.exists() else 0
        if (ppm.is_file() and png.is_file()
                and ppm.stat().st_mtime_ns >= src_mtime
                and png.stat().st_mtime_ns >= src_mtime):
            return ppm, png
        try:
            ppm.unlink(missing_ok=True)
            png.unlink(missing_ok=True)
            (local_dir / f"{safe_stem}_{tag}_poster.ppm").unlink(missing_ok=True)
            (local_dir / f"{safe_stem}_{tag}_poster.png").unlink(missing_ok=True)
        except OSError:
            pass
        ok = False
        # Extract frame 0 so the static fallback matches the exact frame where playback starts/resumes.
        for seek in ("0", "0.5", "1"):
            cmd = ["ffmpeg", "-y", "-loglevel", "error"]
            if seek != "0":
                cmd += ["-ss", seek]
            cmd += ["-i", str(src), "-frames:v", "1",
                    "-vf", "scale=1920:1080:force_original_aspect_ratio=decrease"]
            try:
                subprocess.run(cmd + ["-pix_fmt", "rgb24", str(ppm)], timeout=40, check=True,
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                subprocess.run(cmd + [str(png)], timeout=40, check=True,
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                if (ppm.is_file() and png.is_file()
                        and ppm.stat().st_size > 0 and png.stat().st_size > 0):
                    ok = True
                    break
            except (subprocess.SubprocessError, OSError):
                continue
        if not ok:
            raise OSError(f"could not extract a frame from {src.name}")
        return ppm, png

    def _image_background_path(self, src: Path, local_dir: Path) -> Path:
        if src.suffix.lower() in {".png", ".jpg", ".jpeg"}:
            return src.resolve()
        safe_stem = re.sub(r"[^A-Za-z0-9._-]+", "_", src.stem).strip("._") or "media"
        tag = hashlib.sha256(str(src.resolve()).encode()).hexdigest()[:8]
        dst = local_dir / f"{safe_stem}_{tag}_bg.png"
        src_mtime = src.stat().st_mtime_ns if src.exists() else 0
        if not dst.is_file() or dst.stat().st_mtime_ns < src_mtime:
            try:
                subprocess.run(
                    ["ffmpeg", "-y", "-loglevel", "error", "-i", str(src),
                     "-frames:v", "1", str(dst)],
                    timeout=20, check=True,
                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                )
            except (subprocess.SubprocessError, OSError):
                return src.resolve()
        return dst

    def _refresh_static_fallback(self) -> None:
        lm = self.cfg.get("last_media", "")
        if not lm:
            return
        src = Path(lm)
        if not src.is_file():
            return
        local_dir = DAEMON_CWD / "active_pack"
        local_dir.mkdir(parents=True, exist_ok=True)
        try:
            if self.cfg.get("last_kind") == "video" or src.suffix.lower() in VIDEO_EXTS:
                _, bg = self._video_poster_paths(src, local_dir)
            else:
                bg = self._image_background_path(src, local_dir)
            if bg.is_file():
                self._set_gnome_background(bg)
        except (subprocess.SubprocessError, OSError):
            pass

    def _monitor_geometries(self) -> list[tuple[int, int, int, int]]:
        out: list[tuple[int, int, int, int]] = []
        disp = Gdk.Display.get_default()
        if disp is not None:
            mons = disp.get_monitors()
            for i in range(mons.get_n_items()):
                g = mons.get_item(i).get_geometry()
                if g.width > 0 and g.height > 0:
                    out.append((int(g.x), int(g.y), int(g.width), int(g.height)))
        return out

    def _fit_blit_pixbuf(self, dst: GdkPixbuf.Pixbuf, src_path: Path, x: int, y: int, w: int, h: int) -> None:
        try:
            src = GdkPixbuf.Pixbuf.new_from_file(str(src_path))
        except Exception:
            return
        sw, sh = src.get_width(), src.get_height()
        if sw <= 0 or sh <= 0 or w <= 0 or h <= 0:
            return
        fit_key = str(self.cfg.get("fit", "Fill")).lower()
        if fit_key == "center":
            scale = 1.0
        elif fit_key == "fit":
            scale = min(w / sw, h / sh)
        else:
            scale = max(w / sw, h / sh)
        nw = max(1, int(round(sw * scale)))
        nh = max(1, int(round(sh * scale)))
        scaled = src.scale_simple(nw, nh, GdkPixbuf.InterpType.BILINEAR)
        if scaled is None:
            return
        # Center-crop/place strictly inside (x, y, w, h)
        crop_x = max(0, (nw - w) // 2)
        crop_y = max(0, (nh - h) // 2)
        copy_w = min(w, nw - crop_x)
        copy_h = min(h, nh - crop_y)
        dst_x = x + max(0, (w - copy_w) // 2)
        dst_y = y + max(0, (h - copy_h) // 2)
        scaled.copy_area(crop_x, crop_y, copy_w, copy_h, dst, dst_x, dst_y)

    def _apply_multi_static_bg(self) -> None:
        """Composite a single spanned PNG placing each connector's own poster/image at its exact rect."""
        if not self.cfg.get("static_fallback", True) or self._is_kde_session():
            return
        assigns = self.cfg.get("display_assignments") or {}
        if not isinstance(assigns, dict) or not assigns:
            return
        dlist = self._display_list()
        if len(dlist) < 2:
            k0 = next(iter(assigns.keys()))
            bp = Path(assigns[k0].get("bg", ""))
            if bp.is_file():
                self._set_gnome_background(bp)
            return
        min_x = min(d["x"] for d in dlist)
        min_y = min(d["y"] for d in dlist)
        max_x = max(d["x"] + d["w"] for d in dlist)
        max_y = max(d["y"] + d["h"] for d in dlist)
        cw = max(1, max_x - min_x)
        ch = max(1, max_y - min_y)
        canvas = GdkPixbuf.Pixbuf.new(GdkPixbuf.Colorspace.RGB, False, 8, cw, ch)
        canvas.fill(0x000000FF)
        fallback_bg = ""
        for v in assigns.values():
            if v.get("bg") and Path(v["bg"]).is_file():
                fallback_bg = v["bg"]
                break
        if not fallback_bg and self.cfg.get("last_media"):
            try:
                lm = Path(self.cfg["last_media"])
                ld = DAEMON_CWD / "active_pack"
                if lm.is_file():
                    if lm.suffix.lower() in VIDEO_EXTS:
                        _, ppng = self._video_poster_paths(lm, ld)
                        fallback_bg = str(ppng)
                    else:
                        fallback_bg = str(self._image_background_path(lm, ld))
            except Exception:
                pass
        for i, d in enumerate(dlist):
            entry = assigns.get(d["connector"]) or assigns.get(str(i)) or {}
            bp = entry.get("bg") or fallback_bg
            if bp and Path(bp).is_file():
                self._fit_blit_pixbuf(canvas, Path(bp), d["x"] - min_x, d["y"] - min_y, d["w"], d["h"])
        out_path = DAEMON_CWD / "active_pack" / "multi_static.png"
        out_path.parent.mkdir(parents=True, exist_ok=True)
        try:
            canvas.savev(str(out_path), "png", [], [])
            uri = Gio.File.new_for_path(str(out_path.resolve())).get_uri()
        except Exception:
            return
        self._save_original_background()
        for schema, key in (
            ("org.gnome.desktop.background", "picture-uri"),
            ("org.gnome.desktop.background", "picture-uri-dark"),
            ("org.gnome.desktop.screensaver", "picture-uri"),
        ):
            self._gsettings_set(schema, key, uri)
        self._gsettings_set("org.gnome.desktop.background", "picture-options", "spanned")
        self._gsettings_set("org.gnome.desktop.screensaver", "picture-options", "spanned")

    def _apply_to_daemon(self, target: int | str, item: dict, max_h: int | None = None, on_stage=None) -> tuple[bool, str, Path | None]:
        ok_d, err_d = ensure_daemon_running(target)
        if not ok_d:
            return False, err_d, None
        send_ipc("resume", target)
        media: Path = item["media"]
        kind = item["kind"]
        local_dir = DAEMON_CWD / "active_pack"
        local_dir.mkdir(parents=True, exist_ok=True)
        bg_path: Path | None = None
        try:
            if kind == "video":
                media_arg = self._stage_worker_file(media, local_dir, None, max_h=max_h, on_stage=on_stage)
                depth_arg = ""
                poster_ppm, poster_png = self._video_poster_paths(media, local_dir)
                poster_arg = str(poster_ppm.relative_to(DAEMON_CWD))
                bg_path = poster_png
            else:
                media_arg = self._stage_worker_file(media, local_dir, ".ppm", max_h=max_h, on_stage=on_stage)
                depth = item.get("depth")
                depth_arg = self._stage_worker_file(depth, local_dir, ".pgm", max_h=max_h, on_stage=on_stage) if depth else ""
                poster_arg = ""
                bg_path = self._image_background_path(media, local_dir)
        except (subprocess.SubprocessError, OSError) as exc:
            return False, f"Could not prepare wallpaper: {exc}", None

        if kind == "video":
            cmd = f"set video {media_arg} {poster_arg}"
        elif kind == "parallax" and depth_arg:
            cmd = f"set parallax {media_arg} {depth_arg}"
        else:
            kind = "static"
            cmd = f"set static {media_arg}"

        fps_num = "0" if self.cfg.get("fps_cap") == "Auto" else str(self.cfg.get("fps_cap", "0"))
        send_ipc(f"config depth {int(self.cfg.get('depth', 45))}", target)
        send_ipc(f"config speed {int(self.cfg.get('speed', 30))}", target)
        send_ipc(f"config fit {str(self.cfg.get('fit', 'Fill')).lower()}", target)
        send_ipc(f"config fps {fps_num}", target)
        for ck, pk in [
            ("pause_fullscreen", "fullscreen"),
            ("pause_covered", "occluded"),
            ("pause_battery", "battery"),
            ("pause_locked", "locked"),
        ]:
            send_ipc(f"policy {pk} {'on' if self.cfg.get(ck, True) else 'off'}", target)
        send_ipc(f"config translucent_bars {'1' if self.cfg.get('translucent_bars', False) else '0'}", target)
        send_ipc(f"config dynamic_blur {'1' if (self.cfg.get('translucent_bars', False) and self.cfg.get('dynamic_blur', False)) else '0'}", target)
        ok, msg = send_ipc(cmd, target)
        return ok, msg, bg_path

    def _apply_item_headless(self, item: dict, max_h: int | None = None, on_stage=None, target_mon: int | str | None = None) -> tuple[bool, str]:
        if self._is_kde_session():
            return self._apply_item_kde(item, max_h=max_h, on_stage=on_stage)
        if self._is_x11_session():
            return self._apply_item_x11(item, max_h=max_h, on_stage=on_stage)
        target: int | str
        if target_mon is not None:
            target = target_mon
        else:
            conn = str(self.cfg.get("display_connector") or "").strip()
            target = conn if conn else -1
        self._write_display_conf()

        if (isinstance(target, str) and target) or (isinstance(target, int) and target >= 0):
            # Independent per-monitor mode keyed by exact connector name (e.g. eDP-1, HDMI-1).
            assigns = dict(self.cfg.get("display_assignments") or {})
            dlist = self._display_list()
            tkey = str(target)

            # Migrate any legacy numeric sockets (purrallax-m0.sock / purrallax-m1.sock)
            # cleanly onto connector-named sockets without losing the other display's wallpaper.
            for legacy_i in range(len(dlist)):
                if os.path.exists(daemon_socket_path(legacy_i)):
                    ok_l, st_l = send_ipc("status", legacy_i)
                    leg_conn = dlist[legacy_i]["connector"]
                    if ok_l and "media=" in st_l and leg_conn != tkey and leg_conn not in assigns:
                        rel_m = st_l.split("media=", 1)[1].split(" ", 1)[0].strip()
                        cand_p = (DAEMON_CWD / rel_m) if rel_m else None
                        if cand_p and cand_p.is_file():
                            lk = "video" if cand_p.suffix.lower() in VIDEO_EXTS else "static"
                            _stop_daemon(legacy_i)
                            ok_m, _mm, bg_m = self._apply_to_daemon(
                                leg_conn, {"media": cand_p, "depth": None, "kind": lk}, max_h=max_h
                            )
                            if ok_m:
                                assigns[leg_conn] = {
                                    "media": str(cand_p),
                                    "depth": "",
                                    "kind": lk,
                                    "bg": str(bg_m) if bg_m else "",
                                }
                            continue
                    _stop_daemon(legacy_i)

            # Preserve legacy numeric assignment mapped to its connector if not already migrated.
            for k in list(assigns.keys()):
                if k.isdigit():
                    ki = int(k)
                    old_entry = assigns.pop(k, None)
                    if isinstance(old_entry, dict) and 0 <= ki < len(dlist):
                        c_name = dlist[ki]["connector"]
                        if c_name not in assigns and c_name != tkey:
                            assigns[c_name] = old_entry

            # If migrating from shared "All Displays" mode, keep the old wallpaper alive on other displays.
            if os.path.exists(daemon_socket_path(-1)):
                prev_m = self.cfg.get("last_media", "")
                prev_d = self.cfg.get("last_depth", "")
                prev_k = self.cfg.get("last_kind", "video")
                _stop_daemon(-1)
                if prev_m and Path(prev_m).is_file():
                    for d in dlist:
                        dc = d["connector"]
                        if dc == tkey or dc in assigns:
                            continue
                        prev_item = {
                            "media": Path(prev_m),
                            "depth": Path(prev_d) if prev_d and Path(prev_d).is_file() else None,
                            "kind": prev_k,
                        }
                        ok_o, _m_o, bg_o = self._apply_to_daemon(dc, prev_item, max_h=max_h)
                        if ok_o:
                            assigns[dc] = {
                                "media": prev_m,
                                "depth": prev_d,
                                "kind": prev_k,
                                "bg": str(bg_o) if bg_o else "",
                            }
            ok, msg, bg_path = self._apply_to_daemon(target, item, max_h=max_h, on_stage=on_stage)
            if ok and not msg.startswith("err"):
                assigns[tkey] = {
                    "media": str(item["media"]),
                    "depth": str(item["depth"]) if item.get("depth") else "",
                    "kind": item["kind"],
                    "bg": str(bg_path) if bg_path else "",
                }
                self.cfg["display_assignments"] = assigns
                self.cfg["last_media"] = str(item["media"])
                self.cfg["last_depth"] = str(item["depth"]) if item.get("depth") else ""
                self.cfg["last_kind"] = item["kind"]
                save_config(self.cfg)
                self._apply_multi_static_bg()
            return ok, msg

        # "All Displays" mode: stop any per-monitor daemons and run the single shared daemon.
        for active_t in _active_daemon_indices():
            if active_t != -1:
                _stop_daemon(active_t)
        self.cfg["display_assignments"] = {}
        ok, msg, bg_path = self._apply_to_daemon(-1, item, max_h=max_h, on_stage=on_stage)
        if ok and not msg.startswith("err"):
            self.cfg["last_media"] = str(item["media"])
            self.cfg["last_depth"] = str(item["depth"]) if item.get("depth") else ""
            self.cfg["last_kind"] = item["kind"]
            save_config(self.cfg)
            if (self.cfg.get("static_fallback", True)
                    and bg_path is not None and bg_path.is_file()):
                self._set_gnome_background(bg_path)
        return ok, msg

    def on_apply_selected(self, _btn: Gtk.Button) -> None:
        if not self.selected:
            self.toast("Select a wallpaper first")
            return
        if self._busy_1080p:
            return
        item = dict(self.selected)
        title = item["title"]
        self._busy_1080p = True
        self._apply_busy_label = "Applying…"
        sw = self._switches.get("downscale_1080p")
        if sw is not None:
            sw.set_sensitive(False)
        self._set_busy_status(True, f"Applying {title}…")
        self._sync_apply_btn()
        max_h = self._max_monitor_height()
        started_at = time.monotonic()

        def on_stage(stage_text: str) -> None:
            def upd() -> bool:
                if self._busy_1080p:
                    self._apply_busy_label = stage_text
                    pill_msg = f"Optimizing {title} to 1080p…" if "Optimizing" in stage_text else f"Applying {title}…"
                    self._set_busy_status(True, pill_msg)
                    self._sync_apply_btn()
                return False
            GLib.idle_add(upd)

        def worker() -> None:
            anchor_state = self._gnome_anchor_state()
            if anchor_state not in ("active", "not_gnome"):
                def show_dlg() -> bool:
                    self._busy_1080p = False
                    if sw is not None:
                        sw.set_sensitive(True)
                    self._set_busy_status(False)
                    self._sync_apply_btn()
                    self._show_gnome_anchor_dialog(anchor_state)
                    return False
                GLib.idle_add(show_dlg)
                return
            ok, msg = self._apply_item_headless(item, max_h=max_h, on_stage=on_stage)
            # Ensure the animated logo state is visibly perceivable even on instant cached applies.
            rem = 0.28 - (time.monotonic() - started_at)
            if rem > 0:
                time.sleep(rem)

            def finish() -> bool:
                self._busy_1080p = False
                if sw is not None:
                    sw.set_sensitive(True)
                self._set_busy_status(False)
                if ok and not msg.startswith("err"):
                    self.paused = False
                    self.pause_btn.set_label("Pause")
                    self.toast(f"Applied {title}")
                else:
                    self.toast(msg)
                self._sync_apply_btn()
                return False

            GLib.idle_add(finish)

        threading.Thread(target=worker, daemon=True).start()

    def on_remove_selected(self, _btn: Gtk.Button) -> None:
        if not self.selected:
            return
        item = self.selected
        dlg = Adw.AlertDialog(
            heading=f"Remove \"{item['title']}\"?",
            body="This deletes the wallpaper file from your library folder on disk.",
        )
        dlg.add_response("cancel", "Cancel")
        dlg.add_response("remove", "Remove")
        dlg.set_response_appearance("remove", Adw.ResponseAppearance.DESTRUCTIVE)
        dlg.set_default_response("cancel")

        def on_resp(_d: Adw.AlertDialog, resp: str) -> None:
            if resp != "remove":
                return
            self._stop_preview_media()
            media: Path = item["media"]
            try:
                if self.cfg.get("last_media") == str(media):
                    send_ipc("pause")
                    self.cfg["last_media"] = ""
                    self.cfg["last_depth"] = ""
                    save_config(self.cfg)
                media.unlink(missing_ok=True)
                depth = item.get("depth")
                if depth is not None:
                    Path(depth).unlink(missing_ok=True)
                self.selected = None
                self.insp_title.set_label("Select a wallpaper")
                self.insp_kind.set_label("")
                self._sync_apply_btn()
                self.remove_btn.set_sensitive(False)
                self.refresh_library()
                if self._comm_items_raw:
                    self._apply_community_view()
                self.toast(f"Removed {item['title']}")
            except OSError as exc:
                self.toast(f"Could not remove: {exc}")

        dlg.connect("response", on_resp)
        dlg.present(self.win)

    def _is_comm_downloaded(self, item: dict) -> bool:
        fname = item.get("media_filename") or ""
        if not fname:
            return False
        root = Path(self.cfg["wallpaper_dir"])
        return (root / "community" / fname).is_file() or (root / fname).is_file()

    def on_add_local(self, _btn: Gtk.Button) -> None:
        dlg = Gtk.FileDialog(title="Add wallpaper")

        def done(d: Gtk.FileDialog, res: Gio.AsyncResult) -> None:
            try:
                gf = d.open_finish(res)
            except GLib.Error:
                return
            src = Path(gf.get_path())
            dst = Path(self.cfg["wallpaper_dir"])
            dst.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src, dst / src.name)
            self.refresh_library()
            self.toast(f"Added {src.name}")

        dlg.open(self.win, None, done)

    def _build_community_page(self) -> Gtk.Widget:
        box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=20)
        box.set_margin_top(6)
        box.set_margin_bottom(24)
        box.set_margin_start(28)
        box.set_margin_end(28)

        hdr = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=10)
        t = Gtk.Label(label="Community", xalign=0)
        t.add_css_class("purr-page-title")
        t.set_hexpand(True)
        hdr.append(t)

        search_entry = Gtk.Entry(placeholder_text="Search wallpapers")
        search_entry.add_css_class("purr-input")
        search_entry.set_size_request(190, -1)
        search_entry.connect("changed", self._on_comm_search)
        hdr.append(search_entry)

        hdr.append(SegmentedControl(["All", "Video", "Static"], "All", self._on_comm_filter))
        hdr.append(SegmentedControl(["Compatible", "Mobile", "All sizes"], "Compatible", self._on_comm_compat))

        upload = Gtk.Button(label="Upload")
        upload.add_css_class("purr-primary")
        upload.connect("clicked", self.on_upload_community)
        hdr.append(upload)
        box.append(hdr)

        self.comm_empty = Gtk.Label(label="", xalign=0)
        self.comm_empty.add_css_class("purr-muted")
        box.append(self.comm_empty)

        self.comm_stack = Gtk.Stack()
        self.comm_stack.set_transition_type(
            Gtk.StackTransitionType.CROSSFADE if self._animations_enabled() else Gtk.StackTransitionType.NONE
        )
        self.comm_stack.set_transition_duration(160 if self._animations_enabled() else 0)
        self.comm_stack.set_vexpand(True)
        self.comm_stack.set_hexpand(True)

        loader_box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10)
        loader_box.set_halign(Gtk.Align.CENTER)
        loader_box.set_valign(Gtk.Align.CENTER)
        self.comm_loader = PurrallaxLogoLoader(size=54, animate=True)
        loader_lbl = Gtk.Label(label="Loading wallpapers…")
        loader_lbl.add_css_class("purr-muted")
        loader_box.append(self.comm_loader)
        loader_box.append(loader_lbl)
        self.comm_stack.add_named(loader_box, "loading")

        scroll = Gtk.ScrolledWindow()
        scroll.set_vexpand(True)
        scroll.set_hexpand(True)
        scroll.set_policy(Gtk.PolicyType.NEVER, Gtk.PolicyType.AUTOMATIC)
        self.comm_sections = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=20)
        self.comm_sections.set_hexpand(True)
        self.comm_sections.set_valign(Gtk.Align.START)
        scroll.set_child(self.comm_sections)
        self.comm_stack.add_named(scroll, "content")

        self.comm_stack.set_visible_child_name("content")
        box.append(self.comm_stack)
        return box

    def _on_comm_search(self, e: Gtk.Entry) -> None:
        self.community_query = e.get_text().strip()
        self._apply_community_view()

    def _on_comm_filter(self, val: str) -> None:
        self.community_filter = val.lower()
        self._apply_community_view()

    def _on_comm_compat(self, val: str) -> None:
        if val == "Compatible":
            self.community_compat = "compatible"
        elif val == "Mobile":
            self.community_compat = "mobile"
        else:
            self.community_compat = "all"
        self._apply_community_view()

    def _is_portrait_item(self, item: dict) -> bool:
        asp = item.get("aspect")
        if asp:
            return asp == "portrait"
        w, h = item.get("width") or 0, item.get("height") or 0
        return bool(w and h and h > w * 1.15)

    def _device_aspect(self) -> str:
        disp = Gdk.Display.get_default()
        if disp:
            mons = disp.get_monitors()
            if mons and mons.get_n_items() > 0:
                geo = mons.get_item(0).get_geometry()
                if geo.width > 0 and geo.height > 0:
                    ratio = geo.width / geo.height
                    if ratio >= 1.15:
                        return "landscape"
                    if ratio <= 0.87:
                        return "portrait"
                    return "square"
        return "landscape"

    def _is_compatible(self, item: dict) -> bool:
        asp = item.get("aspect")
        if not asp:
            w, h = item.get("width") or 0, item.get("height") or 0
            if w and h:
                r = w / h
                asp = "landscape" if r >= 1.15 else ("portrait" if r <= 0.87 else "square")
            else:
                return True
        dev = self._device_aspect()
        if asp == "square" or dev == "square":
            return True
        return asp == dev

    def _res_label(self, item: dict) -> str:
        w, h = item.get("width") or 0, item.get("height") or 0
        fps = item.get("fps") or 0
        parts = []
        if max(w, h) >= 3800:
            parts.append("4K")
        elif max(w, h) >= 2500:
            parts.append("1440p")
        elif max(w, h) >= 1900:
            parts.append("1080p")
        elif w and h:
            parts.append(f"{w}x{h}")
        if fps and item.get("kind") == "video":
            parts.append(f"{fps} fps")
        return " · ".join(parts)

    def _upvoted_set(self) -> set[str]:
        raw = self.cfg.get("upvoted_ids", [])
        return set(raw) if isinstance(raw, list) else set()

    def _item_votes(self, item: dict) -> int:
        base = int(item.get("upvotes") or 0)
        wid = str(item.get("id", ""))
        if self._is_github_feed(self._community_url()) and wid in self._upvoted_set():
            return base + 1
        return base

    def _on_upvote_community(self, item: dict) -> None:
        wid = str(item.get("id", ""))
        if not wid:
            return
        up = self._upvoted_set()
        adding = wid not in up
        if adding:
            up.add(wid)
        else:
            up.discard(wid)
        self.cfg["upvoted_ids"] = sorted(up)
        save_config(self.cfg)

        base = self._community_url()
        if not self._is_github_feed(base):
            delta = 1 if adding else -1
            item["upvotes"] = max(0, int(item.get("upvotes") or 0) + delta)

            def worker() -> None:
                try:
                    req = urllib.request.Request(
                        f"{base}/api/wallpapers/{wid}/upvote",
                        data=json.dumps({"delta": delta}).encode("utf-8"),
                        headers={"Content-Type": "application/json"},
                        method="POST",
                    )
                    with urllib.request.urlopen(req, timeout=5.0) as resp:
                        res = json.loads(resp.read().decode("utf-8"))
                        item["upvotes"] = int(res.get("upvotes", item["upvotes"]))
                        GLib.idle_add(self._apply_community_view)
                except Exception:
                    pass

            threading.Thread(target=worker, daemon=True).start()
        self._apply_community_view()

    def _community_url(self) -> str:
        return (os.environ.get("PURR_COMMUNITY_URL") or DEFAULT_COMMUNITY_URL).rstrip("/")

    def _is_github_feed(self, url: str) -> bool:
        return url.endswith(".json") or "raw.githubusercontent.com" in url or "cdn.jsdelivr.net" in url

    def _github_submit_url(self, feed_url: str) -> str | None:
        # raw.githubusercontent.com/<owner>/<repo>/<branch>/index.json
        p = urllib.parse.urlparse(feed_url)
        parts = [x for x in p.path.split("/") if x]
        if p.hostname == "raw.githubusercontent.com" and len(parts) >= 2:
            return f"https://github.com/{parts[0]}/{parts[1]}/issues/new?template=submit-wallpaper.yml"
        if p.hostname == "cdn.jsdelivr.net" and len(parts) >= 3 and parts[0] == "gh":
            repo = parts[2].split("@")[0]
            return f"https://github.com/{parts[1]}/{repo}/issues/new?template=submit-wallpaper.yml"
        return None

    def _make_cover_pic(self, tex: Gdk.Texture) -> Gtk.Picture:
        pic = Gtk.Picture.new_for_paintable(tex)
        pic.set_content_fit(Gtk.ContentFit.COVER)
        pic.set_can_shrink(True)
        pic.set_hexpand(True)
        pic.set_vexpand(True)
        return pic

    def _fetch_thumb_async(self, url: str, frame: Gtk.Frame, portrait: bool = False) -> None:
        if not url or (not url.startswith("https://") and not url.startswith("http://")):
            return
        tw, th = (360, 640) if portrait else (480, 300)
        ck = f"{url}:{tw}x{th}"
        cached_tex = self._comm_tex_cache.get(ck)
        if cached_tex is not None:
            frame.set_child(self._make_cover_pic(cached_tex))
            return
        THUMB_DIR.mkdir(parents=True, exist_ok=True)
        cache = THUMB_DIR / f"rem_{hashlib.sha256(url.encode()).hexdigest()[:16]}.jpg"
        if cache.is_file():
            tex = load_cover_texture(cache, tw, th)
            if tex is not None:
                self._comm_tex_cache[ck] = tex
                frame.set_child(self._make_cover_pic(tex))
                return

        def worker() -> None:
            try:
                with urllib.request.urlopen(url, timeout=8.0) as resp:
                    cache.write_bytes(resp.read())
                tex = load_cover_texture(cache, tw, th)
                if tex is not None:
                    self._comm_tex_cache[ck] = tex
                    GLib.idle_add(self._set_frame_tex, frame, tex)
            except Exception:
                pass

        threading.Thread(target=worker, daemon=True).start()

    def _set_frame_tex(self, frame: Gtk.Frame, tex: Gdk.Texture) -> bool:
        if frame.get_root() is not None:
            frame.set_child(self._make_cover_pic(tex))
        return False

    def _slice_preview_sprite(self, path: Path, count: int) -> list[Gdk.Texture]:
        if count <= 0 or not path.is_file():
            return []
        try:
            pb = GdkPixbuf.Pixbuf.new_from_file(str(path))
            tw, th = pb.get_width(), pb.get_height()
            fw = tw // count
            if fw <= 0 or th <= 0:
                return []
            fmt = Gdk.MemoryFormat.R8G8B8A8 if pb.get_has_alpha() else Gdk.MemoryFormat.R8G8B8
            out: list[Gdk.Texture] = []
            for i in range(count):
                sub = pb.new_subpixbuf(i * fw, 0, fw, th)
                out.append(Gdk.MemoryTexture.new(sub.get_width(), sub.get_height(), fmt, sub.read_pixel_bytes(), sub.get_rowstride()))
            return out
        except Exception:
            return []

    def _stop_comm_preview(self, frame: Gtk.Frame | None = None, thumb_url: str | None = None, portrait: bool = False) -> None:
        self._comm_hover_gen += 1
        if self._comm_hover_timer:
            GLib.source_remove(self._comm_hover_timer)
            self._comm_hover_timer = 0
        self._comm_hover_frames = []
        self._comm_hover_pic = None
        if frame is not None and thumb_url:
            tw, th = (360, 640) if portrait else (480, 300)
            tex = self._comm_tex_cache.get(f"{thumb_url}:{tw}x{th}")
            if tex is not None:
                frame.set_child(self._make_cover_pic(tex))

    def _play_comm_preview(self, frame: Gtk.Frame, frames: list[Gdk.Texture], gen: int) -> bool:
        if gen != self._comm_hover_gen or not frames:
            return False
        if frame.get_root() is None:
            return False
        self._comm_hover_frames = frames
        self._comm_hover_idx = 0
        pic = self._make_cover_pic(frames[0])
        self._comm_hover_pic = pic
        frame.set_child(pic)

        def step() -> bool:
            if gen != self._comm_hover_gen or not self._comm_hover_pic or not self._comm_hover_frames:
                self._comm_hover_timer = 0
                return False
            if self._comm_hover_pic.get_root() is None:
                self._comm_hover_timer = 0
                return False
            self._comm_hover_idx = (self._comm_hover_idx + 1) % len(self._comm_hover_frames)
            self._comm_hover_pic.set_paintable(self._comm_hover_frames[self._comm_hover_idx])
            return True

        self._comm_hover_timer = GLib.timeout_add(125, step)
        return False

    def _start_comm_preview(self, item: dict, frame: Gtk.Frame) -> None:
        if not self._animations_enabled():
            return
        url = item.get("preview_url")
        count = int(item.get("preview_frames") or 12)
        if not url or item.get("kind") != "video":
            return
        self._stop_comm_preview()
        gen = self._comm_hover_gen
        cached = self._comm_preview_cache.get(url)
        if cached:
            self._play_comm_preview(frame, cached, gen)
            return
        THUMB_DIR.mkdir(parents=True, exist_ok=True)
        cache = THUMB_DIR / f"prev_{hashlib.sha256(url.encode()).hexdigest()[:16]}.jpg"
        if cache.is_file():
            frames = self._slice_preview_sprite(cache, count)
            if frames:
                self._comm_preview_cache[url] = frames
                self._play_comm_preview(frame, frames, gen)
                return

        def worker() -> None:
            try:
                with urllib.request.urlopen(url, timeout=8.0) as resp:
                    cache.write_bytes(resp.read())
                frames = self._slice_preview_sprite(cache, count)
                if frames:
                    self._comm_preview_cache[url] = frames
                    GLib.idle_add(self._play_comm_preview, frame, frames, gen)
            except Exception:
                pass

        threading.Thread(target=worker, daemon=True).start()

    def refresh_community(self) -> None:
        base = self._community_url()
        is_feed = self._is_github_feed(base)
        url = base if is_feed else f"{base}/api/wallpapers"
        if hasattr(self, "comm_stack") and not self._comm_items_raw:
            self.comm_empty.set_label("")
            self.comm_loader.start()
            self.comm_stack.set_visible_child_name("loading")

        def worker() -> None:
            try:
                with urllib.request.urlopen(url, timeout=5.0) as resp:
                    data = json.loads(resp.read().decode("utf-8"))
                items = data.get("wallpapers", [])
                GLib.idle_add(self._set_community_items, items, None)
            except Exception:
                GLib.idle_add(self._set_community_items, [], f"Community feed unreachable ({base})")

        threading.Thread(target=worker, daemon=True).start()

    def _set_community_items(self, items: list[dict], err: str | None) -> bool:
        if hasattr(self, "comm_loader"):
            self.comm_loader.stop()
        if hasattr(self, "comm_stack"):
            self.comm_stack.set_visible_child_name("content")
        self._comm_items_raw = items
        if err:
            while (ch := self.comm_sections.get_first_child()) is not None:
                self.comm_sections.remove(ch)
            self.comm_empty.set_label(err)
            return False
        self._apply_community_view()
        return False

    def _apply_community_view(self) -> bool:
        q = self.community_query.lower()
        k = self.community_filter
        items = [
            it for it in self._comm_items_raw
            if (k in ("", "all") or it.get("kind") == k)
            and (not q or q in it.get("title", "").lower() or q in it.get("author", "").lower())
            and (
                self.community_compat == "all"
                or (self.community_compat == "mobile" and self._is_portrait_item(it))
                or (self.community_compat == "compatible" and self._is_compatible(it))
            )
        ]
        items.sort(key=lambda it: (self._item_votes(it), int(it.get("created_at") or 0)), reverse=True)
        return self._render_community(items, None)

    def _build_comm_card(self, it: dict, idx: int, portrait: bool, upvoted: set[str]) -> Gtk.Widget:
        card = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8 if portrait else 10)
        card.set_hexpand(True)
        card.set_halign(Gtk.Align.FILL)

        aspect = Gtk.AspectFrame(xalign=0.5, yalign=0.5, ratio=(0.5625 if portrait else 1.6), obey_child=False)
        aspect.set_hexpand(True)
        aspect.set_halign(Gtk.Align.FILL)
        fr = Gtk.Frame()
        fr.add_css_class("purr-thumb-frame")
        fr.set_overflow(Gtk.Overflow.HIDDEN)
        fr.set_hexpand(True)
        fr.set_vexpand(True)
        lbl = Gtk.Label(label=it.get("kind", "static").capitalize())
        lbl.add_css_class("purr-muted")
        fr.set_child(lbl)
        aspect.set_child(fr)
        if it.get("thumb_url"):
            self._fetch_thumb_async(it["thumb_url"], fr, portrait=portrait)
        card.append(aspect)

        motion = Gtk.EventControllerMotion.new()
        turl = it.get("thumb_url")
        motion.connect("enter", lambda _m, _x, _y, f=fr, item=it: (f.add_css_class("hover"), self._start_comm_preview(item, f)))
        motion.connect("leave", lambda _m, f=fr, tu=turl, p=portrait: (f.remove_css_class("hover"), self._stop_comm_preview(f, tu, portrait=p)))
        card.add_controller(motion)

        meta = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=1)
        meta.set_hexpand(True)
        tl = Gtk.Label(label=it.get("title", "Untitled"), xalign=0, ellipsize=Pango.EllipsizeMode.END)
        tl.add_css_class("purr-item-title")
        res = self._res_label(it)
        info = f"@{it.get('author', 'anon')} · {it.get('kind', 'static').capitalize()}"
        if res:
            info += f" · {res}"
        ml = Gtk.Label(label=info, xalign=0, ellipsize=Pango.EllipsizeMode.END)
        ml.add_css_class("purr-item-meta")
        meta.append(tl)
        meta.append(ml)

        votes = self._item_votes(it)
        up_btn = Gtk.Button(label=f"▲ {votes}")
        up_btn.add_css_class("purr-upvote")
        if str(it.get("id", "")) in upvoted:
            up_btn.add_css_class("active")
        up_btn.set_valign(Gtk.Align.CENTER)
        up_btn.connect("clicked", lambda _b, item=it: self._on_upvote_community(item))

        is_dl = self._is_comm_downloaded(it)
        dl = Gtk.Button(label="Downloaded" if is_dl else "Download")
        dl.add_css_class("purr-secondary")
        dl.set_valign(Gtk.Align.CENTER)
        dl.set_sensitive(not is_dl)
        dl.connect("clicked", lambda b, item=it: self.on_download_community(item, b))

        if portrait:
            card.append(meta)
            actions = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=6)
            dl.set_hexpand(True)
            actions.append(up_btn)
            actions.append(dl)
            card.append(actions)
        else:
            row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
            row.append(meta)
            row.append(up_btn)
            row.append(dl)
            card.append(row)

        self._reveal_card(card, idx)
        return card

    def _render_community(self, items: list[dict], err: str | None) -> bool:
        self._stop_comm_preview()
        while (ch := self.comm_sections.get_first_child()) is not None:
            self.comm_sections.remove(ch)
        if err:
            self.comm_empty.set_label(err)
            return False
        if not items:
            if self._comm_items_raw and self.community_compat == "mobile":
                msg = "No mobile wallpapers yet."
            elif self._comm_items_raw and self.community_compat == "compatible":
                msg = "No wallpapers match this display orientation."
            else:
                msg = "No approved community wallpapers yet."
            self.comm_empty.set_label(msg)
            return False
        self.comm_empty.set_label("")

        desktop_items = [it for it in items if not self._is_portrait_item(it)]
        mobile_items = [it for it in items if self._is_portrait_item(it)]
        show_headers = bool(desktop_items and mobile_items)
        upvoted = self._upvoted_set()

        def attach_section(title: str, group: list[dict], cols: int, portrait: bool) -> None:
            if not group:
                return
            if show_headers:
                hdr = Gtk.Label(label=title, xalign=0)
                hdr.add_css_class("purr-section-title")
                self.comm_sections.append(hdr)
            grid = Gtk.Grid()
            grid.set_column_homogeneous(True)
            grid.set_row_homogeneous(False)
            grid.set_column_spacing(16 if portrait else 18)
            grid.set_row_spacing(22)
            grid.set_hexpand(True)
            grid.set_valign(Gtk.Align.START)
            for idx, it in enumerate(group):
                grid.attach(self._build_comm_card(it, idx, portrait, upvoted), idx % cols, idx // cols, 1, 1)
            self.comm_sections.append(grid)

        attach_section("Desktop", desktop_items, 3, False)
        attach_section("Mobile", mobile_items, 5, True)
        return False

    def on_download_community(self, item: dict, btn: Gtk.Button | None = None) -> None:
        if self._is_comm_downloaded(item):
            return
        base = self._community_url()
        wid = item["id"]
        fname = item["media_filename"]
        sha = item.get("media_sha256", "")
        media_url = item.get("media_url") or f"{base}/api/wallpapers/{wid}/media"
        depth_url = item.get("depth_url") or (f"{base}/api/wallpapers/{wid}/depth" if item.get("depth_filename") else None)
        depth_sha = item.get("depth_sha256", "")
        if btn is not None:
            btn.set_sensitive(False)
            btn.set_label("0%")

        def _set_pct(pct: int) -> bool:
            if btn is not None:
                btn.set_label(f"{pct}%")
            return False

        def worker() -> None:
            try:
                dst = Path(self.cfg["wallpaper_dir"]) / "community"
                dst.mkdir(parents=True, exist_ok=True)
                chunks: list[bytes] = []
                got = 0
                last_pct = -1
                with urllib.request.urlopen(media_url, timeout=60.0) as resp:
                    total = int(resp.headers.get("Content-Length") or 0)
                    while True:
                        chunk = resp.read(65536)
                        if not chunk:
                            break
                        chunks.append(chunk)
                        got += len(chunk)
                        if total > 0:
                            pct = min(100, int(got * 100 / total))
                            if pct != last_pct and (pct == 100 or pct - last_pct >= 2):
                                last_pct = pct
                                GLib.idle_add(_set_pct, pct)
                raw = b"".join(chunks)
                if sha and hashlib.sha256(raw).hexdigest() != sha:
                    raise ValueError("Media SHA-256 mismatch")
                (dst / fname).write_bytes(raw)
                if depth_url and item.get("depth_filename"):
                    with urllib.request.urlopen(depth_url, timeout=20.0) as dr:
                        draw = dr.read()
                    if depth_sha and hashlib.sha256(draw).hexdigest() != depth_sha:
                        raise ValueError("Depth SHA-256 mismatch")
                    (dst / item["depth_filename"]).write_bytes(draw)
                GLib.idle_add(self._on_dl_done, f"Downloaded {item.get('title', fname)}", True)
            except Exception as exc:
                GLib.idle_add(self._on_dl_done, f"Download failed: {exc}", False)

        threading.Thread(target=worker, daemon=True).start()

    def _on_dl_done(self, msg: str, ok: bool = True) -> bool:
        self.toast(msg)
        self.refresh_library()
        if self._comm_items_raw:
            self._apply_community_view()
        return False

    def on_upload_community(self, _btn: Gtk.Button) -> None:
        base = self._community_url()
        submit_url = self._github_submit_url(base)
        if submit_url:
            try:
                Gio.AppInfo.launch_default_for_uri(submit_url, None)
                self.toast("Opened GitHub submission form")
            except GLib.Error as exc:
                self.toast(f"Could not open browser: {exc}")
            return

        dlg = Gtk.FileDialog(title="Upload wallpaper")

        def done(d: Gtk.FileDialog, res: Gio.AsyncResult) -> None:
            try:
                gf = d.open_finish(res)
            except GLib.Error:
                return
            path = Path(gf.get_path())
            kind = "video" if path.suffix.lower() in VIDEO_EXTS else "static"
            base = self._community_url()

            def worker() -> None:
                try:
                    payload = {
                        "title": path.stem[:80],
                        "author": self.cfg.get("author", "local"),
                        "kind": kind,
                        "media_filename": path.name,
                        "media_b64": base64.b64encode(path.read_bytes()).decode("ascii"),
                    }
                    depth = path.with_suffix(".pgm")
                    if kind == "static" and depth.is_file():
                        payload["kind"] = "parallax"
                        payload["depth_filename"] = depth.name
                        payload["depth_b64"] = base64.b64encode(depth.read_bytes()).decode("ascii")
                    req = urllib.request.Request(
                        f"{base}/api/wallpapers",
                        data=json.dumps(payload).encode("utf-8"),
                        headers={"Content-Type": "application/json"},
                        method="POST",
                    )
                    with urllib.request.urlopen(req, timeout=20.0) as resp:
                        resp.read()
                    GLib.idle_add(self._on_up_done, f"Uploaded {path.stem}")
                except Exception as exc:
                    GLib.idle_add(self._on_up_done, f"Upload failed: {exc}")

            threading.Thread(target=worker, daemon=True).start()

        dlg.open(self.win, None, done)

    def _on_up_done(self, msg: str) -> bool:
        self.toast(msg)
        self.refresh_community()
        return False

    def _build_settings_page(self) -> Gtk.Widget:
        scroll = Gtk.ScrolledWindow()
        scroll.set_policy(Gtk.PolicyType.NEVER, Gtk.PolicyType.AUTOMATIC)
        clamp = Adw.Clamp(maximum_size=640, tightening_threshold=560)
        scroll.set_child(clamp)

        box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=24)
        box.set_margin_top(12)
        box.set_margin_bottom(32)
        box.set_margin_start(28)
        box.set_margin_end(28)
        clamp.set_child(box)

        title = Gtk.Label(label="Settings", xalign=0)
        title.add_css_class("purr-page-title")
        box.append(title)

        # Displays card (real Gdk monitors)
        d_sec = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10)
        dl = Gtk.Label(label="Displays", xalign=0)
        dl.add_css_class("purr-section-title")
        d_sec.append(dl)

        d_card = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=0)
        d_card.add_css_class("purr-card")

        diag = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=18)
        diag.set_halign(Gtk.Align.CENTER)
        diag.set_margin_top(26)
        diag.set_margin_bottom(22)
        dpy = Gdk.Display.get_default()
        mons = dpy.get_monitors() if dpy else None
        count = mons.get_n_items() if mons else 0
        for i in range(max(1, count)):
            mwrap = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=8)
            rect = Gtk.Box()
            rect.add_css_class("purr-monitor")
            rect.set_size_request(148 if i == 0 else 120, 88 if i == 0 else 72)
            rect.set_valign(Gtk.Align.END)
            nl = Gtk.Label(label=str(i + 1))
            nl.set_hexpand(True)
            nl.set_vexpand(True)
            rect.append(nl)
            mwrap.append(rect)
            if mons and i < count:
                g = mons.get_item(i).get_geometry()
                sub = f"Display {i + 1} — {g.width}×{g.height}"
            else:
                sub = "Display 1"
            sl = Gtk.Label(label=sub)
            sl.add_css_class("purr-muted")
            mwrap.append(sl)
            diag.append(mwrap)
        d_card.append(diag)

        sep = Gtk.Box()
        sep.add_css_class("purr-row-sep")
        d_card.append(sep)

        arow = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=12)
        arow.set_margin_top(12)
        arow.set_margin_bottom(12)
        arow.set_margin_start(16)
        arow.set_margin_end(16)
        al = Gtk.Label(label="Arrangement mode", xalign=0)
        al.set_hexpand(True)
        arow.append(al)
        arow.append(SegmentedControl(["Per display", "Span", "Duplicate"], self.cfg["arrangement"], self._on_arrangement))
        d_card.append(arow)
        d_sec.append(d_card)
        box.append(d_sec)

        # Playback card
        p_sec = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10)
        pl = Gtk.Label(label="Playback", xalign=0)
        pl.add_css_class("purr-section-title")
        p_sec.append(pl)

        p_card = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=0)
        p_card.add_css_class("purr-card")
        toggles = [
            ("autostart", "Start on login"),
            ("pause_fullscreen", "Pause when fullscreen"),
            ("pause_covered", "Pause when covered"),
            ("pause_battery", "Pause on battery saver"),
            ("pause_locked", "Pause when locked"),
            ("static_fallback", "Keep static wallpaper underneath"),
            ("downscale_1080p", "Optimize 4K video for 1080p (saves RAM)"),
        ]
        for key, label in toggles:
            row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=12)
            row.set_margin_top(12)
            row.set_margin_bottom(12)
            row.set_margin_start(16)
            row.set_margin_end(16)
            lb = Gtk.Label(label=label, xalign=0)
            lb.set_hexpand(True)
            sw = Gtk.Switch()
            sw.add_css_class("purr-switch")
            sw.set_active(bool(self.cfg.get(key, True)))
            sw.set_valign(Gtk.Align.CENTER)
            sw.connect("state-set", lambda _s, state, k=key: self._save_toggle(k, state))
            self._switches[key] = sw
            row.append(lb)
            row.append(sw)
            p_card.append(row)
            sep = Gtk.Box()
            sep.add_css_class("purr-row-sep")
            p_card.append(sep)

        frow = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=12)
        frow.set_margin_top(12)
        frow.set_margin_bottom(12)
        frow.set_margin_start(16)
        frow.set_margin_end(16)
        fl = Gtk.Label(label="Frame rate cap", xalign=0)
        fl.set_hexpand(True)
        frow.append(fl)
        frow.append(SegmentedControl(["24", "30", "60", "Auto"], self.cfg["fps_cap"], self._on_fps))
        p_card.append(frow)
        p_sec.append(p_card)
        box.append(p_sec)

        # Appearance card (GNOME Wayland top bar & dock)
        ap_sec = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10)
        apl = Gtk.Label(label="Appearance", xalign=0)
        apl.add_css_class("purr-section-title")
        ap_sec.append(apl)

        ap_card = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=0)
        ap_card.add_css_class("purr-card")
        self._ap_switches: dict[str, Gtk.Switch] = {}
        self._ap_rows: dict[str, Gtk.Box] = {}
        self._syncing_ap_toggles = False
        ap_toggles = [
            ("translucent_bars", "Translucent top bar and dock"),
            ("dynamic_blur", "Dynamic bar blur"),
        ]
        trans_on = bool(self.cfg.get("translucent_bars", False))
        for idx, (key, label) in enumerate(ap_toggles):
            row = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=12)
            row.set_margin_top(12)
            row.set_margin_bottom(12)
            row.set_margin_start(16)
            row.set_margin_end(16)
            lb = Gtk.Label(label=label, xalign=0)
            lb.set_hexpand(True)
            sw = Gtk.Switch()
            sw.add_css_class("purr-switch")
            active = bool(self.cfg.get(key, False))
            if key == "dynamic_blur" and not trans_on:
                active = False
            sw.set_active(active)
            sw.set_valign(Gtk.Align.CENTER)
            sw.connect("state-set", lambda _s, state, k=key: self._save_toggle(k, state))
            row.append(lb)
            row.append(sw)
            ap_card.append(row)
            self._ap_switches[key] = sw
            self._ap_rows[key] = row
            if idx < len(ap_toggles) - 1:
                sep = Gtk.Box()
                sep.add_css_class("purr-row-sep")
                ap_card.append(sep)
        self._sync_appearance_sensitivity()
        ap_sec.append(ap_card)
        box.append(ap_sec)

        # Storage card
        s_sec = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10)
        sl = Gtk.Label(label="Storage", xalign=0)
        sl.add_css_class("purr-section-title")
        s_sec.append(sl)

        s_card = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=0)
        s_card.add_css_class("purr-card")

        wrow = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=12)
        wrow.set_margin_top(12)
        wrow.set_margin_bottom(12)
        wrow.set_margin_start(16)
        wrow.set_margin_end(16)
        wm = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=2)
        wm.set_hexpand(True)
        wm.append(Gtk.Label(label="Wallpaper folder", xalign=0))
        self.folder_lbl = Gtk.Label(label=self.cfg["wallpaper_dir"], xalign=0, ellipsize=3)
        self.folder_lbl.add_css_class("purr-muted")
        wm.append(self.folder_lbl)
        wrow.append(wm)
        ch_btn = Gtk.Button(label="Change")
        ch_btn.add_css_class("purr-secondary")
        ch_btn.set_valign(Gtk.Align.CENTER)
        ch_btn.connect("clicked", self._on_change_folder)
        wrow.append(ch_btn)
        s_card.append(wrow)

        s_sec.append(s_card)
        box.append(s_sec)
        return scroll

    def _on_arrangement(self, val: str) -> None:
        self.cfg["arrangement"] = val
        save_config(self.cfg)
        self._write_display_conf()
        opt = "spanned" if (self._arrange_key() == "span" and int(self.cfg.get("display_idx", -1)) < 0) else "zoom"
        self._gsettings_set("org.gnome.desktop.background", "picture-options", opt)
        self._gsettings_set("org.gnome.desktop.screensaver", "picture-options", opt)
        if self._active_wallpaper_item():
            self._reapply_active_async("Updating display arrangement…", f"Arrangement: {val}")
        else:
            self.toast(f"Arrangement: {val}")

    def _on_fps(self, val: str) -> None:
        self.cfg["fps_cap"] = val
        save_config(self.cfg)
        fps_num = "0" if val == "Auto" else val
        ok, _ = broadcast_ipc(f"config fps {fps_num}")
        if ok:
            self.toast(f"Frame rate cap: {val}")

    def _sync_autostart(self, enabled: bool) -> None:
        if enabled:
            AUTOSTART_PATH.parent.mkdir(parents=True, exist_ok=True)
            exec_cmd = "/usr/bin/purrallax --restore" if (SYS_LIB_DIR / "purrallaxd").is_file() else f"{REPO_ROOT / 'bin' / 'purrallax-ui'} --restore"
            AUTOSTART_PATH.write_text(
                "[Desktop Entry]\n"
                "Type=Application\n"
                "Name=Purrallax Wallpaper\n"
                f"Exec={exec_cmd}\n"
                "X-GNOME-Autostart-enabled=true\n"
                "NoDisplay=true\n",
                "utf-8",
            )
        else:
            AUTOSTART_PATH.unlink(missing_ok=True)

    def _sync_appearance_sensitivity(self) -> None:
        trans = bool(self.cfg.get("translucent_bars", False))
        blur_sw = getattr(self, "_ap_switches", {}).get("dynamic_blur")
        blur_row = getattr(self, "_ap_rows", {}).get("dynamic_blur")
        if blur_sw is not None:
            blur_sw.set_sensitive(trans)
            if not trans and blur_sw.get_active():
                self._syncing_ap_toggles = True
                try:
                    blur_sw.set_active(False)
                finally:
                    self._syncing_ap_toggles = False
        if blur_row is not None:
            blur_row.set_opacity(1.0 if trans else 0.45)

    def _save_toggle(self, key: str, state: bool) -> bool:
        self.cfg[key] = bool(state)
        save_config(self.cfg)
        if key == "autostart":
            self._sync_autostart(bool(state))
            self.toast("Enabled start on login" if state else "Disabled start on login")
            return False
        if key == "static_fallback":
            if state:
                self._refresh_static_fallback()
            else:
                self._restore_original_background()
            self.toast("Static wallpaper fallback on" if state else "Static wallpaper fallback off")
            return False
        if key == "downscale_1080p":
            active = self._active_wallpaper_item()
            if active and active.get("kind") == "video":
                label = "Optimizing active wallpaper to 1080p…" if state else "Switching back to original 4K video…"
                done = "Applied optimized 1080p wallpaper" if state else "Restored original video"
                self._reapply_active_async(label, done)
            else:
                self.toast("1080p optimization enabled" if state else "1080p optimization disabled")
            return False
        if key in ("translucent_bars", "dynamic_blur"):
            if getattr(self, "_syncing_ap_toggles", False):
                return False
            if key == "translucent_bars" and not state:
                self.cfg["dynamic_blur"] = False
                blur_sw = getattr(self, "_ap_switches", {}).get("dynamic_blur")
                if blur_sw is not None and blur_sw.get_active():
                    self._syncing_ap_toggles = True
                    try:
                        blur_sw.set_active(False)
                    finally:
                        self._syncing_ap_toggles = False
            elif key == "dynamic_blur" and state and not self.cfg.get("translucent_bars", False):
                self.cfg["dynamic_blur"] = False
                save_config(self.cfg)
                self._sync_appearance_sensitivity()
                self.toast("Enable Translucent top bar and dock first")
                return True
            save_config(self.cfg)
            self._sync_appearance_sensitivity()
            self._push_bars_ipc()
            if key == "translucent_bars":
                self.toast("Translucent bars on" if state else "Translucent bars off")
            else:
                self.toast("Dynamic bar blur on" if state else "Dynamic bar blur off")
            return False
        pk_map = {
            "pause_fullscreen": "fullscreen",
            "pause_covered": "occluded",
            "pause_battery": "battery",
            "pause_locked": "locked",
        }
        if key in pk_map:
            broadcast_ipc(f"policy {pk_map[key]} {'on' if state else 'off'}")
        return False

    def _on_change_folder(self, _btn: Gtk.Button) -> None:
        dlg = Gtk.FileDialog(title="Select wallpaper folder")

        def done(d: Gtk.FileDialog, res: Gio.AsyncResult) -> None:
            try:
                gf = d.select_folder_finish(res)
            except GLib.Error:
                return
            p = gf.get_path()
            self.cfg["wallpaper_dir"] = p
            save_config(self.cfg)
            self.folder_lbl.set_label(p)
            self.refresh_library()
            self.toast("Updated wallpaper folder")

        dlg.select_folder(self.win, None, done)


def main() -> int:
    import sys
    if "--restore" in sys.argv[1:]:
        app = PurrallaxApp()
        assigns = app.cfg.get("display_assignments") or {}
        if isinstance(assigns, dict) and assigns and not app._is_kde_session() and not app._is_x11_session():
            for mkey, entry in sorted(assigns.items()):
                mp = Path(entry.get("media", ""))
                if not mp.is_file():
                    continue
                dp = entry.get("depth", "")
                lk = entry.get("kind", "video" if mp.suffix.lower() in VIDEO_EXTS else "static")
                tgt: int | str = int(mkey) if mkey.isdigit() else mkey
                app._apply_item_headless({
                    "media": mp,
                    "depth": Path(dp) if dp and Path(dp).is_file() else None,
                    "kind": lk,
                }, target_mon=tgt)
            app._apply_multi_static_bg()
        else:
            lm = app.cfg.get("last_media", "")
            if lm and Path(lm).is_file():
                ld = app.cfg.get("last_depth", "")
                lk = app.cfg.get("last_kind", "video" if Path(lm).suffix.lower() in VIDEO_EXTS else "static")
                app._apply_item_headless({
                    "media": Path(lm),
                    "depth": Path(ld) if ld and Path(ld).is_file() else None,
                    "kind": lk,
                }, target_mon=-1)
        try:
            from purrallax_widgets_ui import restore_widgets_if_enabled
            restore_widgets_if_enabled(BIN_DIR)
        except Exception:
            pass
        return 0
    app = PurrallaxApp()
    try:
        return app.run(None)
    finally:
        app._preview.shutdown()


if __name__ == "__main__":
    raise SystemExit(main())
