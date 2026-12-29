-- pime-neural-context 2.4.0: V4.5 Engram End-to-End Streaming Neural + PDI1 Lexicon IME Engine
--
-- Primary standalone decoder on the streamlined PIME desktop pinyin & shuangpin chains:
--   - Native per-keystroke streaming mixed-Pinyin (Quanpin, Jianpin, Shuangpin, apostrophes,
--     inline smart punctuation, inline mixed digits & alphanumeric units)
--     + zero-copy PDI1 (1.6M+ base & user external .pdict) lexicon cohesion fusion
--     + simultaneous mixed-English + hierarchical prefix partial word/char selection
--   - Full single-syllable homophone recall (100+ chars ranked by neural context + unigram freq)
--   - Context-aware Bayes Pinyin & English typo correction + optional fuzzy pinyin
--   - Arbitrary-position Cursor FIM disambiguation & next-word association
--   - Multi-user isolated dynamic user dictionary & real-time 1-shot commit learning
--   - Seamless co-existence with v-calculator (v123/v1+2), u-shape/backtick glyph filter,
--     shortcuts, dates/times, CamelCase/iPhone/ChatGPT, and inline emoji suggestions.

local cfg = {
  enabled = true,
  model_id = "ime-v45-engram36m",
  typo_correction = true,
  en_typo = true,
  fuzzy_zh_z = false,
  fuzzy_n_l = false,
  fuzzy_f_h = false,
  fuzzy_ng_n = false,
  enable_fim = true,
  enable_personalization = true,
  predict_enabled = true,
  emoji_suggest = true,
  beam_width = 8,
  max_candidates = 96,
  temperature_pct = 115,
}

local EMOJI_MAP = {
  ["哈哈"] = "😂", ["开心"] = "😄", ["笑"] = "😄", ["微笑"] = "🙂",
  ["谢谢"] = "🙏", ["感谢"] = "🙏", ["爱你"] = "😘", ["喜欢"] = "❤️",
  ["爱心"] = "❤️", ["加油"] = "💪", ["好的"] = "👌", ["赞"] = "👍",
  ["点赞"] = "👍", ["厉害"] = "👍", ["哭"] = "😭", ["难过"] = "😢",
  ["生气"] = "😠", ["晚安"] = "🌙", ["早安"] = "☀️", ["生日"] = "🎂",
  ["生日快乐"] = "🎂", ["恭喜"] = "🎉", ["庆祝"] = "🎉", ["干杯"] = "🍻",
  ["咖啡"] = "☕", ["火箭"] = "🚀",
}

local DEDICATED_SPECIAL_CODES = {
  rq = true, sj = true, xq = true, iso = true,
}

local ROLLING_TTL_MS = 15000
local ROLLING_MAX_BYTES = 160
local ROLLING_MAX_SESSIONS = 32

local session_id = nil
local is_v4_backend = false
local commit_count = 0
local page_size = 5

local rolling = {}
local rolling_count = 0

-- Per-session screen cache, paging, and personalization undo state so background
-- window focus/reset events never clobber the active window's composition state.
local sessions = {}
local sessions_count = 0

local function get_session(sid, now)
  local st = sessions[sid]
  if st then
    st.ts = now
    return st
  end
  if sessions_count >= ROLLING_MAX_SESSIONS then
    local oldest_k, oldest_ts = nil, nil
    for k, v in pairs(sessions) do
      if oldest_ts == nil or v.ts < oldest_ts then
        oldest_k, oldest_ts = k, v.ts
      end
    end
    if oldest_k ~= nil then
      sessions[oldest_k] = nil
      sessions_count = math.max(0, sessions_count - 1)
    end
  end
  sessions_count = sessions_count + 1
  st = {
    cache_raw = "",
    cache_before = "",
    cache_after = "",
    cache_dom = "im",
    cache_opts = 0,
    cache_ranked = nil,
    cache_preedit = "",
    page_idx = 0,
    can_undo = false,
    last_word = "",
    idle_preds = nil,
    partial_segs = {},
    prev_locked_len = 0,
    prev_locked_raw_len = 0,
    ts = now,
  }
  sessions[sid] = st
  return st
end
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

