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
ENTRY = re.compile(r"^(manifest\.json|main\.lua|phone\.js|icon\.bin|assets/[A-Za-z0-9._-]+\.(bin|txt))$")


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


def check(folder):
    """The rules the X4 and the store rely on. Exits with the reason if one is broken."""
    def bad(why):
        sys.exit(f"{folder.name}: {why}")

    try:
        m = json.loads((folder / "manifest.json").read_text())
    except (OSError, ValueError) as e:
        bad(f"manifest.json: {e}")
    if not re.fullmatch(r"[a-z0-9-]{1,23}", str(m.get("id", ""))) or m["id"] != folder.name:
        bad("id must be 1-23 of a-z 0-9 - and match the folder name")
    for key in ("name", "version", "description"):
        if not isinstance(m.get(key), str) or not m[key]:
            bad(f"manifest needs {key}")
    if len(m["name"].encode()) > 39 or len(m["version"].encode()) > 11:
        bad("name is limited to 39 bytes and version to 11")
    if not re.fullmatch(r"[0-9A-Za-z._-]+", m["version"]):
        bad("version may only use letters, digits, . _ -")
    if m.get("type") not in ("device", "phone") or m.get("api") != 1:
        bad('type must be "device" or "phone", and api must be 1')
    if set(m.get("permissions", [])) - {"storage", "phone", "net", "books"}:
        bad("permissions are storage, phone, net and books")
    for s in m.get("secrets", []):
        if not isinstance(s, dict) or not re.fullmatch(r"[a-z0-9_]{1,24}", str(s.get("key", ""))):
            bad('secrets need a "key" of a-z 0-9 _ (24 characters at most)')
        if not isinstance(s.get("label"), str) or not s["label"] or len(s["label"].encode()) > 40:
            bad("each secret needs a label of 1 to 40 bytes")
        if not isinstance(s.get("visible", False), bool) or not isinstance(s.get("help", ""), str):
            bad('"visible" must be true or false, and "help" must be text')
    if len((folder / "manifest.json").read_bytes()) > 1024:
        bad("manifest.json is larger than 1 KB")
    needed = ["main.lua", "icon.bin"] + (["phone.js"] if m["type"] == "phone" else [])
    for name in needed:
        if not (folder / name).is_file():
            bad(f"{name} is missing")
    return m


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
    if len(out) > 10 * 1024 * 1024:
        sys.exit(f"{folder.name}: bundle is larger than 10 MB")
    return out


def publish_apps():
    index = read_index()
    apps = []
    for folder in sorted((ROOT / "apps").iterdir()):
        if not (folder / "manifest.json").is_file():
            continue
        m = check(folder)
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
