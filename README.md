# X4 Companion (v0.2)

An open companion OS for the Xteink X4 Pro (e-ink). The iPhone is the brain:
it pushes apps, AI channel status and books to the X4 over Bluetooth Low Energy.
The X4 keeps working without the phone: it reads books from the SD card and
shows the last apps the phone sent. Built on the FreeInk SDK (MIT).

```
firmware/   ESP32-S3 firmware (PlatformIO, FreeInk SDK vendored under vendor/)
ios/        SwiftUI app (XcodeGen project + IPA script)
web/        browser flasher page (ESP Web Tools)
PROTOCOL.md BLE message format
BACKEND.md  contract for your own AI backend
```

## What it does

- **Launcher:** Books, Status, and every app the phone has pushed.
- **AI channels:** the phone syncs your backend's channels as a list app. Tap a
  channel on the X4 and the phone loads its recent messages. Send replies from the phone.
- **Custom apps:** list, text, or status apps defined as JSON in the iPhone app.
- **Books:** send `.txt` or `.md` files from the phone to the SD card. Read them
  with the phone off. Progress is saved per book.
- **Status screen:** firmware version, boot reset reason, last BLE disconnect
  reason, battery, SD, and book count.

## 1. Flash the firmware

1. Open the latest **firmware** run in the Actions tab and download the
   `x4pro-companion-flasher` artifact.
2. Unzip it and serve the folder: `python3 -m http.server 8000`.
3. Open http://localhost:8000 in Chrome or Edge, connect the X4 Pro over USB-C,
   and click **Install**.

Flashing writes one merged image at 0x0 and resets the boot selector, so the
companion boots instead of stock.

To build it yourself:

```sh
cd firmware
pip install platformio esptool
pio run -e x4pro
./flash.sh /dev/ttyACM0      # macOS: /dev/cu.usbmodem*
```

Back up the stock firmware before flashing. The stock image is not published:

```sh
esptool.py --chip esp32s3 --port /dev/ttyACM0 read_flash 0 0x1000000 stock-x4pro-backup.bin
```

If the serial port doesn't appear, the unit may be USB-locked. See
`x4pro-research/PLAN.md`, section 4.

## 2. Install the iPhone app

The GitHub **ios-ipa** workflow builds `X4Companion-unsigned.ipa` on every push.
Download it from the run's Artifacts section.

The IPA is unsigned, so sign it with your own Apple ID:

1. On a Windows or Mac computer, install Sideloadly (sideloadly.io).
2. On the iPhone, turn on Developer Mode (Settings → Privacy & Security), then restart.
3. Connect the iPhone, drag the IPA into Sideloadly, enter your Apple ID, and start.
4. On the iPhone, trust the profile in Settings → General → VPN & Device Management.

A free Apple ID signing lasts 7 days. Repeat step 3 when it expires. Sideloadly
may ask for a unique bundle ID, such as `com.yourname.x4companion`.

To build with your own Team ID on a Mac instead:

```sh
brew install xcodegen
cd ios
TEAM_ID=YOURTEAMID BUNDLE_ID=com.yourname.x4companion ./scripts/build-ipa.sh
```

## 3. Use it

1. Power the X4 Pro. It advertises as `X4 Companion`.
2. In the iPhone app, open **Device** and tap **Connect**.
3. Open **Settings** and enter your AI backend URL (see BACKEND.md). Optional token.
4. Open **Apps** and tap **Sync AI channels to device**. Tap a channel on the X4.
5. Open **Books** to send a `.txt` or `.md` file to the X4.

## Status and limits

- Verified in CI: the firmware and the iOS app compile (GitHub Actions).
- Not verified on hardware yet: BLE stability on battery, the book transfer, and
  the AI channel flow. If the connection drops, report the Status screen's
  "Boot reset" and "Last disconnect" values.
- Reader supports `.txt` and `.md` only. EPUB is not implemented.
- Live status updates need a manual sync. Automatic polling is not implemented.
