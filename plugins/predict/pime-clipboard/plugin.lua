-- pime-clipboard: clipboard history kept by the plugin.
--
-- The host owns the platform clipboard and the byte cache: it reads every
-- enabled format, writes assets under its data directory, and forwards a flat
-- percent-encoded record on UPDATE. The plugin owns the ordered history,
-- classification, filtering, notes/edits and retention.
--
-- Wire record: k=v&k=v, values percent-encoded. UPDATE carries op=add plus the
-- capture fields; COMMAND (action 7) carries op=<mutation>; candidate labels
-- carry the same flat record minus the payload. A commit sentinel
-- (\x1ePIMECLIP1&op=paste&...) asks the host to put the entry back on the
-- clipboard instead of inserting it as text.

local settings = {
  enabled = true,
  max_items = 200,
  retention_days = 30,
  preview_chars = 80,
  inline_chars = 2048,
  capture_text = true,
  capture_images = true,
  capture_files = true,
  max_image_mb = 32,
  secret_mode = "mask",
  source_app = true,
  move_to_top = true,
  click_behavior = "copy_single_paste_double",
  density = "standard",
  tabs_images = true,
  tabs_links = true,
  tabs_files = true,
  tabs_pinned = true,
  hotkey = "ctrl_alt_v",
  paused = false,
  fetch_url_titles = false,
  double_copy = "none",
  excluded_apps = "",
}

local KEY = "history"
local MAX_EMIT = 200

-- ---- flat record coding ---------------------------------------------------

local function unreserved(byte)
  return (byte >= 48 and byte <= 57) or (byte >= 65 and byte <= 90) or
         (byte >= 97 and byte <= 122) or byte == 45 or byte == 95 or
         byte == 46 or byte == 126
end

