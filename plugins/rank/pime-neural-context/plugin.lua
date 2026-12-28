-- pime-neural-context 2.0.0: V4 End-to-End Streaming Neural IME Engine
--
-- Primary standalone decoder on the streamlined PIME desktop pinyin chain:
--   - Native per-keystroke streaming mixed-Pinyin (Quanpin, Jianpin, apostrophes)
--     + simultaneous mixed-English + long whole sentences (`ime_engine_v4.c`)
--   - Context-aware Bayes Pinyin & English typo correction + optional fuzzy pinyin
--   - Arbitrary-position Cursor FIM disambiguation & next-word association
--   - Multi-user isolated dynamic user dictionary & real-time 1-shot commit learning
--     persisted per user in `pime.store` (`ime_profile_v1` + `usr/` sync)
--   - Graceful compatibility with special modes (u-shape, v-calc, shortcuts, dates,
--     URL mode, capitalized/mixed-case input, and V3 fallback if a V3 model is loaded).

local cfg = {
  enabled = true,
  model_id = "ime-v4-mini14m",
  typo_correction = true,
  en_typo = true,
  fuzzy_zh_z = false,
  fuzzy_n_l = false,
  fuzzy_f_h = false,
  fuzzy_ng_n = false,
  enable_fim = true,
  enable_personalization = true,
  predict_enabled = true,
  beam_width = 6,
  max_candidates = 12,
  temperature_pct = 115,
}

local ROLLING_TTL_MS = 15000
local ROLLING_MAX_BYTES = 160
local ROLLING_MAX_SESSIONS = 32

local session_id = nil
local is_v4_backend = false
local can_undo = false
local last_word = ""
local commit_count = 0
local page_size = 5
local page_idx = 0

local rolling = {}
local rolling_count = 0

-- Screen cache for exact 0 ms screen-to-commit consistency
local cache_raw = ""
local cache_before = ""
local cache_after = ""
local cache_dom = "im"
local cache_opts = 0
local cache_ranked = nil
local idle_preds = nil

local function empty()
  return { state = {}, handled = false, commands = {} }
end

local function now_ms()
  if pime.time and pime.time.monotonic_ms then
    local v = pime.time.monotonic_ms()
    if type(v) == "number" then return v end
  end
  return 0
end

local function compute_opt_flags()
  local f = 0
  if cfg.typo_correction then f = f + 1 end
  if cfg.fuzzy_zh_z then f = f + 2 end
  if cfg.fuzzy_n_l then f = f + 4 end
  if cfg.fuzzy_f_h then f = f + 8 end
  if cfg.fuzzy_ng_n then f = f + 16 end
  if cfg.en_typo then f = f + 32 end
  return f
end

local function trim_tail_utf8(s, max_bytes)
  if type(s) ~= "string" then return "" end
  if #s <= max_bytes then return s end
  local idx = #s - max_bytes + 1
  while idx <= #s do
    local b = s:byte(idx)
    if b < 0x80 or b >= 0xC0 then break end
    idx = idx + 1
  end
  return s:sub(idx)
end

local function trim_last_utf8_char(s)
  if type(s) ~= "string" or #s == 0 then return "" end
  local i = #s
  while i > 1 do
    local b = s:byte(i)
    if b < 0x80 or b >= 0xC0 then break end
    i = i - 1
  end
  return s:sub(1, i - 1)
end

