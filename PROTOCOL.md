# X4 Companion BLE protocol (v0.1)

- Device name (advertised): `X4 Companion`
- Service UUID: `6E400001-B5A3-F393-E0A9-E50E24DCCA9E` (Nordic UART style)
- RX (phone writes, write-without-response): `6E400002-B5A3-F393-E0A9-E50E24DCCA9E`
- TX (device notifies): `6E400003-B5A3-F393-E0A9-E50E24DCCA9E`

## Messages

One UTF-8 JSON object per line, terminated by `\n` (a trailing `\r` is ignored).
Lines are at most 1024 bytes.

```json
{"app":"status","title":"Build passed","body":"42 tests, 0 failures"}
```

| field | limit | meaning |
|---|---|---|
| `app` | 23 chars | Stable id for a stream of messages, e.g. `status`, `articles`. A new message replaces the previous one for the same app. |
| `title` | 39 chars | Shown in the list. Required. |
| `body` | 512 chars | Shown when the card is opened. Optional. |

Up to 6 apps are kept, newest first. The oldest is evicted when a 7th app arrives.

## Acks

For each line the device notifies on TX:

- `{"ok":true}` when stored
- `{"ok":false,"error":"..."}` for invalid JSON, a missing field, or a line over 1024 bytes

## Controls on the device

- List: Left/Right buttons move the selection; tap a row to open it.
- Detail: Left, Right, Home, or a tap goes back.

## Not in v0.1

Button events back to the phone, binary payloads, encryption/pairing, and
multiple devices. The link is open: anyone nearby can push messages while the
device is advertising. Keep this to a personal device for now.
