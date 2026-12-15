# pime-clipboard

`predict`（Lua）：剪贴板历史。文本、HTML/RTF 富文本、图片（含离线 OCR 文字）与文件列表都进入历史；
宿主负责平台剪贴板、字节缓存与离线图片 OCR，插件负责顺序、分类、多词与拼音首字母过滤、备注、保留策略、页签计数与提交。

## 事件

| `event.type` | `action` | 行为 |
|---|---|---|
| `clipboard` | 0 | UPDATE：`text` 是宿主投递的 `k=v` 记录（`op=add`），插入历史；不带记录前缀时按纯文本兼容 |
| `clipboard` | 1 | OPEN：清空查询，输出全部 `show_candidates` |
| `clipboard` | 2 | CLOSE：清空状态并隐藏 |
| `clipboard` | 3 | SEARCH：`text` 是完整查询串（支持空格多关键词、汉字拼音首字母与多音字缩写、前导 `/` 原样检索），过滤后重发候选 |
| `clipboard` | 4 | PIN：切换 `index` 条目置顶 |
| `clipboard` | 5 | DELETE：删除 `index` 条目 |
| `clipboard` | 6 | FILTER：0 全部 / 1 文本 / 2 图片 / 3 链接 / 4 文件 / 5 收藏 |
| `clipboard` | 7 | COMMAND：`text` 是 `k=v` 记录，`op` 为 `note`/`edit`/`used`/`batch`/`clear_unpinned`/`set_title`/`set_ocr`/`set_paused`/`import`/`refresh` 等 |
| `candidate` | — | 按 `index` 提交；内联纯文本提交原文，外置长文本/富文本/图片/文件提交带回执的记录，由宿主写回剪贴板 |
| `key` | — | PageUp/PageDown/Up/Down 重发列表；Esc 关闭 |
| `text` / `reset` | — | 结束列表 |

候选的 `text` 是预览（按 `preview_chars` 截断），`comment` 是类型标签（含 `图片·文`、`敏感` 等），
`label` 是给宿主的记录（`id/kind/sub/pinned/image_file/ocr/...`，首条附带 `tc` 六类页签实时计数）。

## 记录

宿主投递的字段（percent-encoded）：`id kind sub text preview text_file html_file
rtf_file files_file image_file thumb_file color app app_path note url url_title
ocr img_w img_h fc time bytes use pinned`。正文超过 `inline_chars` 时 `text` 为空，
`text_file` 指向宿主缓存；历史里始终保存预览与 OCR 识别文本。

## Settings

| key | 类型 | 默认 | 说明 |
|---|---|---|---|
| `enabled` | bool | true | 关闭后不记录、不弹出 |
| `paused` | bool | false | 暂停记录，仍可查看与粘贴 |
| `capture_text` / `capture_images` / `capture_files` | bool | true | 采集类型 |
| `ocr_images` | bool | true | 后台离线提取图片文字，支持搜索图片文字与一键复制 |
| `max_image_mb` | int | 32 | 单张图片上限 |
| `max_items` | int | 200 | 未固定条目上限 |
| `retention_days` | int | 30 | 0 = 永久 |
| `preview_chars` | int | 80 | 预览字符数 |
| `inline_chars` | int | 2048 | 内联正文上限 |
| `secret_mode` | enum | mask | `mask` / `skip` / `none` |
| `excluded_apps` | string | "" | 每行一个进程名或路径（宿主执行） |
| `source_app` | bool | true | 显示来源应用 |
| `move_to_top` | bool | true | 复用后置顶 |
| `click_behavior` | enum | copy_single_paste_double | 单击/双击行为 |
| `density` | enum | standard | compact / standard / relaxed |
| `tabs_images` / `tabs_links` / `tabs_files` / `tabs_pinned` | bool | true | 页签开关 |
| `hotkey` | enum | ctrl_alt_v | win_v / alt_v / ctrl_alt_v / off |
| `fetch_url_titles` | bool | false | 后台抓取网页标题 |
| `double_copy` | enum | none | 700ms 内两次 Ctrl+C 时固定 |

## Store

`history` → JSON 数组；每条包含 `id/kind/sub/text/preview/text_file/html_file/
rtf_file/files_file/image_file/thumb_file/color/app/app_path/note/url/url_title/
ocr/img_w/img_h/file_count/time/bytes/use/pinned`。旧版自动迁移。`store_schema` 2。

## 用例

- `tests/cases/001-history.yaml`：记录两条 → 打开 → 搜索 → 按索引提交。
- `tests/cases/002-pinyin-ocr-search.yaml`：汉字拼音首字母缩写与图片 OCR 文字多词联合检索。
