# pime-pinyin-translate

`translate` 插件：把原始字母网格映射为候选词与整句。

## 事件

只处理同步 `key` / `text` 事件；不产生命令，只写 workspace。

## 输入

| 键 | 生产者 | 说明 |
|---|---|---|
| `plugin/pime-pinyin-parse/raw` | pime-pinyin-parse | 用户输入的原始字母串（主输入）；翻译不依赖单一预切分 |
| `plugin/pime-pinyin-parse/corrected` | pime-pinyin-parse | 纠错读法（可选）；与字面读法比较后择优 |
| `plugin/pime-pinyin-parse/corrections` | pime-pinyin-parse | 同档纠错读法数组；各自建格后取词典最高分，缺省时回退 `corrected` |
| `plugin/pime-pinyin-parse/syllables` | pime-pinyin-parse | 回退：没有 `raw` 时把各段拼回字母串 |

`pime-pinyin-parse` 仍会输出显示用的切分（完整音节、尾部半音节、单字母），但
translate 只把它当提示，不把它当作唯一的音节边界。

## 匹配

词典键是空格分隔的音节（`wo shi`）。网格的节点是原始字母的每个位置；一个条目
可以从当前位置出发，把它的每个音节依次匹配到一段连续字母上，每段必须是该音节
的前缀：

- **完整**：`wo` ↔ `wo`。
- **半音节**：`zh` ↔ `zhong`，按缺少的字母数罚分。
- **简拼**：一个字母 ↔ 任意以它开头的音节（`w` ↔ `wo/wei/wu`）。
- **模糊音**（`settings.fuzzy`）：`zh/z`、`ch/c`、`sh/s`、`n/l`、`an/ang`、
  `en/eng`、`in/ing`、`ian/iang`、`uan/uang`、`ü/u`，额外罚分。

因为不先固定切分，同一串字母可以同时保留多种解释：`xian` 既能到“先”（完整
音节），也能到“西安”（`xi` + `an`）；`ysh` 既能到“也是”（`y` + `sh`），也能到
“有时候”（`y` + `s` + `h`）；`deg` 既能到“德国”（`de` + `g`），也能到“第二个”
（`d` + `e` + `g`）。哪条路径胜出由下面的打分决定。

## 整句合成

在原始字母网格上做有界束搜索（宽度 16）：词典条目覆盖连续字母，路径按词概率
累加。边按“覆盖的音节数”分桶，每桶保留分数最高的 24 条，避免高频单字把长短语
提前挤掉（`hbg` → `hai bu gou` → 还不够）。分数使用 `log2(词频)`，每个词减去
语料规模常数，再给覆盖字母数更多的词一点内聚奖励：

```
score = log2(freq) - 26500 - 简拼/模糊罚分 + 9000 * (覆盖字母数 - 1)
```

内聚奖励按“字母”而不是“音节”增长，因此少用词、长词的路径优先：`dd` 会给出
“等等”而不是“的 + 的”，`srkl` 会给出“生日快乐”；同时 `zh` 仍优先解释为一个
半音节（这），不会被拆成 `z` + `h` 的“之后”。没有整词时也能拼出“我是中国人”
这类多词组合。

## 字符搭配与次优整句

词与词的接缝处再加一层字符二元搭配分：路径最后一个字与下一个词的第一个字
在 `pinyin.collocations` 中有记录时，按搭配词频给奖励（`collocation_weight`
缩放，封顶 9000，不会压过整词内聚奖励）。这样“你好 + 嘛”会比“年 + 好吗”
更自然地排到前面；把 `collocation_weight` 设为 `0` 即可退回纯词频模型。

束搜索的第二条多词路径标记为 `source: "sentence"`，与普通 `compose` 区分，
UI 可以把它当作“次优整句”单独提供。

## 输出

写入 `plugin/pime-pinyin-translate/candidates`：`array<map>`，每项
`{ text: str, score: uint, source: str, words: uint }`，按分数降序，最多
`settings.max_candidates` 条（默认 640，够"全部"展开用）。`source` 取值：

