#!/usr/bin/env python3
"""
Purrallax Community Wallpapers API — Real, zero-dependency, zero-mock server.

Endpoints:
  GET    /api/health
  GET    /api/wallpapers?q=<query>&kind=<all|parallax|video|static>
  POST   /api/wallpapers          (binary body + headers X-Purr-Title, X-Purr-Author,
                                   X-Purr-Kind, X-Purr-Filename; optional JSON body for
                                   multi-file parallax packs with base64 media + depth)
  GET    /api/wallpapers/<id>/media
  GET    /api/wallpapers/<id>/depth
  DELETE /api/wallpapers/<id>

Storage: community_server/data/ (starts genuinely empty — zero fake seeds).
Security: blocks path traversal, executable extensions, invalid kinds, oversize payloads.
"""

from __future__ import annotations

import base64
import hashlib
import json
import mimetypes
import os
import re
import sys
import threading
import time
import uuid
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

ROOT = Path(os.environ.get("PURR_COMMUNITY_DATA", Path(__file__).parent / "data"))
INDEX_PATH = ROOT / "index.json"
PACKS_DIR = ROOT / "packs"
MAX_BYTES = int(os.environ.get("PURR_MAX_UPLOAD_BYTES", 100 * 1024 * 1024))
ALLOWED_KINDS = {"static", "parallax", "video"}
BLOCKED_EXTS = {".sh", ".so", ".dll", ".exe", ".js", ".mjs", ".py", ".wasm", ".bat", ".cmd", ".ps1"}
ID_RE = re.compile(r"^[a-f0-9]{12}$")

_lock = threading.Lock()


def _safe_filename(name: str) -> str | None:
    name = (name or "").strip()
    if not name or "/" in name or "\\" in name or ".." in name or "\x00" in name:
        return None
    ext = Path(name).suffix.lower()
    if ext in BLOCKED_EXTS or not ext:
        return None
    cleaned = re.sub(r"[^A-Za-z0-9._-]", "_", name)
    return cleaned[:120] if cleaned else None


def _load_index() -> list[dict]:
    if not INDEX_PATH.exists():
        return []
    try:
        data = json.loads(INDEX_PATH.read_text("utf-8"))
        return data if isinstance(data, list) else []
    except (json.JSONDecodeError, OSError):
        return []


def _save_index(items: list[dict]) -> None:
    ROOT.mkdir(parents=True, exist_ok=True)
    tmp = INDEX_PATH.with_suffix(".tmp")
    tmp.write_text(json.dumps(items, indent=2), "utf-8")
    tmp.replace(INDEX_PATH)


def _sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


