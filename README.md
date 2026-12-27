# X4 Companion (MVP)

Pushes messages from an iPhone to an Xteink X4 Pro over Bluetooth Low Energy,
and shows them on the e-ink panel. Built on the FreeInk SDK (MIT).

```
firmware/   ESP32-S3 firmware (PlatformIO, FreeInk SDK vendored under vendor/)
ios/        SwiftUI app (XcodeGen project + IPA script)
PROTOCOL.md BLE message format
```

## 1. Back up the stock firmware first

Do this before flashing anything. The stock image is not published, so this
dump is your only way back.

```sh
pip install esptool
esptool.py --chip esp32s3 --port /dev/ttyACM0 read_flash 0 0x1000000 stock-x4pro-backup.bin
```

Dump it twice and compare checksums:

```sh
sha256sum stock-x4pro-backup.bin
```

Keep the file somewhere safe. To restore: `esptool.py --chip esp32s3 --port … write_flash 0x0 stock-x4pro-backup.bin`.

## 2. Build the firmware

```sh
cd firmware
pip install platformio
pio run -e x4pro
```

Output: `.pio/build/x4pro/{bootloader,partitions,firmware}.bin`.

## 3. Install the firmware

Connect the X4 Pro with USB-C, wake it, then:

```sh
./flash.sh /dev/ttyACM0      # macOS: /dev/cu.usbmodem*
```

This writes one merged image at 0x0 and resets the boot selector, so the
companion boots instead of stock.

If the serial port doesn't appear, the unit may be USB-locked. See the hardware
research notes (`x4pro-research/PLAN.md`, section 4). Unlock is per-unit and
unverified here.

## 4. Build the iPhone app

Requires a Mac with Xcode and an Apple ID (a free account works for installing
on your own phone, but the install expires after 7 days).

```sh
brew install xcodegen
cd ios
TEAM_ID=YOURTEAMID BUNDLE_ID=com.yourname.x4companion ./scripts/build-ipa.sh
```

Output: `ios/build/ipa/X4Companion.ipa`. To install it, use Xcode (Window → Devices
and Simulators → drag the IPA onto your phone) or Apple Configurator. To iterate,
open `ios/X4Companion.xcodeproj` in Xcode and press Run.

## 5. Use it

1. Power the X4 Pro. It advertises as `X4 Companion`.
2. Open the iPhone app and tap **Connect**. Status turns to "Connected".
3. Tap **Send demo**. A card appears on the X4 Pro.

## Status and limits

- Verified here: the firmware compiles (see the build section in the handoff).
- Not verified here: flashing, BLE pairing, and the iPhone build. Those need your
  device and a Mac. The first run is the real test.
- The Xteink panel-controller variant is detected at boot; the firmware uses
  FreeInk's detection, so the same build should work on all three panel batches.
- Body text uses FreeInk's built-in Latin font. Non-ASCII text may not render.
- No security yet: anyone nearby can push messages while the device is advertising.
