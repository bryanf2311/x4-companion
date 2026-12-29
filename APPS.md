# Apps, Store and updates (v0.3)

This is the contract shared by the firmware, the iPhone app and the store server.

## The `.xte` bundle

```
<zip archive, every entry STORED (uncompressed)>
<signature: DER ECDSA P-256 / SHA-256 over the zip bytes>
<signature length: uint16 little-endian>
"XTE1"
```

At most 10 MB (10485760 bytes). Entry names are relative, `[A-Za-z0-9._/-]`, no `..`, no leading `/`, at most 40 characters.

| Entry | Required | Content |
|---|---|---|
| `manifest.json` | yes | see below |
| `main.lua` | yes | runs on the X4 (Lua 5.4, source text only) |
| `phone.js` | if `type` is `phone` | runs inside the iPhone app |
| `icon.bin` | yes | 48x48 image |
| `assets/*.bin` | no | more images |
| `assets/*.txt` | no | text the app reads with `assets.read` |

Image format: `uint16 width, uint16 height` (little-endian), then rows of 1-bit pixels, MSB first, each row padded to a whole byte. A set bit is ink.

```json
{"id":"hello","name":"Hello World","version":"1.0.0","type":"phone","api":1,
 "description":"Tests every part of a bundle.","permissions":["storage","phone","net"]}
```

`id`: `[a-z0-9-]`, 1 to 23 characters. `name`: at most 39 bytes. `type`: `device` or `phone`.

The public key that verifies bundles and firmware is in `firmware/src/pubkey.h` (PEM). The private key stays on the store server.

## Lua API (device)

The app may define these callbacks, all optional except `draw`:

`draw()`, `on_open()`, `on_close()`, `on_button(name)` (`"left"`, `"right"`), `on_tap(x, y)`, `on_hold(x, y)` (touch held still; firmware 0.6.0), `on_back()` (return true to keep the app open), `on_message(data)` (from `phone.js`), `on_phone(connected)`, `on_timer()`.

The screen is 480 x 800, white when `draw()` starts. Drawing functions work only inside `draw()`.

| Call | Notes |
|---|---|
| `ui.width`, `ui.height` | 480, 800 |
| `ui.text(x, y, w, h, text, opts)` | `opts`: `font` (`small`, `body`, `title`, `reader`, `huge`), `align` (`left`, `center`, `right`), `color` (`black`, `white`), `lines`. `huge` has only digits and `%`. |
| `ui.rect(x, y, w, h, opts)` | `opts`: `fill` (bool), `color` (`black`, `white`, `light`, `dark`), `radius`, `width` (outline) |
| `ui.line(x1, y1, x2, y2, width)` | |
| `ui.image(x, y, name, color)` | `name` is a bundle entry such as `"icon.bin"` |
| `ui.header(title)` | back arrow, title and rule; uses the top 84 px |
| `ui.redraw()` | ask for `draw()` again |
| `app.exit()`, `app.timer(ms)` | one-shot timer, at least 1000 ms |
| `store.get(key)`, `store.set(key, value)` | permission `storage`; strings, numbers, booleans; `nil` deletes |
| `phone.send(table)`, `phone.connected()` | permission `phone` |
| `http.get(url)` | permission `net`; returns `status, body` (body at most 16 KB), or `nil, error`. Blocks; turns Wi-Fi on. |
| `files.write(name, text)`, `files.append(name, text)` | permission `storage`; writes to this app's own folder `/apps-data/<id>/`. Names: letters, digits, `. - _`, 40 characters at most. Text at most 64 KB per call. Returns `true`. |
| `files.read(name)` | permission `storage`; returns the file's text, or `nil` if it does not exist. At most 64 KB. |
| `books.write(name, text)`, `books.append(name, text)` | permission `books`; writes `/books/<name>`, which shows in the Books app. Name must end in `.txt` or `.md`. A book is at most 4 MB. |

`assets.read(name)`: no permission. Returns the text of a file the bundle carries, such as `"assets/data.txt"`, or `nil`. At most 64 KB per call, like `files.read`. Read-only.

Libraries: basic functions, `string`, `table`, `math`, `utf8`. No `io`, `os`, `require`, `load`, `dofile`. An app is stopped if it uses more than 256 KB of memory or runs too long in one callback.

## phone.js API (iPhone, JavaScriptCore)

```js
x4.onOpen(function () {});          // the app was opened on the X4
x4.onClose(function () {});
x4.onMessage(function (data) {});   // from phone.send()
x4.send({any: "json"});             // to on_message()
x4.fetch(url, {method, headers, body}, function (status, text, error) {});  // permission "net"
x4.storage.get(key); x4.storage.set(key, value);                              // permission "storage"
x4.secret(key);                      // a value entered on the app's page on the iPhone; null if not set
x4.log("text");
```

### Settings (`secrets`)

An app that needs an API key, a server address or similar lists it in its manifest:

```json
"secrets": [{"key": "token", "label": "Readwise access token", "help": "readwise.io/access_token"}]
```

The app's page in the iPhone app shows one field per entry, and says "Needs setup" until all are filled. `help` is optional; a web address becomes a link. Add `"visible":true` for a value that needs no hiding, such as a server address. Values are kept in the iPhone's Keychain (not in the bundle, not on the X4). `x4.secret(key)` returns the value only for keys the manifest declares. Uninstalling the app removes its keys.

There are no timers: iOS suspends the app in the background and wakes it for Bluetooth messages. The X4 asks, the phone answers.

## Bluetooth additions

The link is not paired or encrypted (since 0.3.5). The device may split one line over several notifications.

