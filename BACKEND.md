# AI backend contract

The iPhone app talks to your own backend over HTTP(S). Set the base URL and optional bearer token in the app's Settings tab. The backend can be on your LAN over plain HTTP. The app allows that.

All paths are relative to the base URL, for example `https://example.com/api`.

## Endpoints

### `GET /channels`
Returns the channels to show on the X4.

```json
[
  { "id": "work", "name": "Work notes", "status": "idle", "unread": 2 },
  { "id": "research", "name": "Research", "status": "running: summarize 3 papers", "unread": 0 }
]
```

- `id` (required): stable string, letters, digits, `-` and `_` preferred.
- `name` (required): shown as the row title on the X4.
- `status` and `unread` are optional. They form the row subtitle, for example `running: summarize 3 papers · 2 new`.

### `GET /channels/{id}/messages?limit=20`
Returns the most recent messages, oldest first.

```json
[
  { "role": "user", "text": "Summarize my notes from today" },
  { "role": "assistant", "text": "Three items: ..." }
]
```

`role` is `user` or `assistant`. The app shows the last 12 messages on the X4, truncated to fit the screen.

### `POST /channels/{id}/messages`
Body: `{ "text": "..." }`. Respond with any 2xx status. The app reloads the channel afterward.

## Auth

If a token is set in Settings, every request sends `Authorization: Bearer <token>`. Reject requests without a valid token with 401.

## Status updates

The X4 shows whatever the phone last pushed. To show live progress, the backend can expose `GET /channels` with an updated `status` string, and the app re-syncs when you tap "Sync AI channels to device". Automatic polling is not implemented yet.

## Minimal example (Python, for testing)

```python
from http.server import BaseHTTPRequestHandler, HTTPServer
import json, re

CHANNELS = [{"id": "demo", "name": "Demo channel", "status": "idle", "unread": 0}]
MESSAGES = {"demo": [{"role": "assistant", "text": "Hello from your backend."}]}

class H(BaseHTTPRequestHandler):
    def _send(self, code, obj):
        body = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path.startswith("/channels/"):
            m = re.match(r"/channels/([^/?]+)/messages", self.path)
            if m: return self._send(200, MESSAGES.get(m.group(1), []))
        if self.path.startswith("/channels"):
            return self._send(200, CHANNELS)
        self._send(404, {"error": "not found"})

    def do_POST(self):
        n = int(self.headers.get("Content-Length", 0))
        data = json.loads(self.rfile.read(n) or b"{}")
        m = re.match(r"/channels/([^/?]+)/messages", self.path)
        if m:
            MESSAGES.setdefault(m.group(1), []).append({"role": "user", "text": data.get("text", "")})
            return self._send(200, {"ok": True})
        self._send(404, {"error": "not found"})

HTTPServer(("0.0.0.0", 8787), H).serve_forever()
```

Run it on a machine on your LAN, then set the Settings URL to `http://<that-machine-ip>:8787`.
