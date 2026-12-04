-- pime-clipboard: clipboard history kept by the plugin.
--
-- The host owns the platform clipboard: it dispatches
--   { type = "clipboard", action = 0, text = "..." }  -- a copy landed
--   { type = "clipboard", action = 1 }                -- user pressed Win+V
--   { type = "clipboard", action = 2 }                -- dismiss
-- The plugin appends to its KV history and turns OPEN into candidates. The
-- candidate text is only a single-line preview; the full entry is committed
-- when the host reports the pick by index (the engine resolves digits, space,
-- Enter and clicks to that index).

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

-- The store only carries text, so the list travels as JSON.
local function load()
  local raw = pime.store.get(KEY)
  if type(raw) ~= "string" or raw == "" then return {} end
  local history = pime.json.decode(raw)
  if type(history) ~= "table" then return {} end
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
  local kept = {}
  for _, item in ipairs(history) do
    if type(item) == "string" and item ~= text and
       #kept < settings.max_items - 1 then
      kept[#kept + 1] = item
    end
  end
  table.insert(kept, 1, text)
  save(kept)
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

-- Type-to-filter: case-insensitive substring match (UTF-8 bytes; Chinese is
-- matched exactly, ASCII is folded).
local function filtered(history, query)
  local needle = string.lower(query or "")
  local out = {}
  for _, text in ipairs(history) do
    if type(text) == "string" and
       (needle == "" or string.find(string.lower(text), needle, 1, true)) then
      out[#out + 1] = text
    end
  end
  return out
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

local function list_command(history, query)
  local list = filtered(history, query)
  if #list == 0 then
    if query and query ~= "" then
      return { type = "show_candidates",
               items = { { text = "没有匹配的剪贴板内容" } } }
    end
    return nil
  end
  local items = {}
  local count = #list
  if count > settings.max_items then count = settings.max_items end
  for i = 1, count do
    local raw = list[i]
    local masked, secret = mask_secret(raw)
    local item = { text = preview(masked) }
    if i <= 9 then item.label = tostring(i) end
    local tag = secret and "敏感" or classify(raw)
    if tag ~= "" then item.comment = tag end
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
      local command = list_command(load(), "")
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
      local command = list_command(load(), state.query)
      local out = empty(state)
      if command then
        out.handled = true
        out.commands = { command }
      else
        state.open = false
        out.handled = true
        out.commands = { { type = "hide_candidates" } }
      end
      return out
    elseif action == 2 then
      state.open = false
      state.query = ""
      local out = empty(state)
      out.handled = true
      out.commands = { { type = "hide_candidates" } }
      return out
    end
    return empty(state)
  end

  if not state.open then return empty(state) end

  if event.type == "candidate" then
    local list = filtered(load(), state.query)
    local index = event.index
    state.open = false
    state.query = ""
    local out = empty(state)
    out.handled = true
    if type(index) == "number" and list[index + 1] then
      out.commands = { { type = "commit", text = list[index + 1] } }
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
      local out = empty(state)
      out.handled = true
      out.commands = { { type = "hide_candidates" } }
      return out
    end
    if keycode == 33 or keycode == 34 or keycode == 38 or keycode == 40 then
      -- PageUp/PageDown/Up/Down: the engine pages the strip, so keep the list
      -- alive and hand it back for the new page.
      local command = list_command(load(), state.query)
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
    return empty(state)
  end

  if event.type == "text" or event.type == "reset" then
    state.open = false
    state.query = ""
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
