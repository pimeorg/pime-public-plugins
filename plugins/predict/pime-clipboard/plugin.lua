-- pime-clipboard: clipboard history kept by the plugin.
--
-- The host owns the platform clipboard: it dispatches
--   { type = "clipboard", action = 0, text = "..." }  -- a copy landed
--   { type = "clipboard", action = 1 }                -- open the panel
--   { type = "clipboard", action = 2 }                -- dismiss
--   { type = "clipboard", action = 3, text = "..." }  -- search query
--   { type = "clipboard", action = 4, index = n }     -- pin/unpin
--   { type = "clipboard", action = 5, index = n }     -- delete
--   { type = "clipboard", action = 6, filter = n }    -- switch tab
-- The plugin appends to its KV history and turns OPEN/SEARCH/FILTER/PIN/DELETE
-- into candidates. The candidate text is a single-line preview; the full entry
-- is committed when the host reports the pick by index.

local settings = {
  enabled = true,
  max_items = 30,
  preview_chars = 32,
  max_chars = 4096,
}

local KEY = "history"

-- Truncates at a UTF-8 boundary so a cut never leaves half a character.
local function truncate(text, limit)
  if #text <= limit then return text end
  local cut = limit
  while cut > 0 do
    local byte = text:byte(cut + 1)
    if not byte or byte < 0x80 or byte >= 0xC0 then break end
    cut = cut - 1
  end
  if cut <= 0 then return "" end
  return text:sub(1, cut)
end

