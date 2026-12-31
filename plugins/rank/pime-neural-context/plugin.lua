-- pime-neural-context 2.4.6: V5 Apex-MoE-50M End-to-End Streaming Neural + PDI1 Lexicon IME Engine
--
-- Primary standalone decoder on the streamlined PIME desktop pinyin & shuangpin chains:
--   - Zero hardcoded session/cache/length limits: dynamic TTL-swept sessions & unbounded clause cache
--   - Real 4-way domain routing (<APP_CODE>, <APP_DOC>, <APP_SEARCH>, <APP_IM>) from host context
--   - Dual-context KV isolation (`role = "main"` vs `role = "focus"`) + cached base sentence reuse
--     so mid-sentence Left/Right cursor navigation runs in O(1) without wiping main sentence KV
--   - Bidirectional Cursor FIM disambiguation (passes right-side `after` context in focus & idle modes)
--   - Qingjian strict candidate tiering (`整句 > 词 > 单字`), Page-1 anti-flooding, circled numbers,
--     case-only English deduplication, common Mandarin misreading tolerance, and post-digit unit boost
--   - Three-layer personalization closed loop: unlimited whole-sentence word-span learning,
--     Qingjian Skip Decay, personal typo memory, <raw> Enter/Shift learning, candidate pin/demote/delete,
--     and deferred idle/focus-out profile persistence (zero per-commit AES-GCM disk stalls)

