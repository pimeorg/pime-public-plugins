-- pime-neural-context: neural context reranking, Cursor FIM disambiguation,
-- and isolated per-user dynamic personalization backed by `pime_ml_ime` (`ime@1`).
--
-- Pipeline placement: right after `pime-english-translate`, before `pime-candidates-format`.
--
-- Design guarantees:
--   1. Cold-start fast path: when there is no surrounding context (neither host
--      surrounding nor recent same-session commit history), pass through in O(1)
--      without touching upstream candidates.
--   2. Resilient session rolling context fallback: hosts without a readable TSF
--      document buffer (e.g. WindowsTerminal, ConPTY, Electron, games) often
--      report empty `surrounding_before` or only the single latest word. A
--      per-session 15s time-bounded rolling commit tail preserves recent
--      committed context seamlessly and clears on focus switch, Enter, caret
--      navigation, Backspace undo, or sentence-ending punctuation.
--   3. Full-coverage group only: reranks only candidates sharing the leading
--      candidate's `consumed` length (plus up to 4 English/ASCII candidates
--      appended by `pime-english-translate`), never pulling 1-char prefixes
--      ahead of full-reading matches.
--   4. Exact screen-to-commit consistency: caches the last reranked candidate
--      array for `(raw, before, after)` so Space / 1..9 / click selection
--      re-emits the identical order in 0 ms AND observes the chosen word into
--      this user's isolated 3-layer profile (L1A lexicon + L1B bigram & CN-EN
--      spacing preference + L2 64-dim INT8 episodic kNN-LM).
--   5. Instant Backspace undo & per-user persistence (`IMEP0001` in `pime.store`).

local cfg = {
  enabled = true,
  model_id = "ime-pro-q4",
  enable_fim = true,
  enable_personalization = true,
  rerank_top_n = 12,
  alpha_lm_pct = 100,
  alpha_base_pct = 35,
  length_penalty_pct = 45,
  predict_enabled = false,
}

local ROLLING_TTL_MS = 15000
local ROLLING_MAX_BYTES = 160
local ROLLING_MAX_SESSIONS = 32

local session_id = nil
local has_user_data = false
local can_undo = false
local last_word = ""
local commit_count = 0
local page_size = 5
local page_idx = 0

-- Per-session time-bounded rolling commit buffer for hosts whose TSF surrounding
-- read returns empty (WindowsTerminal, ConPTY, games, Electron) or truncates.
local rolling = {}
local rolling_count = 0

-- Screen cache for the active composition frame
local cache_raw = ""
local cache_before = ""
local cache_after = ""
local cache_dom = "im"
local cache_ranked = nil
local cache_first_text = ""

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

-- Trim multi-line / multi-sentence left context to the current clause/line so
-- words committed on a previous line (e.g. "双方达成共识\n数学题的") do not
-- trigger Transformer copy-head interference on the new line.
local function trim_current_sentence(s)
  if type(s) ~= "string" or #s == 0 then return "" end
  -- A trailing newline means the caret is on a brand-new empty line
  if s:match("[\r\n]%s*$") then return "" end
  -- 1. Prefer tail after the last newline (\n or \r) when non-empty
  local nl = s:match(".*[\r\n]()")
  if nl and nl <= #s then
    local tail = s:sub(nl):gsub("^%s+", "")
    if #tail > 0 then s = tail end
  end
  -- 2. Trim after the last sentence-ending punctuation (。！？) when >= 3 bytes follow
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
  if type(ctx) ~= "table" then return "im" end
  local ft = ctx.field_type
  if ft == 6 then return "search" end
  local app = tostring(ctx.app_id or ""):lower()
  if app:find("code") or app:find("idea") or app:find("terminal") or
     app:find("wt") or app:find("cursor") or app:find("vim") or
     app:find("powershell") or app:find("cmd") then
    return "code"
  end
  if app:find("word") or app:find("wps") or app:find("notion") or
     app:find("obsidian") or app:find("docs") or app:find("notepad") then
    return "doc"
  end
  if app:find("chrome") or app:find("edge") or app:find("firefox") then
    return "search"
  end
  return "im"
