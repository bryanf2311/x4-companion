#!/usr/bin/env python3
"""The morning brief: collects widgets, encrypts them and puts the result on the store.

Private files live in ~/.x4-brief (never in the repo). See brief/AGENTS.md.
"""
import argparse
import fcntl
import hashlib
import json
import os
import re
import secrets
import sys
import time
from contextlib import contextmanager
from datetime import datetime
from pathlib import Path
from zoneinfo import ZoneInfo

from cryptography.hazmat.primitives.ciphers.aead import AESGCM

HOME = Path(os.environ.get("X4_BRIEF_DIR", "~/.x4-brief")).expanduser()
STORE = Path(os.environ.get("X4_STORE_DIR", "~/x4-store-public")).expanduser()
ALPHABET = "abcdefghjkmnpqrstuvwxyz"  # no i, l or o
ID = re.compile(r"^[a-z0-9-]{1,24}$")
MAGIC = b"X4B1"
MAX_JSON = 16 * 1024
DEFAULTS = {"tz": "America/Chicago", "order": ["agenda", "tasks", "brief"]}


def config():
    try:
        return {**DEFAULTS, **json.loads((HOME / "config.json").read_text())}
    except FileNotFoundError:
        return dict(DEFAULTS)


def write(path, data, mode=0o600):
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + ".tmp")
    tmp.write_bytes(data)
    tmp.chmod(mode)
    tmp.replace(path)


@contextmanager
def lock():
    HOME.mkdir(mode=0o700, parents=True, exist_ok=True)
    with open(HOME / "lock", "w") as f:
        fcntl.flock(f, fcntl.LOCK_EX)
        yield


def read_code():
    try:
        return (HOME / "code").read_text().strip()
    except FileNotFoundError:
        sys.exit("No code yet. Run: x4brief.py init")


def key_of(code):
    return hashlib.sha256(f"x4-brief-key:{code}".encode()).digest()


def file_of(code):
    return STORE / "brief" / hashlib.sha256(f"x4-brief-id:{code}".encode()).hexdigest()[:32]


def seal(code, data):
    nonce = secrets.token_bytes(12)
    return MAGIC + nonce + AESGCM(key_of(code)).encrypt(nonce, data, MAGIC)


def unseal(code, blob):
    if blob[:4] != MAGIC:
        raise ValueError("not a brief")
    return AESGCM(key_of(code)).decrypt(blob[4:16], blob[16:], MAGIC)


def text(value, cap, newlines=False):
    """A string cut to `cap` UTF-8 bytes on a whole character."""
    s = "" if value is None else str(value)
    s = s.strip() if newlines else " ".join(s.split())
    return s.encode()[:cap].decode(errors="ignore")


def widget(ident, raw):
    """One widget, checked and cut to what the X4 shows."""
    if not ID.match(ident):
        raise ValueError("id must be a-z, 0-9 or -, up to 24 characters")
    if not isinstance(raw, dict) or raw.get("type") not in ("list", "stat", "text"):
        raise ValueError('type must be "list", "stat" or "text"')
    out = {"id": ident, "type": raw["type"], "title": text(raw.get("title") or ident, 24)}
    if raw["type"] == "list":
        rows = raw.get("rows") or []
        if not isinstance(rows, list):
            raise ValueError("rows must be a list")
        out["rows"] = [{"l": text(r.get("l"), 12), "t": text(r.get("t"), 80)} for r in rows[:5]]
        if raw.get("check"):
            out["check"] = True
        more = int(raw.get("more") or 0) + max(0, len(rows) - 5)
        if more > 0:
            out["more"] = more
    elif raw["type"] == "stat":
        out["value"] = text(raw.get("value"), 12)
        out["text"] = text(raw.get("text"), 80)
    else:
        out["text"] = text(raw.get("text"), 400)
    detail = text(raw.get("detail"), 4000, newlines=True)
    if detail:
        out["detail"] = detail
    return out


def set_widget(ident, raw, hours):
    w = widget(ident, raw)
    now = int(time.time())
    write(HOME / "widgets" / f"{ident}.json",
          json.dumps({"set": now, "expires": now + int(hours * 3600), "widget": w}).encode())


def set_headline(value, hours):
    now = int(time.time())
    write(HOME / "headline.json",
          json.dumps({"set": now, "expires": now + int(hours * 3600), "text": text(value, 120)}).encode())


