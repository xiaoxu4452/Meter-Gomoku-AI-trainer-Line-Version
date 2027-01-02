#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Local development server for Momoku Web Calculator with COOP/COEP headers.

Serves files from web/ and automatically maps:
  /wasm/<file>    -> build/wasm/*/wasm/<file> (or web/wasm/<file>)
  /weights/<file> -> build/weights/<file>     (or web/weights/<file>)
"""
from __future__ import annotations

import argparse
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import unquote

ROOT = Path(__file__).resolve().parents[1]
WEB_DIR = ROOT / "web"


def resolve_dev_asset(url_path: str) -> Path | None:
    rel = unquote(url_path.split("?", 1)[0]).lstrip("/")
    if not rel:
        return WEB_DIR / "index.html"
    direct = (WEB_DIR / rel).resolve()
    if direct.is_relative_to(WEB_DIR) and direct.is_file():
        return direct
    if rel.startswith("wasm/"):
        name = Path(rel).name
        wasm_root = ROOT / "build" / "wasm"
        if name and name not in (".", "..") and wasm_root.is_dir():
            for variant_dir in sorted(wasm_root.iterdir()):
                candidate = variant_dir / "wasm" / name
                if candidate.is_file():
                    return candidate
    if rel.startswith("weights/"):
        name = Path(rel).name
        candidate = ROOT / "build" / "weights" / name
        if candidate.is_file():
            return candidate
    if rel == "favicon.png" or rel == "assets/momoku.png":
        logo = ROOT / "docs" / "assets" / "momoku.png"
        if logo.is_file():
            return logo
    return None


class MomokuCalcHandler(SimpleHTTPRequestHandler):
    extensions_map = {
        **SimpleHTTPRequestHandler.extensions_map,
        ".js": "application/javascript; charset=utf-8",
        ".mjs": "application/javascript; charset=utf-8",
        ".wasm": "application/wasm",
        ".lz4": "application/octet-stream",
        ".css": "text/css; charset=utf-8",
        ".html": "text/html; charset=utf-8",
        ".svg": "image/svg+xml",
        ".png": "image/png",
    }

    def __init__(self, *args, disable_coi: bool = False, **kwargs):
        self._disable_coi = disable_coi
        super().__init__(*args, directory=str(WEB_DIR), **kwargs)

    def end_headers(self):
        if not self._disable_coi:
            self.send_header("Cross-Origin-Opener-Policy", "same-origin")
            self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
            self.send_header("Cross-Origin-Resource-Policy", "same-origin")
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def translate_path(self, path: str) -> str:
        resolved = resolve_dev_asset(path)
        if resolved is not None:
            return str(resolved)
        return super().translate_path(path)


def main() -> None:
    parser = argparse.ArgumentParser(description="Serve Momoku Web Calculator locally.")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8080)
    parser.add_argument("--no-coi", action="store_true", help="Disable COOP/COEP headers to test single-thread fallback")
    args = parser.parse_args()

    def handler(*hargs, **hkwargs):
        return MomokuCalcHandler(*hargs, disable_coi=args.no_coi, **hkwargs)

    server = ThreadingHTTPServer((args.host, args.port), handler)
    print(f"Momoku Calculator serving at http://{args.host}:{args.port}/ (COI={'off' if args.no_coi else 'on'})", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()


if __name__ == "__main__":
    main()