local function trim_current_sentence(s)
  if type(s) ~= "string" or #s == 0 then return "" end
  if s:match("[\r\n]%s*$") then return "" end
  local nl = s:match(".*[\r\n]()")
  if nl and nl <= #s then
    local tail = s:sub(nl):gsub("^%s+", "")
    if #tail > 0 then s = tail end
  end
  local last_end = nil
  for _, sep in ipairs({ "。", "！", "？" }) do
    local pos = 1
    while true do
      local f, e = s:find(sep, pos, true)
      if not f then break end
      if not last_end or e > last_end then last_end = e end
      pos = e + 1
    end
  end
  if last_end and (#s - last_end) >= 3 then
    local tail = s:sub(last_end + 1):gsub("^%s+", "")
    if #tail >= 3 then s = tail end
  end
  return s
end

local function trim_after_sentence(s)
  if type(s) ~= "string" or #s == 0 then return "" end
  local cut = nil
  local nl = s:find("[\r\n]")
  if nl then cut = nl - 1 end
  for _, sep in ipairs({ "。", "！", "？" }) do
    local f = s:find(sep, 1, true)
    if f and (not cut or (f - 1) < cut) then cut = f - 1 end
  end
  if cut ~= nil then
    if cut <= 0 then return "" end
    s = s:sub(1, cut)
  end
  if #s > 96 then
    local i = 96
    while i > 1 do
      local b = s:byte(i + 1)
      if not b or b < 0x80 or b >= 0xC0 then break end
      i = i - 1
    end
    s = s:sub(1, i)
  end
  return s
end

local function is_fresh(r, now)
  if type(r) ~= "table" or type(r.text) ~= "string" or #r.text == 0 then
    return false
  end
  if now == 0 or r.ts == 0 then return true end
  return (now - r.ts) <= ROLLING_TTL_MS
end

local function set_rolling(sid, text, now)
  local trimmed = trim_tail_utf8(text, ROLLING_MAX_BYTES)
  if #trimmed == 0 then
    if rolling[sid] ~= nil then
      rolling[sid] = nil
      rolling_count = math.max(0, rolling_count - 1)
    end
    return
  end
  if rolling[sid] == nil then
    if rolling_count >= ROLLING_MAX_SESSIONS then
      local oldest_k, oldest_ts = nil, nil
      for k, v in pairs(rolling) do
        if oldest_ts == nil or v.ts < oldest_ts then
          oldest_k, oldest_ts = k, v.ts
        end
      end
      if oldest_k ~= nil then
        rolling[oldest_k] = nil
        rolling_count = math.max(0, rolling_count - 1)
      end
    end
    rolling_count = rolling_count + 1
  end
  rolling[sid] = { text = trimmed, ts = now }
end

local function clear_rolling(sid)
  if rolling[sid] ~= nil then
    rolling[sid] = nil
    rolling_count = math.max(0, rolling_count - 1)
  end
end

local function detect_domain(ctx)
  -- Use the best-calibrated universal Chinese + mixed CN-EN prior (`im`) across
  -- desktop chat, editors, terminals, and browsers so formal-encyclopedia (`doc`)
  -- or sparse (`search`) domain tokens never skew daily Chinese / mixed-Jianpin input.
  return "im"
end

local function clear_cache()
  cache_raw = ""
  cache_before = ""
  cache_after = ""
  cache_ranked = nil
  page_idx = 0
end

local function flush_profile()
  if not session_id or not cfg.enable_personalization then return end
  local res = pime.ml.run(session_id, { op = "profile_export" })
  if type(res) == "table" and type(res.profile) == "string" and #res.profile >= 16 then
    pime.store.set("ime_profile_v1", res.profile)
    pime.store.flush()
  end
end

local last_usr_ver = nil

-- Sync any `usr/<code>\x1f<word>` user dictionary entries stored in pime.store into V4 user_dict
local function sync_store_user_dict(clear_first)
  if not session_id or not is_v4_backend or not pime.store or not pime.store.scan then return end
  if clear_first then
    pime.ml.run(session_id, { op = "user_dict_sync", clear = 1, entries = {} })
    local saved = pime.store.get("ime_profile_v1")
    if type(saved) == "string" and #saved >= 16 then
      pime.ml.run(session_id, { op = "profile_import", profile = saved })
    end
  end
  local entries = {}
  local iter = pime.store.scan("usr/")
  if type(iter) ~= "function" then return end
  for k, v in iter do
    if type(k) == "string" and k:sub(1, 4) == "usr/" then
      local body = k:sub(5)
      local sep = body:find("\x1f", 1, true)
      if sep and sep > 1 and sep < #body then
        local code = body:sub(1, sep - 1)
        local word = body:sub(sep + 1)
        local freq = tonumber(tostring(v or "1"):match("^(%d+)")) or 1
        entries[#entries + 1] = { keys = code, text = word, boost = 1.8, freq = freq }
        if #entries >= 2000 then
          pime.ml.run(session_id, { op = "user_dict_sync", entries = entries })
          entries = {}
        end
      end
    end
  end
  if #entries > 0 then
    pime.ml.run(session_id, { op = "user_dict_sync", entries = entries })
  end
  last_usr_ver = pime.store.get("usr_ver") or ""
end

local function observe_commit(keys_str, word, before, after, dom)
  if not session_id or not cfg.enable_personalization then return end
  if type(word) ~= "string" or #word == 0 then return end
  pime.ml.run(session_id, {
    op = "observe",
    keys = keys_str or "",
    before = before or "",
    after = after or "",
    committed = word,
    prev_word = last_word,
    domain = dom or "im",
  })
  last_word = word
  can_undo = true
  commit_count = commit_count + 1
  if commit_count == 1 or (commit_count % 4 == 0) then
    flush_profile()
  end
end

local init_attempted = false

local function ensure_session()
  if session_id or init_attempted then return session_id ~= nil end
  if not cfg.enabled or not pime.ml then return false end
  init_attempted = true
  session_id = pime.ml.load(cfg.model_id)
  if not session_id and cfg.model_id ~= "ime-v4-mini14m" then
    session_id = pime.ml.load("ime-v4-mini14m")
  end
  if session_id then
    local info = pime.ml.run(session_id, { op = "info" })
    if type(info) == "table" and info.is_v4 then
      is_v4_backend = true
    end
    if cfg.enable_personalization then
      local saved = pime.store.get("ime_profile_v1")
      if type(saved) == "string" and #saved >= 16 then
        pime.ml.run(session_id, { op = "profile_import", profile = saved })
      end
      sync_store_user_dict()
    end
  end
  return session_id ~= nil
end

local function decode_v4_candidates(input_raw, before, after, dom, opts)
  local temp = (tonumber(cfg.temperature_pct) or 115) / 100.0
  local max_c = tonumber(cfg.max_candidates) or 12
  local bw = tonumber(cfg.beam_width) or 4
  local use_u = cfg.enable_personalization and 1 or 0

  -- 1. Capitalized leading word (e.g. "Zhang", "GitHub"): keep exact literal first
  if input_raw:match("^[A-Z][A-Za-z0-9_%-%.]*$") then
    local list = {
      { text = input_raw, consumed = #input_raw, score = 10000, comment = "" },
    }
    local res = pime.ml.run(session_id, {
      op = "decode",
      keys = input_raw:lower(),
      before = before,
      after = after,
      domain = dom,
      beam_width = bw,
      top_k = math.max(4, max_c - 1),
      temperature = temp,
      opt_flags = opts,
      use_user = use_u,
    })
    if type(res) == "table" and type(res.items) == "table" then
      for i = 1, #res.items do
        local it = res.items[i]
        if type(it) == "table" and type(it.text) == "string" and it.text ~= input_raw then
          list[#list + 1] = {
            text = it.text,
            consumed = #input_raw,
            score = math.floor((tonumber(it.prob) or 0) * 9000),
            comment = it.is_typo and "纠错" or "",
          }
        end
      end
    end
    return list
  end

  -- 2. Lowercase pinyin prefix + uppercase trailing tag (e.g. "fanganA" -> "方案A")
  local low_pref, up_suf = input_raw:match("^([a-z']+)([A-Z][A-Za-z0-9]*)$")
  if low_pref and up_suf then
    local res = pime.ml.run(session_id, {
      op = "decode",
      keys = low_pref,
      before = before,
      after = after,
      domain = dom,
      beam_width = bw,
      top_k = max_c,
      temperature = temp,
      opt_flags = opts,
      use_user = use_u,
    })
    local list = {}
    if type(res) == "table" and type(res.items) == "table" then
      for i = 1, #res.items do
        local it = res.items[i]
        if type(it) == "table" and type(it.text) == "string" and #it.text > 0 then
          list[#list + 1] = {
            text = it.text .. up_suf,
            consumed = #input_raw,
            score = math.floor((tonumber(it.prob) or 0) * 10000),
            comment = it.is_typo and "纠错" or "",
          }
        end
      end
    end
    list[#list + 1] = { text = input_raw, consumed = #input_raw, score = 1, comment = "" }
    return list
  end

  -- 3. Standard V4 end-to-end streaming decode (whole sentence, mixed pinyin, mixed EN, typo, user dict)
  local res = pime.ml.run(session_id, {
    op = "decode",
    keys = input_raw,
    before = before,
    after = after,
    domain = dom,
    beam_width = bw,
    top_k = max_c,
    temperature = temp,
    opt_flags = opts,
    use_user = use_u,
  })
  if type(res) ~= "table" or type(res.items) ~= "table" or #res.items == 0 then
    return nil
  end

  local list = {}
  local seen = {}
  for i = 1, #res.items do
    local it = res.items[i]
    if type(it) == "table" and type(it.text) == "string" and #it.text > 0 and not seen[it.text] then
      seen[it.text] = true
      list[#list + 1] = {
        text = it.text,
        consumed = #input_raw,
        score = math.floor((tonumber(it.prob) or 0) * 10000),
        comment = it.is_typo and "纠错" or "",
      }
    end
  end

  -- Merge any upstream special candidates (e.g. date/time for rq/sj/xq) right after #1
  local spec = pime.workspace.get("plugin/pime-special-candidates/candidates")
  if type(spec) == "table" and #spec > 0 and #list > 0 then
    local merged = { list[1] }
    local mseen = { [list[1].text] = true }
    for i = 1, #spec do
      local sp = spec[i]
      if type(sp) == "table" and type(sp.text) == "string" and #sp.text > 0 and not mseen[sp.text] then
        mseen[sp.text] = true
        merged[#merged + 1] = {
          text = sp.text,
          consumed = #input_raw,
          score = tonumber(sp.score) or 5000,
          comment = sp.comment or "",
        }
      end
    end
    for i = 2, #list do
      if not mseen[list[i].text] then
        mseen[list[i].text] = true
        merged[#merged + 1] = list[i]
      end
    end
    list = merged
  end

  return list
end

function pime.init(config)
  local s = config and config.settings
  if type(s) == "table" then
    for k, v in pairs(s) do
      if cfg[k] ~= nil then cfg[k] = v end
    end
  end
  ensure_session()
end

function pime.process(input)
  local out = empty()
  if not cfg.enabled or not ensure_session() then return out end

  local ev = input.event or {}
  local ev_type = ev.type or ""
  local ctx = input.context or {}
  local sid = tonumber(input.session) or 0
  local now = now_ms()

  local dom = detect_domain(ctx)
  if type(ctx.page_size) == "number" and ctx.page_size >= 1 and ctx.page_size <= 64 then
    page_size = ctx.page_size
  end

  if ev_type == "focus" then
    clear_cache()
    clear_rolling(sid)
    idle_preds = nil
    return out
  end
  if ev_type == "reset" then
    clear_cache()
    idle_preds = nil
    return out
  end

  -- Resolve surrounding text (host TSF + resilient same-session rolling commit fallback)
  local host_before = ctx.surrounding_before or ""
  local host_after = (cfg.enable_fim and ctx.surrounding_after) or ""
  if ev_type == "surrounding" then
    host_before = ev.before or host_before
    host_after = (cfg.enable_fim and (ev.after or host_after)) or ""
    if host_before == "\n" or host_before:match("[\r\n]%s*$") then
      clear_cache()
      clear_rolling(sid)
      return out
    end
  elseif host_before == "\n" or host_before:match("[\r\n]%s*$") then
    host_before = ""
  end

  local before = host_before
  local after = host_after
  if #host_before > 0 then
    local r = rolling[sid]
    if is_fresh(r, now) and #r.text > #host_before and
       r.text:sub(-#host_before) == host_before then
      before = r.text
      r.ts = now
    else
      set_rolling(sid, host_before, now)
      before = host_before
    end
  elseif #host_after == 0 then
    local r = rolling[sid]
    if is_fresh(r, now) then
      before = r.text
    end
  end
  if #before > 0 then
    before = trim_current_sentence(before)
  end
  if #after > 0 then
    after = trim_after_sentence(after)
  end

  local action = pime.workspace.get("plugin/pime-keymap-default/action") or ""
  local raw = pime.workspace.get("plugin/pime-pinyin-parse/raw") or ""
  local orig_input = pime.workspace.get("plugin/pime-pinyin-parse/input") or ""
  local input_raw = (#orig_input > 0) and orig_input or raw
  local locked = pime.workspace.get("plugin/pime-pinyin-parse/locked") or ""

  -- 1. Escape cancels composition or hides idle prediction strip
  if ev_type == "key" and action == "escape" then
    clear_cache()
    idle_preds = nil
    if #input_raw == 0 and #locked == 0 then
      clear_rolling(sid)
      out.commands = { { type = "hide_candidates" } }
    end
    return out
  end

  -- 1b. Clicking an idle cursor-prediction candidate commits it via pime-candidates-format
  if ev_type == "candidate" and #input_raw == 0 and #locked == 0 and idle_preds and #idle_preds > 0 then
    pime.workspace.set("candidates", idle_preds)
    local idx = (type(ev.index) == "number") and (ev.index + 1) or nil
    if idx and idle_preds[idx] and type(idle_preds[idx].text) == "string" and #idle_preds[idx].text > 0 then
      local base = (#before > 0) and before or ""
      set_rolling(sid, base .. idle_preds[idx].text, now)
    end
    idle_preds = nil
    return out
  end

  -- 2. Idle keys: Backspace undo, Enter/nav clear, punctuation tracking
  if ev_type == "key" and #input_raw == 0 and #locked == 0 then
    if action == "backspace" then
      clear_cache()
      local r = rolling[sid]
      if r and #r.text > 0 then
        if can_undo and #last_word > 0 and #r.text >= #last_word and
           r.text:sub(-#last_word) == last_word then
          set_rolling(sid, r.text:sub(1, #r.text - #last_word), now)
        else
          set_rolling(sid, trim_last_utf8_char(r.text), now)
        end
      end
      if can_undo and cfg.enable_personalization then
        pime.ml.run(session_id, { op = "undo" })
        can_undo = false
        last_word = ""
        flush_profile()
      end
      return out
    elseif action == "enter" or action == "left" or action == "right" or
           action == "up" or action == "down" or action == "home" or
           action == "end" or action == "pageup" or action == "pagedown" then
      clear_cache()
      clear_rolling(sid)
      return out
    elseif type(ev.text) == "string" and #ev.text > 0 then
      if ev.text == "." or ev.text == "!" or ev.text == "?" or ev.text == ";" then
        clear_rolling(sid)
      elseif ev.text == "," and is_fresh(rolling[sid], now) then
        set_rolling(sid, rolling[sid].text .. "，", now)
      elseif ev.text == " " and is_fresh(rolling[sid], now) then
        set_rolling(sid, rolling[sid].text .. " ", now)
      end
    end
  end

  -- 3. Yield to explicit u-mode shape picker, shortcuts, or v-mode calculator
  local shape = pime.workspace.get("plugin/pime-shape-translate/candidates")
  if type(shape) == "table" and #shape > 0 then
    clear_cache()
    return out
  end
  local shortcuts = pime.workspace.get("plugin/pime-shortcuts/candidates")
  if type(shortcuts) == "table" and #shortcuts > 0 then
    clear_cache()
    return out
  end
  if #input_raw > 0 then
    local fb = input_raw:byte(1)
    if fb == 118 or fb == 86 then -- 'v' or 'V' calculator/number mode
      clear_cache()
      return out
    end
  end

  -- 4. Track paging for digit selection
  local is_paging = false
  if ev_type == "key" and #input_raw > 0 then
    if action == "pagedown" or action == "down" then
      page_idx = page_idx + 1
      is_paging = true
    elseif action == "pageup" or action == "up" then
      if page_idx > 0 then page_idx = page_idx - 1 end
      is_paging = true
    elseif action == "home" then
      page_idx = 0
      is_paging = true
    end
  end

  -- 5. Active Composition: V4 Standalone End-to-End Streaming Decoder
  if is_v4_backend and (#input_raw > 0 or #locked > 0) then
    idle_preds = nil
    if cfg.enable_personalization and pime.store then
      local cur_ver = pime.store.get("usr_ver") or ""
      if cur_ver ~= last_usr_ver then
        sync_store_user_dict(true)
        clear_cache()
      end
    end
    -- Detect commit action on this frame (pime-candidates-format runs after us!)
    local commit_slot = nil
    if ev_type == "key" and action == "space" then
      commit_slot = 1
    elseif ev_type == "key" and action == "digit" then
      local d = tonumber(pime.workspace.get("plugin/pime-keymap-default/digit"))
      if d and d >= 1 and d <= 9 then
        commit_slot = page_idx * page_size + d
      end
    elseif ev_type == "candidate" and type(ev.index) == "number" then
      commit_slot = ev.index + 1
    end

    local opts = compute_opt_flags()
    local ranked = nil
    if cache_ranked and cache_raw == input_raw and cache_before == before and
       cache_after == after and cache_dom == dom and cache_opts == opts and
       (commit_slot ~= nil or is_paging or ev_type == "key") then
      ranked = cache_ranked
    end

    if not ranked and #input_raw > 0 then
      ranked = decode_v4_candidates(input_raw, before, after, dom, opts)
      if not is_paging and commit_slot == nil then
        page_idx = 0
      end
      if ranked then
        cache_raw = input_raw
        cache_before = before
        cache_after = after
        cache_dom = dom
        cache_opts = opts
        cache_ranked = ranked
      else
        clear_cache()
      end
    end

    if ranked and #ranked > 0 then
      pime.workspace.set("candidates", ranked)
    end

    -- Observe selected candidate into this user's V4 dynamic dict & rolling context
    if commit_slot ~= nil and ranked and ranked[commit_slot] then
      local picked = ranked[commit_slot]
      if type(picked) == "table" and type(picked.text) == "string" and #picked.text > 0 then
        local full_word = (#locked > 0) and (locked .. picked.text) or picked.text
        observe_commit(input_raw, full_word, before, after, dom)
        local base = (#before > 0) and before or ""
        set_rolling(sid, base .. full_word, now)
      end
      clear_cache()
    elseif ev_type == "key" and action == "enter" then
      clear_cache()
      clear_rolling(sid)
    end
    return out
  end

  -- 6. Idle surrounding update -> arbitrary-position Cursor FIM / next-word association
  if cfg.predict_enabled and #input_raw == 0 and #locked == 0 and ev_type == "surrounding" then
    if #before == 0 and #after == 0 then
      idle_preds = nil
      return out
    end
    local res = pime.ml.run(session_id, {
      op = "predict",
      before = before,
      after = after,
      domain = dom,
      top_k = 5,
      temperature = (tonumber(cfg.temperature_pct) or 115) / 100.0,
      use_user = cfg.enable_personalization and 1 or 0,
    })
    if type(res) == "table" and type(res.items) == "table" and #res.items > 0 then
      local items = {}
      local cmd_items = {}
      local tag = (res.mode == "fim") and "光标补全" or "联想"
      for i = 1, #res.items do
        local txt = res.items[i].text or ""
        if #txt > 0 then
          items[#items + 1] = {
            text = txt,
            comment = tag,
            score = math.floor((tonumber(res.items[i].score) or 0) * 10000),
          }
          cmd_items[#cmd_items + 1] = {
            text = txt,
            comment = tag,
            label = "",
          }
        end
      end
      if #items > 0 then
        idle_preds = items
        pime.workspace.set("candidates", items)
        pime.workspace.set("ghost", res.ghost or "")
        out.commands = { { type = "show_candidates", items = cmd_items } }
      else
        idle_preds = nil
      end
    else
      idle_preds = nil
    end
  end

  return out
end

function pime.on_event(event)
  return empty()
end

function pime.shutdown()
  flush_profile()
  if session_id and pime.ml then
    pime.ml.free(session_id)
    session_id = nil
  end
end