end

local function flush_profile()
  if not session_id or not cfg.enable_personalization then return end
  local res = pime.ml.run(session_id, { op = "profile_export" })
  if type(res) == "table" and type(res.profile) == "string" and #res.profile >= 32 then
    pime.store.set("ime_profile_v1", res.profile)
    pime.store.flush()
  end
end

local function clear_cache()
  cache_raw = ""
  cache_before = ""
  cache_after = ""
  cache_ranked = nil
  cache_first_text = ""
  page_idx = 0
end

local function pick_upstream_candidates()
  -- Do not interfere with u-mode shape picker or explicit shortcut triggers
  local shape = pime.workspace.get("plugin/pime-shape-translate/candidates")
  if type(shape) == "table" and #shape > 0 then return nil end
  local shortcuts = pime.workspace.get("plugin/pime-shortcuts/candidates")
  if type(shortcuts) == "table" and #shortcuts > 0 then return nil end

  local sources = {
    "plugin/pime-english-translate/candidates",
    "plugin/pime-hans-hant/candidates",
    "plugin/pime-special-candidates/candidates",
    "plugin/pime-pinyin-rank/candidates",
    "plugin/pime-pinyin-translate/candidates",
  }
  for i = 1, #sources do
    local c = pime.workspace.get(sources[i])
    if type(c) == "table" and #c > 0 then
      return c
    end
  end
  return nil
end

local function observe_commit(word, before, after, dom)
  if not session_id or not cfg.enable_personalization then return end
  if type(word) ~= "string" or #word == 0 then return end
  local res = pime.ml.run(session_id, {
    op = "observe",
    before = before or "",
    after = after or "",
    committed = word,
    prev_word = last_word,
    domain = dom or "im",
  })
  if type(res) == "table" then
    local lc = tonumber(res.lexicon_count) or 0
    local kc = tonumber(res.knn_count) or 0
    has_user_data = (lc > 0 or kc > 0)
  else
    has_user_data = true
  end
  last_word = word
  can_undo = true
  commit_count = commit_count + 1
  if commit_count % 4 == 0 then
    flush_profile()
  end
end

local init_attempted = false

