# Changelog

## 1.7.0

- 新增字级 bigram+trigram 上下文语言模型资产 `pinyin.lm`（`tools/lm/build.py`
  从词表统计词内相邻字，Q8 条件对数概率）。排序时读取宿主
  `context.surrounding_before` 的光标前 1~2 个汉字，按 P(候选首字 | 前文) 给
  候选加分（毫比特单位，罚分上限 9000），用于同音歧义消歧（「咨」+xun 首选
  「询」，「答」+an 首选「案」）。
- 无上下文时严格 no-op，候选分数与顺序与旧版逐字节一致。
- 新设置 `context_lm_weight`（默认 1000，0 = 关闭并跳过载入）。

## 1.6.3

- 长输入热路径优化：词典加载时 intern 音节，查询期缓存相同的音节片段匹配，
  对多音节条目用按音节/输入位置的代价支配剪枝，避免重复递归状态；不改候选
  评分、边上限、稳定顺序或匹配规则。
- 对 1,251 个全拼、简拼、混输、随机串及全部词典音节输入，与旧构建逐帧输出
  CBOR 完全一致；Windows 原生模拟器基准约 2.4× 提速（环境与数据集见 README）。

## 1.6.0

- 纠正读法改为多候选：读取 parse 的 `corrections` 数组，对每个同档读法各建
  一次格、取词典分数最高者；`corrected`（单条）作为旧生产者的回退。
  这样结构平票的纠正交给词典定，`wishi` 取 `woshi`（我是）而不是
  `waishi`/`wushi`（外食/五十）。
- 选择时沿用最终裁决的短输入词长加成，保证与取用逻辑一致。
- `sync_us` 由 300 提到 600：仅在出现纠正时多建至多几条格，常规输入不变。

## 1.5.1

- 全量词表改用 `asset.map` 零拷贝指针：core 把 `pinyin.full.dict` 直接读进
  WASM 线性内存，返回 guest 内地址，插件当只读指针使用。去掉 48 MB 静态
  缓冲（`kFullDictBytes`）和 4 MB 分块的 CBOR 拷贝；core 侧也不再保留 47 MB
  的 host 缓冲（open 变懒加载，map 时直接落盘→guest）。
- `memory_mb` 仍为 96：WASM 实例的线性内存堆按 manifest 的 `memory_mb` 分配，
  这块零拷贝区域就放在同一堆里。
- 行为不变（查找结果、排序、用例全部通过）；启动耗时主要由 core 加载插件时
  的包哈希决定，本版基本持平。

## 1.5.0

- 新增 `pinyin.full.dict` 资产：rime-wanxiang 全量词语（1,612,327 条，约
  45 MB）。精简词表裁掉的词不再无法输入——完整拼音会在全量词表上做排序后
  的二分精确查找，简拼/半音节/模糊音仍走原来的首字母桶。
- 精确查找按完整音节切分枚举，并用词表前缀剪枝；正常输入每键只有个位数次
  查找，按键开销与 1.4.0 持平。启动时多读约 45 MB（一次性）。
- manifest `memory_mb` 32 → 96；`load_dict()`/`load_full()` 按 4 MB 分块读取
  大资产。
- 整词命中优先：完整词表里存在的短语（如 `nihaoma` 的“你号码”“你好嘛”）
  现在按整词参与排序，可能排在单字拼合的候选之前。
- 用例：新增 `jianyue` → 僭越（仅全量词表存在）；调整 `nihaoma` 的两条
  排序用例以覆盖整词命中。

## 1.1.0

- 修复：`CMakeLists.txt` 的 `ASSETS` 补上 `assets/pinyin.collocations`。该
  文件自本版起就声明在 manifest 里，但构建清单漏了，打出的包缺它；插件在
  `collocation_weight != 0` 时 fail-closed 返回 `PIME_NOT_FOUND`，宿主的链
  会因此在第一个 translate 插件中断。
- 新增字符二元搭配模型：`pinyin.collocations` 资产（由词表生成，14k 字对），
  在词边界按搭配词频加分，`collocation_weight` 可调（0 关闭）。
- 次优整句：束搜索第二条多词路径标记为 `source: "sentence"`。
- 非纯拼音输入保留原字母候选（`source: "raw"`），并预留候选名额，
  `english_passthrough` 可关闭；纯拼音输入不受影响。
- 候选新增 `words` 字段，供 rank/format 区分整句与词组。
- 新增 `tools/collocations/build.py` 生成搭配表。
- 新增 4 条用例：搭配开/关排序、英文原字母、关闭透传。

## 1.0.0

- 首个版本：音节串前缀查词典、精确命中加权、workspace 候选输出。
- 音节级匹配：完整音节、尾部半音节前缀、单字母简拼（`ws` → 我是）。
- 模糊音：`zh/z`、`ch/c`、`sh/s`、`n/l`、`an/ang`、`en/eng`、`in/ing` 等。
- 音节网格上的有界束搜索，支持整句合成（`wsm` → 为什么，其次“我什么”）。
- 翻译改为原始字母网格：不再要求 parse 的单一预切分，同一串字母同时保留
  完整音节、半音节、简拼与多重边界（`xian` → 先/西安，`ysh` → 也是/有时候）。
- 边按覆盖音节数分桶（每桶 24 条），长短语不会被高频单字提前剪掉；
  `hbg` → 还不够 首位，`bzd` → 不知道，`zmy` → 怎么样。
- 内聚奖励改为随覆盖字母数增长（`9000 * (letters - 1)`），既保留整词优势，
  又不会让 `zh` 被拆成 `z`+`h` 的“之后”压过“这”。权重足以让 `dd` 给出
  “等等”而不是两个字频极高的“的”叠加，也让 `srkl` → 生日快乐。
- 束宽从 8 提高到 16；新增 `candidates_include` 用例断言。
- 词表升级为 20k 条带词频的 rime-wanxiang 紧凑词表（CC BY 4.0，见
  `data/pinyin/SOURCES.md`）；加载时建立首字母桶索引。
- 新增 `data/pinyin/extra.txt` 与 `tools/pinyin_merge`：把晚安、生日快乐、
  天安门、女孩、绿色等聊天高频短语并入词表，补充表可提高也可下调词频，
  合并幂等。
- 新增多场景实测用例：`dd` → 等等、`woshizhongguoren` 两词合成；
  Android MuMu 实测覆盖全拼短语、四字母简拼、模糊音和 `xian` 多重切分。
- 处理无上下文 LM 时的同键歧义：补充表提高 `早上好`、`广州`、`深圳`、`吧`
  的词频，并以短语条目加入 `我在家`、`一起去吧`、`一起吃饭吧`。`zsh` →
  早上好、`gz` → 广州、`sz` → 深圳、`yiqichifanba` → 一起吃饭吧、
  `wozaijia` → 我在家 均为首位；词表 20,069 条。
- 新增 5 条对应回归用例，共 61 条用例通过。
- 新增 `pimeplug/memory.hpp`：freestanding wasm 的弱 `memset/memcpy/memmove`，
  避免未解析的 `env` 导入。