-- Only treat v/V as v-mode calculator/number when followed by non-alpha (v123, v1+2, v-5, v.5, v(2)).
-- English words starting with v ("vip", "vue", "vscode", "video", "vim") are decoded normally!
local function is_v_calc_input(s)
  if type(s) ~= "string" or #s < 2 then return false end
  local b1 = s:byte(1)
  if b1 ~= 118 and b1 ~= 86 then return false end
  local b2 = s:byte(2)
  local is_alpha2 = (b2 >= 65 and b2 <= 90) or (b2 >= 97 and b2 <= 122)
  return not is_alpha2
end

local function is_pure_ascii_word(s)
  return type(s) == "string" and #s >= 1 and s:match("^[A-Za-z0-9_%-%.]+$") ~= nil
end

local function count_utf8_chars(s)
  if type(s) ~= "string" then return 0 end
  local n = 0
  for i = 1, #s do
    local b = s:byte(i)
    if b < 0x80 or b >= 0xC0 then n = n + 1 end
  end
  return n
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
  return "im"
end

local function clear_cache(st)
  if not st then return end
  st.cache_raw = ""
  st.cache_before = ""
  st.cache_after = ""
  st.cache_ranked = nil
  st.cache_preedit = ""
  st.page_idx = 0
end

local function reset_partial_segs(st)
  if not st then return end
  st.partial_segs = {}
  st.prev_locked_len = 0
  st.prev_locked_raw_len = 0
end

local function map_raw_cursor_to_preedit(raw_s, seg_s, raw_cur)
  if type(raw_s) ~= "string" or type(seg_s) ~= "string" then return 0 end
  if raw_cur <= 0 then return 0 end
  if raw_cur >= #raw_s then return #seg_s end
  local ri, si = 1, 1
  while ri <= raw_cur and si <= #seg_s do
    local rb = raw_s:byte(ri)
    local sb = seg_s:byte(si)
    if sb == rb or
       (rb >= 65 and rb <= 90 and sb == rb + 32) or
       (sb >= 65 and sb <= 90 and rb == sb + 32) then
      ri = ri + 1
      si = si + 1
    else
      si = si + 1
    end
  end
  return si - 1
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

local function observe_commit(st, keys_str, word, before, after, dom, is_typo, defer_flush)
  if not session_id or not cfg.enable_personalization then return false end
  if type(word) ~= "string" or #word == 0 then return false end
  local has_punct = (keys_str or ""):find("[^A-Za-z0-9']") ~= nil
  local clean_k = (keys_str or ""):gsub("[^A-Za-z0-9]", "")
  local n_chars = count_utf8_chars(word)
  local prev_w = st and st.last_word or ""
  local learned = false
  -- Guard user_dict against raw typo spellings, multi-clause punctuated strings, and overly long keys
  if not is_typo and not has_punct and #clean_k >= 2 and #clean_k <= 24 and n_chars <= 7 then
    pime.ml.run(session_id, {
      op = "observe",
      keys = keys_str or "",
      before = before or "",
      after = after or "",
      committed = word,
      prev_word = prev_w,
      domain = dom or "im",
    })
    if st then st.can_undo = true end
    commit_count = commit_count + 1
    learned = true
    if not defer_flush then
      flush_profile()
    end
  else
    if st then st.can_undo = false end
  end
  if st then st.last_word = word end
  return learned
end

local init_attempted = false

local function ensure_session()
  if session_id or init_attempted then return session_id ~= nil end
  if not cfg.enabled or not pime.ml then return false end
  init_attempted = true
  session_id = pime.ml.load(cfg.model_id)
  if not session_id and cfg.model_id ~= "ime-v45-engram36m" then
    session_id = pime.ml.load("ime-v45-engram36m")
  end
  if not session_id and cfg.model_id ~= "ime-v4-mid36m" then
    session_id = pime.ml.load("ime-v4-mid36m")
  end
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

local function normalize_consumed(c_val, full_len, shuangpin_base)
  local c = tonumber(c_val) or full_len
  if c <= 0 or c > full_len then c = full_len end
  -- When Shuangpin has an uncommitted half-key tail, partial selection may only consume completed syllables
  if shuangpin_base and shuangpin_base >= 0 and c < full_len then
    if shuangpin_base == 0 or c > shuangpin_base then
      c = full_len
    end
  end
  return c
end

