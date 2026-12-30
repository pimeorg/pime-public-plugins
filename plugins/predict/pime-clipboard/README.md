# pime-clipboard

`predict`（Lua）：智能剪贴板与百宝箱工作台。记录文本、代码片段、HTML/RTF 富文本、图片（含离线 OCR 文字）与文件列表，并内置 68 条动态模板、职场与开发常用语、精选符号集与情绪颜文字。
宿主负责平台剪贴板读写、字节资产缓存、离线 OCR 与智能衍生求值（算式、时间戳、验证码、纯净链接、色彩空间、JWT/Base64 解码与实时模板展开），插件负责有序历史、精细语义分类、多行 UTF-8 预览、多关键词与拼音首字母检索、备注/新建、误删撤销栈、8 类页签计数与提交。

## 事件

| `event.type` | `action` | 行为 |
|---|---|---|
| `clipboard` | 0 | UPDATE：`text` 是宿主投递的 `k=v` 记录（`op=add`），插入历史；不带记录前缀时按纯文本兼容 |
| `clipboard` | 1 | OPEN：清空查询并复位分类，输出 8 类页签计数与列表 `show_candidates` |
| `clipboard` | 2 | CLOSE：清空状态并隐藏 |
| `clipboard` | 3 | SEARCH：`text` 是完整查询串（支持空格多关键词、汉字拼音首字母与多音字缩写、前导 `/` 原样检索；在「全部」页签同时召回匹配的百宝箱模板/符号/颜文字），过滤后重发候选 |
| `clipboard` | 4 | PIN：切换 `index` 条目固定收藏（百宝箱条目固定时自动克隆入个人收藏） |
| `clipboard` | 5 | DELETE：删除 `index` 条目并压入撤销栈 |
| `clipboard` | 6 | FILTER：`0` 全部 / `1` 文本 / `2` 代码 / `3` 图片 / `4` 链接 / `5` 文件 / `6` 收藏 / `7` 百宝箱 |
| `clipboard` | 7 | COMMAND：`text` 是 `k=v` 记录，`op` 支持 `create`/`undo`/`hub_cat`/`note`/`edit`/`used`/`batch`/`clear_unpinned`/`set_title`/`set_ocr`/`set_paused`/`import`/`refresh` |
| `candidate` | — | 按 `index` 提交；静态纯文本直接提交原文，动态模板/外置长文本/富文本/图片/文件提交带回执的记录，由宿主展开或写回剪贴板 |
| `key` | — | PageUp/PageDown/Up/Down 重发列表；Esc 关闭 |

候选的 `text` 是保留换行与缩进的 UTF-8 字符级预览，`comment` 是精细语义标签（如 `代码·C++`、`验证码 849201`、`算式`、`时间戳`、`图片·文`、`模板`、`常用语`、`符号`、`颜文字`、`敏感`），`label` 是给宿主的记录（首条附带 `tc` 8 类页签实时计数、`hc` 百宝箱子分类与 `undo` 可撤销项数）。
