-- Readwise Reader: Inbox and Feed. The iPhone does every Readwise call (see phone.js);
-- the token never reaches the X4. The last list is kept for when the phone is away.

local TABS = { { id = "new", name = "Inbox" }, { id = "feed", name = "Feed" } }
local PER_PAGE = 4
local CACHE_MAX = 8

local tab = 1
local view = "list"            -- "list" or "article"
local status = "Starting..."
local busy = false
local pendingLoc = nil         -- the list we asked for, until its answer arrives
local lists = {}               -- per location: items, pending, cursor, first, loaded, page, nextPage
local art = nil                -- article being read: id, title, site, n, total, text
local saving = nil             -- article being saved to Books: id, name, n, total
local saveNote = nil           -- last save result, shown on the Save button
local picked = nil             -- Feed item held down: the save-or-delete page

local function loc() return TABS[tab].id end

local function listOf(l)
  if not lists[l] then
    lists[l] = { items = {}, pending = nil, cursor = nil, first = true, loaded = false, page = 1, nextPage = nil }
  end
  return lists[l]
end

local function shorten(s, n)
  s = s or ""
  if #s > n then return s:sub(1, n - 3) .. "..." end
  return s
end

-- Saved titles, so the lists still show when the iPhone is away.
local function loadCache(l)
  local s = listOf(l)
  if s.loaded or #s.items > 0 then return end
  local raw = store.get("cache_" .. l)
  if not raw then return end
  for line in string.gmatch(raw, "[^\n]+") do
    local id, t, site, rt = line:match("^([^\t]*)\t([^\t]*)\t([^\t]*)\t(.*)$")
    if id and id ~= "" then
      s.items[#s.items + 1] = { id = id, title = t, site = site, rt = rt }
    end
  end
end

local function saveCache(l)
  local s = listOf(l)
  local out = {}
  for i = 1, math.min(#s.items, CACHE_MAX) do
    local it = s.items[i]
    out[#out + 1] = table.concat({ it.id, it.title, it.site, it.rt }, "\t")
  end
  store.set("cache_" .. l, table.concat(out, "\n"))
end

local function offlineStatus()
  return "iPhone not connected. Showing saved copy."
end

-- Ask the iPhone for one page of a list. cursor is nil for the first page.
local function ask(l, cursor)
  if busy then return false end
  if not phone.connected() then
    status = offlineStatus()
    ui.redraw()
    return false
  end
  local s = listOf(l)
  s.first = (cursor == nil)
  s.pending = {}
  busy = true
  pendingLoc = l
  status = "Syncing..."
  phone.send({ c = "list", loc = l, cursor = cursor or "" })
  ui.redraw()
  return true
end

local function switchTab(i)
  if i == tab then return end
  tab = i
  local s = listOf(loc())
  if not s.loaded and phone.connected() then ask(loc()) end
  ui.redraw()
end

local function open(item)
  if not phone.connected() then
    status = "Connect your iPhone to open this item."
    ui.redraw()
    return
  end
  view = "article"
  saveNote = nil
  art = { id = item.id, title = item.title, site = item.site, n = 1, total = nil, text = nil }
  phone.send({ c = "read", id = item.id, n = 1 })
  ui.redraw()
end

local function turn(n)
  if saving then return end
  if not art or art.text == nil then return end
  if n < 1 or (art.total and n > art.total) then return end
  if not phone.connected() then
    status = offlineStatus()
    ui.redraw()
    return
  end
  art.n = n
  art.text = nil
  phone.send({ c = "read", id = art.id, n = n })
  ui.redraw()
end

-- Save the whole article as a .txt in the Books app: the title, then every page in order.
local function saveToBooks()
  if saving or not art or art.text == nil or not art.total then return end
  if not phone.connected() then
    saveNote = "Connect your iPhone to save"
    ui.redraw()
    return
  end
  local base = (art.title or ""):gsub("[^%w]+", "_"):sub(1, 36)  -- 40 with ".txt", the X4's limit
  if base == "" or base == "_" then base = "article" end
  local name = base .. ".txt"
  local header = (art.title or "") .. "\n" .. (art.site or "") .. "\n\n"
  local ok, err = pcall(books.write, name, header)
  if not ok then
    saveNote = "Save failed: " .. tostring(err)
    ui.redraw()
    return
  end
  saving = { id = art.id, name = name, n = 1, total = art.total }
  saveNote = nil
  phone.send({ c = "read", id = art.id, n = 1 })
  ui.redraw()
end

-- Drawing

local function drawTabs()
  for i, t in ipairs(TABS) do
    local x = i == 1 and 20 or 246
    local on = (i == tab)
    ui.rect(x, 96, 214, 64, { fill = on, radius = 14, width = 2 })
    ui.text(x, 112, 214, 36, t.name, { font = "body", align = "center", color = on and "white" or "black" })
  end
end

local function navButton(x, label)
  ui.rect(x, 736, 110, 50, { radius = 12, width = 2 })
  ui.text(x, 748, 110, 28, label, { font = "small", align = "center" })
end

-- Which small page button was tapped, with some room around it: "prev", "next" or nil.
local function navAt(x, y)
  if y < 722 then return nil end
  if x < 160 then return "prev" elseif x >= 320 then return "next" end
  return nil
end

local function drawList()
  drawTabs()
  ui.text(20, 166, 440, 28, status, { font = "small", align = "center" })
  local s = listOf(loc())
  if #s.items == 0 then
    local msg
    if busy then msg = "Loading..."
    elseif phone.connected() then msg = "Nothing here. Tap the status line to refresh."
    else msg = "Connect your iPhone to load your " .. TABS[tab].name .. "." end
    ui.text(20, 300, 440, 120, msg, { font = "body", align = "center", lines = 3 })
    return
  end
  local first = (s.page - 1) * PER_PAGE
  for i = 0, PER_PAGE - 1 do
    local it = s.items[first + i + 1]
    if it then
      local y = 200 + i * 110
      ui.rect(20, y, 440, 104, { radius = 12, width = 2 })
      ui.text(36, y + 6, 408, 66, it.title, { font = "body", lines = 2 })
      local meta = it.site
      if it.rt ~= "" then meta = meta .. " | " .. it.rt end
      ui.text(36, y + 76, 408, 22, meta, { font = "small", lines = 1 })
    end
  end
  local pc = math.max(1, math.ceil(#s.items / PER_PAGE))
  ui.text(160, 748, 160, 28, "Page " .. s.page .. " of " .. pc, { font = "small", align = "center" })
  navButton(20, "Prev")
  local nextLabel = "End"
  if s.page < pc then nextLabel = "Next" elseif s.cursor then nextLabel = "More" end
  navButton(350, nextLabel)
end

local function drawArticle()
  local where = ""
  if art.total then where = "  |  " .. art.n .. " of " .. art.total end
  ui.text(20, 96, 440, 28, (art.site or "") .. where, { font = "small", align = "center" })
  if art.text then
    ui.text(20, 128, 440, 448, art.text, { font = "reader", lines = 10 })
  else
    ui.text(20, 300, 440, 60, "Loading...", { font = "body", align = "center" })
  end
  local label = saveNote or "Save to Books"
  if saving then label = "Saving " .. saving.n .. " of " .. saving.total end
  ui.rect(20, 640, 440, 64, { radius = 14, width = 2, fill = saving ~= nil })
  ui.text(20, 654, 440, 36, label, { font = "body", align = "center", color = saving and "white" or "black" })
  navButton(20, "Prev")
  navButton(350, "Next")
end

local function choice(y, label, filled)
  ui.rect(40, y, 400, 84, { radius = 16, width = 2, fill = filled })
  ui.text(40, y + 24, 400, 36, label, { font = "body", align = "center", color = filled and "white" or "black" })
end

local function drawChoose()
  ui.text(30, 130, 420, 110, picked.item.title, { font = "body", align = "center", lines = 3 })
  ui.text(30, 260, 420, 60, picked.note, { font = "small", align = "center", lines = 2 })
  if picked.busy then return end
  choice(340, "Save to Inbox", true)
  choice(450, "Delete", false)
  choice(560, "Cancel", false)
end

-- Move a Feed item to the Inbox, or delete it from Readwise.
local function act(command)
  if not phone.connected() then
    picked.note = "Connect your iPhone first."
  else
    picked.busy = true
    picked.note = command == "delete" and "Deleting..." or "Saving to Inbox..."
    phone.send({ c = command, id = picked.item.id })
  end
  ui.redraw()
end

local function dropItem(l, id)
  local s = listOf(l)
  for i, it in ipairs(s.items) do
    if it.id == id then
      table.remove(s.items, i)
      break
    end
  end
  s.page = math.min(s.page, math.max(1, math.ceil(#s.items / PER_PAGE)))
  saveCache(l)
end

function draw()
  if view == "choose" and picked then
    ui.header("Feed item")
    drawChoose()
  elseif view == "article" and art then
    ui.header(shorten(art.title or "Article", 26))
    drawArticle()
  else
    ui.header("Readwise Reader")
    drawList()
  end
end

-- Lifecycle and input

function on_open()
  view = "list"
  picked = nil
  art = nil
  saving = nil
  saveNote = nil
  busy = false
  for _, t in ipairs(TABS) do loadCache(t.id) end
  if phone.connected() then
    ask(loc())
  else
    status = offlineStatus()
    ui.redraw()
  end
end

function on_close()
  busy = false
  saving = nil
end

function on_phone(connected)
  if connected then
    status = "iPhone connected"
    if not listOf(loc()).loaded then ask(loc()) end
  else
    busy = false
    if saving then
      saveNote = "Save stopped: iPhone disconnected"
      saving = nil
    end
    for _, t in ipairs(TABS) do listOf(t.id).pending = nil end
    status = offlineStatus()
  end
  ui.redraw()
end

function on_message(d)
  if type(d) ~= "table" then return end
  if d.k == "item" then
    local s = listOf(d.loc)
    s.pending = s.pending or {}
    s.pending[#s.pending + 1] = { id = d.id, title = d.t or "", site = d.s or "", rt = d.r or "" }
  elseif d.k == "done" then
    local s = listOf(d.loc)
    local got = s.pending or {}
    s.pending = nil
    if s.first then
      s.items = got
      s.page = 1
    else
      for _, it in ipairs(got) do s.items[#s.items + 1] = it end
      if s.nextPage then s.page = s.nextPage end
    end
    s.nextPage = nil
    s.cursor = (d.next ~= nil and d.next ~= "") and d.next or nil
    s.loaded = true
    if s.first then saveCache(d.loc) end
    busy = false
    pendingLoc = nil
    if #s.items == 0 then status = "Nothing here yet"
    else status = "Synced " .. #s.items .. " items" end
    ui.redraw()
  elseif d.k == "page" then
    if saving and d.id == saving.id then
      local ok, err = pcall(books.append, saving.name, (d.text or "") .. " ")
      if not ok then
        saveNote = "Save failed: " .. tostring(err)
        saving = nil
      elseif d.n < saving.total then
        saving.n = d.n + 1
        phone.send({ c = "read", id = saving.id, n = saving.n })
      else
        saveNote = "Saved to Books"
        saving = nil
      end
      ui.redraw()
      return
    end
    if art and d.id == art.id then
      art.n = d.n or art.n
      art.total = d.total
      art.title = d.title or art.title
      art.site = d.site or art.site
      art.text = d.text or ""
      ui.redraw()
    end
  elseif d.k == "moved" or d.k == "deleted" then
    dropItem("feed", d.id)
    if d.k == "moved" then
      listOf("new").loaded = false  -- fetched again when the Inbox is opened
      status = "Saved to Inbox"
    else
      status = "Deleted"
    end
    if picked and picked.item.id == d.id then
      picked = nil
      view = "list"
    end
    ui.redraw()
  elseif d.k == "err" then
    if view == "choose" and picked and picked.busy then
      picked.busy = false
      picked.note = d.msg or "Error"
      ui.redraw()
      return
    end
    busy = false
    if pendingLoc then
      local s = listOf(pendingLoc)
      s.pending = nil
      s.nextPage = nil
      pendingLoc = nil
    end
    status = d.msg or "Error"
    if saving then
      saveNote = d.msg or "Save failed"
      saving = nil
    end
    if view == "article" and art then
      art.text = d.msg or "Error"
    end
    ui.redraw()
  end
end

function on_hold(x, y)
  if view ~= "list" or loc() ~= "feed" or busy then return end
  local s = listOf("feed")
  for i = 0, PER_PAGE - 1 do
    local y0 = 200 + i * 110
    if y >= y0 and y < y0 + 104 then
      local item = s.items[(s.page - 1) * PER_PAGE + i + 1]
      if item then
        picked = { item = item, note = "", busy = false }
        view = "choose"
        ui.redraw()
      end
      return
    end
  end
end

function on_tap(x, y)
  if view == "choose" then
    if picked.busy then return end
    if y >= 340 and y < 424 then
      act("move")
    elseif y >= 450 and y < 534 then
      act("delete")
    elseif y >= 560 and y < 644 then
      picked = nil
      view = "list"
      ui.redraw()
    end
    return
  end
  if view == "article" then
    if y >= 640 and y < 704 then
      saveToBooks()
      return
    end
    local nav = navAt(x, y)
    if nav and art then turn(art.n + (nav == "prev" and -1 or 1)) end
    return
  end

  if y >= 96 and y < 160 then
    switchTab(x < 240 and 1 or 2)
    return
  end

  if y >= 164 and y < 196 then
    ask(loc())
    return
  end

  local s = listOf(loc())
  for i = 0, PER_PAGE - 1 do
    local y0 = 200 + i * 110
    if y >= y0 and y < y0 + 104 then
      local item = s.items[(s.page - 1) * PER_PAGE + i + 1]
      if item then open(item) end
      return
    end
  end

  local nav = navAt(x, y)
  if nav then
    local pc = math.max(1, math.ceil(#s.items / PER_PAGE))
    if nav == "prev" then
      if s.page > 1 then
        s.page = s.page - 1
        ui.redraw()
      end
    elseif s.page < pc then
      s.page = s.page + 1
      ui.redraw()
    elseif s.cursor then
      if ask(loc(), s.cursor) then s.nextPage = s.page + 1 end
    end
  end
end

function on_button(name)
  if view == "choose" then return end
  if view == "article" then
    if name == "left" then turn(art.n - 1) elseif name == "right" then turn(art.n + 1) end
  else
    if name == "left" then switchTab(1) elseif name == "right" then switchTab(2) end
  end
end

function on_back()
  if view == "choose" then
    view = "list"
    picked = nil
    ui.redraw()
    return true
  end
  if view == "article" then
    view = "list"
    art = nil
    saveNote = nil
    ui.redraw()
    return true
  end
  return false
end
