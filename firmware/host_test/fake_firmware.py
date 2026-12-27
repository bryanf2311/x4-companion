# Adds a signed stand-in for a newer firmware to the test store.
import base64
import json
import sys

sys.path.insert(0, "../../store")
import publish

data = bytes(range(256)) * 16
publish.write(publish.OUT / "firmware/x4-9.0.0.bin", data)
index = publish.read_index()
index["firmware"] = {"version": "9.0.0", "size": len(data), "url": "firmware/x4-9.0.0.bin",
                     "signature": base64.b64encode(publish.sign(data)).decode()}
publish.write(publish.OUT / "index.json", json.dumps(index).encode())
