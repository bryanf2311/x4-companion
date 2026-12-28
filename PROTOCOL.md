# X4 Companion protocol (v0.3)

Since 0.3.5 the link is not paired or encrypted. App, Store, Wi-Fi and update messages are
listed in [APPS.md](APPS.md).

## Transport

Nordic UART-style BLE service, advertised as `X4 Companion`.

| Item | UUID |
|---|---|
| Service | `F7291A74-F7FD-43AB-B8BB-954749FD88AB` |
| RX (phone writes) | `6E400002-B5A3-F393-E0A9-E50E24DCCA9E` |
| TX (device notifies) | `6E400003-B5A3-F393-E0A9-E50E24DCCA9E` |

Frames are newline-terminated JSON objects, at most 1024 bytes each. Bytes can be split across BLE writes or notifications. The receiver buffers until `\n`.

## Phone to device

Every request except `ping` and `open` gets exactly one reply, in the order sent:

- Success: `{"ok":true}` (file `data` replies add `"got":N`, and `end` adds `"bytes":N`)
- Failure: `{"ok":false,"error":"message"}`

### `ping`
`{"t":"ping"}`. The device answers with a `hello` event (below), not a reply line.

### `app`: push or replace an app
Apps are stored on the device, newest first, up to 6 apps. Pushing an existing `id` replaces it.

List app (rows the user can tap):
```json
{"t":"app","id":"ai","title":"AI","type":"list",
 "items":[{"id":"work","label":"Work notes","sub":"idle"}]}
```

Text app (paged, scrollable):
```json
{"t":"app","id":"chat","title":"Work notes","type":"text","body":"Hello\n\nWorld"}
```

Status app (key/value rows):
```json
{"t":"app","id":"build","title":"Build","type":"status",
 "rows":[{"k":"State","v":"running"},{"k":"Step","v":"3 of 5"}]}
```

Limits: 16 list items, 12 rows, 2048 bytes of body text, 24-character `id`, 40-character `title`. Longer values are truncated.

A legacy line `{"app":"id","title":"...","body":"..."}` (no `t`) is treated as a text app.

### `open`
`{"t":"open","id":"chat"}` switches the X4 to that app. Replies `{"ok":true}`, or an error if the app is unknown.

### `rm`
`{"t":"rm","id":"chat"}` removes an app.

### `file`: send a book
The iPhone app turns EPUB files into plain text before sending. Books are stored under `/books/` on the SD card. Only `.txt` and `.md` names are accepted, up to 4 MB.

1. `{"t":"file","op":"begin","name":"book.txt","size":12345}`
2. Repeat `{"t":"file","op":"data","b64":"<base64 of up to 384 raw bytes>"}`, waiting for each `{"ok":true,"got":N}`
3. `{"t":"file","op":"end"}`, reply `{"ok":true,"bytes":N}`

`{"t":"file","op":"abort"}` cancels an open transfer.

Names may contain only letters, digits, `.`, `-` and `_`.

### `dash`: home screen settings
`{"t":"dash","time":1798416000,"offset":-21600,"code":"...","town":{"name":"Austin, TX","lat":30.27,"lon":-97.74}}`.
Every field is optional. `code` is the 20-letter brief code (`""` removes it and the brief);
`time` is Unix seconds and `offset` the time zone in seconds east of UTC. Needs firmware 0.4.0.
The `hello` event also carries `town`, `code` (whether one is saved) and `brief` (when the
shown brief was written).

## Device to phone

### `hello` (event)
Sent on connect and in reply to `ping`:
```json
{"t":"hello","fw":"0.3.0","reset":"power-on","batt":84,"sd":true,"books":3}
```
`reset` is the reason for the last boot, for example `power-on`, `brownout`, or `software`. It helps diagnose disconnects.

### `event` (tap)
When you tap a list row on the X4 (the iPhone app only logs it since 0.3.8): `{"t":"event","app":"ai","item":"work"}`.

## Device behavior

- Left and Right move the selection, turn pages, or change the light. Tapping a row opens it. In a book, tap the left half for the previous page and the right half for the next.
- Home pad: goes to the launcher. A swipe right or a tap on the header arrow goes back one level.
- Power: a click sleeps (the power button wakes it). Hold for 0.7 s for a menu with Restart, Power off and Cancel. On USB power, Power off sleeps instead.
- Reading progress is saved per book on the SD card.
- Books and apps stay usable when the phone is not connected.
- The Status screen shows the boot reset reason, the last BLE disconnect reason, battery, SD, and book count.
