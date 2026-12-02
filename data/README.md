# data/

共享数据的**规范源**。构建时由各插件把需要的文件复制进自己的 `assets/`，运行时
只读包内资产，不读本目录。

## 布局

| 路径 | 内容 |
|---|---|
| `pinyin/pinyin.dict` | 全拼精简词表（`<音节 空格 音节>\t<word>\t<freq>`，18 万条；简拼/整句束搜索用） |
| `pinyin/pinyin.full.dict` | 全拼全量词表（同上格式，161 万条 / 约 45 MB；完整音节精确查找用） |
| `pinyin/lm.tsv` | 字级 bigram+trigram 语言模型（`B`/`T` 两段，Q8 条件对数概率；`tools/lm/build.py` 从词表生成，供 translate 上下文排序） |
| `pinyin/SOURCES.md` | 词表来源（rime-wanxiang，CC BY 4.0）、生成器与裁剪规则 |
| `wubi/wubi.dict` | 五笔 86 starter 词表（`<code>\t<word>\t<freq>`） |
| `cangjie/cangjie.dict` | 仓颉 starter 码表（`<code>	<word>	<freq>`） |
| `english/english.dict` | 英文 starter 词表（`<word>	<word>	<freq>`） |
| `locks/` | 大文件来源与 sha256 的说明 |
| `models/` | 模型分发说明（权重不入库） |

拼音有两份词表：精简词表驱动简拼与整句束搜索，全量词表负责完整拼音的精确
查找，两者都随插件包分发、都在本目录入库（全量词表能按文本 diff，不属于
`assets.lock` 的二进制资产）。五笔/仓颉仍保持 starter 规模。

## 规则

- 规范源在本目录；插件 `assets/` 是构建产物的一部分，内容应与这里同步。
- 本目录只放文本/可 diff 的数据；二进制权重一律走 lock。
- 词表格式：UTF-8，Tab 分隔，`#` 起始为注释；数值字段为十进制无符号整数。