class Handler(BaseHTTPRequestHandler):
    server_version = "PurrallaxCommunity/1.0"

    def log_message(self, fmt: str, *args) -> None:
        sys.stderr.write(f"[community] {self.address_string()} - {fmt % args}\n")

    def _send_json(self, code: int, payload: dict | list) -> None:
        body = json.dumps(payload).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Access-Control-Allow-Headers", "Content-Type, X-Purr-Title, X-Purr-Author, X-Purr-Kind, X-Purr-Filename")
        self.send_header("Access-Control-Allow-Methods", "GET, POST, DELETE, OPTIONS")
        self.end_headers()
        self.wfile.write(body)

    def _send_file(self, path: Path, sha256: str) -> None:
        if not path.is_file():
            self._send_json(404, {"error": "file not found"})
            return
        data = path.read_bytes()
        ctype, _ = mimetypes.guess_type(path.name)
        self.send_response(200)
        self.send_header("Content-Type", ctype or "application/octet-stream")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("X-Purr-Sha256", sha256)
        self.send_header("Content-Disposition", f'attachment; filename="{path.name}"')
        self.send_header("Access-Control-Allow-Origin", "*")
        self.end_headers()
        self.wfile.write(data)

    def do_OPTIONS(self) -> None:
        self._send_json(204, {})

    def do_GET(self) -> None:
        parsed = urlparse(self.path)
        path = parsed.path.rstrip("/") or "/"
        qs = parse_qs(parsed.query)

        if path == "/api/health":
            with _lock:
                items = _load_index()
            self._send_json(200, {"ok": True, "count": len(items)})
            return

        if path == "/api/wallpapers":
            q = (qs.get("q", [""])[0] or "").strip().lower()
            kind = (qs.get("kind", ["all"])[0] or "all").strip().lower()
            with _lock:
                items = _load_index()
            out = []
            for it in items:
                if kind not in ("", "all") and it.get("kind") != kind:
                    continue
                if q and q not in it.get("title", "").lower() and q not in it.get("author", "").lower():
                    continue
                out.append(it)
            self._send_json(200, {"wallpapers": out})
            return

        parts = [p for p in path.split("/") if p]
        if len(parts) == 4 and parts[0] == "api" and parts[1] == "wallpapers" and ID_RE.match(parts[2]):
            wid, field = parts[2], parts[3]
            with _lock:
                entry = next((x for x in _load_index() if x.get("id") == wid), None)
            if not entry:
                self._send_json(404, {"error": "not found"})
                return
            if field == "media":
                self._send_file(PACKS_DIR / wid / entry["media_filename"], entry.get("media_sha256", ""))
                return
            if field == "depth":
                df = entry.get("depth_filename")
                if not df:
                    self._send_json(404, {"error": "no depth map"})
                    return
                self._send_file(PACKS_DIR / wid / df, entry.get("depth_sha256", ""))
                return

        self._send_json(404, {"error": "not found"})

    def do_POST(self) -> None:
        parsed = urlparse(self.path)
        parts = [p for p in parsed.path.split("/") if p]
        if len(parts) == 4 and parts[0] == "api" and parts[1] == "wallpapers" and parts[3] == "upvote" and ID_RE.match(parts[2]):
            wid = parts[2]
            delta = 1
            try:
                length = int(self.headers.get("Content-Length", "0"))
                if 0 < length <= 1024:
                    obj = json.loads(self.rfile.read(length).decode("utf-8"))
                    delta = -1 if int(obj.get("delta", 1)) < 0 else 1
            except Exception:
                delta = 1
            with _lock:
                items = _load_index()
                found = None
                for it in items:
                    if it.get("id") == wid:
                        it["upvotes"] = max(0, int(it.get("upvotes", 0)) + delta)
                        found = it
                        break
                if found is None:
                    self._send_json(404, {"error": "not found"})
                    return
                _save_index(items)
            self._send_json(200, {"id": wid, "upvotes": found["upvotes"]})
            return
        if parsed.path.rstrip("/") != "/api/wallpapers":
            self._send_json(404, {"error": "not found"})
            return

        try:
            length = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            self._send_json(400, {"error": "invalid content-length"})
            return
        if length <= 0 or length > MAX_BYTES:
            self._send_json(413, {"error": f"payload must be 1..{MAX_BYTES} bytes"})
            return

        raw = self.rfile.read(length)
        ctype = (self.headers.get("Content-Type") or "").lower()

        depth_filename = None
        depth_bytes = None
        if "application/json" in ctype:
            try:
                obj = json.loads(raw.decode("utf-8"))
            except (UnicodeDecodeError, json.JSONDecodeError):
                self._send_json(400, {"error": "invalid json"})
                return
            title = str(obj.get("title", "")).strip()
            author = str(obj.get("author", "anonymous")).strip() or "anonymous"
            kind = str(obj.get("kind", "static")).strip().lower()
            media_filename = _safe_filename(str(obj.get("media_filename", "")))
            try:
                media_bytes = base64.b64decode(obj.get("media_b64", ""), validate=True)
            except Exception:
                self._send_json(400, {"error": "invalid media_b64"})
                return
            if obj.get("depth_b64"):
                depth_filename = _safe_filename(str(obj.get("depth_filename", "depth.pgm")))
                try:
                    depth_bytes = base64.b64decode(obj["depth_b64"], validate=True)
                except Exception:
                    self._send_json(400, {"error": "invalid depth_b64"})
                    return
        else:
            title = (self.headers.get("X-Purr-Title") or "").strip()
            author = (self.headers.get("X-Purr-Author") or "anonymous").strip() or "anonymous"
            kind = (self.headers.get("X-Purr-Kind") or "static").strip().lower()
            media_filename = _safe_filename(self.headers.get("X-Purr-Filename") or "")
            media_bytes = raw

        if not title or len(title) > 80:
            self._send_json(400, {"error": "title required (1..80 chars)"})
            return
        if kind not in ALLOWED_KINDS:
            self._send_json(400, {"error": "kind must be static, parallax, or video"})
            return
        if not media_filename or not media_bytes:
            self._send_json(400, {"error": "valid media filename and non-empty body required"})
            return
        if kind == "parallax" and (not depth_filename or not depth_bytes):
            self._send_json(400, {"error": "parallax upload requires depth_filename and depth_b64"})
            return

        wid = uuid.uuid4().hex[:12]
        pack_dir = PACKS_DIR / wid
        pack_dir.mkdir(parents=True, exist_ok=True)
        (pack_dir / media_filename).write_bytes(media_bytes)

        entry = {
            "id": wid,
            "title": title,
            "author": author[:40],
            "kind": kind,
            "media_filename": media_filename,
            "media_size": len(media_bytes),
            "media_sha256": _sha256(media_bytes),
            "depth_filename": None,
            "depth_sha256": None,
            "upvotes": 0,
            "created_at": int(time.time()),
        }
        if depth_filename and depth_bytes:
            (pack_dir / depth_filename).write_bytes(depth_bytes)
            entry["depth_filename"] = depth_filename
            entry["depth_sha256"] = _sha256(depth_bytes)

        with _lock:
            items = _load_index()
            items.insert(0, entry)
            _save_index(items)

        self._send_json(201, entry)

    def do_DELETE(self) -> None:
        parts = [p for p in urlparse(self.path).path.split("/") if p]
        if len(parts) != 3 or parts[0] != "api" or parts[1] != "wallpapers" or not ID_RE.match(parts[2]):
            self._send_json(404, {"error": "not found"})
            return
        wid = parts[2]
        with _lock:
            items = _load_index()
            new_items = [x for x in items if x.get("id") != wid]
            if len(new_items) == len(items):
                self._send_json(404, {"error": "not found"})
                return
            _save_index(new_items)
        pack_dir = PACKS_DIR / wid
        if pack_dir.is_dir():
            for child in pack_dir.iterdir():
                child.unlink(missing_ok=True)
            pack_dir.rmdir()
        self._send_json(200, {"deleted": wid})


def main() -> None:
    host = os.environ.get("PURR_COMMUNITY_HOST", "127.0.0.1")
    port = int(os.environ.get("PURR_COMMUNITY_PORT", "8787"))
    ROOT.mkdir(parents=True, exist_ok=True)
    PACKS_DIR.mkdir(parents=True, exist_ok=True)
    srv = ThreadingHTTPServer((host, port), Handler)
    sys.stderr.write(f"Purrallax Community server listening on http://{host}:{port}\n")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        srv.server_close()


if __name__ == "__main__":
    main()
