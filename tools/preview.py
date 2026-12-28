#!/usr/bin/env python3
"""Check an app and see it, without an X4.

  tools/preview.py <app id> [step ...]

Packs and signs apps/<id>, installs it with the firmware's own code, runs it and
saves a PNG. With no steps it takes one screenshot of the first screen. Steps:
shot, left, right, back, tap:X,Y, hold:X,Y, 'msg:{"text":"hi"}', connected, disconnected,
wait:MS. Needs the signing key, and one `pio run -e x4pro` beforehand.
"""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "store"))
import publish  # noqa: E402

FW = ROOT / "firmware"
HOST = FW / "host_test"
BUILD = Path(tempfile.gettempdir()) / "x4preview-build"
UI = FW / "vendor/freeink-sdk/libs/ui/FreeInkUI"


def build():
    BUILD.mkdir(exist_ok=True)
    binary = BUILD / "preview"
    lua = FW / "lib/lua/src"
    sources = [HOST / "preview.cpp", HOST / "crypto_host.cpp", FW / "src/bundle.cpp", FW / "src/luaapp.cpp",
               FW / "src/text.cpp", UI / "src/FreeInkUI.cpp"]
    deps = sources + list((FW / "src").glob("*.h")) + list((HOST / "stubs").rglob("*.h"))
    if binary.exists() and binary.stat().st_mtime > max(p.stat().st_mtime for p in deps):
        return binary
    objects = []
    for c in lua.glob("*.c"):
        obj = BUILD / (c.stem + ".o")
        subprocess.run(["cc", "-O1", "-c", str(c), "-o", str(obj)], check=True)
        objects.append(str(obj))
    includes = [HOST / "stubs", FW / "src", UI / "include", lua, FW / ".pio/libdeps/x4pro/ArduinoJson/src"]
    subprocess.run(["c++", "-std=gnu++20", "-O1", "-w", *[f"-I{i}" for i in includes], *map(str, sources),
                    *objects, "-l:libcrypto.so.3", "-pthread", "-o", str(binary)], check=True)
    return binary


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    folder = ROOT / "apps" / sys.argv[1]
    if not (folder / "manifest.json").is_file():
        sys.exit(f"no app at {folder}")
    publish.check(folder)
    steps = sys.argv[2:] or ["shot"]
    if "shot" not in steps:
        steps.append("shot")
    binary = build()
    out = Path(tempfile.gettempdir()) / "x4preview" / folder.name
    shutil.rmtree(out, ignore_errors=True)
    (out / "sd/apps").mkdir(parents=True)
    (out / "sd/apps/.incoming.xte").write_bytes(publish.bundle(folder))
    result = subprocess.run([str(binary), str(out), *steps])
    shots = sorted(out.glob("shot*.pbm"), key=lambda p: int(p.stem[4:]))
    if shots:
        from PIL import Image

        sheet = Image.new("L", (492 * len(shots) - 12, 800), 128)
        for i, shot in enumerate(shots):
            sheet.paste(Image.open(shot).convert("L"), (i * 492, 0))
        sheet.save(out / "preview.png")
        print(f"screens: {out / 'preview.png'}")
    sys.exit(result.returncode)


if __name__ == "__main__":
    main()
