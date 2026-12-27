#!/usr/bin/env python3
"""Start a new app: tools/new_app.py <id> "<Name>" [--phone]

Writes apps/<id>/ with a manifest, a working main.lua, an icon (the first letter)
and, with --phone, a phone.js. Needs Pillow.
"""
import json
import re
import struct
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent

LUA_DEVICE = '''local count = store.get("count") or 0

function draw()
  ui.header("@NAME@")
  ui.text(20, 300, 440, 60, tostring(count), { font = "title", align = "center" })
  ui.text(20, 380, 440, 30, "Tap or press Right to count", { font = "small", align = "center" })
end

local function add(n)
  count = count + n
  store.set("count", count)
  ui.redraw()
end

function on_tap(x, y) add(1) end
function on_button(name) add(name == "left" and -1 or 1) end
'''

LUA_PHONE = '''local line = "Tap to ask your iPhone"

function draw()
  ui.header("@NAME@")
  ui.text(20, 320, 440, 160, line, { font = "body", align = "center", lines = 4 })
end

local function ask()
  if not phone.connected() then
    line = "No iPhone connected"
  else
    line = "Asking..."
    phone.send({ ask = true })
  end
  ui.redraw()
end

function on_tap(x, y) ask() end

function on_message(data)
  line = data.text or "No answer"
  ui.redraw()
end
'''

PHONE_JS = '''x4.onMessage(function (data) {
  if (!data.ask) return;
  x4.send({ text: "Hello from your iPhone" });
});
'''


def icon(letter):
    scale = 4
    big = Image.new("L", (48 * scale, 48 * scale), 255)
    d = ImageDraw.Draw(big)
    d.ellipse((2 * scale, 2 * scale, 46 * scale, 46 * scale), outline=0, width=4 * scale)
    d.text((24 * scale, 24 * scale), letter, font=ImageFont.load_default(size=28 * scale), fill=0, anchor="mm")
    img = big.resize((48, 48), Image.LANCZOS)
    px = img.load()
    out = bytearray(struct.pack("<HH", 48, 48))
    for y in range(48):
        row = bytearray(6)
        for x in range(48):
            if px[x, y] < 140:
                row[x // 8] |= 0x80 >> (x % 8)
        out += row
    return bytes(out)


def main():
    args = [a for a in sys.argv[1:] if a != "--phone"]
    phone = "--phone" in sys.argv
    if len(args) != 2:
        sys.exit(__doc__)
    app_id, name = args
    if not re.fullmatch(r"[a-z0-9-]{1,23}", app_id):
        sys.exit("id must be 1 to 23 of a-z, 0-9 and -")
    if len(name.encode()) > 39 or '"' in name or "\\" in name:
        sys.exit("name must be at most 39 bytes, without quotes or backslashes")
    folder = ROOT / "apps" / app_id
    if folder.exists():
        sys.exit(f"{folder} already exists")
    folder.mkdir(parents=True)
    manifest = {"id": app_id, "name": name, "version": "1.0.0", "type": "phone" if phone else "device",
                "api": 1, "description": name, "permissions": ["phone"] if phone else ["storage"]}
    (folder / "manifest.json").write_text(json.dumps(manifest) + "\n")
    (folder / "main.lua").write_text((LUA_PHONE if phone else LUA_DEVICE).replace("@NAME@", name))
    if phone:
        (folder / "phone.js").write_text(PHONE_JS)
    (folder / "icon.bin").write_bytes(icon(name[0].upper()))
    print(f"created {folder}")


if __name__ == "__main__":
    main()
