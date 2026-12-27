-- Hello World: touches every part of the app platform.
local greetings = { "Hello", "Hola", "Bonjour", "Ciao", "Aloha", "Hallo" }

local page = "home"      -- "home" or "about"
local which = store.get("greeting") or 1
local opens, taps = 0, store.get("taps") or 0
local phoneLine = "Tap to ask your iPhone"
local netLine = "Tap to reach the internet"

function on_open()
  opens = (store.get("opens") or 0) + 1
  store.set("opens", opens)
end

function on_close()
  store.set("greeting", which)
  store.set("taps", taps)
end

local function center(y, h, text, font, color, lines)
  ui.text(20, y, ui.width - 40, h, text,
          { font = font, align = "center", color = color or "black", lines = lines or 1 })
end

local function tile(x, value, label)
  ui.rect(x, 448, 214, 108, { radius = 18, width = 2 })
  ui.text(x, 458, 214, 52, tostring(value), { font = "title", align = "center" })
  ui.text(x, 514, 214, 26, label, { font = "small", align = "center" })
end

local function button(y, title, line)
  ui.rect(20, y, 440, 84, { radius = 18, width = 2 })
  ui.text(40, y + 12, 400, 32, title, { font = "body" })
  ui.text(40, y + 48, 400, 26, line, { font = "small" })
end

local function home()
  ui.header("Hello World")
  ui.image(20, 92, "assets/hero.bin")
  ui.rect(20, 296, 440, 136, { fill = true, radius = 24 })
  center(314, 56, greetings[which] .. ", world", "title", "white")
  center(380, 28, "Left and Right change the greeting", "small", "white")
  tile(20, opens, "times opened")
  tile(246, taps, "screen taps")
  button(570, "iPhone", phoneLine)
  button(664, "Internet", netLine)
  center(760, 26, "About this app", "small")
  ui.line(170, 788, 310, 788, 2)
end

local function about()
  ui.header("About")
  ui.image(216, 130, "icon.bin")
  center(206, 44, "Hello World 1.0.0", "title")
  center(280, 200, "A test of everything in an .xte bundle: a manifest, this Lua script, "
         .. "a phone script, an icon and a picture.", "reader", "black", 6)
  ui.rect(60, 520, 360, 2, { fill = true, color = "dark" })
  center(548, 120, "Saved on the X4: your greeting, the open count and the tap count.", "body", "black", 4)
  center(720, 30, "Swipe back to return", "small")
end

function draw()
  if page == "home" then home() else about() end
end

function on_button(name)
  which = (which - 1 + (name == "left" and -1 or 1)) % #greetings + 1
  store.set("greeting", which)
  ui.redraw()
end

function on_tap(x, y)
  if page ~= "home" then return end
  taps = taps + 1
  store.set("taps", taps)
  if y >= 570 and y < 654 then
    if phone.connected() then
      phoneLine = "Asking..."
      phone.send({ ask = "hello", greeting = greetings[which] })
    else
      phoneLine = "No iPhone connected"
    end
  elseif y >= 664 and y < 748 then
    local status, body = http.get("https://letsencrypt.org/robots.txt")
    netLine = status and ("Online: HTTPS answered " .. status) or ("Offline: " .. body)
  elseif y >= 750 then
    page = "about"
  end
  ui.redraw()
end

function on_back()
  if page == "about" then
    page = "home"
    ui.redraw()
    return true
  end
  return false
end

function on_message(data)
  if type(data) == "table" and data.text then
    phoneLine = data.text
    ui.redraw()
  end
end

function on_phone(connected)
  phoneLine = connected and "Tap to ask your iPhone" or "No iPhone connected"
  ui.redraw()
end
