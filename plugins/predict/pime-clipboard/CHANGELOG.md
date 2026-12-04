# Changelog

## 2.0.1

- 打包修订：候选预览默认 80 字符、新增 `double_copy` 设置；重生成 2.0.1
  包与方案链，避免与先前 2.0.0 的 code_hash 缓存冲突。

## 2.0.0

- 历史从纯文本扩展为富条目：文本/HTML-RTF/图片/文件列表；宿主缓存字节，
  插件保存相对路径与预览。旧的字符串数组与 `{text, pinned}` 自动迁移。
- 新增采集策略与保留：`capture_*`、`max_image_mb`、`max_items`、
  `retention_days`、`inline_chars`、`secret_mode`（脱敏/不记录/正常）。
- 新增备注/编辑、批量固定/删除、清空未固定、复用计数、来源应用与时间。
- 新增 6 类页签（全部/文本/图片/链接/文件/收藏）、点击行为、列表密度、
  页签开关、自定义呼出热键、暂停记录、连续复制固定。
- 新增 COMMAND 动作（action 7）：`note`、`edit`、`used`、`batch`、
  `clear_unpinned`、`set_title`、`import`、`refresh`。
- 候选 `label` 改为宿主可解析的 `k=v` 记录；非文本条目提交回执记录，宿主
  负责写回剪贴板。

## 1.0.0

- 首个版本：宿主投递 `clipboard` 事件，插件在 KV 中保存有界历史；
  OPEN 输出候选，按索引提交完整原文，Esc/翻页/输入新内容结束列表。
- 输入即过滤（SEARCH 事件）；候选带网址/邮箱/颜色/路径/文件/代码标注；
  高置信 token 与 `api_key=` 一类标签的预览打码；文件路径按换行文本记录。
- 置顶（PIN）、删除（DELETE）、页签过滤（FILTER，全部/文本/链接/文件/置顶）；
  历史条目改为 `{text, pinned}`，旧的字符串数组自动迁移。