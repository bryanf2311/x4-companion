#!/usr/bin/env python3
"""Builds, signs and publishes the store: apps/<id>/ and, optionally, firmware.

  publish.py apps                    pack and sign every app
  publish.py firmware VERSION NOTES  build the firmware as VERSION and publish it

Output goes to $X4_STORE_DIR (default ~/x4-store-public). The signing key is
$X4_SIGNING_KEY (default ~/.config/x4-store/signing.pem) and never leaves this machine.
"""
import base64
import hashlib
import io
import json
import os
import re
import subprocess
import sys
import zipfile
from pathlib import Path

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec

ROOT = Path(__file__).resolve().parent.parent
OUT = Path(os.environ.get("X4_STORE_DIR", "~/x4-store-public")).expanduser()
KEY = Path(os.environ.get("X4_SIGNING_KEY", "~/.config/x4-store/signing.pem")).expanduser()
PIO = os.environ.get("PIO", str(Path("~/.venvs/fw/bin/pio").expanduser()))
ENTRY = re.compile(r"^(manifest\.json|main\.lua|phone\.js|icon\.bin|assets/[A-Za-z0-9._-]+\.bin)$")


def sign(data):
    key = serialization.load_pem_private_key(KEY.read_bytes(), password=None)
    return key.sign(data, ec.ECDSA(hashes.SHA256()))


def write(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + ".tmp")
    tmp.write_bytes(data)
    tmp.replace(path)


def read_index():
    try:
        return json.loads((OUT / "index.json").read_text())
    except FileNotFoundError:
        return {"apps": []}


def bundle(folder):
    names = sorted(str(p.relative_to(folder)) for p in folder.rglob("*") if p.is_file())
    names = [n for n in names if ENTRY.match(n) and len(n) <= 40]
    raw = io.BytesIO()
    with zipfile.ZipFile(raw, "w", zipfile.ZIP_STORED) as z:
        for name in names:
            info = zipfile.ZipInfo(name, (2026, 1, 1, 0, 0, 0))  # same input, same zip
            z.writestr(info, (folder / name).read_bytes())
    data = raw.getvalue()
    sig = sign(data)
    out = data + sig + len(sig).to_bytes(2, "little") + b"XTE1"
    if len(out) > 131072:
        sys.exit(f"{folder.name}: bundle is larger than 128 KB")
    return out


def publish_apps():
    index = read_index()
    apps = []
    for folder in sorted((ROOT / "apps").iterdir()):
        if not (folder / "manifest.json").is_file():
            continue
        m = json.loads((folder / "manifest.json").read_text())
        data = bundle(folder)
        url = f"apps/{m['id']}-{m['version']}.xte"
        write(OUT / url, data)
        apps.append({k: m[k] for k in ("id", "name", "version", "type", "description")}
                    | {"size": len(data), "url": url, "sha256": hashlib.sha256(data).hexdigest()})
        print(f"app {m['id']} {m['version']}: {len(data)} bytes")
    index["apps"] = apps
    write(OUT / "index.json", json.dumps(index, indent=1).encode())


def publish_firmware(version, notes):
    if not re.fullmatch(r"\d+\.\d+\.\d+", version):
        sys.exit("version must look like 1.2.3")
    ini = ROOT / "firmware" / "platformio.ini"
    original = ini.read_text()
    try:
        ini.write_text(re.sub(r'(COMPANION_VERSION=\\")[0-9.]+', rf"\g<1>{version}", original))
        env = dict(os.environ)
        address = KEY.with_name("url")  # the public address new devices start with
        if address.is_file():
            env["X4_DEFAULT_STORE"] = address.read_text().strip()
        subprocess.run([PIO, "run", "-e", "x4pro"], cwd=ROOT / "firmware", check=True, env=env)
        data = (ROOT / "firmware" / ".pio" / "build" / "x4pro" / "firmware.bin").read_bytes()
    finally:
        ini.write_text(original)
    url = f"firmware/x4-{version}.bin"
    write(OUT / url, data)
    index = read_index()
    index["firmware"] = {"version": version, "size": len(data), "url": url,
                         "sha256": hashlib.sha256(data).hexdigest(),
                         "signature": base64.b64encode(sign(data)).decode(), "notes": notes}
    write(OUT / "index.json", json.dumps(index, indent=1).encode())
    print(f"firmware {version}: {len(data)} bytes")


if __name__ == "__main__":
    if sys.argv[1:] == ["apps"]:
        publish_apps()
    elif len(sys.argv) == 4 and sys.argv[1] == "firmware":
        publish_firmware(sys.argv[2], sys.argv[3])
    else:
        sys.exit(__doc__)