local function merge_auxiliary_candidates(list, input_raw, shape_mode, shape_items, special_items, shortcut_items, typed_ascii)
  local full_len = #input_raw
  local seen = {}
  for i = 1, #list do seen[list[i].text] = true end

  -- 1. Merge u-mode shape candidates without killing English words ("ui", "url", "usb", "user", "use")
  if shape_mode == "shape" and type(shape_items) == "table" and #shape_items > 0 then
    local exact_shapes = {}
    local comp_shapes = {}
    for i = 1, #shape_items do
      local sh = shape_items[i]
      if type(sh) == "table" and type(sh.text) == "string" and #sh.text > 0 and not seen[sh.text] then
        seen[sh.text] = true
        local entry = {
          text = sh.text,
          consumed = full_len,
          score = tonumber(sh.score) or 6000,
          comment = sh.comment or "拆字",
        }
        if sh.comment == "拆字" then
          exact_shapes[#exact_shapes + 1] = entry
        else
          comp_shapes[#comp_shapes + 1] = entry
        end
      end
    end
    if #exact_shapes > 0 then
      -- Exact component composition ("umumu" -> 林) wins #1!
      local out = {}
      for i = 1, #exact_shapes do out[#out + 1] = exact_shapes[i] end
      for i = 1, #list do out[#out + 1] = list[i] end
      for i = 1, #comp_shapes do out[#out + 1] = comp_shapes[i] end
      list = out
    elseif #comp_shapes > 0 then
      -- Prefix shape completions ("us" -> 水(补全hui), "use" -> 森(补全n)) sit right after clean top-1 English if present
      local out = {}
      local idx = 1
      if #list > 0 and not list[1].is_typo then
        out[#out + 1] = list[1]
        idx = 2
      end
      for i = 1, #comp_shapes do out[#out + 1] = comp_shapes[i] end
      for i = idx, #list do out[#out + 1] = list[i] end
      list = out
    end
  end

  -- 2. Merge shortcuts & special date/time candidates WITHOUT wiping normal Chinese words ("今天", "现在", "时间", "单位", "邮箱")!
  local aux = {}
  if type(shortcut_items) == "table" then
    for i = 1, #shortcut_items do
      local sc = shortcut_items[i]
      if type(sc) == "table" and type(sc.text) == "string" and #sc.text > 0 and not seen[sc.text] then
        seen[sc.text] = true
        aux[#aux + 1] = {
          text = sc.text,
          consumed = full_len,
          score = tonumber(sc.score) or 5600,
          comment = sc.comment or "快捷",
        }
      end
    end
  end
  if type(special_items) == "table" then
    for i = 1, #special_items do
      local sp = special_items[i]
      if type(sp) == "table" and type(sp.text) == "string" and #sp.text > 0 and not seen[sp.text] then
        seen[sp.text] = true
        aux[#aux + 1] = {
          text = sp.text,
          consumed = full_len,
          score = tonumber(sp.score) or 5500,
          comment = sp.comment or "",
        }
      end
    end
  end
  if #aux > 0 then
    local out = {}
    local lead_aux = DEDICATED_SPECIAL_CODES[input_raw:lower()] == true
    if lead_aux or #list == 0 then
      for i = 1, #aux do out[#out + 1] = aux[i] end
      for i = 1, #list do out[#out + 1] = list[i] end
    else
      -- Keep natural Chinese word #1, place top-1 dynamic date/time/shortcut at #2,
      -- preserve top homophones (#2, #3 -> slots #3, #4) on Page 1, and place extra date formats after #4!
      out[#out + 1] = list[1]
      out[#out + 1] = aux[1]
      local hom_end = math.min(#list, 3)
      for i = 2, hom_end do out[#out + 1] = list[i] end
      for i = 2, #aux do out[#out + 1] = aux[i] end
      for i = hom_end + 1, #list do out[#out + 1] = list[i] end
    end
    list = out
  end

  -- 3. Optional non-intrusive inline Emoji suggestion at slot #3 when #1 matches an emotion/chat word
  if cfg.emoji_suggest and #list >= 1 then
    local em = EMOJI_MAP[list[1].text]
    if em and not seen[em] then
      seen[em] = true
      local ins_at = math.min(#list + 1, 3)
      table.insert(list, ins_at, {
        text = em,
        consumed = full_len,
        score = 4500,
        comment = "表情",
      })
    end
  end

  -- 4. Always provide exact ASCII literal fallback so OOV identifiers/acronyms are always committable
  if type(typed_ascii) == "string" and #typed_ascii >= 1 and is_pure_ascii_word(typed_ascii) and not seen[typed_ascii] then
    seen[typed_ascii] = true
    list[#list + 1] = {
      text = typed_ascii,
      consumed = full_len,
      score = (#list == 0) and 5000 or 2,
      comment = "",
    }
  end
  if is_pure_ascii_word(input_raw) and #input_raw >= 1 and not seen[input_raw] then
    seen[input_raw] = true
    list[#list + 1] = {
      text = input_raw,
      consumed = full_len,
      score = (#list == 0) and 5000 or 1,
      comment = "",
    }
  end

  return list
end

local function decode_v4_candidates(input_raw, before, after, dom, opts, shuangpin_base)
  local temp = (tonumber(cfg.temperature_pct) or 115) / 100.0
  local max_c = tonumber(cfg.max_candidates) or 96
  local bw = tonumber(cfg.beam_width) or 6
  local use_u = cfg.enable_personalization and 1 or 0
  local full_len = #input_raw

  -- 1. Capitalized leading word (e.g. "Zhang", "GitHub", "VSCode"): keep exact literal first
  if input_raw:match("^[A-Z][A-Za-z0-9_%-%.]*$") then
    local list = {
      { text = input_raw, consumed = full_len, score = 10000, comment = "", is_english = true },
    }
    local seen = { [input_raw] = true }
    local res = pime.ml.run(session_id, {
      op = "decode",
      keys = input_raw:lower(),
      before = before,
      after = after,
      domain = dom,
      beam_width = bw,
      top_k = math.min(32, math.max(8, max_c - 1)),
      temperature = temp,
      opt_flags = opts,
      use_user = use_u,
    })
    if type(res) == "table" and type(res.items) == "table" then
      for i = 1, #res.items do
        local it = res.items[i]
        if type(it) == "table" and type(it.text) == "string" and #it.text > 0 and not seen[it.text] then
          seen[it.text] = true
          list[#list + 1] = {
            text = it.text,
            consumed = normalize_consumed(it.consumed, full_len, shuangpin_base),
            score = math.floor((tonumber(it.prob) or 0) * 9000),
            comment = it.is_typo and "纠错" or "",
            is_typo = it.is_typo == true,
            is_english = it.is_english == true,
          }
        end
      end
    end
    return list, input_raw
  end

  -- 2. Lowercase prefix + internal uppercase tail (e.g. "iPhone", "woyongiPhone", "zuoPPT", "yongAI", "chatGPT", "macOS", "fanganA")
  local low_pref, up_suf = input_raw:match("^([a-z']+)([A-Z][A-Za-z0-9_%-%.]*)$")
  if low_pref and up_suf then
    -- 2a. Pure i/e-prefixed brand ("iPhone", "iPad", "iOS", "iCloud", "eBay") -> literal brand #1!
    if low_pref == "i" or low_pref == "e" then
      return {
        { text = input_raw, consumed = full_len, score = 10000, comment = "", is_english = true },
      }, input_raw
    end

    -- 2b. Chinese prefix + iPhone/iPad/iOS ("woyongiPhone" -> "woyong" + "iPhone" -> "我用iPhone"!)
    local cn_pref = low_pref
    local tail_suf = up_suf
    if #low_pref >= 2 and low_pref:sub(-1) == "i" and up_suf:match("^P[A-Za-z]+") or
       (#low_pref >= 2 and low_pref:sub(-1) == "i" and (up_suf == "OS" or up_suf:match("^Cloud") or up_suf:match("^Mac"))) then
      cn_pref = low_pref:sub(1, -2)
      tail_suf = "i" .. up_suf
    end

    local fim_after = (cfg.enable_fim and #tail_suf > 0) and (tail_suf .. after) or after
    local res = pime.ml.run(session_id, {
      op = "decode",
      keys = cn_pref,
      before = before,
      after = fim_after,
      domain = dom,
      beam_width = bw,
      top_k = math.min(24, max_c),
      temperature = temp,
      opt_flags = opts,
      use_user = use_u,
    })

    local pref_is_en = false
    if type(res) == "table" and type(res.items) == "table" then
      if res.items[1] and res.items[1].is_english == true then
        pref_is_en = true
      else
        for i = 1, math.min(5, #res.items) do
          local it = res.items[i]
          if type(it) == "table" and it.is_english == true and
             type(it.text) == "string" and it.text:lower() == cn_pref then
            pref_is_en = true
            break
          end
        end
      end
    end

    local list = {}
    local seen = {}
    -- Only promote raw CamelCase ("chatGPT", "macOS", "openAI", "typeScript", "gitHub") ahead of
    -- Chinese+suffix when `cn_pref` itself is an English token (`pref_is_en`), so
    -- mixed Chinese+acronym inputs ("zuoPPT" -> "做PPT", "yongAI" -> "用AI", "wodePPT" -> "我的PPT") win #1!
    local camel_word = (#cn_pref <= 6 and not cn_pref:find("'", 1, true) and #tail_suf >= 2 and pref_is_en)
    if camel_word then
      seen[input_raw] = true
      list[#list + 1] = {
        text = input_raw,
        consumed = full_len,
        score = 10000,
        comment = "",
        is_english = true,
      }
    end

    if type(res) == "table" and type(res.items) == "table" then
      for i = 1, #res.items do
        local it = res.items[i]
        if type(it) == "table" and type(it.text) == "string" and #it.text > 0 then
          local it_cons = tonumber(it.consumed) or #cn_pref
          -- Never concatenate `tail_suf` onto an English prefix completion (prevents "ChatGPT" + "GPT" = "ChatGPTGPT"!)
          if not it.is_english then
            if it_cons >= #cn_pref then
              local combined = it.text .. tail_suf
              if not seen[combined] then
                seen[combined] = true
                list[#list + 1] = {
                  text = combined,
                  consumed = full_len,
                  score = math.floor((tonumber(it.prob) or 0) * 9500),
                  comment = it.is_typo and "纠错" or "",
                  is_typo = it.is_typo == true,
                }
              end
            elseif it_cons > 0 and not seen[it.text] then
              seen[it.text] = true
              list[#list + 1] = {
                text = it.text,
                consumed = it_cons,
                score = math.floor((tonumber(it.prob) or 0) * 7000),
                comment = "",
              }
            end
          end
        end
      end
    end
    if not seen[input_raw] then
      seen[input_raw] = true
      list[#list + 1] = { text = input_raw, consumed = full_len, score = 1, comment = "", is_english = true }
    end
    local pre2 = input_raw
    if not camel_word and type(res) == "table" and type(res.preedit) == "string" and #res.preedit > 0 then
      if res.preedit:sub(-1) == "'" then
        pre2 = res.preedit .. tail_suf
      else
        pre2 = res.preedit .. "'" .. tail_suf
      end
    end
    return list, pre2
  end

  -- 3. Standard V4 end-to-end streaming decode (whole sentence, PDI1 lexicon, mixed EN, partial words, homophones)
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
  local list = {}
  local seen = {}
  local best_preedit = input_raw
  if type(res) == "table" then
    if type(res.preedit) == "string" and #res.preedit > 0 then
      best_preedit = res.preedit
    end
    if type(res.items) == "table" then
      for i = 1, #res.items do
        local it = res.items[i]
        if type(it) == "table" and type(it.text) == "string" and #it.text > 0 and not seen[it.text] then
          seen[it.text] = true
          local cons = normalize_consumed(it.consumed, full_len, shuangpin_base)
          list[#list + 1] = {
            text = it.text,
            consumed = cons,
            score = math.floor((tonumber(it.prob) or 0) * 10000),
            comment = it.is_typo and "纠错" or "",
            is_typo = it.is_typo == true,
            is_english = it.is_english == true,
          }
        end
      end
    end
  end
  if #list == 0 then
    best_preedit = input_raw
  end
  return list, best_preedit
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
  local st = get_session(sid, now)

  local dom = detect_domain(ctx)
  if type(ctx.page_size) == "number" and ctx.page_size >= 1 and ctx.page_size <= 9 then
    page_size = ctx.page_size
  end

  if ev_type == "focus" then
    clear_cache(st)
    reset_partial_segs(st)
    if ev.focused == false then
      clear_rolling(sid)
    end
    st.idle_preds = nil
    return out
  end
  if ev_type == "reset" then
    clear_cache(st)
    reset_partial_segs(st)
    st.idle_preds = nil
    return out
  end

  -- Resolve surrounding text (host TSF + resilient same-session rolling commit fallback)
  local host_before = ctx.surrounding_before or ""
  local host_after = (cfg.enable_fim and ctx.surrounding_after) or ""
  if ev_type == "surrounding" then
    host_before = ev.before or host_before
    host_after = (cfg.enable_fim and (ev.after or host_after)) or ""
    if host_before == "\n" or host_before:match("[\r\n]%s*$") then
      clear_cache(st)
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

  local ws = input.workspace or {}
  local action = ws["plugin/pime-keymap-default/action"] or ""
  local raw = ws["plugin/pime-pinyin-parse/raw"] or ""
  local orig_input = ws["plugin/pime-pinyin-parse/input"] or ""
  local typed_raw = ws["plugin/pime-pinyin-parse/typed"] or ""
  local sp_pending = ws["plugin/pime-pinyin-parse/shuangpin_pending"] == true
  local sp_base_val = ws["plugin/pime-pinyin-parse/shuangpin_base_len"]
  local sp_base = (sp_base_val ~= nil) and tonumber((sp_base_val)) or nil
  local input_raw = sp_pending and raw or ((#orig_input > 0) and orig_input or raw)
  local locked = ws["plugin/pime-pinyin-parse/locked"] or ""
  local locked_raw = ws["plugin/pime-pinyin-parse/locked_raw"] or ""

  -- 1. Escape cancels composition or hides idle prediction strip
  if ev_type == "key" and action == "escape" then
    clear_cache(st)
    reset_partial_segs(st)
    st.idle_preds = nil
    if #input_raw == 0 and #locked == 0 then
      clear_rolling(sid)
      out.commands = { { type = "hide_candidates" } }
    end
    return out
  end

  -- 1b. Clicking an idle cursor-prediction candidate commits it via pime-candidates-format
  if ev_type == "candidate" and #input_raw == 0 and #locked == 0 and st.idle_preds and #st.idle_preds > 0 then
    out.workspace = { candidates = st.idle_preds }
    local idx = (type(ev.index) == "number") and (ev.index + 1) or nil
    if idx and st.idle_preds[idx] and type(st.idle_preds[idx].text) == "string" and #st.idle_preds[idx].text > 0 then
      local base = (#before > 0) and before or ""
      set_rolling(sid, base .. st.idle_preds[idx].text, now)
    end
    st.idle_preds = nil
    return out
  end

  -- 2. Idle keys: Backspace undo, Enter/nav clear, punctuation tracking
  if ev_type == "key" and #input_raw == 0 and #locked == 0 then
    if action == "backspace" then
      clear_cache(st)
      local r = rolling[sid]
      if r and #r.text > 0 then
        if st.can_undo and #st.last_word > 0 and #r.text >= #st.last_word and
           r.text:sub(-#st.last_word) == st.last_word then
          set_rolling(sid, r.text:sub(1, #r.text - #st.last_word), now)
        else
          set_rolling(sid, trim_last_utf8_char(r.text), now)
        end
      end
      if st.can_undo and cfg.enable_personalization then
        pime.ml.run(session_id, { op = "undo" })
        st.can_undo = false
        st.last_word = ""
        flush_profile()
      end
      return out
    elseif action == "enter" or action == "left" or action == "right" or
           action == "up" or action == "down" or action == "home" or
           action == "end" or action == "pageup" or action == "pagedown" then
      clear_cache(st)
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

  -- 3. Yield ONLY to explicit backtick glyph filter (`mu) or real v-mode math/number expression (v123, v1+2).
  --    Never shut down V4 on u-prefixed words ("ui", "url", "usb", "user"), v-prefixed words ("vip", "vue", "vscode"),
  --    or shortcut/date words ("jintian", "xianzai", "shijian", "danwei", "youxiang")!
  local sp_active = ws["plugin/pime-shuangpin-standard/active"] == true
  local shape_mode = (not sp_active) and (ws["plugin/pime-shape-parse/mode"] or "") or ""
  local shape_items = (not sp_active) and ws["plugin/pime-shape-translate/candidates"] or nil
  if shape_mode == "glyph" and type(shape_items) == "table" and #shape_items > 0 then
    clear_cache(st)
    return out
  end
  if not sp_active and is_v_calc_input(input_raw) then
    clear_cache(st)
    return out
  end

  -- 4. Track paging for direct key-mode digit selection (clamped to valid page bounds)
  -- 4. Track paging for direct key-mode digit selection (clamped to valid page bounds).
  --    Note: Home/End during active composition move the preedit cursor (`paging_blocked`), not pages!
  local paging_blocked = ws["plugin/pime-pinyin-parse/paging_blocked"] == true
  local is_paging = false
  if ev_type == "key" and #input_raw > 0 and not paging_blocked then
    local last_p = 0
    if st.cache_ranked and #st.cache_ranked > 0 then
      last_p = math.max(0, math.floor((#st.cache_ranked - 1) / math.max(1, page_size)))
    end
    if action == "pagedown" or action == "down" then
      if st.page_idx < last_p then st.page_idx = st.page_idx + 1 end
      is_paging = true
    elseif action == "pageup" or action == "up" then
      if st.page_idx > 0 then st.page_idx = st.page_idx - 1 end
      is_paging = true
    end
  end
  -- 5. Active Composition: V4 Standalone End-to-End Streaming Neural + Lexicon Decoder
  if #locked == 0 then
    reset_partial_segs(st)
  elseif #locked > (st.prev_locked_len or 0) and #locked_raw > (st.prev_locked_raw_len or 0) then
    local seg_w = locked:sub((st.prev_locked_len or 0) + 1)
    local seg_k = locked_raw:sub((st.prev_locked_raw_len or 0) + 1)
    if #seg_w > 0 and #seg_k > 0 then
      st.partial_segs[#st.partial_segs + 1] = { keys = seg_k, text = seg_w }
    end
    st.prev_locked_len = #locked
    st.prev_locked_raw_len = #locked_raw
  elseif #locked < (st.prev_locked_len or 0) or #locked_raw < (st.prev_locked_raw_len or 0) then
    reset_partial_segs(st)
    st.prev_locked_len = #locked
    st.prev_locked_raw_len = #locked_raw
  end

  if is_v4_backend and (#input_raw > 0 or #locked > 0) then
    st.idle_preds = nil
    if cfg.enable_personalization and pime.store then
      local cur_ver = pime.store.get("usr_ver") or ""
      if cur_ver ~= last_usr_ver then
        sync_store_user_dict(true)
        for _, sst in pairs(sessions) do clear_cache(sst) end
      end
    end

    local commit_slot = nil
    if ev_type == "key" and action == "space" then
      if type(ev.selected_index) == "number" and ev.selected_index >= 0 then
        commit_slot = math.floor(ev.selected_index) + 1
      else
        commit_slot = st.page_idx * page_size + 1
      end
    elseif ev_type == "key" and action == "digit" then
      local d_val = ws["plugin/pime-keymap-default/digit"]
      local d = (d_val ~= nil) and tonumber((d_val)) or nil
      if d and d >= 1 and d <= 9 then
        commit_slot = st.page_idx * page_size + d
      end
    elseif ev_type == "candidate" and type(ev.index) == "number" then
      commit_slot = ev.index + 1
    end

    -- Include any partial-selected `locked` Chinese prefix in left neural context!
    local eff_before = (#locked > 0) and (before .. locked) or before
    local opts = compute_opt_flags()
    local ranked = nil
    local seg_preedit = nil
    -- Screen-to-commit WYSIWYG lock: Space/digit/click selection and paging MUST always operate on
    -- the exact candidate list already rendered on screen, even if rolling TTL expired or context shifted.
    if st.cache_ranked and st.cache_raw == input_raw and ev_type ~= "partial_select" and
       ((commit_slot ~= nil or is_paging) or
        (ev_type == "key" and st.cache_before == eff_before and st.cache_after == after and
         st.cache_dom == dom and st.cache_opts == opts)) then
      ranked = st.cache_ranked
      seg_preedit = st.cache_preedit
    end

    if not ranked and #input_raw > 0 then
      local base_list, v4_pre = decode_v4_candidates(input_raw, eff_before, after, dom, opts, sp_pending and sp_base or nil)
      local special_items = ws["plugin/pime-special-candidates/candidates"]
      local shortcut_items = ws["plugin/pime-shortcuts/candidates"]
      ranked = merge_auxiliary_candidates(base_list or {}, input_raw, shape_mode, shape_items, special_items, shortcut_items, sp_active and typed_raw or nil)
      seg_preedit = v4_pre or input_raw
      -- Keep u-mode radical decomposition codes ("umumu" -> 林(拆字)) compact without "'"
      if (shape_mode == "shape" or shape_mode == "u") and ranked and ranked[1] and
         (ranked[1].comment == "拆字" or ranked[1].comment == "笔画") then
        seg_preedit = input_raw
      end
      if not is_paging and commit_slot == nil then
        st.page_idx = 0
      end
      if ranked and #ranked > 0 then
        st.cache_raw = input_raw
        st.cache_before = eff_before
        st.cache_after = after
        st.cache_dom = dom
        st.cache_opts = opts
        st.cache_ranked = ranked
        st.cache_preedit = seg_preedit
      else
        clear_cache(st)
      end
    end

    if ranked and #ranked > 0 then
      out.workspace = { candidates = ranked }
    end
    local want_seg_preedit = (ws["plugin/pime-pinyin-parse/segment_preedit"] == true)
    if want_seg_preedit and commit_slot == nil and #input_raw > 0 and
       not (ev_type == "key" and (action == "enter" or action == "escape" or action == "shift")) and
       type(seg_preedit) == "string" and #seg_preedit > 0 then
      local cur_val = ws["plugin/pime-pinyin-parse/cursor"]
      local raw_cur = (cur_val ~= nil) and tonumber((cur_val)) or #input_raw
      local disp_cur = #locked + map_raw_cursor_to_preedit(input_raw, seg_preedit, raw_cur)
      out.commands = {
        {
          type = "set_composition",
          text = locked .. seg_preedit,
          cursor = disp_cur,
        },
      }
    end
    if commit_slot ~= nil and ranked then
      if commit_slot > #ranked then commit_slot = 1 end
      local picked = ranked[commit_slot]
      -- On punctuation precommit, pime-candidates-format falls back to slot #1 if the highlighted item is partial
      if ev.precommit == true and type(picked) == "table" and (tonumber(picked.consumed) or #input_raw) < #input_raw and ranked[1] then
        picked = ranked[1]
      end
      -- Observe ONLY full final commits (never partial-selection locks, which pime-core replays as `partial_select`!)
      if type(picked) == "table" and type(picked.text) == "string" and #picked.text > 0 then
        local p_cons = tonumber(picked.consumed) or #input_raw
        if p_cons >= #input_raw or #input_raw == 0 or ev.precommit == true then
          local full_word = (#locked > 0) and (locked .. picked.text) or picked.text
          local full_keys = (#locked_raw > 0) and (locked_raw .. input_raw) or input_raw
          if #locked > 0 and st.partial_segs and #st.partial_segs > 0 then
            local any_learned = false
            local cur_b = before
            for i = 1, #st.partial_segs do
              local sg = st.partial_segs[i]
              local nc = count_utf8_chars(sg.text)
              if nc >= 2 and nc <= 6 then
                if observe_commit(st, sg.keys, sg.text, cur_b, after, dom, false, true) then
                  any_learned = true
                end
              else
                st.last_word = sg.text
              end
              cur_b = cur_b .. sg.text
            end
            if #input_raw > 0 then
              local tail_nc = count_utf8_chars(picked.text)
              if tail_nc >= 2 and tail_nc <= 6 then
                if observe_commit(st, input_raw, picked.text, cur_b, after, dom, picked.is_typo, true) then
                  any_learned = true
                end
              end
            end
            if count_utf8_chars(full_word) <= 4 then
              if observe_commit(st, full_keys, full_word, before, after, dom, picked.is_typo, true) then
                any_learned = true
              end
            else
              st.last_word = full_word
            end
            if any_learned then flush_profile() end
          else
            observe_commit(st, full_keys, full_word, before, after, dom, picked.is_typo, false)
          end
          local base = (#before > 0) and before or ""
          set_rolling(sid, base .. full_word, now)
          clear_cache(st)
          reset_partial_segs(st)
        end
      end
    elseif ev_type == "key" and (action == "enter" or action == "shift") then
      clear_cache(st)
      reset_partial_segs(st)
      clear_rolling(sid)
    end
    return out
  end

  -- 6. Idle surrounding update -> arbitrary-position Cursor FIM / next-word association
  if cfg.predict_enabled and #input_raw == 0 and #locked == 0 and ev_type == "surrounding" then
    if #before == 0 and #after == 0 then
      st.idle_preds = nil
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
        st.idle_preds = items
        out.workspace = { candidates = items, ghost = res.ghost or "" }
        out.commands = { { type = "show_candidates", items = cmd_items } }
      else
        st.idle_preds = nil
      end
    else
      st.idle_preds = nil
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
