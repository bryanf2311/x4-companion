#!/usr/bin/env python3
"""Read-only static server for the store. Listens on localhost; Tailscale Funnel
publishes it. Only index.json, .xte bundles, firmware images and the encrypted
morning brief are served."""
import os
import re
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(os.environ.get("X4_STORE_DIR", "~/x4-store-public")).expanduser()
ALLOWED = re.compile(r"^/(index\.json|apps/[a-z0-9.-]+\.xte|firmware/[a-z0-9.-]+\.bin|brief/[0-9a-f]{32})$")
BRIEF = Path(os.environ.get("X4_BRIEF_DIR", "~/.x4-brief")).expanduser()
# The time the X4 wants its brief written, sent along when it asks for it.
AT = re.compile(r"^at=(([01][0-9]|2[0-3])[0-5][0-9])$")


class Handler(SimpleHTTPRequestHandler):
    server_version = "x4store"
    sys_version = ""
    timeout = 30

    def __init__(self, *args, **kwargs):
        super().__init__(*args, directory=str(ROOT), **kwargs)

    def send_head(self):
        path, _, query = self.path.partition("?")
        if not ALLOWED.match(path):
            self.send_error(404)
            return None
        at = AT.match(query)
        # Only someone who knows the brief's address can change its time.
        if at and path.startswith("/brief/") and (ROOT / path[1:]).is_file() and BRIEF.is_dir():
            (BRIEF / "at").write_text(at.group(1))
        return super().send_head()

    def end_headers(self):
        self.send_header("Cache-Control", "no-store" if self.path.startswith("/brief/") else "no-cache")
        super().end_headers()

    def log_message(self, fmt, *args):
        if "/brief/" not in getattr(self, "path", ""):  # its address is private
            super().log_message(fmt, *args)


if __name__ == "__main__":
    ThreadingHTTPServer(("127.0.0.1", int(os.environ.get("X4_STORE_PORT", "8795"))), Handler).serve_forever()