def load(path, now):
    try:
        item = json.loads(path.read_text())
    except (FileNotFoundError, ValueError):
        return None
    if item.get("expires", 0) <= now:
        path.unlink(missing_ok=True)
        return None
    return item


def assemble(now=None):
    now = now or int(time.time())
    cfg = config()
    items = [i for i in (load(p, now) for p in sorted((HOME / "widgets").glob("*.json"))) if i]
    rank = {ident: n for n, ident in enumerate(cfg["order"])}
    items.sort(key=lambda i: (rank.get(i["widget"]["id"], len(rank)), i["widget"]["id"]))
    head = load(HOME / "headline.json", now)
    # The brief is as old as its newest part, so the X4 can say when it is from.
    stamps = [i["set"] for i in items[:8]] + ([head["set"]] if head else [])
    generated = max(stamps, default=now)
    brief = {"v": 1, "generated": generated,
             "date": datetime.fromtimestamp(generated, ZoneInfo(cfg["tz"])).date().isoformat(),
             "headline": head["text"] if head else "",
             "widgets": [i["widget"] for i in items[:8]]}
    while len(dump(brief)) > MAX_JSON:
        longest = max(brief["widgets"], key=lambda w: len(w.get("detail", "")))
        if not longest.get("detail"):
            brief["widgets"].pop()
        else:
            longest["detail"] = text(longest["detail"], len(longest["detail"].encode()) // 2, newlines=True)
    return brief


def dump(brief):
    return json.dumps(brief, ensure_ascii=False, separators=(",", ":")).encode()


def build():
    """Writes the encrypted brief if its contents changed. True if it did."""
    code = read_code()
    target = file_of(code)
    data = dump(assemble())
    for old in target.parent.glob("*"):  # left over from an earlier code
        if old.name != target.name:
            old.unlink()
    try:
        if unseal(code, target.read_bytes()) == data:
            return False
    except Exception:
        pass
    write(target, seal(code, data), 0o644)
    return True


def due(now=None):
    """True once a day, from the time chosen on the X4."""
    local = datetime.fromtimestamp(now or time.time(), ZoneInfo(config()["tz"]))
    try:
        at = (HOME / "at").read_text().strip()
    except FileNotFoundError:
        at = "0600"
    # A quarter hour early, so it is ready at the chosen time.
    want = int(at[:2]) * 60 + int(at[2:]) - 15
    try:
        last = (HOME / "last-run").read_text().strip()
    except FileNotFoundError:
        last = ""
    return last != local.date().isoformat() and local.hour * 60 + local.minute >= want


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = p.add_subparsers(dest="cmd", required=True)
    for name in ("init", "code", "build", "show", "due", "done"):
        sub.add_parser(name)
    s = sub.add_parser("set")
    s.add_argument("id")
    s.add_argument("file", help="JSON file, or - for standard input")
    h = sub.add_parser("headline")
    h.add_argument("text")
    for q in (s, h):
        q.add_argument("--ttl", type=float, default=36, help="hours to keep it (default 36)")
    r = sub.add_parser("rm")
    r.add_argument("id")
    a = p.parse_args()

    if a.cmd == "due":
        sys.exit(0 if due() else 1)
    with lock():
        if a.cmd == "init":
            if (HOME / "code").exists():
                sys.exit("A code already exists. It was not changed.")
            write(HOME / "code", "".join(secrets.choice(ALPHABET) for _ in range(20)).encode())
            print("Code created. Show it with: x4brief.py code")
        elif a.cmd == "code":
            c = read_code()
            print(" ".join(c[i:i + 5] for i in range(0, 20, 5)))
        elif a.cmd == "set":
            raw = sys.stdin.read() if a.file == "-" else Path(a.file).read_text()
            try:
                set_widget(a.id, json.loads(raw), a.ttl)
            except (ValueError, AttributeError, TypeError) as e:
                sys.exit(f"Not stored: {e}")
        elif a.cmd == "headline":
            set_headline(a.text, a.ttl)
        elif a.cmd == "rm":
            if not ID.match(a.id):
                sys.exit("bad id")
            (HOME / "widgets" / f"{a.id}.json").unlink(missing_ok=True)
        elif a.cmd == "build":
            print("Brief updated." if build() else "No change.")
        elif a.cmd == "done":
            write(HOME / "last-run", datetime.now(ZoneInfo(config()["tz"])).date().isoformat().encode())
        elif a.cmd == "show":
            print(json.dumps(assemble(), ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