| 值 | 含义 |
|---|---|
| `dict` | 单个词典词 |
| `compose` | 多个词合成的整句 |
| `sentence` | 次优整句（第二条多词路径） |
| `raw` | 原字母透传（英文/非拼音输入） |
| `corrected` | 纠正读法的候选（仅在纠正胜出时出现） |

纠正读法可来多个：parse 的 `corrections` 数组里每条同档读法都会建一次格，
取词典分数最高者（`corrected` 单条作为旧生产者的回退）。所以结构平票的
`wishi` 会由词典选中 `woshi`（我是），而不是 `waishi`/`wushi`（外食/五十）。

纠正读法只有在比字面读法高 `6000` 分以上才取代字面读法；若字面首选本身就是
覆盖整串的**单个词条**（`words == 1`，如 `xxie → 谢谢`、`xiee → 邪恶`）则不做
纠正——WeaveText 的“完整词条不删字”规则。字面是多词拼接时（`nihhao → 你好好`）
纠正会改变字数，所以要求更大的优势；不足时保留字面读法。

扩展词表后这条规则按词频分档：整词条目的 log2 分数 ≥ `12200`（约等于旧版
16k 词表会收录的常用词）才拥有无条件的纠错否决权；更罕见的整词（例如
`nihhao` 下的 `你还好`）不会阻止纠正，改为先按删去的字母数补回词长加成再比较。
这样扩大了词表，又不会让生僻短语抢走常用词的自动纠错。

`words` 是路径包含的词数，供 rank/format 判断整句与词组。

当输入不是完整拼音串（如 `hello`、`iiii`）且 `english_passthrough` 开启时，
原字母作为最后一条候选追加，并为其预留一个名额，保证英文可以直接上屏；
纯拼音输入不会出现这种候选。

## 资产

`assets/pinyin.dict`：`<空格分隔音节>\t<候选词>\t<词频>`，UTF-8，`#` 开头为注释。
紧凑词表由 `data/pinyin/pinyin.dict` 同步而来，其中 rime-wanxiang 的基础词表
（CC BY 4.0）再合并 `data/pinyin/extra.txt` 的常用短语；补充表也承担无上下文
时的排序选择（`zsh` → 早上好、`gz` → 广州、`sz` → 深圳、句末“吧”，以及
“我在家/一起去吧/一起吃饭吧”短语）。来源、合并规则与许可见
`data/pinyin/SOURCES.md`。

当前词表 181,658 条 / 4,313,455 字节（约 4.1 MB；4 万条单字读音 + 15 万个
词语，外加 `extra.txt` 合并的 42 条、78 条词频改写）。词表超过 core 单次
`asset.read` 的 4 MB 上限，`load_dict()` 以 1 MB 分块读入静态缓冲；静态上限
为 `kDictBytes` 6 MB、`kMaxEntries` 196,608 条。

加载时只解析一次：按首字母建立连续桶，并把条目缓存为 `Entry` 表；按键路径不再
线性扫描整个文本文件。

`assets/pinyin.full.dict`：rime-wanxiang 的全量词语（1,612,329 条 / 约 45 MB），
不参与上面的束搜索扫描，也不映射进线性内存。`assets/pinyin.full.idx` 是它的
稀疏索引：每 4 KB 块记录该块第一条数据行的偏移和读音键（当前 11,526 条 /
829,888 字节）。`load_full()` 只把这份索引和精简词表读进来；按键时先用索引
在内存里二分定位块，再用 `asset.read` 把该块（4 KB + 512 B 窗口）读进滑动
缓冲区，只解析块内的数据行做精确查找（`exact_walk`）。匹配到的行把键和候选词
拷进每次 compose 复位的静态 arena，行数上限与直接候选池相同。

因此精简词表裁掉的词不会消失：只要用户把完整拼音打完，就能从全量词表里精确
命中（例如 `jianyue` → 僭越、`chimeiwangliang` → 魑魅魍魉）。简拼、半音节和
模糊音仍由精简词表的首字母桶处理。45 MB 文件本身不再占用 WASM 线性内存，插件
常驻增量主要是 829 KB 索引和几 KB 滑动窗口；manifest 的 `memory_mb` 从 96
降到 16，作为插件线性内存的动态增长上限（宿主不再预分配固定 app heap，帧缓冲
和插件大表通过 core 的 `pime_host_alloc/free` 按需增长）。搭配表与 LM 静态
缓冲也按实际资产收紧到 560 KB / 1.2 MB。索引由
`tools/pinyin_merge --index-out` 随词表生成，格式见 `data/pinyin/SOURCES.md`。

