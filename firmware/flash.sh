#!/usr/bin/env bash
# Installs the X4 Companion firmware on an Xteink X4 Pro over USB-C.
#   ./flash.sh /dev/ttyACM0
# Writes a full image (bootloader + partition table + app) at 0x0. This also
# resets the OTA selector, so the companion boots instead of stock firmware.
# Back up your stock firmware first (see README). Do not use with a C3 X4.
set -euo pipefail

PORT="${1:?usage: ./flash.sh /dev/ttyACM0  (or your serial port)}"
HERE="$(cd "$(dirname "$0")" && pwd)"
BUILD="$HERE/.pio/build/x4pro"
ESPTOOL="${ESPTOOL:-esptool.py}"
IMG="$HERE/build/x4pro-companion-merged.bin"

for f in bootloader.bin partitions.bin firmware.bin; do
  [ -f "$BUILD/$f" ] || { echo "Missing $BUILD/$f. Run: pio run -e x4pro"; exit 1; }
done

mkdir -p "$HERE/build"
"$ESPTOOL" --chip esp32s3 merge_bin -o "$IMG" --flash_mode dio --flash_size 16MB \
  0x0 "$BUILD/bootloader.bin" \
  0x8000 "$BUILD/partitions.bin" \
  0x10000 "$BUILD/firmware.bin"

"$ESPTOOL" --chip esp32s3 --port "$PORT" --baud 921600 write_flash 0x0 "$IMG"
echo "Done. Press the reset button or power-cycle the X4 Pro."