local cfg = {
  enabled = true,
  model_id = "ime-v5-apex-moe50m",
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

local CIRCLED_NUMBERS = {
  ["一"] = "①", ["二"] = "②", ["三"] = "③", ["四"] = "④", ["五"] = "⑤",
  ["六"] = "⑥", ["七"] = "⑦", ["八"] = "⑧", ["九"] = "⑨", ["十"] = "⑩",
}

-- Common Mandarin misreading tolerance table (Qingjian-inspired phonetic guide)
local MISREADINGS = {
  fazhi        = { { text = "阈值", note = "正音 yù zhí" } },
  faxiao       = { { text = "发酵", note = "正音 fā jiào" } },
  jiaose       = { { text = "角色", note = "正音 jué sè" } },
  milu         = { { text = "秘鲁", note = "正音 bì lǔ" } },
  hongpei      = { { text = "烘焙", note = "正音 hōng bèi" } },
  quezuo       = { { text = "确凿", note = "正音 què záo" } },
  tengman      = { { text = "藤蔓", note = "正音 téng wàn" } },
  xunmazhen    = { { text = "荨麻疹", note = "正音 qián má zhěn" } },
  xinxinxuezi  = { { text = "莘莘学子", note = "正音 shēn shēn" } },
  moban        = { { text = "模板", note = "正音 mú bǎn" } },
  shuifu       = { { text = "说服", note = "正音 shuō fú" } },
  aiban        = { { text = "呆板", note = "正音 dāi bǎn" } },
  gonggei      = { { text = "供给", note = "正音 gōng jǐ" } },
  bojing       = { { text = "脖颈", note = "正音 bó gěng" } },
  zhaolu       = { { text = "着陆", note = "正音 zhuó lù" } },
  annai        = { { text = "按捺", note = "正音 àn nà" } },
  puguang      = { { text = "曝光", note = "正音 bào guāng" } },
  zhire        = { { text = "炽热", note = "正音 chì rè" } },
  chuangshang  = { { text = "创伤", note = "正音 chuāng shāng" } },
  xiezhi       = { { text = "血脂", note = "正音 xuè zhī" } },
  jishou       = { { text = "棘手", note = "正音 jí shǒu" } },
  cuchao       = { { text = "粗糙", note = "正音 cū cāo" } },
  qianshou     = { { text = "纤手", note = "正音 xiān shǒu" } },
}

-- High-frequency measure/date/classifier units boosted right after a trailing digit ("3" + "hao" -> "号")
local DIGIT_FOLLOW_UNITS = {
  hao   = { "号", "毫" },
  ge    = { "个" },
  dian  = { "点" },
  yue   = { "月" },
  ri    = { "日" },
  nian  = { "年" },
  zhou  = { "周" },
  tian  = { "天" },
  sui   = { "岁" },
  lou   = { "楼" },
  ceng  = { "层" },
  dong  = { "栋" },
  shi   = { "室", "时" },
  fen   = { "分", "份" },
  miao  = { "秒" },
  ci    = { "次" },
  kuai  = { "块" },
  yuan  = { "元" },
  wan   = { "万" },
  yi    = { "亿" },
  bei   = { "倍" },
  cheng = { "成" },
  qi    = { "期" },
  ban   = { "班", "版" },
  zhang = { "张", "章" },
  tiao  = { "条" },
  jian  = { "件" },
  wei   = { "位" },
  ming  = { "名" },
  jia   = { "家", "架" },
  tai   = { "台" },
  bu    = { "部", "步" },
  ben   = { "本" },
  ye    = { "页" },
  xing  = { "行", "星" },
  lie   = { "列" },
  lun   = { "轮" },
  jie   = { "届", "节" },
  ji    = { "级", "集", "季" },
  xiang = { "项", "箱" },
  ke    = { "克", "颗", "棵" },
  jin   = { "斤" },
  mi    = { "米" },
  gongli = { "公里" },
  xiaoshi = { "小时" },
  fenzhong = { "分钟" },
  miaozhong = { "秒钟" },
  baifenbi = { "百分比" },
}

local DEDICATED_SPECIAL_CODES = {
  rq = true, sj = true, xq = true, iso = true,
}

local ROLLING_TTL_MS = 30000
local SESSION_IDLE_TTL_MS = 1800000
local PROFILE_FLUSH_INTERVAL_MS = 25000

local session_id = nil
local is_v4_backend = false
local commit_count = 0
local page_size = 5
local profile_dirty = false
local last_flush_ms = 0
local sweep_tick = 0

-- Dynamic session & rolling tables (no hardcoded session count ceiling; swept by idle TTL)
local rolling = {}
local sessions = {}

local function sweep_expired_state(now, active_sid)
  if now <= 0 then return end
  for k, r in pairs(rolling) do
    if k ~= active_sid and type(r) == "table" and r.ts and r.ts > 0 and (now - r.ts) > ROLLING_TTL_MS then
      rolling[k] = nil
    end
  end
  for k, st in pairs(sessions) do
    if k ~= active_sid and type(st) == "table" and st.ts and st.ts > 0 and (now - st.ts) > SESSION_IDLE_TTL_MS then
      sessions[k] = nil
    end
  end
end

local function get_session(sid, now)
  sweep_tick = sweep_tick + 1
  if sweep_tick >= 64 then
    sweep_tick = 0
    sweep_expired_state(now, sid)
  end
  local st = sessions[sid]
  if st then
    st.ts = now
    return st
  end
  st = {
    cache_raw = "",
    cache_cur = "-1",
    cache_before = "",
    cache_after = "",
    cache_dom = "im",
    cache_opts = 0,
    cache_bw = 0,
    cache_base_ranked = nil,
    cache_ranked = nil,
    cache_preedit = "",
    clause_cache = {},
    page_idx = 0,
    can_undo = false,
    last_word = "",
    idle_preds = nil,
    partial_segs = {},
    prev_locked_len = 0,
    prev_locked_raw_len = 0,
    tab_pin_raw = "",
    tab_pin_text = "",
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

local function is_pure_ascii_alpha(s)
  return type(s) == "string" and #s >= 1 and s:match("^[A-Za-z]+$") ~= nil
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

local function drop_first_utf8_chars(s, n_drop)
  if type(s) ~= "string" or #s == 0 or n_drop <= 0 then return s or "" end
  local idx = 1
  local dropped = 0
  while idx <= #s and dropped < n_drop do
    local b = s:byte(idx)
    local step = 1
    if b >= 0xF0 then step = 4
    elseif b >= 0xE0 then step = 3
    elseif b >= 0xC0 then step = 2 end
    idx = idx + step
    dropped = dropped + 1
  end
  if idx > #s then return "" end
  return s:sub(idx)
end

local function trim_tail_utf8(s, max_bytes)
  if type(s) ~= "string" then return "" end
  if not max_bytes or #s <= max_bytes then return s end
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
  if #s > 192 then
    local i = 192
    while i > 1 do
      local b = s:byte(i + 1)
      if not b or b < 0x80 or b >= 0xC0 then break end
      i = i - 1
    end
    s = s:sub(1, i)
  end
  return s
end

local function ends_with_digit_context(before_s)
  if type(before_s) ~= "string" or #before_s == 0 then return false end
  local last_b = before_s:byte(#before_s)
  if last_b >= 48 and last_b <= 57 then return true end
  for _, cn_num in ipairs({ "零", "一", "二", "两", "三", "四", "五", "六", "七", "八", "九", "十", "百", "千", "万", "几" }) do
    if #before_s >= #cn_num and before_s:sub(#before_s - #cn_num + 1) == cn_num then
      return true
    end
  end
  return false
end

local function is_fresh(r, now)
  if type(r) ~= "table" or type(r.text) ~= "string" or #r.text == 0 then
    return false
  end
  if now == 0 or r.ts == 0 then return true end
  return (now - r.ts) <= ROLLING_TTL_MS
end

local function set_rolling(sid, text, now)
  local trimmed = trim_tail_utf8(text, 512)
  if #trimmed == 0 then
    rolling[sid] = nil
    return
  end
  rolling[sid] = { text = trimmed, ts = now }
end

local function clear_rolling(sid)
  rolling[sid] = nil
end

local CODE_APPS = {
  code = true, cursor = true, windsurf = true, zed = true, devenv = true,
  clion = true, idea = true, idea64 = true, pycharm = true, pycharm64 = true,
  goland = true, goland64 = true, webstorm = true, webstorm64 = true,
  rustrover = true, rustrover64 = true, rider = true, rider64 = true,
  phpstorm = true, phpstorm64 = true, studio64 = true, androidstudio = true,
  nvim = true, vim = true, gvim = true, neovide = true, sublime_text = true,
  ["notepad++"] = true, xcode = true,
  ida = true, ida64 = true, x64dbg = true, x32dbg = true, windbg = true,
  ghidra = true, dbeaver = true, navicat = true, datagrip = true, datagrip64 = true,
}

local TERM_APPS = {
  windowsterminal = true, wt = true, powershell = true, pwsh = true,
  cmd = true, bash = true, sh = true, mintty = true,
  alacritty = true, wezterm = true, ["wezterm-gui"] = true, kitty = true,
  putty = true, xshell = true, mobaxterm = true, tabby = true, warp = true,
  iterm2 = true, terminal = true, ["git-bash"] = true,
}

local IM_APPS = {
  wechat = true, weixin = true, wechatappex = true, qq = true, tim = true,
  telegram = true, discord = true, slack = true, teams = true, ["ms-teams"] = true,
  feishu = true, lark = true, dingtalk = true, aliwangwang = true,
  whatsapp = true, signal = true, line = true, skype = true,
  element = true, mattermost = true, zoom = true, kook = true,
}

local DOC_APPS = {
  winword = true, wps = true, wpp = true, et = true, excel = true,
  powerpnt = true, onenote = true, obsidian = true, typora = true,
  notion = true, logseq = true, joplin = true, evernote = true,
  yuque = true, acrobat = true, foxitreader = true, foxitpdfeditor = true,
  outlook = true, olk = true, thunderbird = true,
  scrivener = true, texstudio = true, zotero = true,
}

local BROWSER_APPS = {
  chrome = true, msedge = true, firefox = true, brave = true,
  arc = true, safari = true, vivaldi = true, opera = true, iexplore = true,
}

local function normalize_app_stem(app_raw)
  if type(app_raw) ~= "string" or #app_raw == 0 then return "" end
  local s = app_raw:lower():gsub("\\", "/")
  local base = s:match("([^/]+)$") or s
  base = base:gsub("%.exe$", ""):gsub("%.app$", "")
  return base
end

-- Real 4-way domain router matching V5's trained <APP_CODE>, <APP_DOC>, <APP_SEARCH>, <APP_IM> tokens
local function detect_domain(ctx, before_s)
  if type(ctx) == "table" then
    local explicit = ctx.domain
    if explicit == "code" or explicit == "doc" or explicit == "search" or explicit == "im" then
      return explicit
    end
    local ft = tonumber(ctx.field_type)
    if ft == 4 or ft == 6 then
      return "search"
    elseif ft == 3 then
      return "doc"
    end
    local scope = tostring(ctx.input_scope or ctx.content_type or ""):lower()
    if scope:find("search", 1, true) or scope:find("url", 1, true) then
      return "search"
    end
    if scope:find("code", 1, true) or scope:find("file", 1, true) or scope:find("path", 1, true) then
      return "code"
    end
    if scope:find("chat", 1, true) then
      return "im"
    end

    local stem = normalize_app_stem(ctx.app_id or ctx.app or ctx.process or ctx.bundle_id or "")
    if #stem > 0 then
      if CODE_APPS[stem] or stem:find("jetbrains", 1, true) or stem:find("vscode", 1, true) then
        return "code"
      end
      if TERM_APPS[stem] or stem:find("terminal", 1, true) or stem:find("console", 1, true) then
        if type(before_s) == "string" and #before_s > 0 and
           (before_s:find("`", 1, true) or before_s:find("::", 1, true) or
            before_s:find("->", 1, true) or before_s:find("=>", 1, true) or
            before_s:find("--", 1, true) or before_s:find("./", 1, true) or
            before_s:find("()", 1, true) or before_s:find("{}", 1, true) or
            before_s:match("[A-Za-z0-9_]+%.[A-Za-z0-9_]+")) then
          return "code"
        end
        return "im"
      end
      if IM_APPS[stem] then
        return "im"
      end
      if DOC_APPS[stem] then
        return "doc"
      end
      if BROWSER_APPS[stem] then
        local title = tostring(ctx.window_title or ""):lower()
        if title:find("search", 1, true) or title:find("搜索", 1, true) or
           title:find("google", 1, true) or title:find("bing", 1, true) or
           title:find("baidu", 1, true) or title:find("百度", 1, true) then
          return "search"
        end
        if title:find("github", 1, true) or title:find("gitlab", 1, true) or
           title:find("colab", 1, true) or title:find("jupyter", 1, true) then
          return "code"
        end
        if title:find("discord", 1, true) or title:find("slack", 1, true) or
           title:find("telegram", 1, true) or title:find("微信", 1, true) or
           title:find("飞书", 1, true) then
          return "im"
        end
        return "doc"
      end
    end
  end

  -- Context cue fallback when host process metadata is absent (e.g. CLI or custom host)
  if type(before_s) == "string" and #before_s > 0 then
    if before_s:find("`", 1, true) or before_s:find("::", 1, true) or
       before_s:find("->", 1, true) or before_s:find("=>", 1, true) or
       before_s:find("()", 1, true) or before_s:find("{}", 1, true) or
       before_s:match("[A-Za-z0-9_]+%.[A-Za-z0-9_]+") then
      return "code"
    end
  end
  return "im"
end

local function clear_cache(st)
  if not st then return end
  st.cache_raw = ""
  st.cache_cur = "-1"
  st.cache_before = ""
  st.cache_after = ""
  st.cache_bw = 0
  st.cache_base_ranked = nil
  st.cache_ranked = nil
  st.cache_preedit = ""
  st.page_idx = 0
  st.tab_pin_raw = ""
  st.tab_pin_text = ""
end

local function clear_clause_cache(st)
  if not st then return end
  st.clause_cache = {}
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
  if ri <= #raw_s and si <= #seg_s and raw_s:byte(ri) ~= 39 and seg_s:byte(si) == 39 then
    si = si + 1
  end
  return si - 1
end

local function flush_profile(force, now, flush_disk)
  if not profile_dirty and not force then return end
  if not session_id or not cfg.enable_personalization then return end
  local res = pime.ml.run(session_id, { op = "profile_export" })
  if type(res) == "table" and type(res.profile) == "string" and #res.profile >= 16 then
    pime.store.set("ime_profile_v1", res.profile)
    if flush_disk ~= false then
      pime.store.flush()
    end
    profile_dirty = false
    last_flush_ms = now or now_ms()
  end
end

local function maybe_idle_flush(now)
  if not profile_dirty then return end
  if commit_count >= 4 and (commit_count % 4 == 0) then
    flush_profile(false, now, false)
  elseif now > 0 and last_flush_ms > 0 and (now - last_flush_ms) >= PROFILE_FLUSH_INTERVAL_MS then
    flush_profile(false, now, false)
  end
end

local last_usr_ver = nil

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
        local raw_v = tostring(v or "1")
        local freq = tonumber(raw_v:match("^([%-]?%d+)")) or 1
        local boost = 1.8
        if raw_v:find("pin", 1, true) then
          boost = 4.5
        elseif raw_v:find("demote", 1, true) or freq < 0 then
          boost = -2.5
          freq = 1
        end
        entries[#entries + 1] = { keys = code, text = word, boost = boost, freq = freq }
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

-- Three-layer personalization closed loop:
--   1. Arbitrary-length whole-sentence commits (segmented dynamically into word spans & bigrams in C11)
--   2. Qingjian Skip Decay (`skipped_top` dampens false top-1 user favorites when user picks slot >= 2)
--   3. Personal typo memory (`is_typo = 1`) and <raw> Enter/Shift English preference (`is_raw = 1`)
local function observe_commit(st, keys_str, word, before, after, dom, is_typo, is_raw, skipped_top)
  if not session_id or not cfg.enable_personalization then return false end
  if type(word) ~= "string" or #word == 0 then return false end
  local clean_k = (keys_str or ""):gsub("[^A-Za-z0-9]", "")
  local prev_w = st and st.last_word or ""
  local learned = false
  if #clean_k >= 1 then
    pime.ml.run(session_id, {
      op = "observe",
      keys = keys_str or "",
      before = before or "",
      after = after or "",
      committed = word,
      prev_word = prev_w,
      domain = dom or "im",
      is_typo = is_typo and 1 or 0,
      is_raw = is_raw and 1 or 0,
      skipped_top = skipped_top or "",
    })
    if st then st.can_undo = true end
    commit_count = commit_count + 1
    profile_dirty = true
    if last_flush_ms == 0 then last_flush_ms = now_ms() end
    maybe_idle_flush(now_ms())
    learned = true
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
  if not session_id and cfg.model_id ~= "ime-v5-apex-moe50m" then
    session_id = pime.ml.load("ime-v5-apex-moe50m")
  end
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
  if shuangpin_base and shuangpin_base >= 0 and c < full_len then
    if shuangpin_base == 0 or c > shuangpin_base then
      c = full_len
    end
  end
  return c
end

-- Qingjian-inspired strict candidate tiering (`整句 > 词 > 单字`), Page-1 anti-flooding,
-- case-only English deduplication, common misreading injection, post-digit unit boost,
-- and first-page single-character guarantee (`keep_single_char_on_first_page`).
local function tier_and_enrich_candidates(list, input_raw, eff_before)
  if type(list) ~= "table" then return {} end
  local full_len = #input_raw
  local low_key = input_raw:lower():gsub("'", "")

  -- 0a. Post-digit unit boost ("3" + "hao" -> "号" at #1)
  if ends_with_digit_context(eff_before) then
    local units = DIGIT_FOLLOW_UNITS[low_key]
    if units then
      local boosted = {}
      local used = {}
      for _, u in ipairs(units) do
        for i = 1, #list do
          if list[i].text == u and not used[u] then
            used[u] = true
            local copy = {}
            for k, v in pairs(list[i]) do copy[k] = v end
            copy.score = 10500
            boosted[#boosted + 1] = copy
            break
          end
        end
        if not used[u] then
          used[u] = true
          boosted[#boosted + 1] = {
            text = u,
            consumed = full_len,
            score = 10400,
            comment = "",
          }
        end
      end
      for i = 1, #list do
        if not used[list[i].text] then
          boosted[#boosted + 1] = list[i]
        end
      end
      list = boosted
    end
  end

  -- 0b. Common Mandarin misreading tolerance ("fazhi" -> "阈值 (正音 yù zhí)")
  local mis = MISREADINGS[low_key]
  if mis then
    local has_text = {}
    for i = 1, #list do has_text[list[i].text] = i end
    for m = #mis, 1, -1 do
      local entry = mis[m]
      local existing_idx = has_text[entry.text]
      if existing_idx then
        if (list[existing_idx].comment or "") == "" then
          list[existing_idx].comment = entry.note
        end
      else
        local ins_pos = math.min(#list + 1, 2)
        table.insert(list, ins_pos, {
          text = entry.text,
          consumed = full_len,
          score = 8600,
          comment = entry.note,
        })
      end
    end
  end

  if #list <= 2 then return list end

  -- 1. Deduplicate case-only English duplicates on primary pages (prefer canonical brand casing first)
  local primary = {}
  local deferred_en_case = {}
  local seen_en_lower = {}
  for i = 1, #list do
    local it = list[i]
    local txt = it.text or ""
    if is_pure_ascii_alpha(txt) then
      local lk = txt:lower()
      if not seen_en_lower[lk] then
        seen_en_lower[lk] = txt
        primary[#primary + 1] = it
      else
        deferred_en_case[#deferred_en_case + 1] = it
      end
    else
      primary[#primary + 1] = it
    end
  end

  -- 2. Partition into strict Qingjian tiers:
  --    Tier A (`full_items`): consumed >= full_len (whole sentences or whole words covering full input)
  --    Tier B (`word_partials`): consumed < full_len and >= 2 UTF-8 chars (prefix words)
  --    Tier C (`char_partials`): consumed < full_len and 1 UTF-8 char (first-syllable single characters)
  local top1 = primary[1]
  if not top1 or top1.is_english then
    for i = 1, #deferred_en_case do primary[#primary + 1] = deferred_en_case[i] end
    return primary
  end

  local full_items = {}
  local word_partials = {}
  local char_partials = {}
  for i = 1, #primary do
    local it = primary[i]
    local cons = tonumber(it.consumed) or full_len
    if cons >= full_len then
      full_items[#full_items + 1] = it
    else
      local nc = count_utf8_chars(it.text)
      if nc >= 2 then
        word_partials[#word_partials + 1] = it
      else
        char_partials[#char_partials + 1] = it
      end
    end
  end

  -- Logical Page-1 tiering size (decoupled from host prefetch window budget like 25)
  local tier_psize = (page_size >= 4 and page_size <= 9) and page_size or 5

  -- Single-syllable input: all Chinese items are full-span single chars; add circled number ①..⑩ at end of Page 1
  if #word_partials == 0 and #char_partials == 0 then
    for i = 1, math.min(tier_psize - 1, #full_items) do
      local sym = CIRCLED_NUMBERS[full_items[i].text]
      if sym then
        local exists = false
        for j = 1, #full_items do
          if full_items[j].text == sym then exists = true; break end
        end
        if not exists then
          local slot = math.min(tier_psize, #full_items + 1)
          table.insert(full_items, slot, {
            text = sym,
            consumed = full_len,
            score = 4200,
            comment = "",
          })
        end
        break
      end
    end
    for i = 1, #deferred_en_case do full_items[#full_items + 1] = deferred_en_case[i] end
    return full_items
  end

  -- Multi-syllable input: enforce `整句 > 词 > 单字` without interleaving, AND guarantee
  -- logical Page 1 (`tier_psize`) avoids whole-sentence flooding and exposes prefix words + a single char!
  local top1_chars = count_utf8_chars(top1.text)
  local is_long_sentence = (top1_chars >= 5)

  local out = {}
  local fi, wi, ci = 1, 1, 1

  if is_long_sentence then
    -- Keep top 3 distinct whole-sentence candidates upfront (matching adaptive multi-row display),
    -- followed by up to 2 top prefix words and 1 single char before remaining whole-sentence candidates
    local lead_sentences = math.min(3, #full_items)
    for _ = 1, lead_sentences do
      out[#out + 1] = full_items[fi]; fi = fi + 1
    end
    local reserve_char = (#char_partials > 0) and 1 or 0
    local word_slots = math.min(2, math.max(1, tier_psize - #out - reserve_char))
    for _ = 1, math.min(word_slots, #word_partials) do
      out[#out + 1] = word_partials[wi]; wi = wi + 1
    end
    if reserve_char > 0 then
      out[#out + 1] = char_partials[ci]; ci = ci + 1
    end
  else
    -- 2..4 syllable word/phrase: keep top full-span homophone words + prefix words on Page 1,
    -- always surfacing at least 1 multi-char prefix word (`word_partials[1]`) ahead of any single char (`char_partials[1]`)!
    local reserve_char = (#char_partials > 0) and 1 or 0
    local page1_word_cap = math.max(1, tier_psize - reserve_char)
    local full_page1_cap = (#word_partials > 0 and page1_word_cap >= 3) and (page1_word_cap - 1) or page1_word_cap
    while fi <= #full_items and #out < full_page1_cap do
      out[#out + 1] = full_items[fi]; fi = fi + 1
    end
    while wi <= #word_partials and #out < page1_word_cap do
      out[#out + 1] = word_partials[wi]; wi = wi + 1
    end
    if reserve_char > 0 then
      out[#out + 1] = char_partials[ci]; ci = ci + 1
    end
  end

  -- Remaining items strictly ordered `整句/整词 -> 前缀词 -> 单字 -> 次级英文大小写`
  while fi <= #full_items do out[#out + 1] = full_items[fi]; fi = fi + 1 end
  while wi <= #word_partials do out[#out + 1] = word_partials[wi]; wi = wi + 1 end
  while ci <= #char_partials do out[#out + 1] = char_partials[ci]; ci = ci + 1 end
  for i = 1, #deferred_en_case do out[#out + 1] = deferred_en_case[i] end

  return out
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
      local out = {}
      for i = 1, #exact_shapes do out[#out + 1] = exact_shapes[i] end
      for i = 1, #list do out[#out + 1] = list[i] end
      for i = 1, #comp_shapes do out[#out + 1] = comp_shapes[i] end
      list = out
    elseif #comp_shapes > 0 then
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

  -- 2. Merge shortcuts & special date/time candidates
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
      out[#out + 1] = list[1]
      out[#out + 1] = aux[1]
      local hom_end = math.min(#list, 3)
      for i = 2, hom_end do out[#out + 1] = list[i] end
      for i = 2, #aux do out[#out + 1] = aux[i] end
      for i = hom_end + 1, #list do out[#out + 1] = list[i] end
    end
    list = out
  end

  -- 3. Optional inline Emoji suggestion at slot #3 when #1 matches an emotion/chat word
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

  -- 4. Exact ASCII literal fallback at tail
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

local function decode_v4_candidates(input_raw, before, after, dom, opts, shuangpin_base, bw_override, ctx_role, max_c_override)
  local temp = (tonumber(cfg.temperature_pct) or 115) / 100.0
  local max_c = max_c_override or (tonumber(cfg.max_candidates) or 96)
  local bw = bw_override or (tonumber(cfg.beam_width) or 8)
  local use_u = cfg.enable_personalization and 1 or 0
  local role = ctx_role or "main"
  local full_len = #input_raw

  -- 1. Capitalized leading word (e.g. "Zhang", "GitHub", "VSCode", "HF_ENDPOINT"): keep exact literal first
  if input_raw:match("^[A-Z][A-Za-z0-9_%-%.]*$") then
    local list = {
      { text = input_raw, consumed = full_len, score = 10000, comment = "", is_english = true },
    }
    local seen = { [input_raw] = true }
    local res = pime.ml.run(session_id, {
      op = "decode",
      role = role,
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

  -- 2. Lowercase prefix + internal uppercase tail ("iPhone", "woyongiPhone", "zuoPPT", "yongAI", "chatGPT", "macOS")
  local low_pref, up_suf = input_raw:match("^([a-z']+)([A-Z][A-Za-z0-9_%-%.]*)$")
  if low_pref and up_suf then
    if low_pref == "i" or low_pref == "e" then
      return {
        { text = input_raw, consumed = full_len, score = 10000, comment = "", is_english = true },
      }, input_raw
    end

    local cn_pref = low_pref
    local tail_suf = up_suf
    if (#low_pref >= 2 and low_pref:sub(-1) == "i" and up_suf:match("^P[A-Za-z]+")) or
       (#low_pref >= 2 and low_pref:sub(-1) == "i" and (up_suf == "OS" or up_suf:match("^Cloud") or up_suf:match("^Mac"))) then
      cn_pref = low_pref:sub(1, -2)
      tail_suf = "i" .. up_suf
    end

    local fim_after = (cfg.enable_fim and #tail_suf > 0) and (tail_suf .. after) or after
    local res = pime.ml.run(session_id, {
      op = "decode",
      role = role,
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

  -- 3. Standard V5 end-to-end streaming decode
  local res = pime.ml.run(session_id, {
    op = "decode",
    role = role,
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

local CLAUSE_SEPS = { "，", "。", "！", "？", "；", "：", "\n", "\t", " " }

local function clause_ends_with_sep(s)
  if type(s) ~= "string" or #s < 2 then return false end
  for i = 1, #CLAUSE_SEPS do
    local sep = CLAUSE_SEPS[i]
    if #s >= #sep and s:sub(#s - #sep + 1) == sep then
      return true
    end
  end
  return false
end

local function find_last_clause_split(s, max_end)
  local limit = max_end or (#s - 1)
  if limit < 5 then return nil end
  local best_e = nil
  for i = 1, #CLAUSE_SEPS do
    local sep = CLAUSE_SEPS[i]
    local pos = 1
    while pos <= limit do
      local f, e = s:find(sep, pos, true)
      if not f or e > limit then break end
      if e >= 5 and (not best_e or e > best_e) then
        best_e = e
      end
      pos = e + 1
    end
  end
  return best_e
end

local function clause_cache_get(st, key)
  if not st or not st.clause_cache then return nil end
  return st.clause_cache[key]
end

-- Unbounded per-composition dynamic clause cache (cleared automatically on commit/reset/escape)
local function clause_cache_put(st, key, text, preedit)
  if not st or type(text) ~= "string" or #text == 0 then return end
  if not st.clause_cache then
    st.clause_cache = {}
  end
  st.clause_cache[key] = { text = text, preedit = preedit or "" }
end

local function join_seg_preedit(a, b)
  if type(a) ~= "string" or #a == 0 then return b or "" end
  if type(b) ~= "string" or #b == 0 then return a end
  local ab = a:byte(#a)
  local bb = b:byte(1)
  local a_alpha = (ab >= 65 and ab <= 90) or (ab >= 97 and ab <= 122)
  local b_alpha = (bb >= 65 and bb <= 90) or (bb >= 97 and bb <= 122)
  if a_alpha and b_alpha then
    return a .. "'" .. b
  end
  return a .. b
end

local function resolve_frozen_prefix(st, pref_raw, eff_before, dom, opts, ctx_role)
  if type(pref_raw) ~= "string" or #pref_raw == 0 then return nil end
  local role = ctx_role or "main"
  local ctx_key = trim_tail_utf8(eff_before or "", 96)
  local key = ctx_key .. "\0" .. pref_raw
  local hit = clause_cache_get(st, key)
  if hit then return hit end

  local split_e = find_last_clause_split(pref_raw, #pref_raw - 1)
  if split_e then
    local sub_pref = pref_raw:sub(1, split_e)
    local sub_tail = pref_raw:sub(split_e + 1)
    local left_hit = resolve_frozen_prefix(st, sub_pref, eff_before, dom, opts, role)
    if left_hit and #left_hit.text > 0 then
      local tail_before = trim_tail_utf8((eff_before or "") .. left_hit.text, 384)
      local t_list, t_pre = decode_v4_candidates(sub_tail, tail_before, "", dom, opts, nil, 3, role, 4)
      if t_list and t_list[1] and type(t_list[1].text) == "string" and #t_list[1].text > 0 then
        local full_txt = left_hit.text .. t_list[1].text
        local full_pre = join_seg_preedit(left_hit.preedit, t_pre or sub_tail)
        clause_cache_put(st, key, full_txt, full_pre)
        return { text = full_txt, preedit = full_pre }
      end
    end
  end

  local p_list, p_pre = decode_v4_candidates(pref_raw, eff_before, "", dom, opts, nil, 3, role, 4)
  if p_list and p_list[1] and type(p_list[1].text) == "string" and #p_list[1].text > 0 then
    clause_cache_put(st, key, p_list[1].text, p_pre or pref_raw)
    return { text = p_list[1].text, preedit = p_pre or pref_raw }
  end
  return nil
end

local function decode_with_clause_cache(st, input_raw, eff_before, after, dom, opts, shuangpin_base, bw_override)
  local ctx_key = trim_tail_utf8(eff_before or "", 96)
  local split_e = (#input_raw > 16) and find_last_clause_split(input_raw, #input_raw - 1) or nil
  if split_e then
    local pref_raw = input_raw:sub(1, split_e)
    local tail_raw = input_raw:sub(split_e + 1)
    local frozen = resolve_frozen_prefix(st, pref_raw, eff_before, dom, opts, "main")
    if frozen and #frozen.text > 0 then
      local tail_sb = nil
      if shuangpin_base and shuangpin_base > split_e then
        tail_sb = shuangpin_base - split_e
      end
      local tail_before = trim_tail_utf8((eff_before or "") .. frozen.text, 384)
      local base_bw = bw_override or (tonumber(cfg.beam_width) or 8)
      local cont_bw = (#frozen.text >= 6) and math.min(base_bw, 4) or base_bw
      local cont_max_c = (#frozen.text >= 12) and 24 or nil
      local tail_list, tail_pre = decode_v4_candidates(
        tail_raw, tail_before, after, dom, opts, tail_sb, cont_bw, "main", cont_max_c
      )
      tail_list = tier_and_enrich_candidates(tail_list, tail_raw, tail_before)
      local combined_pre = join_seg_preedit(frozen.preedit, tail_pre or tail_raw)
      local list = {}
      local seen_full = {}
      local compact_partials = (#frozen.text > 24)
      if type(tail_list) == "table" then
        for i = 1, #tail_list do
          local it = tail_list[i]
          if type(it) == "table" and type(it.text) == "string" and #it.text > 0 then
            local it_c = tonumber(it.consumed) or #tail_raw
            local full_commit = frozen.text .. it.text
            if it_c >= #tail_raw then
              if not seen_full[full_commit] then
                seen_full[full_commit] = true
                list[#list + 1] = {
                  text = full_commit,
                  consumed = #input_raw,
                  score = it.score,
                  comment = it.comment or "",
                  is_typo = it.is_typo,
                  is_english = it.is_english,
                }
              end
            elseif it_c > 0 then
              local tot_c = normalize_consumed(split_e + it_c, #input_raw, shuangpin_base)
              if compact_partials then
                list[#list + 1] = {
                  text = it.text,
                  commit_text = full_commit,
                  consumed = tot_c,
                  score = it.score,
                  comment = it.comment or "",
                }
              elseif not seen_full[full_commit] then
                seen_full[full_commit] = true
                list[#list + 1] = {
                  text = full_commit,
                  consumed = tot_c,
                  score = it.score,
                  comment = it.comment or "",
                }
              end
            end
          end
        end
      end
      if #list > 0 then
        if clause_ends_with_sep(input_raw) and not shuangpin_base then
          clause_cache_put(st, ctx_key .. "\0" .. input_raw, list[1].text, combined_pre)
        end
        return list, combined_pre
      end
    end
  end

  local list, pre = decode_v4_candidates(input_raw, eff_before, after, dom, opts, shuangpin_base, bw_override, "main")
  list = tier_and_enrich_candidates(list, input_raw, eff_before)
  if list and list[1] and clause_ends_with_sep(input_raw) and not shuangpin_base then
    clause_cache_put(st, ctx_key .. "\0" .. input_raw, list[1].text, pre or input_raw)
  end
  return list, pre
end

local function collect_preedit_cuts(raw_s, seg_s)
  if type(raw_s) ~= "string" or #raw_s == 0 then return { 0 } end
  if type(seg_s) ~= "string" or #seg_s == 0 then seg_s = raw_s end
  local cuts = { 0 }
  local ri, si = 1, 1
  while ri <= #raw_s and si <= #seg_s do
    local rb = raw_s:byte(ri)
    local sb = seg_s:byte(si)
    if sb == 39 and rb ~= 39 then
      if cuts[#cuts] ~= (ri - 1) then cuts[#cuts + 1] = ri - 1 end
      si = si + 1
    else
      local is_alpha = (rb >= 65 and rb <= 90) or (rb >= 97 and rb <= 122)
      if not is_alpha then
        if cuts[#cuts] ~= (ri - 1) then cuts[#cuts + 1] = ri - 1 end
        local step = 1
        if rb >= 0xF0 then step = 4
        elseif rb >= 0xE0 then step = 3
        elseif rb >= 0xC0 then step = 2 end
        ri = ri + step
        si = si + step
        if ri - 1 <= #raw_s and cuts[#cuts] ~= (ri - 1) then
          cuts[#cuts + 1] = ri - 1
        end
      else
        ri = ri + 1
        si = si + 1
      end
    end
  end
  if cuts[#cuts] ~= #raw_s then cuts[#cuts + 1] = #raw_s end
  return cuts
end

local function find_cursor_syllable_bounds(raw_s, seg_s, raw_cur)
  local cuts = collect_preedit_cuts(raw_s, seg_s)
  local start_off = 0
  local end_off = #raw_s
  local seg_idx = 1
  for i = 1, #cuts - 1 do
    if raw_cur >= cuts[i] and raw_cur < cuts[i + 1] then
      start_off = cuts[i]
      end_off = cuts[i + 1]
      seg_idx = i
      break
    end
  end
  return start_off, end_off, seg_idx, cuts
end

-- Extract Chinese prefix & right-side FIM suffix directly from `top_full.text` when syllable counts align,
-- avoiding redundant prefix re-decodes AND keeping all focus queries on isolated `role = "focus"` KV cache!
local function slice_utf8_prefix_chars(s, n_chars)
  if type(s) ~= "string" or n_chars <= 0 then return "" end
  local rest = drop_first_utf8_chars(s, n_chars)
  return s:sub(1, #s - #rest)
end

local function apply_cursor_focus(st, ranked, seg_preedit, input_raw, raw_cur, eff_before, after, dom, opts, shuangpin_base)
  if type(ranked) ~= "table" or #ranked == 0 then return ranked end
  if raw_cur < 0 or raw_cur >= #input_raw then return ranked end
  if input_raw:find("[A-Z]") then return ranked end

  local focus_off, syl_end, seg_idx, cuts = find_cursor_syllable_bounds(input_raw, seg_preedit, raw_cur)
  while focus_off < #input_raw do
    local b = input_raw:byte(focus_off + 1)
    if b and b >= 97 and b <= 122 then break end
    local next_s, next_e, next_idx = find_cursor_syllable_bounds(input_raw, seg_preedit, syl_end)
    if next_s <= focus_off or syl_end >= #input_raw then
      return ranked
    end
    focus_off, syl_end, seg_idx = next_s, next_e, next_idx
  end
  if focus_off >= #input_raw or syl_end <= focus_off then return ranked end

  local cur_syl = input_raw:sub(focus_off + 1, syl_end)
  if not cur_syl:match("^[a-z]+$") then return ranked end

  local temp = (tonumber(cfg.temperature_pct) or 115) / 100.0
  local use_u = cfg.enable_personalization and 1 or 0
  local top_full = ranked[1]
  local out = { top_full }
  local seen_disp = {}

  -- Compute right-side FIM context after any segment cut index `after_seg_count` (0..n_segs)
  local n_segs = #cuts - 1
  local top_chars = count_utf8_chars(top_full.text)
  local aligned_one_to_one = (n_segs > 0 and top_chars == n_segs and not input_raw:find("[^a-z']"))
  local is_long_preedit = (#input_raw > 36)
  local focus_bw = is_long_preedit and 3 or 6
  local function fim_after_seg(after_seg_count, end_byte)
    if not cfg.enable_fim then return "" end
    if aligned_one_to_one and after_seg_count <= top_chars then
      local right_mid = slice_utf8_prefix_chars(drop_first_utf8_chars(top_full.text, after_seg_count), 8)
      return trim_after_sentence(right_mid .. ((end_byte >= #input_raw) and (after or "") or ""))
    elseif end_byte >= #input_raw then
      return trim_after_sentence(after or "")
    end
    return ""
  end
  local syl_fim_after = fim_after_seg(seg_idx, syl_end)

  if focus_off == 0 then
    seen_disp[top_full.text] = true
    -- Targeted 2-syllable local FIM decode at start of sentence (e.g. `|zhe'shi'wei'xin...` -> `这是` ahead of single chars)
    if not is_long_preedit and seg_idx + 1 < n_segs then
      local span2_end = cuts[seg_idx + 2]
      if span2_end and span2_end > #cur_syl and span2_end < #input_raw and span2_end <= 14 then
        local span2_raw = input_raw:sub(1, span2_end)
        local w2_res = pime.ml.run(session_id, {
          op = "decode",
          role = "focus",
          keys = span2_raw,
          before = eff_before,
          after = fim_after_seg(seg_idx + 1, span2_end),
          domain = dom,
          beam_width = focus_bw,
          top_k = 10,
          temperature = temp,
          opt_flags = opts,
          use_user = use_u,
        })
        if type(w2_res) == "table" and type(w2_res.items) == "table" then
          local added_w2 = 0
          for i = 1, #w2_res.items do
            local it = w2_res.items[i]
            if type(it) == "table" and type(it.text) == "string" and #it.text > 0 and not it.is_typo and not seen_disp[it.text] then
              local ic = tonumber(it.consumed) or #span2_raw
              if ic >= #span2_raw and count_utf8_chars(it.text) >= 2 then
                local c_cons = normalize_consumed(span2_end, #input_raw, shuangpin_base)
                if c_cons < #input_raw then
                  seen_disp[it.text] = true
                  out[#out + 1] = {
                    text = it.text,
                    consumed = c_cons,
                    score = math.floor((tonumber(it.prob) or 0) * 9300),
                    comment = "",
                  }
                  added_w2 = added_w2 + 1
                  if added_w2 >= 3 then break end
                end
              end
            end
          end
        end
      end
    end
    for i = 2, math.min(#ranked, 8) do
      local r = ranked[i]
      local rc = tonumber(r.consumed) or #input_raw
      if rc > #cur_syl and rc < #input_raw and not seen_disp[r.text] then
        seen_disp[r.text] = true
        out[#out + 1] = r
        break
      end
    end
    if #cur_syl < #input_raw then
      local s_res = pime.ml.run(session_id, {
        op = "decode",
        role = "focus",
        keys = cur_syl,
        before = eff_before,
        after = syl_fim_after,
        domain = dom,
        beam_width = focus_bw,
        top_k = 24,
        temperature = temp,
        opt_flags = opts,
        use_user = use_u,
      })
      if type(s_res) == "table" and type(s_res.items) == "table" then
        for i = 1, #s_res.items do
          local it = s_res.items[i]
          if type(it) == "table" and type(it.text) == "string" and #it.text > 0 and not seen_disp[it.text] then
            local c_cons = normalize_consumed(#cur_syl, #input_raw, shuangpin_base)
            if c_cons < #input_raw then
              seen_disp[it.text] = true
              out[#out + 1] = {
                text = it.text,
                consumed = c_cons,
                score = math.floor((tonumber(it.prob) or 0) * 9000),
                comment = "",
              }
            end
          end
        end
      end
    end
    for i = 2, #ranked do
      local r = ranked[i]
      if not seen_disp[r.text] then
        seen_disp[r.text] = true
        out[#out + 1] = r
      end
    end
    return out
  end

  -- focus_off > 0: extract `pref_text` in O(1) when aligned 1-to-1 with `top_full.text`,
  -- otherwise resolve via `role = "focus"` so `ctx_main` KV cache is NEVER disturbed!
  local pref_text = ""
  if aligned_one_to_one and seg_idx > 1 then
    pref_text = slice_utf8_prefix_chars(top_full.text, seg_idx - 1)
  else
    local pref_raw = input_raw:sub(1, focus_off)
    local pref_hit = resolve_frozen_prefix(st, pref_raw, eff_before, dom, opts, "focus")
    pref_text = pref_hit and pref_hit.text or ""
  end
  if #pref_text == 0 then return ranked end

  local suf_raw = input_raw:sub(focus_off + 1)
  -- Snap lookahead cleanly to a 3..5-syllable local phrase window (12..22 bytes, strict cap 18 fallback!)
  local suf_limit = #suf_raw
  local end_cut_idx = nil
  if suf_limit <= 22 then
    end_cut_idx = #cuts
  else
    suf_limit = 18
    for i = seg_idx + 1, #cuts do
      local span = cuts[i] - focus_off
      if span >= 12 then
        if span <= 22 then
          suf_limit = span
          end_cut_idx = i
        end
        break
      end
    end
  end
  local suf_query = suf_raw:sub(1, suf_limit)
  local suf_before = trim_tail_utf8((eff_before or "") .. pref_text, is_long_preedit and 128 or 192)
  local suf_after = (not is_long_preedit and end_cut_idx) and fim_after_seg(end_cut_idx - 1, focus_off + suf_limit)
                    or ((cfg.enable_fim and suf_limit >= #suf_raw) and trim_after_sentence(after or "") or "")

  local suf_res = pime.ml.run(session_id, {
    op = "decode",
    role = "focus",
    keys = suf_query,
    before = suf_before,
    after = suf_after,
    domain = dom,
    beam_width = focus_bw,
    top_k = is_long_preedit and 12 or 20,
    temperature = temp,
    opt_flags = opts,
    use_user = use_u,
  })
  if type(suf_res) == "table" and type(suf_res.items) == "table" then
    for i = 1, #suf_res.items do
      local it = suf_res.items[i]
      if type(it) == "table" and type(it.text) == "string" and #it.text > 0 and not it.is_typo then
        local ic = tonumber(it.consumed) or #suf_query
        if not (is_long_preedit and suf_limit < #suf_raw and ic >= #suf_query) then
          local tot_c = normalize_consumed(focus_off + ic, #input_raw, shuangpin_base)
          local c_word = pref_text .. it.text
          if not (tot_c >= #input_raw and c_word == top_full.text) and not seen_disp[it.text] then
            seen_disp[it.text] = true
            out[#out + 1] = {
              text = it.text,
              commit_text = c_word,
              consumed = tot_c,
              score = math.floor((tonumber(it.prob) or 0) * 9200),
              comment = "",
            }
          end
        end
      end
    end
  end

  -- Targeted 2-syllable word FIM decode right at cursor (`zhe'shi'|wei'xin'shu'ru'fa` -> `微信` ahead of 20 single chars)
  if not is_long_preedit and seg_idx + 1 <= n_segs then
    local span2_end = cuts[seg_idx + 2]
    if span2_end and (span2_end - focus_off) > #cur_syl and (span2_end - focus_off) < suf_limit and (span2_end - focus_off) <= 14 then
      local span2_raw = input_raw:sub(focus_off + 1, span2_end)
      local w2_res = pime.ml.run(session_id, {
        op = "decode",
        role = "focus",
        keys = span2_raw,
        before = suf_before,
        after = fim_after_seg(seg_idx + 1, span2_end),
        domain = dom,
        beam_width = focus_bw,
        top_k = 10,
        temperature = temp,
        opt_flags = opts,
        use_user = use_u,
      })
      if type(w2_res) == "table" and type(w2_res.items) == "table" then
        local added_w2 = 0
        for i = 1, #w2_res.items do
          local it = w2_res.items[i]
          if type(it) == "table" and type(it.text) == "string" and #it.text > 0 and not it.is_typo and not seen_disp[it.text] then
            local ic = tonumber(it.consumed) or #span2_raw
            if ic >= #span2_raw and count_utf8_chars(it.text) >= 2 then
              local tot_c = normalize_consumed(span2_end, #input_raw, shuangpin_base)
              local c_word = pref_text .. it.text
              if not (tot_c >= #input_raw and c_word == top_full.text) then
                seen_disp[it.text] = true
                out[#out + 1] = {
                  text = it.text,
                  commit_text = c_word,
                  consumed = tot_c,
                  score = math.floor((tonumber(it.prob) or 0) * 9100),
                  comment = "",
                }
                added_w2 = added_w2 + 1
                if added_w2 >= 3 then break end
              end
            end
          end
        end
      end
    end
  end

  if #cur_syl < #suf_raw then
    local syl_res = pime.ml.run(session_id, {
      op = "decode",
      role = "focus",
      keys = cur_syl,
      before = suf_before,
      after = is_long_preedit and suf_after or syl_fim_after,
      domain = dom,
      beam_width = is_long_preedit and 3 or 6,
      top_k = 24,
      temperature = temp,
      opt_flags = opts,
      use_user = use_u,
    })
    if type(syl_res) == "table" and type(syl_res.items) == "table" then
      for i = 1, #syl_res.items do
        local it = syl_res.items[i]
        if type(it) == "table" and type(it.text) == "string" and #it.text > 0 and not seen_disp[it.text] then
          local tot_c = normalize_consumed(focus_off + #cur_syl, #input_raw, shuangpin_base)
          local c_word = pref_text .. it.text
          if not (tot_c >= #input_raw and c_word == top_full.text) then
            seen_disp[it.text] = true
            out[#out + 1] = {
              text = it.text,
              commit_text = c_word,
              consumed = tot_c,
              score = math.floor((tonumber(it.prob) or 0) * 8800),
              comment = "",
            }
          end
        end
      end
    end
  end

  seen_disp[top_full.text] = true
  for i = 2, #ranked do
    local r = ranked[i]
    if not seen_disp[r.text] then
      seen_disp[r.text] = true
      out[#out + 1] = r
    end
  end
  return out
end

local function handle_candidate_action(ev, now)
  if not session_id or not cfg.enable_personalization then return false end
  local act = tostring(ev.action or "")
  local text = tostring(ev.text or "")
  local keys = tostring(ev.keys or "")
  if #text == 0 or (act ~= "pin" and act ~= "demote" and act ~= "delete") then
    return false
  end
  pime.ml.run(session_id, {
    op = "candidate_action",
    action = act,
    keys = keys,
    text = text,
  })
  if pime.store and #keys > 0 then
    local skey = "usr/" .. keys:lower():gsub("'", "") .. "\x1f" .. text
    if act == "pin" then
      pime.store.set(skey, "50:pin")
    elseif act == "demote" then
      pime.store.set(skey, "-1:demote")
    elseif act == "delete" then
      pime.store.delete(skey)
    end
  end
  for _, sst in pairs(sessions) do
    clear_cache(sst)
    clear_clause_cache(sst)
  end
  profile_dirty = true
  flush_profile(false, now)
  return true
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

  if ev_type == "candidate_action" then
    out.handled = handle_candidate_action(ev, now)
    return out
  end

  if type(ctx.page_size) == "number" and ctx.page_size >= 1 then
    page_size = ctx.page_size
  end

  if ev_type == "focus" then
    clear_cache(st)
    clear_clause_cache(st)
    reset_partial_segs(st)
    if ev.focused == false then
      clear_rolling(sid)
      flush_profile(false, now)
    end
    st.idle_preds = nil
    return out
  end
  if ev_type == "reset" then
    clear_cache(st)
    clear_clause_cache(st)
    reset_partial_segs(st)
    st.idle_preds = nil
    maybe_idle_flush(now)
    return out
  end

  -- Resolve surrounding text (host TSF + resilient same-session rolling commit fallback)
  local host_before = ctx.surrounding_before or ""
  local host_after = (cfg.enable_fim and ctx.surrounding_after) or ""
  if ev_type == "surrounding" then
    host_before = ev.before or ""
    host_after = (cfg.enable_fim and (ev.after or "")) or ""
    maybe_idle_flush(now)
    clear_cache(st)
    if host_before == "\n" or host_before:match("[\r\n]%s*$") then
      host_before = ""
      clear_clause_cache(st)
      clear_rolling(sid)
      if #host_after == 0 then
        if st.idle_preds then
          out.commands = { { type = "hide_candidates" } }
        end
        st.idle_preds = nil
        return out
      end
    elseif #host_before > 0 then
      set_rolling(sid, host_before, now)
    elseif #host_after > 0 then
      clear_rolling(sid)
    end
  elseif host_before == "\n" or host_before:match("[\r\n]%s*$") then
    host_before = ""
  end

  local before = host_before
  local after = host_after
  if ev_type ~= "surrounding" then
    if #host_before > 0 then
      local r = rolling[sid]
      if #host_after == 0 and #host_before >= 48 and is_fresh(r, now) and
         #r.text > #host_before and r.text:sub(-#host_before) == host_before then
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
  end
  if #before > 0 then
    before = trim_current_sentence(before)
  end
  if #after > 0 then
    after = trim_after_sentence(after)
  end

  local dom = detect_domain(ctx, before)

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
    clear_clause_cache(st)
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
        profile_dirty = true
        flush_profile(false, now, false)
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

  -- 4. Track paging for direct key-mode digit selection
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

  -- 5. Active Composition: V5 Standalone End-to-End Streaming Neural + Lexicon Decoder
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
        for _, sst in pairs(sessions) do
          clear_cache(sst)
          clear_clause_cache(sst)
        end
      end
    end

    local commit_slot = nil
    local digit_requested = nil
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
        digit_requested = d
        commit_slot = st.page_idx * page_size + d
      end
    elseif ev_type == "candidate" and type(ev.index) == "number" then
      commit_slot = ev.index + 1
    end

    local eff_before = (#locked > 0) and (before .. locked) or before
    if #eff_before > 192 then
      eff_before = trim_tail_utf8(eff_before, 192)
    end
    local cur_val = ws["plugin/pime-pinyin-parse/cursor"]
    local raw_cur = (cur_val ~= nil) and tonumber((cur_val)) or #input_raw
    if raw_cur < 0 then raw_cur = 0 end
    if raw_cur > #input_raw then raw_cur = #input_raw end
    local cur_focus_key = "-1"
    if raw_cur < #input_raw then
      if st.cache_raw == input_raw and type(st.cache_preedit) == "string" and #st.cache_preedit > 0 then
        local f_off, f_end = find_cursor_syllable_bounds(input_raw, st.cache_preedit, raw_cur)
        cur_focus_key = tostring(f_off) .. ":" .. tostring(f_end)
      else
        cur_focus_key = "raw:" .. tostring(raw_cur)
      end
    end

    -- Qingjian dual-track adaptive beam support: fast keystroke track may pass `ctx.fast_beam`,
    -- while async 30ms rescore re-invokes with full `cfg.beam_width`.
    local target_bw = tonumber(cfg.beam_width) or 8
    if type(ctx.fast_beam) == "number" and ctx.fast_beam >= 2 and ctx.fast_beam < target_bw then
      target_bw = math.floor(ctx.fast_beam)
    end

    local opts = compute_opt_flags()

    -- Tab auto-completes the currently highlighted candidate's Pinyin into canonical Quanpin;
    -- when already fully completed, falls back seamlessly to syllable-step navigation.
    if ev_type == "key" and action == "tab" and st.cache_ranked and #st.cache_ranked > 0 and #st.cache_raw > 0 then
      local sel_slot = st.page_idx * page_size + 1
      if type(ev.selected_index) == "number" and ev.selected_index >= 0 then
        sel_slot = math.floor(ev.selected_index) + 1
      end
      if sel_slot > #st.cache_ranked then sel_slot = 1 end
      local picked = st.cache_ranked[sel_slot]
      if type(picked) == "table" and type(picked.text) == "string" and #picked.text > 0 then
        local prev_raw = st.cache_raw
        local focus_off = 0
        if type(picked.commit_text) == "string" and #picked.commit_text > #picked.text and type(st.cache_cur) == "string" then
          local fo = tonumber(st.cache_cur:match("^(%d+):"))
          if fo and fo > 0 and fo < #prev_raw then
            focus_off = fo
          end
        end
        local p_cons = tonumber(picked.consumed) or #prev_raw
        if p_cons <= focus_off or p_cons > #prev_raw then p_cons = #prev_raw end
        local cp_res = pime.ml.run(session_id, {
          op = "complete_pinyin",
          keys = prev_raw,
          start_off = focus_off,
          consumed = p_cons,
          text = picked.text,
          opt_flags = opts,
        })
        if type(cp_res) == "table" and type(cp_res.raw) == "string" and #cp_res.raw > 0 and cp_res.raw ~= prev_raw then
          if focus_off == 0 and p_cons >= #prev_raw then
            st.tab_pin_raw = cp_res.raw
            st.tab_pin_text = picked.text
          else
            st.tab_pin_raw = ""
            st.tab_pin_text = ""
          end
          out.handled = true
          out.commands = {
            {
              type = "replace_raw",
              text = cp_res.raw,
              cursor = tonumber(cp_res.cursor) or #cp_res.raw,
            },
          }
          return out
        end
      end
    end

    local ranked = nil
    local seg_preedit = nil
    local same_sentence_inputs =
      st.cache_base_ranked ~= nil and
      st.cache_raw == input_raw and
      st.cache_before == eff_before and
      st.cache_after == after and
      st.cache_dom == dom and
      st.cache_opts == opts and
      (st.cache_bw or 0) >= target_bw

    -- Screen-to-commit WYSIWYG lock + O(1) cursor navigation base reuse
    if st.cache_ranked and st.cache_raw == input_raw and ev_type ~= "partial_select" and
       ((commit_slot ~= nil or is_paging) or
        (same_sentence_inputs and st.cache_cur == cur_focus_key)) then
      ranked = st.cache_ranked
      seg_preedit = st.cache_preedit
    end

    if not ranked and #input_raw > 0 then
      local base_merged = nil
      if same_sentence_inputs and ev_type ~= "partial_select" then
        -- Cursor moved (`Left` / `Right` / `Tab` / `Home` / `End`) while sentence keys did not change:
        -- reuse cached base sentence decode in O(1) with ZERO main KV decodes!
        base_merged = st.cache_base_ranked
        seg_preedit = st.cache_preedit
      else
        if st.cache_base_ranked and st.cache_base_ranked[1] and #st.cache_raw >= 5 and
           not sp_pending and st.cache_before == eff_before and clause_ends_with_sep(st.cache_raw) then
          clause_cache_put(
            st,
            trim_tail_utf8(eff_before or "", 96) .. "\0" .. st.cache_raw,
            st.cache_base_ranked[1].text,
            st.cache_preedit
          )
        end
        local base_list, v4_pre = decode_with_clause_cache(
          st, input_raw, eff_before, after, dom, opts, sp_pending and sp_base or nil, target_bw
        )
        local special_items = ws["plugin/pime-special-candidates/candidates"]
        local shortcut_items = ws["plugin/pime-shortcuts/candidates"]
        base_merged = merge_auxiliary_candidates(
          base_list or {}, input_raw, shape_mode, shape_items, special_items, shortcut_items,
          sp_active and typed_raw or nil
        )
        seg_preedit = v4_pre or input_raw
        if (shape_mode == "shape" or shape_mode == "u") and base_merged and base_merged[1] and
           (base_merged[1].comment == "拆字" or base_merged[1].comment == "笔画") then
          seg_preedit = input_raw
        end
        if st.tab_pin_raw ~= input_raw then
          st.tab_pin_raw = ""
          st.tab_pin_text = ""
        elseif type(st.tab_pin_text) == "string" and #st.tab_pin_text > 0 and type(base_merged) == "table" then
          local pin_idx = nil
          for i = 1, #base_merged do
            if base_merged[i].text == st.tab_pin_text and (tonumber(base_merged[i].consumed) or #input_raw) >= #input_raw then
              pin_idx = i
              break
            end
          end
          if pin_idx and pin_idx > 1 then
            local item = table.remove(base_merged, pin_idx)
            table.insert(base_merged, 1, item)
          elseif not pin_idx then
            table.insert(base_merged, 1, {
              text = st.tab_pin_text,
              consumed = #input_raw,
              score = 10800,
              comment = "",
            })
          end
        end
        st.cache_base_ranked = base_merged
        st.cache_bw = target_bw
      end

      ranked = base_merged
      if cur_focus_key ~= "-1" and shape_mode == "" and not sp_pending then
        ranked = apply_cursor_focus(
          st, base_merged, seg_preedit, input_raw, raw_cur, eff_before, after, dom, opts,
          sp_pending and sp_base or nil
        )
      end
      if not is_paging and commit_slot == nil then
        st.page_idx = 0
      end
      if ranked and #ranked > 0 then
        st.cache_raw = input_raw
        if raw_cur < #input_raw and type(seg_preedit) == "string" and #seg_preedit > 0 then
          local f_off, f_end = find_cursor_syllable_bounds(input_raw, seg_preedit, raw_cur)
          st.cache_cur = tostring(f_off) .. ":" .. tostring(f_end)
        else
          st.cache_cur = "-1"
        end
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
      local disp_cur = #locked + map_raw_cursor_to_preedit(input_raw, seg_preedit, raw_cur)
      out.commands = {
        {
          type = "set_composition",
          text = locked .. seg_preedit,
          cursor = disp_cur,
        },
      }
    end

    -- Check out-of-range digit passthrough: when `digit_requested` exceeds items shown on the current page,
    -- `pime-candidates-format` replays `inline_append` ("gpt6") instead of committing!
    if digit_requested ~= nil and ranked then
      local page_start = st.page_idx * page_size
      local page_shown = math.max(0, math.min(page_size, #ranked - page_start))
      if digit_requested > page_shown then
        commit_slot = nil
      end
    end

    if commit_slot ~= nil and ranked then
      if commit_slot > #ranked then commit_slot = 1 end
      local picked = ranked[commit_slot]
      if ev.precommit == true and type(picked) == "table" and (tonumber(picked.consumed) or #input_raw) < #input_raw and ranked[1] then
        picked = ranked[1]
        commit_slot = 1
      end
      if type(picked) == "table" and type(picked.text) == "string" and #picked.text > 0 then
        local picked_word = (type(picked.commit_text) == "string" and #picked.commit_text > 0) and picked.commit_text or picked.text
        local p_cons = tonumber(picked.consumed) or #input_raw
        if p_cons >= #input_raw or #input_raw == 0 or ev.precommit == true then
          -- Qingjian Skip Decay: if user explicitly picked candidate #2+ over #1 of the same span, decay false top-1 boost
          local skipped_top = ""
          if commit_slot > 1 and ranked[1] and type(ranked[1].text) == "string" then
            local top_cons = tonumber(ranked[1].consumed) or #input_raw
            local top_word = (type(ranked[1].commit_text) == "string" and #ranked[1].commit_text > 0) and ranked[1].commit_text or ranked[1].text
            if top_cons == p_cons and top_word ~= picked_word then
              skipped_top = top_word
            end
          end

          local full_word = (#locked > 0) and (locked .. picked_word) or picked_word
          local full_keys = (#locked_raw > 0) and (locked_raw .. input_raw) or input_raw
          if #locked > 0 and st.partial_segs and #st.partial_segs > 0 then
            local cur_b = before
            for i = 1, #st.partial_segs do
              local sg = st.partial_segs[i]
              observe_commit(st, sg.keys, sg.text, cur_b, after, dom, false, false, "")
              cur_b = cur_b .. sg.text
            end
            if #input_raw > 0 then
              observe_commit(st, input_raw, picked_word, cur_b, after, dom, picked.is_typo, false, skipped_top)
            end
            if count_utf8_chars(full_word) <= 6 then
              observe_commit(st, full_keys, full_word, before, after, dom, picked.is_typo, false, "")
            else
              st.last_word = full_word
            end
          else
            observe_commit(st, full_keys, full_word, before, after, dom, picked.is_typo, false, skipped_top)
          end
          local base = (#before > 0) and before or ""
          set_rolling(sid, base .. full_word, now)
          clear_cache(st)
          clear_clause_cache(st)
          reset_partial_segs(st)
        end
      end
    elseif ev_type == "key" and (action == "enter" or action == "shift") then
      -- <raw> Enter/Shift commit learning: remember user's explicit raw ASCII preference ("tsx", "vite", "redis")
      local raw_committed = (#typed_raw > 0) and typed_raw or input_raw
      if #locked == 0 and is_pure_ascii_alpha(raw_committed) and #raw_committed >= 2 and #raw_committed <= 32 then
        local skipped_top = (ranked and ranked[1] and not ranked[1].is_english) and (ranked[1].text or "") or ""
        observe_commit(st, raw_committed:lower(), raw_committed, before, after, dom, false, true, skipped_top)
        local base = (#before > 0) and before or ""
        set_rolling(sid, base .. raw_committed, now)
      else
        clear_rolling(sid)
      end
      clear_cache(st)
      clear_clause_cache(st)
      reset_partial_segs(st)
    end
    return out
  end

  -- 6. Idle surrounding update -> arbitrary-position Cursor FIM / next-word association
  if cfg.predict_enabled and #input_raw == 0 and #locked == 0 and ev_type == "surrounding" then
    if #before == 0 then
      if st.idle_preds then
        out.commands = { { type = "hide_candidates" } }
      end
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
  if type(event) == "table" then
    local ev = event.event or event
    if ev.type == "candidate_action" then
      local out = empty()
      out.handled = handle_candidate_action(ev, now_ms())
      return out
    end
  end
  return empty()
end

function pime.shutdown()
  flush_profile(true, now_ms())
  if session_id and pime.ml then
    pime.ml.free(session_id)
    session_id = nil
  end
end