## Settings

| key | 类型 | 默认 | 说明 |
|---|---|---|---|
| `max_candidates` | int | 640 | 输出条数上限（1–640）。这是"全部"的技术上限，不是显示偏好 |
| `fuzzy` | bool | true | 模糊音开关 |
| `collocation_weight` | int | 500 | 字符搭配分缩放（0 关闭，最大 2000） |
| `english_passthrough` | bool | true | 非纯拼音输入保留原字母候选 |

## 预算

`sync_us: 300`。首次调用会解析 4.1 MB / 181,658 条精简词表和 829 KB 全量词表
索引（均一次性），之后按首字母桶匹配并做束搜索；完整音节另走索引定位 + 单块
读取的精确查找。束宽 16 只决定整句合成保留多少条路径；完整覆盖输入串的词典
条目另存一张按分数排好的表，所以候选可以继续列到 `max_candidates`。
全量词表的按键成本是索引二分 + 最多一次 4 KB `asset.read`；启动耗时不再包含
47 MB 全量词表读取，主要由 core 加载插件时的包哈希（对每个资产文件做
SHA-256）决定。manifest 将 `instructions` 提高到 20M、`time_ms` 提高到 10，
覆盖 64 个字母的最坏输入。单音节输入（`s`、`sh`）会扫描该首字母的全部词条并
产出数百条候选，是最重的路径；插件侧的候选数组遍历已改为单次游标，避免下游
插件按索引重扫数组（见 `pimeplug::ArrayView::Cursor`）。

长输入热路径在词典加载时把读音音节 intern 成 ID，避免每条词重复扫描键串寻找
空格；一次 compose 内缓存相同“输入位置、音节 ID、片段长度”的匹配结果。
`align()` 对同一词条、音节序号和输入位置只扩展累计罚分最低的到达状态；较高
代价的路径具有相同后续选择，不能产生更优边；等价代价保留首次到达顺序。该剪枝
不裁剪候选或改变匹配规则。代价是约 0.9 MiB 匹配缓存及约 2.8 MiB 词条音节 ID。

可用原生模拟器复测（在仓库根目录执行）：

```sh
cmake --build build/native --target sim_pime_pinyin_translate -j
python tests/perf/pinyin_translate_bench.py \
  --sim build/native/sim/sim_pime_pinyin_translate.exe
```

对比基线时加 `--compare <旧版模拟器路径>`。固定种子 `0xD1FF` 生成 1,251 帧，
覆盖全拼、简拼、混输、半音节、随机输入和全部 411 个词典音节。Windows MinGW
Release 15 轮中位数为 5.831 s → 2.375 s（约 2.46×；4.661 → 1.898 ms/帧），
前后输出字节完全相同，SHA-256 为
`cf3216389d7b7d83160d223ed0b60e2617afced94768446ff6f4115b884b713a`。不同批次受
主机负载影响，绝对耗时会波动；比较应使用同机交错运行。时间包含模拟器启动和
一次词典加载摊销；这是原生算法比较，不代表目标设备 WASM 的端到端延迟。

## 用例

`tests/cases/`：`nihao`、`ws` 简拼、`nh`、`wsm` 整句、`hbg` → 还不够、
`dd` → 等等（叠词压过“的的”）、`woshizhongguoren` 多词合成、`zongguo`
模糊音/关闭模糊音、半音节前缀、无命中；网格保留多重切分的 `ysh`（有时候
可见）、`xian`（西安可见）、`deg`（第二个可见）；以及无上下文排序的
`zsh` → 早上好、`gz` → 广州、`sz` → 深圳、`yiqichifanba` → 一起吃饭吧、
`wozaijia` → 我在家；字符搭配开关（`nihaoma` 第三候选 `你好嘛` vs `年好吗`）、
英文原字母候选（`hello`、`iiii`）与关闭透传。
