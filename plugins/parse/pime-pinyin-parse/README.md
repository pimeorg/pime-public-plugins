# pime-pinyin-parse

`parse` 插件：把全拼字母流切成音节、纠正常见错拼，写 workspace 并驱动预编辑。

## 事件

| 事件 | 行为 |
|---|---|
| `key` / `text`，`event.text` 为字母 | 追加到内部缓冲，重新切分并纠错 |
| `text` 且无 state（一次传入整串） | 以 `event.text` 作为当前组合串 |
| `text` 带 `event.neighbour` | 触点邻键纠正的候选字母 |
| `key`，workspace 有 `action=backspace` | 删除光标前一个字节 |
| `key`，workspace 有 `action=delete` | 删除光标处的字节 |
| `key`，workspace 有 `action=left` / `right` | 光标在缓冲内左/右移动一字节 |
| `key`，workspace 有 `action=escape` | 清空缓冲 |
| 双拼链：`plugin/pime-shuangpin-standard/consumed=true` | 读取 `syllable` 追加完整音节，忽略原始按键文本 |

缓冲只保留 `[a-z']`，最多 96 字节；`'` 作为音节分隔符，不参与匹配。

切分：先做完整音节最长匹配；某个位置无法成音节时，若剩余整串是某音节的前缀
（`zh`、`h`），保持为一个“半音节”段，供 translate 做前缀匹配；否则按单字母切成
简拼段（`ws` → `["w","s"]`）。

## 自动纠错

只有“原串本身读不成拼音”且“纠正后能读成音节（允许末尾半音节）”时才尝试；
纯简拼（不含元音的串，如 `zsh`、`hbg`、`dhrs`）和已能读的串（如 `xianr`、
正在打的 `shangh`）不纠。

搜索在音节上做，不是对整串盲改一次：**每个音节最多一处修正**，全串预算按
长度给（每 3 个字母一处，最多 3 处），所以两处手误可以分别落在两个音节里。
规则与讯飞、微信的纠错口径一致：

- 删字母、补字母都不动音节首字母；删/补之后还要有打对的字母接着走通，
  只有末尾多按可以例外。
- 多按的字母必须像手滑：与前一个相同（连按）或落在键盘邻键上。
- 漏字母只补 `a e i o u v n g`：补元音可以收尾音节（`nhao`），补 `n`/`g`
  收尾不做，否则会凭空造出 an/ang 一类的模糊音。
- 两个音节交界共用一个字母时补齐（`zhonguo` → `zhongguo`），并且这一读法
  优先于“互换后恰好也成音节”的读法（不会再纠成 `zhongou`）。
- 宿主传 `event.neighbour` 时按触点证据优先；没传时，只在本来读不成拼音的
  串上按 QWERTY 邻键纠正（`zhonh` → `zhong`）。

| 类型 | 例子 |
|---|---|
| `swap` | `zhogn` → `zhong` |
| `delete` | `nihhao` → `nihao`（优先删重复字母） |
| `insert` | `zhonguo` → `zhongguo`（交界共用字母）、`nhao` → `nihao` |
| `replace` | 触点 `nihap` + neighbour `o` → `nihao`；`zhonh` → `zhong`（QWERTY 邻键） |
| 多处 | `dnaewi` → `danwei`、`gogzuuo` → `gongzuo` |

多个候选按“编辑次数 → 保留的输入前缀长度 → 编辑类型”排序；同一条修正拼写
从多条路径走到时只保留一条。编辑类型里“邻键替换”优先于“插入漏字”，因为
插入没有物理证据、容易凭空造音节。
排序后仍平票的读法（如 `wishi` 的 `wo`/`wu` 都能由 i 换邻键得到）不丢，全部
写进 `corrections` 交给 translate 用词典定，`corrected` 只是搜索的首选。

## Workspace

写入（短键）：

| 键 | 类型 | 说明 |
|---|---|---|
| `plugin/pime-pinyin-parse/raw` | text | **用户实际输入**的字母串（预编辑原样显示，不静默改字） |
| `plugin/pime-pinyin-parse/input` | text | 同 `raw`（兼容旧消费方） |
| `plugin/pime-pinyin-parse/corrected` | text | 纠正后的读法（无纠正时为空），translate 拿来比较；搜索自己的首选 |
| `plugin/pime-pinyin-parse/corrections` | array<text> | 同档（同编辑次数、同编辑类型）的纠正读法，如 `wishi` 的 `[wushi, woshi]`；translate 用词典在其中挑最优 |
| `plugin/pime-pinyin-parse/syllables` | array<text> | 原始输入的最大匹配切分，如 `["ni","hao"]` |
| `plugin/pime-pinyin-parse/marks` | array<map> | 纠正标记 `{type, start, end}`（一处一条），偏移相对 `input` |
| `plugin/pime-pinyin-parse/complete` | bool | 原始字母串能否完整切成音节（`ni`/`nihao` 为 true，`goo`/`hel`/`nh` 为 false；v-mode 恒为 false） |
| `plugin/pime-pinyin-parse/abbreviation` | bool | 两段式简拼：完整音节 + 下一个声母（`benj`、`key`、`zhongg`）；`linux`（li+nu+x）等多音节输入为 false |

### 纠正策略

- 预编辑和 `raw` **永远保留用户输入**：`xxie` 就显示 `xxie`，不会变成 `xie`。
- 纠正结果只写 `corrected` + `marks`；`pime-pinyin-translate` 会同时计算
  字面读法与纠正读法，只有纠正读法明显更好（分数高 6000 以上）才采用。
  所以 `xxie` 仍然是「谢谢」（字面缩写），`nihhao` 才纠正成「你好」。

`set_composition.segments[].type`：`0` 正常、`1` 纠正、`2` 半音节/简拼。

读取：

| 键 | 生产者 |
|---|---|
| `plugin/pime-keymap-default/action` | pime-keymap-default |
| `plugin/pime-shuangpin-standard/consumed` | pime-shuangpin-standard |
| `plugin/pime-shuangpin-standard/syllable` | pime-shuangpin-standard |

## 输出

缓冲非空时发 `set_composition`（`cursor` 为插入光标的字节偏移，`segments` 与音节
一一对应）；清空时发 `hide_candidates`。状态保存原串和光标，下一次按键在光标处
插入/删除（`buf` 为空时 `cur`=0）。

## Settings

| key | 类型 | 默认 | 说明 |
|---|---|---|---|
| `fuzzy` | bool | true | 保留位：由 translate 使用 |
| `max_syllables` | int | 8 | 一次切分的音节上限 |
| `auto_correct` | bool | true | 错拼自动纠正 |
| `tap_correct` | bool | true | 触点邻键纠正 |

## 预算

`sync_us: 150`。音节表在 `pime_init` 建一次哈希索引，纠错搜索的每次查表
只做几次探测；搜索节点数有上限（6000），长串乱码不会跑满同步预算。最大匹配
仍是 6 字节 × 8 段，无堆分配。

## 用例

`tests/cases/`：`nihao` 切分、退格、转义清空、分隔符。