-- The store only carries text, so the list travels as JSON. Entries are
-- { text = string, pinned = bool }; a bare string is an older entry.
local function load()
  local raw = pime.store.get(KEY)
  if type(raw) ~= "string" or raw == "" then return {} end
  local decoded = pime.json.decode(raw)
  if type(decoded) ~= "table" then return {} end
  local history = {}
  for _, item in ipairs(decoded) do
    if type(item) == "string" then
      history[#history + 1] = { text = item, pinned = false }
    elseif type(item) == "table" and type(item.text) == "string" then
      history[#history + 1] = { text = item.text, pinned = item.pinned == true }
    end
  end
  return history
end

local function save(history)
  pime.store.set(KEY, pime.json.encode(history))
  pime.store.flush()
end

local function remember(text)
  if type(text) ~= "string" or text == "" then return end
  if #text > settings.max_chars then text = truncate(text, settings.max_chars) end
  local history = load()
  local was_pinned = false
  local kept = {}
  local unpinned = 0
  for _, entry in ipairs(history) do
    if entry.text == text then
      was_pinned = entry.pinned
    elseif entry.pinned or unpinned < settings.max_items - 1 then
      kept[#kept + 1] = entry
      if not entry.pinned then unpinned = unpinned + 1 end
    end
  end
  table.insert(kept, 1, { text = text, pinned = was_pinned })
  save(kept)
end

local function looks_like_path(line)
  return line:match("^[A-Za-z]:[\\/]") ~= nil or line:match("^\\\\") ~= nil
end

-- Short type tag shown next to the preview (DeskBox's text sub-kinds).
local function classify(text)
  local trimmed = text:match("^%s*(.-)%s*$") or text
  if trimmed:match("^http://") or trimmed:match("^https://") or
     trimmed:match("^www%.") then
    return "网址"
  end
  if trimmed:match("^[%w%._%+%-]+@[%w%.%-]+%.[A-Za-z][A-Za-z]+$") then
    return "邮箱"
  end
  if trimmed:match("^#%x%x%x$") or trimmed:match("^#%x%x%x%x%x%x$") or
     trimmed:match("^#%x%x%x%x%x%x%x%x$") or trimmed:match("^rgb%(") or
     trimmed:match("^rgba%(") or trimmed:match("^hsl%(") or
     trimmed:match("^hsla%(") then
    return "颜色"
  end
  local lines, paths = 0, 0
  for line in text:gmatch("[^\n]+") do
    lines = lines + 1
    if looks_like_path(line) then paths = paths + 1 end
  end
  if lines > 0 and paths == lines then
    return lines > 1 and "文件" or "路径"
  end
  if trimmed:match("^[A-Za-z]:[\\/]") or trimmed:match("^\\\\") then
    return "路径"
  end
  if text:find("\n") and (text:find("{", 1, true) or text:find(";", 1, true) or
                          text:find("=", 1, true)) then
    return "代码"
  end
  return ""
end

local function kind_of(text)
  local tag = classify(text)
  if tag == "网址" then return "url" end
  if tag == "路径" or tag == "文件" then return "file" end
  return "text"
end

-- Masks high-confidence tokens/labeled secrets in the preview. The full text
-- stays in the store and is what gets committed.
local function mask_secret(text)
  local lower = string.lower(text)
  local labeled = lower:find("api_key", 1, true) or
                  lower:find("api-key", 1, true) or
                  lower:find("access_token", 1, true) or
                  lower:find("access-token", 1, true) or
                  lower:find("client_secret", 1, true) or
                  lower:find("secret_key", 1, true) or
                  lower:find("authorization: bearer", 1, true)
  local token = text:match("^%s*(sk%-[%w_%-]+)") or
                text:match("^%s*(gh[pousr]_[%w_]+)") or
                text:match("^%s*(xox[baprs]%-[%w%-]+)") or
                text:match("^%s*(AKIA[0-9A-Z]+)") or
                text:match("^%s*(eyJ[%w_%-]+%.[%w_%-]+%.[%w_%-]+)")
  if not labeled and not token then return text, false end
  local masked = text:gsub("[%w_%-%.~%+/=]{16,}", function(value)
    return value:sub(1, 4) .. "…" .. value:sub(-3)
  end)
  return masked, true
end

local function preview(text)
  local line = text:gsub("%s+", " ")
  line = line:gsub("^%s+", ""):gsub("%s+$", "")
  if #line > settings.preview_chars then
    line = truncate(line, settings.preview_chars) .. "…"
  end
  if line == "" then line = "（空白）" end
  return line
end

-- Filter tabs: 0 all, 1 text, 2 links, 3 files, 4 pinned. Pinned entries are
-- listed first, preserving recency inside each group.
local function filtered(history, query, filter)
  local needle = string.lower(query or "")
  local pinned, rest = {}, {}
  for _, entry in ipairs(history) do
    local text = entry.text
    local matches = needle == "" or
                    string.find(string.lower(text), needle, 1, true)
    if matches and filter == 4 then matches = entry.pinned end
    if matches and filter == 1 then matches = kind_of(text) == "text" end
    if matches and filter == 2 then matches = kind_of(text) == "url" end
    if matches and filter == 3 then matches = kind_of(text) == "file" end
    if matches then
      if entry.pinned then pinned[#pinned + 1] = entry
      else rest[#rest + 1] = entry end
    end
  end
  for _, entry in ipairs(rest) do pinned[#pinned + 1] = entry end
  return pinned
end

local function placeholder(query, filter)
  if query and query ~= "" then return "没有匹配的剪贴板内容" end
  if filter and filter ~= 0 then return "这个分类还没有内容" end
  return "剪贴板是空的"
end

local function list_command(history, query, filter)
  local list = filtered(history, query, filter)
  if #list == 0 then
    return { type = "show_candidates",
             items = { { text = placeholder(query, filter) } } }
  end
  local items = {}
  local count = #list
  if count > settings.max_items then count = settings.max_items end
  for i = 1, count do
    local entry = list[i]
    local masked, secret = mask_secret(entry.text)
    local item = { text = preview(masked) }
    local tag = secret and "敏感" or classify(entry.text)
    if tag ~= "" then item.comment = tag end
    if entry.pinned then item.label = "★" end
    items[i] = item
  end
  return { type = "show_candidates", items = items }
end

local function empty(state)
  return { state = state, workspace = {}, handled = false, commands = {} }
end

function pime.init(config)
  settings.enabled = true
  settings.max_items = 30
  settings.preview_chars = 32
  settings.max_chars = 4096
  local s = config and config.settings
  if type(s) == "table" then
    if type(s.enabled) == "boolean" then settings.enabled = s.enabled end
    if type(s.max_items) == "number" and s.max_items >= 1 then
      settings.max_items = math.floor(s.max_items)
    end
    if type(s.preview_chars) == "number" and s.preview_chars >= 4 then
      settings.preview_chars = math.floor(s.preview_chars)
    end
    if type(s.max_chars) == "number" and s.max_chars >= 16 then
      settings.max_chars = math.floor(s.max_chars)
    end
  end
end

function pime.process(input)
  local state = input.state
  if type(state) ~= "table" then state = {} end
  local event = input.event
  if type(event) ~= "table" then return empty(state) end

  if not settings.enabled then
    if state.open then
      state.open = false
      state.query = ""
      local out = empty(state)
      out.commands = { { type = "hide_candidates" } }
      return out
    end
    return empty(state)
  end

  if event.type == "clipboard" then
    local action = event.action
    if action == 0 then
      remember(event.text)
      return empty(state)
    elseif action == 1 then
      state.query = ""
      state.filter = 0
      local command = list_command(load(), "", 0)
      state.open = command ~= nil
      if not command then return empty(state) end
      local out = empty(state)
      out.handled = true
      out.commands = { command }
      return out
    elseif action == 3 then
      -- The host owns the query: it sends the whole string on every edit.
      state.query = event.text or ""
      state.open = true
      local out = empty(state)
      out.handled = true
      out.commands = { list_command(load(), state.query, state.filter) or
                       { type = "hide_candidates" } }
      return out
    elseif action == 4 or action == 5 then
      local history = load()
      local list = filtered(history, state.query, state.filter)
      local entry = list[(event.index or 0) + 1]
      if entry then
        if action == 4 then
          entry.pinned = not entry.pinned
        else
          for i = #history, 1, -1 do
            if history[i] == entry then table.remove(history, i) end
          end
        end
        save(history)
      end
      state.open = true
      local out = empty(state)
      out.handled = true
      out.commands = { list_command(load(), state.query, state.filter) or
                       { type = "hide_candidates" } }
      return out
    elseif action == 6 then
      state.filter = event.filter or 0
      state.open = true
      local out = empty(state)
      out.handled = true
      out.commands = { list_command(load(), state.query, state.filter) or
                       { type = "hide_candidates" } }
      return out
    elseif action == 2 then
      state.open = false
      state.query = ""
      state.filter = 0
      local out = empty(state)
      out.handled = true
      out.commands = { { type = "hide_candidates" } }
      return out
    end
    return empty(state)
  end

  if not state.open then return empty(state) end

  if event.type == "candidate" then
    local list = filtered(load(), state.query, state.filter)
    local index = event.index
    state.open = false
    state.query = ""
    state.filter = 0
    local out = empty(state)
    out.handled = true
    if type(index) == "number" and list[index + 1] then
      out.commands = { { type = "commit", text = list[index + 1].text } }
    else
      out.commands = { { type = "hide_candidates" } }
    end
    return out
  end

  if event.type == "key" then
    local keycode = event.keycode
    if keycode == 27 then  -- VK_ESCAPE
      state.open = false
      state.query = ""
      state.filter = 0
      local out = empty(state)
      out.handled = true
      out.commands = { { type = "hide_candidates" } }
      return out
    end
    if keycode == 33 or keycode == 34 or keycode == 38 or keycode == 40 then
      -- PageUp/PageDown/Up/Down: the engine moves the panel selection or
      -- pages, so hand the filtered list back.
      local command = list_command(load(), state.query, state.filter)
      if not command then
        state.open = false
        state.query = ""
        local out = empty(state)
        out.commands = { { type = "hide_candidates" } }
        return out
      end
      local out = empty(state)
      out.handled = true
      out.commands = { command }
      return out
    end
    -- Any other key belongs to the normal chain (typing starts a new
    -- composition); do not consume it.
    state.open = false
    state.query = ""
    state.filter = 0
    return empty(state)
  end

  if event.type == "text" or event.type == "reset" then
    state.open = false
    state.query = ""
    state.filter = 0
  end
  return empty(state)
end

function pime.on_event(input)
  -- Async events carry the frame too; keep the state (open flag) intact.
  local state = input and input.state
  if type(state) ~= "table" then state = {} end
  return empty(state)
end

function pime.shutdown()
end
