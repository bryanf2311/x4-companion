# X4 Companion (v0.4.0)

The X4 starts on a **dashboard**: the date, a one-line headline, the weather and your morning
brief, with **Apps** and **Keep reading** below. Tap a card for the full text, Left / Right
for more pages. It updates when you wake it, and stays on screen while it sleeps.

- **Weather:** set a town under Settings, Dashboard on the X4, or in the iPhone app.
- **Morning brief:** enter your 20-letter code once in the iPhone app, under Dashboard. How the
  brief is made and how other agents add cards: [brief/AGENTS.md](brief/AGENTS.md).

An open companion OS for the Xteink X4 Pro (e-ink). The iPhone is the brain:
it pushes apps, AI channel status and books to the X4 over Bluetooth Low Energy.
The X4 keeps working without the phone: it reads books from the SD card and
shows the last apps the phone sent. Built on the FreeInk SDK (MIT).

```
firmware/   ESP32-S3 firmware (PlatformIO, FreeInk SDK vendored under vendor/)
ios/        SwiftUI app (XcodeGen project + IPA script)
web/        browser flasher page (ESP Web Tools)
apps/       apps for the X4 (each folder becomes a signed .xte bundle)
store/      publish tool and read-only server for the Store and firmware updates
PROTOCOL.md BLE message format
APPS.md     app bundles, app APIs, Store and update formats
docs/       how to make an app
tools/      new_app.py and preview.py (try an app without an X4)
```

## What it does

- **Launcher:** Books, Store, Light, Settings, installed apps, and screens the phone has pushed.
- **Apps:** `.xte` bundles with a Lua script that runs on the X4 and, optionally, a
  `phone.js` that runs inside the iPhone app. Bundles must be signed. See APPS.md.
- **Store:** install and update apps over Wi-Fi on the X4, or from the iPhone app.
- **Firmware updates:** Settings, Firmware update. Images are signature-checked, and a
  new image that crashes early is rolled back.
- **Internet through the iPhone:** with no Wi-Fi in range, the Store, updates and apps
  fetch through the phone over Bluetooth. Slower; the app must not be swiped away.
- **Delete an app:** press and hold it on the home screen.
- **Bluetooth has no pairing.** Anyone in range who connects first can send content to
  the X4. Apps and firmware still have to be signed.
- **App pages:** every app has a page in the iPhone app to install, open, update and
  remove it, and to edit its settings (API keys stay in the iPhone's Keychain).
- **Books:** add `.epub`, `.txt` or `.md` files to the iPhone app. Read them there, or
  send them to the X4's SD card and read with the phone off. Progress is saved per book.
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
2. In the iPhone app, tap Connect. There is no code. If iOS has an old pairing, first
   choose Forget This Device in Settings, Bluetooth.
3. On the X4: Settings, Wi-Fi. Pick your network (2.4 GHz) and type the password.
   The Store address can be changed under Settings, Store address.
4. Open **Store** on the X4 or in the app and install Hello World.
5. Do not swipe the iPhone app away: iOS then stops reconnecting until you open it again.

Settings, Screen timeout puts the X4 to sleep when idle (default 5 minutes).

A sleeping X4 cannot be reached. It reconnects after you wake it. Reflashing over USB
erases the Wi-Fi settings.

## Run your own Store

```sh
openssl ecparam -genkey -name prime256v1 -noout -out ~/.config/x4-store/signing.pem
python3 store/publish.py apps
python3 store/publish.py firmware 0.3.1 "notes"
python3 store/serve.py          # localhost:8795; put HTTPS in front of it
```

Put the matching public key in `firmware/src/pubkey.h` and `ios/X4Companion/XteBundle.swift`.

## Status and limits

- Verified in CI: the firmware and the iOS app compile (GitHub Actions).
- `firmware/host_test/run.sh` runs the firmware UI on a computer against simulated
  buttons, touch and panel, and saves every screen as an image.
- Fonts and icons are generated by `firmware/tools/gen_assets.py`: Inter and
  Literata (SIL OFL 1.1) and Lucide (ISC). Licenses are in `firmware/assets/`.
- The X4 reads `.epub` with the SDK's FreeInkBook engine (headings, bold, italic,
  pictures), and `.txt` and `.md` as plain text. Copy-protected EPUBs are refused.
  The iPhone app sends an EPUB as it is and reads its own text copy of it. A book added
  to the iPhone before version 0.5.0 still goes as text: add it again to send the EPUB.
- Book fonts are generated by `firmware/tools/gen_book_fonts.py` (Literata).
- Reading positions are not shared between the iPhone and the X4.
- The iPhone app itself does not update over the air.
