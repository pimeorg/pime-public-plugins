# Changelog

## 1.3.2

- 先检测组合态再加载资产与读取上下文，使用数组单遍游标。

# CHANGELOG

## 1.2.1

- 修复：宿主报告的上下文为空串时（光标在字段开头），不再回退到
  `plugin/pime-learn-user-dict/last`。空报告是「光标前没有可联想的文本」，
  与「宿主不知道光标在哪」不是一回事；只有整帧都没有报告时才回退。
- 修复：光标前文本比 `next_key` 短时，用户二元组档现在也会丢弃。此前只在
  文本够长且尾部不匹配时丢弃，文本过短会漏过去，照样显示旧词的后继。

## 1.2.0

- 增强：联想表由手写小样换成由 17 万词词表生成的全量数据（接续表 53KB、
  三字搭配 42KB、字符搭配 148KB），静态缓冲相应放大到能装下整表。
- 增强：用户二元组档校验 `plugin/pime-learn-user-dict/next_key` 与当前光标前
  文本的尾部是否一致；光标移走后不再显示为旧词学到的后继。
- 新增：三字搭配档（`assets/trigrams.tsv`，取光标前两字的后继），五档来源依次为
  用户二元组、接续表、三字搭配、字符搭配、末字续字。
- 新增：`trigram` 设置（默认开）。

## 1.1.0

- 修复：`CMakeLists.txt` 补上 `ASSETS assets/continuation.tsv assets/collocations.tsv`。
  两个文件自本版起声明在 manifest 里，但构建清单漏了，打出的包没有 `assets/`，
  接续表与搭配模型因此从未生效。
- 增强：联想从单一短语表改为四档：用户二元组、接续表、字符搭配模型、末字续字。
- 新增：`assets/continuation.tsv` 接续表与 `assets/collocations.tsv` 搭配表（懒加载）。
- 新增：`show_candidates` 命令与「组合进行中不联想」守卫。
- 新增：`user_bigram` / `continuation` / `collocation` / `fallback` / `show_command` 设置。

## 1.0.0

- 初版：按光标前文本匹配内置短语表，产出下一词候选。
