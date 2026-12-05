# pinyin.dict / pinyin.full.dict 来源与生成

`pinyin.dict` 是 `pime-pinyin-translate` 随包发布的精简词表，驱动简拼
（`ws` → 我是）与整句合成；`pinyin.full.dict` 是同一来源的**全量**词表
（1,612,329 条 / 约 45 MB），只用于完整音节的精确查找，保证精简时裁掉的词
仍能通过完整拼音输入。两者都不是 starter 占位数据。

## 来源

- 数据：**rime-wanxiang**（雾凇拼音配置）的 `zi.dict.yaml`（单字）与
  `jichu.dict.yaml`（词语）。
- 仓库：<https://github.com/amzxyz/rime_wanxiang>
- 本仓库生成时使用的提交：`6ab77371f1ba72154e74645965e53a287ce3cb39`
  （`wanxiang` 分支，2026-11-15）
- 许可证：**CC BY 4.0**（Attribution 4.0 International）。原始数据版权归
  rime-wanxiang 作者所有；本仓库只做格式转换与裁剪，并在本文件与插件 README
  中署名。

## 处理

`tools/pinyin_dictgen` 做以下转换：

1. 语音节去声调（`wǒ` → `wo`），`ü` 写作 `v`（与 `pime-pinyin-parse` 的
   413 音节表一致）。
2. 只保留音节表内的读音；词语的音节数与汉字数不一致的条目丢弃。
3. `(词, 读音)` 合并不同声调的重复行，取最大词频。
4. 取词频最高的 40000 条单字读音与 150000 个词语，按首字母排序。
5. 输出 `<空格分隔音节>\t<词>\t<词频>`，键形如 `wo shi`，便于翻译插件做
   音节级精确/前缀/简拼匹配，而无需在运行时重新分词。

音节表从 `shared/cpp/include/pimeplug/pinyin.hpp` 的 `syllable_list()` 读取
（413 个音节）；旧版工具从 parse 插件源码里找表，表搬走后会静默生成空词表，
两个工具都已改为直接读共享头文件。

生成命令（源文件不入库）：

```sh
python -I tools/pinyin_dictgen \
    --zi /path/to/rime_wanxiang/dicts/zi.dict.yaml \
    --jichu /path/to/rime_wanxiang/dicts/jichu.dict.yaml \
    --singles 40000 --words 150000 \
    --out data/pinyin/pinyin.dict
```

## 常用短语补充

裁剪后的词表会漏掉一批聊天里高频、但在通用语料里排名靠后的短语
（`晚安`、`生日快乐`、`天安门`、`女孩`、`绿色` 等）。这些词不写死在代码里，
而是放在 `data/pinyin/extra.txt`，由 `tools/pinyin_merge` 合并：

```sh
python -I tools/pinyin_merge \
    --base data/pinyin/pinyin.dict \
    --extra data/pinyin/extra.txt \
    --out data/pinyin/pinyin.dict
```

补充表与基础词表同格式。规则：

- `(读音, 词)` 唯一；补充表是权威值，可提高、也可下调已有词频（例如避免
  `女孩` 压过 `你好`）。
- 每个音节必须存在于 parse 插件的 413 音节表，音节数必须等于汉字数。
- 输出按 `(首字母, 读音, -词频)` 排序，保证翻译插件按首字母建连续桶。

补充表还承担一部分**无上下文时的排序选择**。没有 bigram 语言模型时，
`zsh`（早上好 vs 这是）、`gz`（广州 vs 工作）、`sz`（深圳 vs 甚至）、
句末“吧 vs 把”无法靠匹配规则区分，只能调整同键竞争词的数据：

- 把 `早上好`、`广州`、`深圳`、`吧` 的词频提高到与常用双字词同一量级；
- 把 `我在家`、`一起去吧`、`一起吃饭吧` 作为多字短语条目加入，让完整短语
  以一个词的身份参与打分，避免被“高频单字 + 高频单字”拆散。

这些是显式的数据覆盖，不是代码里的特例分支；换用带上下文 LM 的排序插件后
可以撤销。合并是幂等的：在 181,616 条基础词表上新增 42 条、改写 78 条词频，
当前产物 181,658 条 / 4,313,455 字节（约 4.1 MB）。词表超过 core 单次
`asset.read` 的 4 MB 上限，翻译插件改为按 1 MB 分块读取（见插件 README）；
全量词表则整体走 `asset.map` 零拷贝指针。
然后同步到插件资产：

```sh
cp data/pinyin/pinyin.dict \
   plugins/translate/pime-pinyin-translate/assets/pinyin.dict
cp data/pinyin/pinyin.full.dict \
   plugins/translate/pime-pinyin-translate/assets/pinyin.full.dict
```

## 全量词表

`pinyin.full.dict` 是不裁剪的同一份数据：去掉 `--singles` / `--words` 上限
（传一个大于总行数的值），再把 `extra.txt` 合并进去：

```sh
python -I tools/pinyin_dictgen \
    --zi /path/to/rime_wanxiang/dicts/zi.dict.yaml \
    --jichu /path/to/rime_wanxiang/dicts/jichu.dict.yaml \
    --singles 100000000 --words 100000000 --max-word-chars 100 \
    --out /tmp/pinyin.full.dict
python -I tools/pinyin_merge --base /tmp/pinyin.full.dict \
    --extra data/pinyin/extra.txt --out data/pinyin/pinyin.full.dict \
    --index-out data/pinyin/pinyin.full.idx
cp data/pinyin/pinyin.full.dict data/pinyin/pinyin.full.idx \
   plugins/translate/pime-pinyin-translate/assets/
```

输出仍按 `(首字母, 读音, -词频)` 排序，供插件做精确查找；实测 1,612,329
条 / 47,208,247 字节，生成约 13 秒。逐条解析进 `Entry` 表会很慢，所以插件
只把它当只读有序文本。

`pinyin.full.idx` 是插件用的稀疏索引：每 4 KB 块记录该块第一条数据行的
偏移（`uint32` LE）和读音键（`uint8` 长度 + 64 字节，记录共 72 字节），
文件头为 `PFI1` + 块大小 + 条数 + 记录大小（16 字节）。当前 11,526 条 /
829,888 字节。插件二分索引定位块后只 `asset.read` 该块，47 MB 词表不进入
WASM 线性内存。

精简词表的上限仍是插件的静态缓冲：`kDictBytes` 6 MB、`kMaxEntries` 196,608
条（当前用到 181,658 条 / 4.1 MB）。全量词表不再占静态缓冲，也不 map 进
guest 线性内存。

## 字对搭配表

`collocations.tsv` 由 `tools/collocations/build.py` 从词表统计相邻汉字对，取
前 40,000 对（约 520 KB），用于合成句的 bigram 打分。更换词表后一并重建并
同步到插件 `assets/`。

## 字级语言模型

`lm.tsv` 由 `tools/lm/build.py` 从同一份词表统计词内相邻字，生成字级
bigram+trigram 条件对数概率（Q8 量化），供 `pime-pinyin-translate` 的
`pinyin.lm` 资产按光标前文本做同音消歧。更换词表后一并重建，并同步到插件
`assets/pinyin.lm`。
