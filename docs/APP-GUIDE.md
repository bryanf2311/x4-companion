# Making an app for the X4

An app is a folder in `apps/<id>/` that is packed and signed into one `.xte` file.
[APPS.md](../APPS.md) is the full reference; this is the working guide.

## The loop

```sh
tools/new_app.py todo "To Do"          # or add --phone for an app with a phone half
$EDITOR apps/todo/main.lua
tools/preview.py todo shot tap:240,300 shot right shot   # runs it, saves preview.png
store/publish.py apps                  # signs every app and updates the Store
```

`publish.py` needs the signing key (`~/.config/x4-store/signing.pem`). It publishes
everything in `apps/`, so keep unfinished apps elsewhere. To release a change,
**raise `version` in manifest.json**, or nobody is offered the update.

## Getting it onto the X4

- **On Wi-Fi:** X4 → Store → select the app. No phone needed.
- **Out and about:** iPhone app → Store → Send to X4. The phone downloads it over
  its own connection and sends it over Bluetooth. The X4 needs no Wi-Fi.

## Which type?

- `device`: runs entirely on the X4. Prefer this.
- `phone`: only when the X4 cannot do it (a login, a large page to parse, a
  secret key, anything over 16 KB). `phone.js` runs in the iPhone app.

## Design for this screen

- 480 x 800, black and white, portrait. Start `draw()` with `ui.header("Title")`;
  content starts at y = 92.
- Every change repaints in about half a second: no animation, no frequent timers.
- Touch targets at least 70 px tall. Left and Right buttons are optional extras;
  everything must work by touch. Swipe back and Home are handled for you.
- `ui.text` does not scroll. Split long content into pages yourself.
- Fonts: `small`, `body`, `title`, `reader` (serif, for reading), `huge` (digits and % only).
- Keep state with `store.set` as it changes. The X4 may sleep at any time.

## Limits

Bundle 128 KB, app memory 256 KB, saved data 4 KB, `http.get` 16 KB, a message to
or from the phone 1 KB. No `require`, `io` or `os`, so there is no clock on the
X4: ask the phone for the time.

## Common mistakes

- Drawing outside `draw()` stops the app. Change state, then call `ui.redraw()`.
- `permissions` must list what you use: `storage`, `phone`, `net`.
- `phone.js` has no timers and only runs while the app is open on the X4.
- Images are `.bin` files (see APPS.md); `apps/hello/make_art.py` shows how to draw them.