local function url_encode(text)
  if type(text) ~= "string" or text == "" then return "" end
  local out = {}
  for i = 1, #text do
    local byte = text:byte(i)
    if unreserved(byte) then
      out[#out + 1] = string.char(byte)
    else
      out[#out + 1] = string.format("%%%02X", byte)
    end
  end
  return table.concat(out)
end

local function url_decode(text)
  if type(text) ~= "string" or text == "" then return "" end
  return (text:gsub("%%(%x%x)", function(hex)
    return string.char(tonumber(hex, 16))
  end))
end

local function decode_fields(text)
  local fields = {}
  if type(text) ~= "string" then return fields end
  local body = text
  if body:sub(1, 11) == "\30PIMECLIP1" then
    local amp = body:find("&", 12, true)
    body = amp and body:sub(amp + 1) or ""
  end
  for pair in body:gmatch("[^&]+") do
    local eq = pair:find("=", 1, true)
    if eq and eq > 1 then
      fields[pair:sub(1, eq - 1)] = url_decode(pair:sub(eq + 1))
    end
  end
  return fields
end

local function encode_fields(fields, sentinel)
  local parts = {}
  local order = {
    "op", "id", "kind", "sub", "text", "preview", "text_file", "html_file",
    "rtf_file", "files_file", "image_file", "thumb_file", "color", "app",
    "app_path", "note", "url", "url_title", "img_w", "img_h", "time", "bytes",
    "use", "pinned", "missing", "ids", "action", "title",
  }
  local seen = {}
  local function add(key)
    local value = fields[key]
    if value == nil or value == "" then return end
    parts[#parts + 1] = key .. "=" .. url_encode(tostring(value))
  end
  for _, key in ipairs(order) do
    seen[key] = true
    add(key)
  end
  for key, value in pairs(fields) do
    if not seen[key] then add(key) end
  end
  return (sentinel and "\30PIMECLIP1&" or "") .. table.concat(parts, "&")
end

local function n(fields, key)
  local value = tonumber(fields[key])
  if not value or value < 0 then return 0 end
  return math.floor(value)
end

local function entry_from_fields(fields)
  return {
    id = fields.id or "",
    kind = fields.kind or "text",
    sub = fields.sub or "plain",
    text = fields.text or "",
    preview = fields.preview or "",
    text_file = fields.text_file or "",
    html_file = fields.html_file or "",
    rtf_file = fields.rtf_file or "",
    files_file = fields.files_file or "",
    image_file = fields.image_file or "",
    thumb_file = fields.thumb_file or "",
    color = fields.color or "",
    app = fields.app or "",
    app_path = fields.app_path or "",
    note = fields.note or "",
    url = fields.url or "",
    url_title = fields.url_title or "",
    img_w = n(fields, "img_w"),
    img_h = n(fields, "img_h"),
    file_count = n(fields, "fc"),
    time = n(fields, "time"),
    bytes = n(fields, "bytes"),
    use = math.max(1, n(fields, "use")),
    pinned = fields.pinned == "1",
  }
end

local function meta_fields(entry)
  return {
    id = entry.id, kind = entry.kind, sub = entry.sub,
    preview = entry.preview, text_file = entry.text_file,
    html_file = entry.html_file, rtf_file = entry.rtf_file,
    files_file = entry.files_file, image_file = entry.image_file,
    thumb_file = entry.thumb_file, color = entry.color,
    app = settings.source_app and entry.app or "",
    fc = entry.file_count, time = entry.time, bytes = entry.bytes,
    use = entry.use, pinned = entry.pinned and "1" or "",
    note = entry.note, url = entry.url, url_title = entry.url_title,
  }
end

-- ---- store ----------------------------------------------------------------

local function load()
  local raw = pime.store.get(KEY)
  if type(raw) ~= "string" or raw == "" then return {} end
  local decoded = pime.json.decode(raw)
  if type(decoded) ~= "table" then return {} end
  local history = {}
  for _, item in ipairs(decoded) do
    if type(item) == "string" then
      history[#history + 1] = {
        id = "legacy-" .. #history, kind = "text", sub = "plain",
        text = item, preview = item, time = 0, use = 1, pinned = false,
        text_file = "", html_file = "", rtf_file = "", files_file = "",
        image_file = "", thumb_file = "", color = "", app = "", app_path = "",
        note = "", url = "", url_title = "", img_w = 0, img_h = 0, bytes = #item,
      }
    elseif type(item) == "table" and type(item.text) == "string" then
      local entry = item
      entry.kind = entry.kind or "text"
      entry.sub = entry.sub or "plain"
      entry.preview = entry.preview or entry.text
      entry.id = entry.id or ("legacy-" .. #history)
      entry.use = entry.use or 1
      entry.pinned = entry.pinned == true
      entry.note = entry.note or ""
      entry.url = entry.url or ""
      entry.url_title = entry.url_title or ""
      entry.image_file = entry.image_file or ""
      entry.thumb_file = entry.thumb_file or ""
      entry.text_file = entry.text_file or ""
      entry.html_file = entry.html_file or ""
      entry.rtf_file = entry.rtf_file or ""
      entry.files_file = entry.files_file or ""
      entry.color = entry.color or ""
      entry.app = entry.app or ""
      entry.app_path = entry.app_path or ""
      entry.img_w = entry.img_w or 0
      entry.img_h = entry.img_h or 0
      entry.file_count = entry.file_count or 0
      entry.bytes = entry.bytes or 0
      entry.time = entry.time or 0
      history[#history + 1] = entry
    end
  end
  return history
end

local function save(history)
  local out = {}
  for _, entry in ipairs(history) do
    out[#out + 1] = {
      id = entry.id, kind = entry.kind, sub = entry.sub,
      text = entry.text, preview = entry.preview,
      text_file = entry.text_file, html_file = entry.html_file,
      rtf_file = entry.rtf_file, files_file = entry.files_file,
      image_file = entry.image_file, thumb_file = entry.thumb_file,
      color = entry.color, app = entry.app, app_path = entry.app_path,
      note = entry.note, url = entry.url, url_title = entry.url_title,
      img_w = entry.img_w, img_h = entry.img_h, file_count = entry.file_count,
      time = entry.time, bytes = entry.bytes, use = entry.use,
      pinned = entry.pinned,
    }
  end
  pime.store.set(KEY, pime.json.encode(out))
  pime.store.flush()
end

-- ---- classification -------------------------------------------------------

local function looks_like_path(line)
  return line:match("^[A-Za-z]:[\\/]") ~= nil or line:match("^\\\\") ~= nil
end

local function classify_text(text)
  if type(text) ~= "string" then return "" end
  local trimmed = text:match("^%s*(.-)%s*$") or text
  if trimmed:match("^http://") or trimmed:match("^https://") or
     trimmed:match("^www%.") then
    return "url"
  end
  if trimmed:match("^[%w%._%+%-]+@[%w%.%-]+%.[A-Za-z][A-Za-z]+$") then
    return "email"
  end
  if trimmed:match("^#%x%x%x$") or trimmed:match("^#%x%x%x%x%x%x$") or
     trimmed:match("^#%x%x%x%x%x%x%x%x$") or trimmed:match("^rgb%(") or
     trimmed:match("^rgba%(") or trimmed:match("^hsl%(") or
     trimmed:match("^hsla%(") then
    return "color"
  end
  local lines, paths = 0, 0
  for line in text:gmatch("[^\n]+") do
    lines = lines + 1
    if looks_like_path(line) then paths = paths + 1 end
  end
  if lines > 0 and paths == lines then return "path" end
  if trimmed:match("^[A-Za-z]:[\\/]") or trimmed:match("^\\\\") then
    return "path"
  end
  if text:find("\n") and (text:find("{", 1, true) or text:find(";", 1, true) or
                          text:find("=", 1, true)) then
    return "code"
  end
  return "plain"
end

local function tag_of(entry)
  if entry.sub == "url" then return "网址" end
  if entry.sub == "email" then return "邮箱" end
  if entry.sub == "color" then return "颜色" end
  if entry.sub == "path" then return "路径" end
  if entry.kind == "files" then return "文件" end
  if entry.kind == "image" then return "图片" end
  if entry.kind == "rich" then return "富文本" end
  if entry.sub == "code" then return "代码" end
  return ""
end

local function is_secret(text)
  if type(text) ~= "string" or text == "" then return false end
  local lower = string.lower(text)
  if lower:find("api_key", 1, true) or lower:find("api-key", 1, true) or
     lower:find("access_token", 1, true) or
     lower:find("access-token", 1, true) or
     lower:find("client_secret", 1, true) or
     lower:find("secret_key", 1, true) or
     lower:find("authorization: bearer", 1, true) then
    return true
  end
  return text:match("^%s*sk%-[%w_%-]+") ~= nil or
         text:match("^%s*gh[pousr]_[%w_]+") ~= nil or
         text:match("^%s*xox[baprs]%-[%w%-]+") ~= nil or
         text:match("^%s*AKIA[0-9A-Z]+") ~= nil or
         text:match("^%s*eyJ[%w_%-]+%.[%w_%-]+%.[%w_%-]+") ~= nil
end

local function mask_secret(text)
  if type(text) ~= "string" then return text end
  local masked = text:gsub("[%w_%-%.~%+/=]{16,}", function(value)
    return value:sub(1, 4) .. "…" .. value:sub(-3)
  end)
  return masked
end

local function preview(text, limit)
  if type(text) ~= "string" then return "" end
  local line = text:gsub("%s+", " ")
  line = line:gsub("^%s+", ""):gsub("%s+$", "")
  if #line > limit then
    local cut = limit
    while cut > 0 do
      local byte = line:byte(cut + 1)
      if not byte or byte < 0x80 or byte >= 0xC0 then break end
      cut = cut - 1
    end
    line = line:sub(1, cut) .. "…"
  end
  if line == "" then line = "（空白）" end
  return line
end

-- ---- history mutation -----------------------------------------------------

local function now_ms()
  local ok, value = pcall(function() return pime.time.wall_ms() end)
  if ok and type(value) == "number" then return math.floor(value) end
  -- A host that does not expose wall_ms still sends its own clock in UPDATE;
  -- mutations simply keep the entry's original time.
  return 0
end

local function prune(history)
  local now = now_ms()
  local retention_ms = settings.retention_days * 86400000
  local kept = {}
  local unpinned = 0
  for _, entry in ipairs(history) do
    local expired = retention_ms > 0 and entry.time > 0 and
                    now > entry.time and now - entry.time > retention_ms
    if entry.pinned then
      kept[#kept + 1] = entry
    elseif not expired and unpinned < settings.max_items then
      kept[#kept + 1] = entry
      unpinned = unpinned + 1
    end
  end
  return kept
end

local function remember(fields)
  local entry = entry_from_fields(fields)
  if entry.id == "" or entry.kind == "" then return end
  if entry.kind == "text" or entry.kind == "rich" then
    if is_secret(entry.text) then
      if settings.secret_mode == "skip" then return end
      entry.secret = true
    end
    if entry.sub == "plain" then entry.sub = classify_text(entry.text) end
    if entry.sub == "url" and entry.url == "" then entry.url = entry.text end
    if entry.sub == "color" and entry.color == "" then
      local trimmed = entry.text:match("^%s*(.-)%s*$") or entry.text
      entry.color = trimmed
    end
  end
  if entry.preview == "" then entry.preview = preview(entry.text, settings.preview_chars) end

  local history = load()
  local kept = {}
  for _, old in ipairs(history) do
    if old.id == entry.id then
      entry.pinned = entry.pinned or old.pinned
      entry.note = old.note ~= "" and old.note or entry.note
      entry.url_title = old.url_title ~= "" and old.url_title or entry.url_title
      entry.use = math.max(entry.use, old.use)
    else
      kept[#kept + 1] = old
    end
  end
  table.insert(kept, 1, entry)
  kept = prune(kept)
  save(kept)
end

local function find_entry(history, id)
  for i, entry in ipairs(history) do
    if entry.id == id then return i end
  end
  return nil
end

-- ---- filtering / list -----------------------------------------------------

local function kind_of(entry)
  if entry.kind == "image" then return "image" end
  if entry.kind == "files" then return "files" end
  if entry.kind == "rich" then return "text" end
  if entry.sub == "url" then return "url" end
  return "text"
end

local function matches(entry, needle, filter)
  if filter == 5 and not entry.pinned then return false end
  if filter == 2 and entry.kind ~= "image" then return false end
  if filter == 3 and kind_of(entry) ~= "url" then return false end
  if filter == 4 and kind_of(entry) ~= "files" then return false end
  if filter == 1 and kind_of(entry) ~= "text" then return false end
  if needle == "" then return true end
  local haystack = table.concat({
    entry.text or "", entry.preview or "", entry.note or "",
    entry.app or "", entry.url or "", entry.url_title or "",
  }, "\n")
  return string.find(string.lower(haystack), needle, 1, true) ~= nil
end

local function filtered(history, query, filter)
  local needle = string.lower(query or "")
  local pinned, rest = {}, {}
  for _, entry in ipairs(history) do
    if matches(entry, needle, filter) then
      if entry.pinned then pinned[#pinned + 1] = entry else rest[#rest + 1] = entry end
    end
  end
  for _, entry in ipairs(rest) do pinned[#pinned + 1] = entry end
  return pinned
end

local function placeholder(query, filter)
  if settings.paused then return "剪贴板记录已暂停" end
  if query and query ~= "" then return "没有匹配的剪贴板内容" end
  if filter and filter ~= 0 then return "这个分类还没有内容" end
  return "剪贴板是空的"
end

local function list_command(history, query, filter)
  local list = filtered(history, query, filter)
  local items = {}
  if #list == 0 then
    items[1] = { text = placeholder(query, filter), comment = "", label =
                 encode_fields({ kind = "placeholder" }, false) }
  else
    local count = math.min(#list, MAX_EMIT)
    for i = 1, count do
      local entry = list[i]
      local shown = entry.preview
      if shown == "" then shown = preview(entry.text, settings.preview_chars) end
      local secret = entry.secret or is_secret(entry.text)
      if secret and settings.secret_mode == "mask" then
        shown = mask_secret(shown)
      end
      local tag = secret and "敏感" or tag_of(entry)
      items[i] = {
        text = shown,
        comment = tag,
        label = encode_fields(meta_fields(entry), false),
      }
    end
  end
  return { type = "show_candidates", items = items }
end

local function empty(state)
  return { state = state, workspace = {}, handled = false, commands = {} }
end

local function emit_list(state, history, filter)
  state.open = true
  local out = empty(state)
  out.handled = true
  out.commands = { list_command(history or load(), state.query or "",
                                state.filter or filter or 0) }
  return out
end

-- ---- commands -------------------------------------------------------------

local function apply_command(state, fields)
  local op = fields.op
  local history = load()
  if op == "note" then
    local index = tonumber(fields.index or "") or -1
    local list = filtered(history, state.query, state.filter)
    local entry = list[index + 1]
    if entry then
      entry.note = fields.text or ""
      save(history)
    end
  elseif op == "edit" then
    local index = tonumber(fields.index or "") or -1
    local list = filtered(history, state.query, state.filter)
    local entry = list[index + 1]
    if entry then
      local text = fields.text or ""
      entry.text = text
      entry.preview = fields.preview or preview(text, settings.preview_chars)
      entry.text_file = fields.text_file or entry.text_file
      entry.sub = classify_text(text)
      entry.bytes = n(fields, "bytes")
      entry.time = now_ms()
      save(history)
    end
  elseif op == "used" then
    local index = find_entry(history, fields.id or "")
    if index then
      local entry = table.remove(history, index)
      entry.use = (entry.use or 1) + 1
      entry.time = math.max(entry.time or 0, now_ms())
      if settings.move_to_top then table.insert(history, 1, entry)
      else table.insert(history, math.min(index, #history + 1), entry) end
      save(history)
    end
  elseif op == "batch" then
    local ids = {}
    for id in (fields.ids or ""):gmatch("[^,]+") do ids[id] = true end
    local action = fields.action or "delete"
    local kept = {}
    for _, entry in ipairs(history) do
      if ids[entry.id] then
        if action == "pin" then
          entry.pinned = fields.value ~= "0"
          kept[#kept + 1] = entry
        end
      else
        kept[#kept + 1] = entry
      end
    end
    save(kept)
  elseif op == "clear_unpinned" then
    local kept = {}
    for _, entry in ipairs(history) do
      if entry.pinned then kept[#kept + 1] = entry end
    end
    save(kept)
  elseif op == "set_title" then
    local index = find_entry(history, fields.id or "")
    if index then
      history[index].url_title = fields.title or ""
      save(history)
    end
  elseif op == "import" then
    remember(fields)
  elseif op == "forget" then
    local index = find_entry(history, fields.id or "")
    if index then table.remove(history, index); save(history) end
  end
end

-- ---- plugin entry points --------------------------------------------------

function pime.init(config)
  local s = config and config.settings
  if type(s) ~= "table" then return end
  if type(s.enabled) == "boolean" then settings.enabled = s.enabled end
  if type(s.paused) == "boolean" then settings.paused = s.paused end
  if type(s.max_items) == "number" and s.max_items >= 1 then
    settings.max_items = math.floor(s.max_items)
  end
  if type(s.retention_days) == "number" and s.retention_days >= 0 then
    settings.retention_days = math.floor(s.retention_days)
  end
  if type(s.preview_chars) == "number" and s.preview_chars >= 4 then
    settings.preview_chars = math.floor(s.preview_chars)
  end
  if type(s.inline_chars) == "number" and s.inline_chars >= 64 then
    settings.inline_chars = math.floor(s.inline_chars)
  end
  if type(s.max_image_mb) == "number" and s.max_image_mb >= 1 then
    settings.max_image_mb = math.floor(s.max_image_mb)
  end
  if type(s.capture_text) == "boolean" then settings.capture_text = s.capture_text end
  if type(s.capture_images) == "boolean" then settings.capture_images = s.capture_images end
  if type(s.capture_files) == "boolean" then settings.capture_files = s.capture_files end
  if type(s.source_app) == "boolean" then settings.source_app = s.source_app end
  if type(s.move_to_top) == "boolean" then settings.move_to_top = s.move_to_top end
  if type(s.fetch_url_titles) == "boolean" then settings.fetch_url_titles = s.fetch_url_titles end
  if type(s.tabs_images) == "boolean" then settings.tabs_images = s.tabs_images end
  if type(s.tabs_links) == "boolean" then settings.tabs_links = s.tabs_links end
  if type(s.tabs_files) == "boolean" then settings.tabs_files = s.tabs_files end
  if type(s.tabs_pinned) == "boolean" then settings.tabs_pinned = s.tabs_pinned end
  if type(s.secret_mode) == "string" then settings.secret_mode = s.secret_mode end
  if type(s.click_behavior) == "string" then settings.click_behavior = s.click_behavior end
  if type(s.density) == "string" then settings.density = s.density end
  if type(s.hotkey) == "string" then settings.hotkey = s.hotkey end
  if type(s.double_copy) == "string" then settings.double_copy = s.double_copy end
  if type(s.excluded_apps) == "string" then settings.excluded_apps = s.excluded_apps end
end

function pime.process(input)
  local state = input.state
  if type(state) ~= "table" then state = {} end
  local event = input.event
  if type(event) ~= "table" then return empty(state) end
  if state.filter == nil then state.filter = 0 end
  if state.query == nil then state.query = "" end

  if event.type == "clipboard" then
    local action = event.action
    if action == 0 then
      if not settings.enabled then return empty(state) end
      local fields = decode_fields(event.text)
      if fields.op == "add" or fields.id then
        if not settings.paused then remember(fields) end
      elseif type(event.text) == "string" and event.text ~= "" then
        if not settings.paused then remember({ id = "legacy-" .. #event.text,
          kind = "text", sub = "plain", text = event.text,
          preview = preview(event.text, settings.preview_chars) }) end
      end
      return empty(state)
    elseif action == 1 then
      state.query = ""
      state.filter = 0
      return emit_list(state, load(), 0)
    elseif action == 3 then
      state.query = event.text or ""
      return emit_list(state, load(), state.filter)
    elseif action == 6 then
      state.filter = event.filter or 0
      return emit_list(state, load(), state.filter)
    elseif action == 7 then
      local fields = decode_fields(event.text)
      apply_command(state, fields)
      if state.open then return emit_list(state, load(), state.filter) end
      return empty(state)
    elseif action == 4 or action == 5 then
      local history = load()
      local list = filtered(history, state.query, state.filter)
      local entry = list[(event.index or 0) + 1]
      if entry then
        if action == 4 then
          entry.pinned = not entry.pinned
        else
          for i = #history, 1, -1 do
            if history[i] == entry then table.remove(history, i); break end
          end
        end
        save(history)
      end
      return emit_list(state, load(), state.filter)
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
    local history = load()
    local list = filtered(history, state.query, state.filter)
    local index = event.index
    local entry = type(index) == "number" and list[index + 1] or nil
    state.open = false
    state.query = ""
    state.filter = 0
    local out = empty(state)
    out.handled = true
    if entry and entry.kind ~= "placeholder" then
      if entry.kind == "text" and entry.text ~= "" then
        out.commands = { { type = "commit", text = entry.text } }
      else
        out.commands = { { type = "commit",
                           text = encode_fields(meta_fields(entry), true) } }
      end
      -- Reuse keeps the list warm for the next open.
      if settings.move_to_top then
        local at = find_entry(history, entry.id)
        if at then
          local used = table.remove(history, at)
          used.use = (used.use or 1) + 1
          used.time = math.max(used.time or 0, now_ms())
          table.insert(history, 1, used)
          save(history)
        end
      end
    else
      out.commands = { { type = "hide_candidates" } }
    end
    return out
  end

  if event.type == "key" then
    local keycode = event.keycode
    if keycode == 27 then
      state.open = false
      state.query = ""
      state.filter = 0
      local out = empty(state)
      out.handled = true
      out.commands = { { type = "hide_candidates" } }
      return out
    end
    if keycode == 33 or keycode == 34 or keycode == 38 or keycode == 40 then
      local out = empty(state)
      out.handled = true
      out.commands = { list_command(load(), state.query, state.filter) }
      return out
    end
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
  local state = input and input.state
  if type(state) ~= "table" then state = {} end
  return empty(state)
end

function pime.shutdown()
end