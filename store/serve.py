#!/usr/bin/env python3
"""Read-only static server for the store. Listens on localhost; Tailscale Funnel
publishes it. Only index.json, .xte bundles and firmware images are served."""
import os
import re
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(os.environ.get("X4_STORE_DIR", "~/x4-store-public")).expanduser()
ALLOWED = re.compile(r"^/(index\.json|apps/[a-z0-9.-]+\.xte|firmware/[a-z0-9.-]+\.bin)$")


class Handler(SimpleHTTPRequestHandler):
    server_version = "x4store"
    sys_version = ""
    timeout = 30

    def __init__(self, *args, **kwargs):
        super().__init__(*args, directory=str(ROOT), **kwargs)

    def send_head(self):
        if not ALLOWED.match(self.path.split("?")[0]):
            self.send_error(404)
            return None
        return super().send_head()

    def end_headers(self):
        self.send_header("Cache-Control", "no-cache")
        super().end_headers()


if __name__ == "__main__":
    ThreadingHTTPServer(("127.0.0.1", int(os.environ.get("X4_STORE_PORT", "8795"))), Handler).serve_forever()
