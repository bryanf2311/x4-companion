-- One Year Bible: the NLT One Year Bible in the order of the book.
-- The pages are laid out ahead of time and ship inside the app (assets/index.txt,
-- assets/chunks.txt and assets/c001.txt...); the X4 only draws the lines.

local TOP = 100

local entries = {}   -- entries[1] = front matter; entries[i] = day (i - 1): label, day, first, count
local chunks = {}    -- chunks[k] = first, count: the pages in file "c<k>"
local today = nil    -- "December 29", sent by the iPhone
local screen = "home"
local backTo = "home"
local listPage = 0
local cur = 0        -- the page on screen, counted from 0
local cacheK, cacheText = nil, nil
local hits = {}

local function hit(x, y, w, h, fn)
  hits[#hits + 1] = { x = x, y = y, w = w, h = h, fn = fn }
end

-- index.txt: "F|label|first|count" for the front matter, "D|n|label|first|count" per day.
local function parseIndex(text)
  entries = {}
  for line in string.gmatch(text, "[^\n]+") do
    local label, first, count = string.match(line, "^F|([^|]*)|(%d+)|(%d+)$")
    if label then
      entries[1] = { label = label, first = tonumber(first), count = tonumber(count) }
    else
      local n, dlabel, dfirst, dcount = string.match(line, "^D|(%d+)|([^|]*)|(%d+)|(%d+)$")
      if n then
        entries[#entries + 1] = { label = dlabel, day = tonumber(n), first = tonumber(dfirst), count = tonumber(dcount) }
      end
    end
  end
end

-- chunks.txt: "C|k|first|count" for each part file c<k>.
local function parseChunks(text)
  chunks = {}
  for line in string.gmatch(text, "[^\n]+") do
    local k, first, count = string.match(line, "^C|(%d+)|(%d+)|(%d+)$")
    if k then
      chunks[tonumber(k)] = { first = tonumber(first), count = tonumber(count) }
    end
  end
end

local function lastPage()
  local e = entries[#entries]
  return e.first + e.count - 1
end

local function entryFor(p)
  for i = 1, #entries do
    local e = entries[i]
    if p >= e.first and p < e.first + e.count then return i end
  end
  return nil
end

local function todayIndex()
  if not today then return nil end
  for i = 2, #entries do
    if entries[i].label == today then return i end
  end
  return nil
end

-- The lines of page p, as strings: the first letter is the code, S (small text),
-- H (heading), G<pixels> (gap) or N (rule). A part file is "P" then lines, page after page,
-- each page starting with a line that is only "P". nil if the part is missing.
local function pageLines(p)
  for k = 1, #chunks do
    local c = chunks[k]
    if p >= c.first and p < c.first + c.count then
      if cacheK ~= k or cacheText == nil then
        cacheText = assets.read(string.format("assets/c%03d.txt", k))
        cacheK = k
      end
      if cacheText == nil then return nil end
      local pos = 1
      for _ = 1, p - c.first do
        local a = string.find(cacheText, "\nP\n", pos, true)
        if not a then return {} end
        pos = a + 1
      end
      local stop = string.find(cacheText, "\nP\n", pos + 2, true)
      local body = string.sub(cacheText, pos + 2, (stop or (#cacheText + 1)) - 1)
      local out = {}
      for line in string.gmatch(body, "[^\n]+") do out[#out + 1] = line end
      return out
    end
  end
  return nil
end

local function openAt(p, from)
  cur = p
  backTo = from or "home"
  screen = "reader"
  store.set("pos", cur)
  ui.redraw()
end

local function go(delta)
  local p = cur + delta
  if p < 0 then p = 0 end
  if p > lastPage() then p = lastPage() end
  if p ~= cur then
    cur = p
    store.set("pos", cur)
  end
  ui.redraw()
end

-- Drawing helpers ----------------------------------------------------------

local function card(y, h, kicker, title, sub, onTap, filled)
  local ink = filled and "white" or "black"
  if filled then
    ui.rect(24, y, 432, h, { fill = true, radius = 18 })
  else
    ui.rect(24, y, 432, h, { radius = 18, width = 2 })
  end
  ui.text(48, y + 16, 384, 26, kicker, { font = "small", color = ink, lines = 1 })
  ui.text(48, y + 46, 384, 40, title, { font = "body", color = ink, lines = 1 })
  if sub then
    ui.text(48, y + h - 42, 384, 28, sub, { font = "small", color = ink, lines = 1 })
  end
  if onTap then hit(24, y, 432, h, onTap) end
end

local function button(y, label, onTap)
  ui.rect(24, y, 432, 76, { radius = 18, width = 2 })
  ui.text(48, y + 21, 384, 34, label, { font = "body", lines = 1 })
  hit(24, y, 432, 76, onTap)
end

-- Screens -------------------------------------------------------------------

local function drawHome()
  ui.header("One Year Bible")
  if #entries == 0 then
    card(TOP + 4, 150, "MISSING", "The book is not in this app", "Reinstall One Year Bible.", nil, false)
    return
  end
  local y = TOP + 4
  local ti = todayIndex()
  if ti then
    local e = entries[ti]
    card(y, 150, "TODAY", e.label, "Day " .. e.day .. " of 365", function() openAt(e.first, "home") end, true)
    y = y + 170
  end
  local saved = store.get("pos")
  local si = saved and entryFor(saved)
  if si then
    local e = entries[si]
    card(y, 130, "CONTINUE", e.label, "Page " .. (saved - e.first + 1) .. " of " .. e.count,
         function() openAt(saved, "home") end, false)
    y = y + 150
  end
  button(y, "Contents", function() screen = "contents"; listPage = 0 end)
  button(y + 96, "Front matter", function() openAt(entries[1].first, "home") end)
end

local function drawContents()
  ui.header("Contents")
  local per = 7
  local pages = math.max(1, math.ceil(#entries / per))
  if listPage >= pages then listPage = pages - 1 end
  local start = listPage * per + 1
  for j = 0, per - 1 do
    local i = start + j
    if i > #entries then break end
    local e = entries[i]
    local y = TOP + j * 76
    ui.rect(24, y, 432, 66, { radius = 14, width = 2 })
    ui.text(44, y + 18, 300, 30, e.label, { font = "body", lines = 1 })
    if e.day then
      ui.text(320, y + 22, 120, 26, "Day " .. e.day, { font = "small", align = "right", lines = 1 })
    end
    hit(24, y, 432, 66, function() openAt(e.first, "contents") end)
  end
  hit(24, 660, 140, 70, function() listPage = listPage - 1 end)
  hit(316, 660, 140, 70, function() listPage = listPage + 1 end)
  ui.rect(24, 660, 140, 70, { radius = 16, width = 2 })
  ui.text(24, 682, 140, 30, "Previous", { font = "small", align = "center", lines = 1 })
  ui.rect(316, 660, 140, 70, { radius = 16, width = 2 })
  ui.text(316, 682, 140, 30, "Next", { font = "small", align = "center", lines = 1 })
  ui.text(170, 682, 140, 30, (listPage + 1) .. " of " .. pages, { font = "small", align = "center", lines = 1 })
end

local function drawReader()
  local i = entryFor(cur)
  if not i then
    ui.header("One Year Bible")
    return
  end
  local e = entries[i]
  ui.header(e.label)
  local lines = pageLines(cur)
  if not lines then
    ui.text(24, 380, 432, 34, "This part is missing from the app.", { font = "body", align = "center", lines = 1 })
  else
    local y = TOP
    for _, line in ipairs(lines) do
      local code = string.sub(line, 1, 1)
      local text = string.sub(line, 2)
      if code == "S" then
        ui.text(24, y, 432, 28, text, { font = "small", lines = 1 })
        y = y + 28
      elseif code == "H" then
        ui.text(24, y, 432, 34, text, { font = "body", lines = 1 })
        y = y + 34
      elseif code == "G" then
        y = y + (tonumber(text) or 14)
      elseif code == "N" then
        ui.line(24, y + 10, 456, y + 10, 1)
        y = y + 22
      end
    end
  end
  ui.line(24, 744, 456, 744, 1)
  local where = e.day and ("Day " .. e.day .. " of 365") or "Front matter"
  ui.text(24, 752, 432, 28, where .. "   -   " .. (cur - e.first + 1) .. " of " .. e.count,
          { font = "small", align = "center", lines = 1 })
end

-- Callbacks -------------------------------------------------------------------

function on_open()
  local idx = assets.read("assets/index.txt")
  if idx then parseIndex(idx) end
  local ch = assets.read("assets/chunks.txt")
  if ch then parseChunks(ch) end
  screen = "home"
end

function draw()
  hits = {}
  if screen == "reader" then
    drawReader()
  elseif screen == "contents" then
    drawContents()
  else
    drawHome()
  end
end

function on_message(data)
  if type(data) ~= "table" then return end
  if type(data.today) == "string" then today = data.today end
  ui.redraw()
end

function on_tap(x, y)
  if screen == "reader" then
    if y < TOP - 4 then return end
    if x < 160 then go(-1) else go(1) end
    return
  end
  for _, h in ipairs(hits) do
    if x >= h.x and x < h.x + h.w and y >= h.y and y < h.y + h.h then
      h.fn()
      break
    end
  end
  ui.redraw()
end

function on_button(name)
  local d = name == "left" and -1 or 1
  if screen == "reader" then
    go(d)
  elseif screen == "contents" then
    listPage = math.max(0, listPage + d)
    ui.redraw()
  end
end

function on_back()
  if screen == "reader" then
    screen = backTo
    ui.redraw()
    return true
  end
  if screen == "contents" then
    screen = "home"
    ui.redraw()
    return true
  end
  return false
end
