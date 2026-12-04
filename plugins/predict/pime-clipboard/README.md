# pime-clipboard

`predict`（Lua）：剪贴板历史。

宿主拥有平台剪贴板：它读取文本、监听变化，并在 Win+V 时投递 OPEN。
插件只负责历史与候选——这是「插件就是一切」的落点：宿主不保存历史，
也不决定列表内容。

## 事件

| `event.type` | `action` | 行为 |
|---|---|---|
| `clipboard` | 0 | 把 `text` 插入历史头部（去重、截断到 `max_items`） |
| `clipboard` | 1 | OPEN：清空查询，输出全部 `show_candidates` |
| `clipboard` | 2 | CLOSE：清 `state.open` / 查询，输出 `hide_candidates` |
| `clipboard` | 3 | SEARCH：`text` 是完整查询串，按它过滤后重发候选 |
| `candidate` | — | 按 `index` 提交**过滤后**列表里的完整原文 |
| `key` | — | PageUp/PageDown/Up/Down 重发过滤后的列表；Esc 关闭 |
| `text` / `reset` | — | 结束列表 |

输入即过滤：宿主在列表打开时把字母/标点追加进查询、Backspace 删除、
Esc 先清查询再关闭；数字/空格/回车仍是选词键。没有匹配时输出一条
「没有匹配的剪贴板内容」占位候选，列表保持打开。

候选的 `text` 只是单行预览（空白折叠、按 `preview_chars` 截断），提交时从
历史里取完整原文。预览会带类型注释（网址/邮箱/颜色/路径/文件/代码）；像
`sk-…`、`ghp_…`、`api_key=…` 这类高置信凭据显示为「敏感」并把中间打码，
但提交的仍是完整原文。历史存在 core 的 AES-GCM `store.kv` 里。

## Store

`history` → JSON 文本（string[]，最新在前）。`store.kv` 只收文本，所以列表
用 `pime.json.encode/decode` 编解码。`store_schema` 1。

## Settings

| key | 类型 | 默认 | 说明 |
|---|---|---|---|
| `enabled` | bool | true | 关闭后不记录、不出候选 |
| `max_items` | int | 30 | 历史条数（5–100） |
| `preview_chars` | int | 32 | 候选预览字符数 |
| `max_chars` | int | 4096 | 单条最大字节数 |

## 宿主契约

- 宿主读系统剪贴板并通过 `pime_core_clipboard(session, UPDATE, text)` 投递；
  文件复制（`CF_HDROP`）按换行拼接路径作为文本；Cut（`DROPEFFECT_MOVE`）、
  `ExcludeClipboardContentFromMonitorProcessing`、`Clipboard Viewer Ignore`、
  `CanIncludeInClipboardHistory=0` 一律不采集；
- OPEN/SEARCH 投递到当前会话；候选由引擎按数字/空格/回车/点击选词；
- Win+V 需要先关闭资源管理器自己的热键（`DisabledHotkeys` 加 `V` 并重启
  资源管理器），否则 `RegisterHotKey` 返回 1409。

## 用例

`tests/cases/`：记录两条 → 打开 → 按索引提交。
