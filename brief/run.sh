#!/usr/bin/env bash
# Run every few minutes by x4-brief.timer: the morning cards once a day, at the time
# chosen on the X4, and otherwise just drop cards that have expired.
HERE="$(cd "$(dirname "$0")" && pwd)"
if python3 -I "$HERE/x4brief.py" due; then
  python3 -I "$HERE/x4brief.py" done   # once a day, even if it fails
  exec "$HERE/morning.sh"
fi
exec python3 -I "$HERE/x4brief.py" build >/dev/null