local function ensure_session()
  if session_id or init_attempted then return session_id ~= nil end
  if not cfg.enabled or not pime.ml then return false end
  init_attempted = true
  session_id = pime.ml.load(cfg.model_id)
  if not session_id and cfg.model_id ~= "ime-nano-q4" then
    session_id = pime.ml.load("ime-nano-q4")
  end
  if session_id and cfg.enable_personalization then
    local saved = pime.store.get("ime_profile_v1")
    if type(saved) == "string" and #saved >= 32 then
      local imp = pime.ml.run(session_id, { op = "profile_import", profile = saved })
      if type(imp) == "table" and imp.ok then
        local st = pime.ml.run(session_id, { op = "profile_export" })
        if type(st) == "table" then
          local lc = tonumber(st.lexicon_count) or 0
          local kc = tonumber(st.knn_count) or 0
          has_user_data = (lc > 0 or kc > 0)
        end
      end
    end
  end
  return session_id ~= nil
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
    return out
  end
  if ev_type == "reset" then
    clear_cache()
    return out
  end

  -- Resolve effective surrounding text: prefer host surrounding when present,
  -- preserve richer same-session rolling prefix if host only kept the latest
  -- single committed word, and fall back to fresh rolling context when host
  -- reports empty surrounding (e.g. WindowsTerminal / ConPTY / Electron).
  local host_before = ctx.surrounding_before or ""
  local host_after = (cfg.enable_fim and ctx.surrounding_after) or ""
  if ev_type == "surrounding" then
    host_before = ev.before or host_before
    host_after = (cfg.enable_fim and (ev.after or host_after)) or ""
    -- One-shot line/caret boundary sent by pure TSF on idle Enter/navigation
    if host_before == "\n" or host_before:match("[\r\n]%s*$") then
      clear_cache()
      clear_rolling(sid)
      return out
    end
  elseif host_before == "\n" or host_before:match("[\r\n]%s*$") then
    -- Stale "\n" boundary still in ctx.surrounding_before after Enter:
    -- treat as empty host context so same-line rolling commits accumulate.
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

  local action = pime.workspace.get("plugin/pime-keymap-default/action") or ""
  local raw = pime.workspace.get("plugin/pime-pinyin-parse/raw") or ""
  local locked = pime.workspace.get("plugin/pime-pinyin-parse/locked") or ""

  -- 1. Escape cancels composition (and clears rolling if idle)
  if ev_type == "key" and action == "escape" then
    clear_cache()
    if #raw == 0 and #locked == 0 then
      clear_rolling(sid)
    end
    return out
  end

  -- 2. Idle keys (no active composition): Backspace undo, Enter/nav clear, punctuation
  if ev_type == "key" and #raw == 0 and #locked == 0 then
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

  -- 3. Track paging so digit selection on page > 0 maps to the right candidate
  local is_paging = false
  if ev_type == "key" and #raw > 0 then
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

  -- 4. Skip v-mode calculator expressions
  local first_byte = raw:byte(1)
  if first_byte == 118 or first_byte == 86 then -- 'v' or 'V'
    clear_cache()
    return out
  end

  -- 5. Active candidate reranking (with screen cache + commit observation)
  local cands = pick_upstream_candidates()
  if type(cands) == "table" and #cands > 0 and (#raw > 0 or #locked > 0) then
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

    local ranked = nil
    local first_text = (cands[1] and cands[1].text) or ""

    -- Reuse cached screen order on paging or commit keystrokes for exact consistency & 0 ms latency
    if cache_ranked and cache_raw == raw and cache_before == before and
       cache_after == after and cache_first_text == first_text and
       (commit_slot ~= nil or is_paging or #cands == #cache_ranked) then
      ranked = cache_ranked
    else
      -- Skip reranking for typo corrections, explicit apostrophe/capitalized raw,
      -- or exact literal ASCII top-1 (e.g. "hello", "python").
      local corrected_raw = pime.workspace.get("plugin/pime-pinyin-translate/corrected_raw") or ""
      local is_typo_fix = (#corrected_raw > 0) or (cands[1] and cands[1].comment == "纠错")
      local has_explicit_raw = (raw:find("'", 1, true) ~= nil) or (raw:find("[A-Z]") ~= nil)
      local is_exact_ascii_top1 = (cands[1] and cands[1].text == raw)
      local need_rerank = (#cands > 1) and (not is_typo_fix) and
                          (not has_explicit_raw) and (not is_exact_ascii_top1) and
                          ((#before > 0) or (#after > 0))
      if need_rerank then
        -- Select the leading full-coverage group (up to rerank_top_n) PLUS up to
        -- 4 mixed English/ASCII candidates appended after Chinese Jianpin items by
        -- pime-english-translate (e.g. "bug" sits at slot #17 behind 16 Jianpin words).
        local c0 = tonumber(cands[1].consumed) or 0
        local picked_idx = {}
        local picked_set = {}
        for i = 1, math.min(#cands, cfg.rerank_top_n) do
          local ci = tonumber(cands[i].consumed) or 0
          if ci == c0 then
            picked_idx[#picked_idx + 1] = i
            picked_set[i] = true
          else
            break
          end
        end
        local en_added = 0
        local scan_cap = math.min(#cands, 32)
        for i = #picked_idx + 1, scan_cap do
          if en_added >= 4 then break end
          local t = cands[i] and cands[i].text or ""
          if #t > 0 and t:match("^[A-Za-z][A-Za-z0-9_%-%.]*$") then
            picked_idx[#picked_idx + 1] = i
            picked_set[i] = true
            en_added = en_added + 1
          end
        end

        local group_n = #picked_idx
        if group_n > 1 then
          -- Prefer un-boosted dictionary scores from pime-pinyin-translate so
          -- pime-pinyin-rank's last-pick recency spike does not override neural
          -- context disambiguation when switching contexts back-to-back.
          local trans_scores = nil
          local trans_max = 0
          local raw_trans = pime.workspace.get("plugin/pime-pinyin-translate/candidates")
          if type(raw_trans) == "table" and #raw_trans > 0 then
            trans_scores = {}
            for i = 1, #raw_trans do
              local ti = raw_trans[i]
              if type(ti) == "table" and type(ti.text) == "string" then
                local sc = tonumber(ti.score) or 0
                if not trans_scores[ti.text] or sc > trans_scores[ti.text] then
                  trans_scores[ti.text] = sc
                end
                if sc > trans_max then trans_max = sc end
              end
            end
          end

          local texts, base_scores = {}, {}
          for i = 1, group_n do
            local item = cands[picked_idx[i]]
            local t = item.text or ""
            texts[i] = t
            local bs = tonumber(item.score) or 0
            if trans_scores then
              if trans_scores[t] ~= nil then
                bs = trans_scores[t]
              elseif trans_max > 0 and bs > trans_max then
                bs = trans_max
              end
            end
            base_scores[i] = bs
          end
          local res = pime.ml.run(session_id, {
            op = "score",
            before = before,
            after = after,
            domain = dom,
            candidates = texts,
            base_scores = base_scores,
            alpha_lm = cfg.alpha_lm_pct / 100.0,
            alpha_base = cfg.alpha_base_pct / 100.0,
            length_penalty = cfg.length_penalty_pct / 100.0,
            use_user = cfg.enable_personalization and 1 or 0,
          })
          if type(res) == "table" and type(res.order) == "table" and #res.order == group_n then
            ranked = {}
            for i = 1, group_n do
              local orig_i = picked_idx[res.order[i] + 1]
              if orig_i and cands[orig_i] then ranked[#ranked + 1] = cands[orig_i] end
            end
            for i = 1, #cands do
              if not picked_set[i] then ranked[#ranked + 1] = cands[i] end
            end
          end
        end
      end

      if not is_paging and commit_slot == nil then
        page_idx = 0
      end
      if ranked then
        cache_raw = raw
        cache_before = before
        cache_after = after
        cache_dom = dom
        cache_first_text = first_text
        cache_ranked = ranked
      else
        clear_cache()
      end
    end

    if ranked then
      pime.workspace.set("candidates", ranked)
    end

    -- Observe selected full candidate into this user's dynamic profile & rolling context
    if commit_slot ~= nil then
      local list = ranked or cands
      local picked = list[commit_slot]
      if type(picked) == "table" and type(picked.text) == "string" and #picked.text > 0 then
        local picked_consumed = tonumber(picked.consumed) or 0
        local is_partial = (picked_consumed > 0 and #raw > 0 and picked_consumed < #raw)
        if not is_partial then
          local full_word = (#locked > 0) and (locked .. picked.text) or picked.text
          observe_commit(full_word, before, after, dom)
          local base = (#before > 0) and before or ""
          set_rolling(sid, base .. full_word, now)
        end
      end
      clear_cache()
    elseif ev_type == "key" and action == "enter" then
      -- Enter commits raw code -> reset cache and rolling context
      clear_cache()
      clear_rolling(sid)
    end
    return out
  end

  -- 6. Idle / surrounding update -> optional neural next-word & FIM prediction
  if cfg.predict_enabled and #raw == 0 and #locked == 0 and (#before > 0 or #after > 0) and
     (ev_type == "surrounding" or ev_type == "key") then
    local res = pime.ml.run(session_id, {
      op = "predict",
      before = before,
      after = after,
      domain = dom,
      prev_word = last_word,
      top_k = 5,
      ghost_tokens = 4,
      use_user = cfg.enable_personalization and 1 or 0,
    })
    if type(res) == "table" and type(res.items) == "table" and #res.items > 0 then
      local items = {}
      for i = 1, #res.items do
        items[i] = {
          text = res.items[i].text or "",
          comment = res.items[i].source or "neural",
          score = math.floor((tonumber(res.items[i].score) or 0) * 10000),
        }
      end
      pime.workspace.set("candidates", items)
      pime.workspace.set("ghost", res.ghost or "")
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