`hello` gains: `"wifi":"<ssid or empty>"`, `"store":"<url or empty>"`, `"apps":<installed count>`.

Phone to device:

| Line | Reply |
|---|---|
| `{"t":"wifi","ssid":"..","pass":"..","store":"https://.."}` | `{"ok":true}`, later a `wifistate` event. Omit `pass` to keep the saved one. `store` alone changes only the store URL. |
| `{"t":"wifi","forget":true}` | `{"ok":true}` |
| `{"t":"apps"}` | `{"ok":true,"apps":[{"id":"hello","v":"1.0.0","name":"Hello World","type":"phone"}]}` |
| `{"t":"file","op":"begin","kind":"app","name":"hello.xte","size":N}` | then `data` and `end` as for books. `end` verifies and installs; an error means nothing was installed. |
| `{"t":"uninstall","id":".."}` | `{"ok":true}` |
| `{"t":"run","id":".."}` | opens an installed app on the X4 |
| `{"t":"app_msg","id":"..","data":{..}}` | `{"ok":true}`, or an error if that app is not open. The whole line is at most 1024 bytes. |
| `{"t":"ota"}` | opens the firmware update screen on the X4 |

Device to phone events (no reply expected):

- `{"t":"app_open","id":"hello","v":"1.0.0","type":"phone"}`: also sent again after a reconnect while the app is open.
- `{"t":"app_close","id":"hello"}`
- `{"t":"app_msg","id":"hello","data":{..}}`
- `{"t":"wifistate","ok":true,"msg":"Connected, 192.168.1.20"}`

## Phone relay

Lets the X4 reach the internet with no Wi-Fi. The app says it can do this with
`{"t":"ping","relay":true}`. Only GET is used. `id` numbers the request.

| Direction | Line |
|---|---|
| X4 to phone | `{"t":"net","id":1,"url":"..","max":32768}` |
| phone to X4 | `{"t":"netr","id":1,"status":200,"size":627}` |
| phone to X4 | `{"t":"netd","id":1,"seq":0,"b64":".."}`, at most 690 bytes of data each, `seq` from 0 |
| phone to X4 | `{"t":"nete","id":1}` when all `size` bytes are sent |
| phone to X4 | `{"t":"neterr","id":1,"err":".."}` instead, on failure |
| X4 to phone | `{"t":"netack","id":1,"seq":3}`: lines received. At most 6 may be unacknowledged. |
| X4 to phone | `{"t":"netcancel","id":1}` |

None of these get an `{"ok":..}` reply. The X4 uses the relay when its saved
Wi-Fi network is not in range or cannot be joined.

## Store server

Static files under one base URL.

```json
{"apps":[{"id":"hello","name":"Hello World","version":"1.0.0","type":"phone",
          "description":"..","size":4321,"url":"apps/hello-1.0.0.xte","sha256":"hex"}],
 "firmware":{"version":"0.3.1","size":123,"url":"firmware/x4-0.3.1.bin","sha256":"hex",
             "signature":"base64 DER ECDSA over the file","notes":".."}}
```

`GET <base>/index.json`. `url` values are relative to `<base>/`.

## Widgets (planned, not built yet)

The home screen will show small pieces of information from installed apps, the way the
Even G2 dashboard does. The user picks which widgets show and in what order. **The firmware
does not draw widgets yet**, so an app can declare them now, but nothing shows until the
dashboard update lands. Until then, keep the app's main screen complete on its own.

### Manifest

```json
"widgets": [{"id": "next", "name": "Next event", "sizes": ["full", "half"]}]
```

`id`: `[a-z0-9-]`, up to 24 characters, unique within the app. `name`: shown in the widget
picker, at most 39 bytes. `sizes`: `half` is 215 x 120 px, `full` is 440 x 120 px. Give the
smallest size that still makes sense.

### `main.lua`

```lua
function widget(id, size)   -- drawn with the same ui.* calls as draw()
  local w = size == "full" and 440 or 215
  ui.rect(0, 0, w, 120, {radius = 16, width = 2})
  ui.text(16, 9, w - 32, 30, "Next", {font = "small"})
  ui.text(16, 44, w - 32, 34, store.get("next_title") or "Nothing today", {font = "body", lines = 1})
  ui.text(16, 82, w - 32, 28, store.get("next_when") or "", {font = "small"})
end
```

Coordinates are relative to the widget's top-left corner. Drawing outside the box is clipped.

### Rules

- **Draw from saved data only.** `widget()` must not call `http.get` or wait on anything.
  Keep what it shows in `store.set`, filled by `on_message` (from the iPhone) or `on_timer`.
- **Refresh rarely.** The screen only changes when the app's data changes. Do not use a
  timer that redraws a widget more often than once a minute, and do not fetch more often
  than once an hour. Every redraw costs battery and time on e-ink.
- **Short text.** At most 3 lines of `small` or 1 line of `body`. No paragraphs, no
  emoji, no markdown. The X4 is small and should be read at a glance.
- **Tap opens the app.** A tap on a widget runs `on_open` for the app, like opening it
  from Apps. Widgets have no tap handler of their own.
- **No network, no timers, no AI calls on the device.** Work that needs an AI or a
  server belongs on the iPhone (`phone.js`), which pushes the result into `store`.
- Permissions are the same as the app's. A widget never gets more than the app has.

### Testing

`tools/preview.py <id> shot` shows the app's screens; widgets will get their own preview
size once the dashboard lands. Until then, check the text fits in the box at both sizes
by drawing it in a test `draw()`.
