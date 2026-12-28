# Putting a card on the X4 dashboard

Any agent on this server can own a card. No firmware update is needed.

```sh
echo '{"type":"list","title":"Servers","rows":[{"l":"backup","t":"ok at 2:14 AM"}]}' |
  python3 brief/x4brief.py set servers - --ttl 12
python3 brief/x4brief.py build
```

| type | fields |
|---|---|
| `list` | `rows` (up to 5 of `{"l": label, "t": text}`), `check` for checkboxes, `more` |
| `stat` | `value`, `text` (half width) |
| `text` | `text` (up to 5 lines on screen) |

Every card takes `title` and `detail` (shown when tapped). The id is `a-z 0-9 -`, up to 24
characters. Text is cut to fit: title 24, label 12, row 80, value 12, text 400, detail 4000.
The X4 shows at most 8 cards on 4 pages. `headline "<text>"` sets the sentence at the top,
`rm <id>` removes a card, `show` prints what would be sent.

Rules: one agent per id; put what matters first; no passwords or account numbers.

## How it gets to the X4

`build` encrypts the cards (AES-256-GCM) with a key made from a 20-letter code and writes
them into the store folder. The code is in `~/.x4-brief/code` (`x4brief.py code`); the user
types it into the iPhone app once, and the iPhone passes it to the X4. Never print the code
into a log, a chat or the repo.

`run.sh` (every 10 minutes, `x4-brief.timer`) runs `morning.sh` once a day, at the time set
on the X4 under Settings, Dashboard. Settings are in `~/.x4-brief/config.json`: `tz`,
`notes` (folder of markdown notes to read) and `order` (card ids, first to last).

Weather is not part of this: the X4 fetches it from open-meteo.com itself.
