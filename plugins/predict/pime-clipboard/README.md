# pime-clipboard

`predict`（Lua）：剪贴板历史。文本、HTML/RTF 富文本、图片与文件列表都进入历史；
宿主负责平台剪贴板与字节缓存，插件负责顺序、分类、过滤、备注、保留策略与提交。

## 事件

| `event.type` | `action` | 行为 |
|---|---|---|
| `clipboard` | 0 | UPDATE：`text` 是宿主投递的 `k=v` 记录（`op=add`），插入历史；不带记录前缀时按纯文本兼容 |
| `clipboard` | 1 | OPEN：清空查询，输出全部 `show_candidates` |
| `clipboard` | 2 | CLOSE：清空状态并隐藏 |
| `clipboard` | 3 | SEARCH：`text` 是完整查询串，过滤后重发候选 |
| `clipboard` | 4 | PIN：切换 `index` 条目置顶 |
| `clipboard` | 5 | DELETE：删除 `index` 条目 |
| `clipboard` | 6 | FILTER：0 全部 / 1 文本 / 2 图片 / 3 链接 / 4 文件 / 5 收藏 |
| `clipboard` | 7 | COMMAND：`text` 是 `k=v` 记录，`op` 为 `note`/`edit`/`used`/`batch`/`clear_unpinned`/`set_title`/`import`/`refresh` 等 |
| `candidate` | — | 按 `index` 提交；纯文本提交原文，富文本/图片/文件提交带回执的记录，由宿主写回剪贴板 |
| `key` | — | PageUp/PageDown/Up/Down 重发列表；Esc 关闭 |
| `text` / `reset` | — | 结束列表 |

候选的 `text` 是预览（按 `preview_chars` 截断），`comment` 是类型标签，
`label` 是给宿主的原样记录（`id/kind/sub/pinned/image_file/...`）。宿主据此绘制
缩略图、颜色块、来源应用与时间，并执行复制/粘贴、打开链接、另存图片等动作。

## 记录

宿主投递的字段（percent-encoded）：`id kind sub text preview text_file html_file
rtf_file files_file image_file thumb_file color app app_path note url url_title
img_w img_h fc time bytes use pinned`。正文超过 `inline_chars` 时 `text` 为空，
`text_file` 指向宿主缓存；历史里始终保存预览。图片/文件的实际字节在宿主缓存，
插件只存相对路径，备份可整体搬移。

## Settings

| key | 类型 | 默认 | 说明 |
|---|---|---|---|
| `enabled` | bool | true | 关闭后不记录、不弹出 |
| `paused` | bool | false | 暂停记录，仍可查看与粘贴 |
| `capture_text` / `capture_images` / `capture_files` | bool | true | 采集类型 |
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
| `hotkey` | enum | win_v | win_v / alt_v / ctrl_alt_v / off |
| `fetch_url_titles` | bool | false | 后台抓取网页标题 |
| `double_copy` | enum | none | 700ms 内两次 Ctrl+C 时固定 |

## Store

`history` → JSON 数组；每条包含 `id/kind/sub/text/preview/text_file/html_file/
rtf_file/files_file/image_file/thumb_file/color/app/app_path/note/url/url_title/
img_w/img_h/file_count/time/bytes/use/pinned`。旧版的字符串数组和 `{text,pinned}`
在读取时自动迁移。`store_schema` 2。

## 用例

`tests/cases/001-history.yaml`：记录两条 → 打开 → 搜索 → 按索引提交。