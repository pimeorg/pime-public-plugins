# TASK

## 本轮：剪贴板与百宝箱 UI、UX 及内容丰富度全方位重构（2026-12-30）

环境：Windows 11 / MSVC + Ninja / NDK WASM / `pime-core` + `pime-public-plugin` + `pime-win`。
需求：用户反馈当前输入法剪贴板非常难用，要求大幅优化 UI、UX 及其内容的丰富程度。

> 开工前检查：上一轮「V4 端到端神经流式引擎接入与桌面拼音主路径精简」4 项任务已全部勾选；历史遗留「直配候选按预算排序」（4 项）与「CI 接入」（1 项）保持原状，本轮未改动。

- [x] `plugins/predict/pime-clipboard` 升级至 **2.4.0**：补齐 `time` 能力声明并扩容 `max_frame_bytes` 至 512 KB；改为按 UTF-8 字符数而非字节数截断并保留多行缩进与换行预览，文件条目结构化展示文件名与父目录；扩展为 8 类页签（`全部 / 文本 / 代码 / 图片 / 链接 / 文件 / 收藏 / 百宝箱`，全部实时输出计数 `tc`）；精细化语义分类（自动识别编程语言 `lang`、算式 `math`、时间戳 `timestamp`、验证码 `otp`、IP/端点等）；内置 60+ 条「百宝箱」丰富内容库（实时动态模板 `{{date}}`/`{{time}}`/`{{weekday}}`/`{{iso}}`/`{{unix}}`/`{{uuid}}`/`{{clipboard}}`、职场与开发常用语、精选排版符号集、情绪标签化人气颜文字，支持子分类浏览及在「全部」页签按汉字/拼音首字母联合检索）；新增 `op=create` 直接新建条目与 `op=undo` 误删/误清空一键撤销栈
- [x] 更新 8 个 Windows 方案包（`schemes/win/*/scheme.yaml`）版本钉至 `pime-clipboard@2.4.0`，新增 `003-hub-undo-multiline.yaml` 回归测试，通过 `check_plugins --write-index`、`ctest` 原生测试并重新打包 `dist/schemes`
- [x] 宿主呼出可靠性与交互重构（`engine_clipboard` / `engine_main` / `clipboard_io` / `settings_*`）：`CopyChordProc` 实时追踪物理修饰键消除 `RegisterHotKey` `err=1409` 冲突漏触发，扩展 `Ctrl+Shift+V` / `Alt+C` 热键、候选框右键入口与设置页「立即呼出面板」按钮；统一独立焦点与 UIPI TSF 回贴双通道，彻底解决无输入框焦点/终端/英文模式下键盘失灵与点击搜索框误触发数字模式的问题；非空搜索词下自然输入 `0-9` 数字，`Space` 预览/展开而非误贴，`Ctrl+V` 粘贴搜索词，`Ctrl+N` 新建常用语，`Ctrl+Z` / 底栏按钮一键撤销删除或清空；新增 `EvaluateClipInsight` 离线智能洞察（动态模板、色彩空间、短信/OCR 验证码、秒/毫秒时间戳、四则/十六进制算式、纯净链接、JWT 与 Base64）及 18 种文本转换工具
- [x] Direct2D 双栏工作台 UI 重构与全链路验证（`candidate_window` / `pime_win_tests`）：默认 `692 DIP` 主从双栏布局（支持顶栏一键切换 `428 DIP` 紧凑单列），全页签实时角标、百宝箱二级分类胶囊、保留换行的多行文本与等宽代码卡片、宽幅比例图片缩略图与内联 OCR 摘要、结构化文件卡片、日历级相对时间；右侧实时详情检视器内置 Direct2D 代码语法着色、智能衍生结果一键粘贴卡、三格式色彩胶囊、高清图片+可滚动 OCR 框与四键快捷动作栏；扩充 `pime_win_tests` 通过并热重启现网引擎实测

## 本轮：V4 端到端神经流式引擎接入与桌面拼音主路径精简（2026-12-28）

环境：Windows 11 / MSVC + Ninja / NDK WASM / `pime-core` + `pime-public-plugin` + `pime-win`。
需求：将 V4 端到端神经流式输入引擎（整句混拼、实时中英混输、物理 QWERTY 拼音/英文贝叶斯纠错、可开关模糊音、任意位置光标 FIM、千人千面动态用户词库与实时上屏学习）接入 PIME 桌面拼音方案，并精简默认主路径中的冗余传统词典/重排/英文/预测/学习插件（全部保留在 `plugins/` 目录不删除，仅移出桌面默认 `pinyin` 主链）。

> 开工前检查：上一轮「神经上下文选词重排、光标 FIM 与动态每用户习惯引擎接入」4 项任务已全部勾选；历史遗留「直配候选按预算排序」（4 项）与「CI 接入」（1 项）保持原状，本轮未改动。

- [x] `pime-win` 原生 V4 后端与宿主适配：接入 `src/backends/ime/ime_engine_v4.{h,c}`（MSVC C11 `/O2 /arch:AVX2` 零警告编译），升级 `pime_ml_ime.dll` 按文件魔数自动兼容 **V3 (`IMEB0001`)** 与 **V4 (`IMEB0002`)** 双格式并补齐 `info` / `decode` / `score` / `predict` / `observe` / `undo` / `user_dict_*` / `profile_*` 完整 CBOR 接口；更新 `core_engine.cpp`，使设置页用户词典 CRUD（`UserDictList/Set/Delete/Clear`）在精简 V4 链下自动路由到 `pime-neural-context` 并通过 `usr_ver` 实时热同步，同时为旧用户 `AppData\Local\PIME\schemes\pinyin\custom.cbor` 增加自动回退到随包 V4 方案链的兼容保护
- [x] `plugins/rank/pime-neural-context` 升级至 **2.0.3**（`after: pime-special-candidates`，新增 `output.emit`）：作为桌面拼音链独立主解码器直接读取 `pime-pinyin-parse/input`，内置双资产 `assets/jianpin_phrases.tsv`（323 KB / 22,517 条纯神经链式概率简拼跨度）与 `assets/en_words.tsv`（214 KB / 17,295 词精选英文词库）；实现全量实时中英混输（`zhongwenheenglish → 中文和English`、`kanyixiaapi → 看一下API`、`dakaiterminal → 打开Terminal`、`shiyongchatgpt → 使用ChatGPT`）、零纠错保底 + 2048 节点 Prefix-Tree + 拼音/英文贝叶斯纠错（`weixn → 微信`、`shurfua → 输入法`、`beijign → 北京`）与 4 组可开关模糊音、默认开启的任意光标位置 FIM 2–4 字贪心词级无拼音联想（`双方达成| → 协议/共识/战略合作`）与右侧 `after` 句界裁剪；配合 `core_engine.cpp` 自动归档旧版 `custom.cbor`（解决设置页修改模糊音/纠错/模型档位不生效缺陷）、`settings_draw.cpp` 补全 V4 设置中文标签与 `text_service.cpp` 追踪 `reported_after_`；内置双档 V4 权重 `ime_v4_mini14m_q4.imebin`（默认，9.9 MB）与 `ime_v4_moe32m_q4.imebin`（19.4 MB）
- [x] 精简桌面 `schemes/win/pinyin/{chain,scheme}.yaml`（**22 → 15 个插件**）：将 7 个已被 V4 端到端原生取代的传统插件移出默认主链（`pime-pinyin-translate`、`pime-pinyin-rank`、`pime-english-translate`、`pime-predict-context`、`pime-learn-user-dict`、`pime-dict-packs`、`pime-personal-merge`，源码与独立插件包均完整保留于 `plugins/`，双拼方案不受影响）；`pime-pinyin-parse` 设置 `auto_correct: false, tap_correct: false`，仅作为纯净组词缓冲与 URL 模式开关
- [x] 全链路校验与回归：`check_plugins --write-index` 43 个插件 **0 error**；WASM `pime_schemes` 重装配完成（`pinyin.cbor + 15 plugin(s)`）；`pime-win` `pime_win_tests.exe` **7/7 全部通过**（覆盖 V4 整句混拼、中英混输 `bangworeviewyixiazhegepr → 帮我review一下这个PR`、`UserDictSet` 热同步、拼音/英文纠错、上下文消歧与剪贴板/词典回归）；真实 `pime.exe --keys` 针对现网 `AppData\Local\PIME` 升级实测启动 31–62 ms，`pin'y → 拼音`、`woyongpython → 我用Python`、`wozenmeganjuezhemoxingxiaoguohenchane → 我怎么感觉这模型效果很差呢`、`beijign → 北京(纠错)`、`pyhton → Python(纠错)`、`nihao{SPACE} → 你好`、`nihao{ENTER} → nihao` 全部符合预期

## 本轮：神经上下文选词重排、光标 FIM 与动态每用户习惯引擎接入（2026-12-27）

环境：Windows 11 / MSVC + Ninja / NDK WASM / MinGW native / `pime-core` + `pime-public-plugin` + `pime-win`。
需求：将自研超小中英混输上下文预测模型（`IME-5.5M-Nano V2`，3.86 MB `Q4_G32`）与三层动态个人习惯引擎（L1A 词库 + L1B 词级搭配/中英空格习惯 + L2 64 维 INT8 情景语义 kNN-LM + 退格撤销）挂接到 PIME 桌面拼音链并完成真实宿主联调。

> 开工前检查：上一轮「共享 SDK 与热路径插件极限低延迟优化」4 项任务已全部勾选；历史遗留「直配候选按预算排序」（4 项）与「CI 接入」（1 项）保持原状，本轮未改动。

- [x] `pime-core` 两项关键修复：`host_bridge.cpp` 加载 `models[]` 时优先解析 `<package_dir>/models/<path>`（回退 `assets/`）；`generation.cpp` 将 `permission_.declare(...)` 提前到 `instance->init()` 之前，使插件在 `pime.init()` 内可正常调用 `ml.infer` / `store.kv` / `timer`
- [x] 新增 Lua 插件 `plugins/rank/pime-neural-context` 1.2.1（`after: pime-english-translate`，`PimePlugins.cmake` 扩展 `pime_add_lua_plugin` 支持 `MODELS` 打包）：内置双档模型设置项 `model_id`（桌面默认 **32.5M Pro V3** `ime-pro-q4` 21.88 MB，严格隔离 60 题评测 **58/60 = 96.67%**、`gongshi` 六路 **10/10**、`hard_zh` **29/30**、`cn_en` **10/10**、`fim` **9/10**；极速轻量档同步升级为 **5.5M Nano V3** `ime-nano-q4` 3.86 MB，由 Pro V3 在线蒸馏 + 94.6 万条 WeType 整词同音对比 QAT 精调，严格隔离 60 题评测 **54/60 = 90.00%**），支持冷启动零开销透传、光标前/后语境与光标 FIM 重排、同会话 15 秒滚动上屏语境兜底、纯 TSF（零 Hook）空闲回车 `"\n"` 断行信号清空滚动缓存、有上下文时优先读取 `pime-pinyin-translate` 原始词典基础分（默认 `alpha_base_pct=35`）、自动纳入中英混输候选（如 `bug`）、上屏实时学习、退格即时撤销与 `pime.store` 紧凑二进制个人档案（`IMEP0001`）持久化
- [x] `pime-candidates-format` 1.7.3：在 `kCandidateSources[]` 中于 `pime-shortcuts` 后、`pime-english-translate` 前接入 `pime-neural-context`，并新增 `span_str()` 兼容 Lua 插件写入 `workspace` 的 CBOR `Bytes` 字符串字段；同步更新 8 个 Windows 方案包版本钉、桌面 `pinyin` 方案链与全部 11 条链锁
- [x] `pime-win` 原生 `ml.infer` 后端、纯 TSF 光标上下文修复（零 Hook）、候选框置顶 Z-Order 根治与全链路宿主回归：新增 MSVC C11 `/arch:AVX2` 编译目标 `pime_ml_ime.dll`（78 KB，零外部依赖）并增加跨按键前缀 KV-Cache 复用、纯神经概率候选重排 + 停用词二元拦截 + `0.60` 余弦门控 L2 kNN-LM + 基础分尖峰截断（**`Pro V3` 1.33 ms/call**，多用户隔离与 ABI 测试 7/7 全部通过）；修复 `candidate_window.cpp` `ShowAt()` / `ShowClipboard()` 仅调用 `ShowWindow` 而不强制 `SetWindowPos(HWND_TOPMOST)` + 幽灵置顶（`WS_EX_TOPMOST` 在 Z-Order 中沉底被 `Notepad4`/`WindowsTerminal` 遮挡）缺陷；修复 `ipc_client.cpp` `Focus()`/`SetMode()` 传空 `commands` 跳过 `DecodeCommands` 导致 `DecodeInputState` 偏移错位缺陷；修复 `text_service.cpp` 长文档 `ReadFromEdge`、无缓冲宿主 `context_before_` 清空、纯 TSF `OnTestKeyDown` 空闲回车发送 `"\n"` 边界信号与首字母刷新；`pime_win_tests.exe` 7/7 全部通过并经真实桌面 `BitBlt` + Z-Order `Z[0]` 实测候选框置顶可见

## 本轮：共享 SDK 与热路径插件极限低延迟优化（2026-12-27）

环境：Windows 11 / MSVC + Ninja / MinGW Release / NDK WASM / pime-core + pime-public-plugin + pime-win。
需求：用户反馈项目延迟过高，要求极限优化内核及其插件，使其在保持 100% 行为与排序等价的前提下几乎无性能损失。

> 开工前检查：上一轮「全链路拼音纠错能力深度优化」4 项任务已全部勾选；历史遗留「直配候选按预算排序」（4 项）与「CI 接入」（1 项）保持原状，本轮未改动。

- [x] 共享 SDK (`shared/cpp/include/pimeplug/`)：8 字节宽 `memory.hpp` 拷贝、非递归 `skip_value()` 与 `MapView::Cursor` / `Frame::workspace_value()` 增量缓存及内联 `Frame::equal()`、`envelope_ok_fast()` + 零额外拷贝 `asset_read_view()`、4 路带 MRU `PageCache` + 懒建二级稀疏 `PDictTopIndex` + `lookup_initials_and_child()` 早停 + 4096 槽 `WordLm` 缓存 + 内联 `cmp_bytes()`、O(1) 2048 槽打包 `pinyin.hpp` 音节/前缀哈希表
- [x] `pime-pinyin-translate` 1.10.2：单遍字典加载、`__builtin_clz` `log2_score` 与 O(1) `last_codepoint`、零排序 O(1) `(syl0, syl1)` 连续区间哈希 `g_pair2_hash` + 按位置 `PosSylMatch` 缓存、O(1) `fuzzy_syllable_prefix` 查表与 `direct_entry_score` 哈希查询、修复纠错试算清空边缓存缺陷并复用胜出纠错格、束搜索上界剪枝与增量前缀检查点 `g_beam_ckpt` 复用、`lookup_initials_and_child` 早停、前缀候选缓存 `g_pcache` 与上下文 LM 懒加载；4 组基准 (`legacy`/`mixed`/`short`/`corrections`) 全部 `outputs_identical=true`
- [x] 高频链路插件优化：`pime-english-translate` 1.2.3（加载期索引 + 二分前缀查找）、`pime-clipboard` 2.2.3（去掉 `remember()` 同步 `store.flush()`、空闲快路径、缓存复用）、`pime-pinyin-rank` 1.6.2（单遍解析候选、常驻写通 store 缓存与存在性探测、有序快路径）、`pime-learn-user-dict` 1.2.2、`pime-candidates-format` 1.7.2、`pime-app-mode` 1.0.4、`pime-emoji-suggest` 1.0.2、`pime-predict-context` 1.3.2、`pime-shape-translate` 1.0.2
- [x] 版本与发布纪律：bump 全部 32 个受影响插件（31 个 WASM + `pime-clipboard`）的 `manifest.yaml` 与 `CHANGELOG.md`，更新 8 个 `schemes/win/*/scheme.yaml` 版本钉，重生成 11 条链锁并更新 `plugins/README.md`；native 361/361、`check_plugins` 0 error、`conformance` ok、WASM `pime_schemes` 与 `pime-win` 7/7 测试及全项目基准全部通过（短词输入 9.55×、错拼纠错 10.28×、51 键长句 12.06×、4096 浏览 18.45×、剪贴板 14.80×）

## 本轮：全链路拼音纠错能力深度优化（2026-12-15）

环境：Windows 11 / MSVC + Ninja / MinGW Release / NDK WASM / pime-core + pime-public-plugin + pime-win。
需求：用户在 Windows 桌面环境下提出优化拼音纠错能力、使其真正好用的需求（解决常见韵母颠倒、邻键误触、跨音节错位、合法音节假阳阻断、纠错后字面候选丢失、中英混输抢占纠错首选及错码污染用户词典等痛点）。

> 开工前检查：上一轮「Windows 剪贴板功能、性能与 UI/UX 全面升级」6 项任务已全部勾选；历史遗留「直配候选按预算排序」（4 项）与「CI 接入」（1 项）保持原状，本轮未改动。

- [x] `pime-pinyin-parse` 1.7.0：修复 `common_prefix` 提前决胜压制音节内纠错的排序缺陷（改为按编辑次数 → 音节数 → 音韵/物理编辑权重 → 前缀保留排序，并扩充次优候选输出）；新增跨音节交界颠倒纠正（如 `zemneyang` → `zenmeyang`）、尾部断音节合并纠正（如 `nihap` → `nihao`、`mingtiam` → `mingtian`、`shenem` → `shenme`）及合法音节软纠错候选（`soft_corrections`，覆盖 `zhonggou`、`pengyuo`、`biejing`、`nihaoo`、`shuruga` 等）
- [x] `pime-pinyin-translate` 1.8.0：新增去空格整词精确哈希索引（`g_exact_word_hash`），区分完整音节下的精确整词与前缀拉伸匹配；接入 `soft_corrections` O(1) 整词裁决与单字母冗余删除补偿；实现「纠错候选 + 字面候选」混排兜底并输出 `corrected_raw`
- [x] `pime-pinyin-rank` 1.5.1 与 `pime-english-translate` 1.2.0：为纠错代表候选标注「纠错」提示，按 `corrected_raw` 召回和记录学习词频以避免错拼污染用户词库；中英混输在拼音纠错命中且输入非完整英文词时保留中文首位（避免 `wishi`、`dain`、`saun` 被英文前缀补全抢占）
- [x] 更新 6 个 Windows 方案包版本钉、重生成 3 条链锁（`default` / `shuangpin` / `latin`）、补齐各插件回归用例与真实错拼基准验证，完成 WASM 方案重打包、`pime-win` 构建测试与文档同步

## 本轮：Windows 剪贴板功能、性能与 UI/UX 全面升级（2026-12-15）

环境：Windows 11 / MSVC + Ninja / NDK WASM / pime-core + pime-public-plugin + pime-win。
需求：用户要求将 Windows 剪贴板做好，做到功能完善、性能卓越、UI 美观、UX 体验好。

> 开工前检查：近期各轮任务均已全部勾选；历史遗留「直配候选按预算排序」（4 项）与「CI 接入」（1 项）保持原状，本轮未改动。

- [x] `pime-clipboard` 2.1.0：修复 `mask_secret` Lua 模式失效 bug；增加内存历史缓存、256 字节查表编解码与预计算索引；支持多关键词过滤、20,902 汉字拼音首字母与常见多音字缩写检索、`/` 原样数字检索、图片 OCR 文本索引（`ocr` / `op=set_ocr`）与 `ocr_images` 开关、按 `id` 精准编辑/备注、页签实时计数（`tc`）及运行态暂停切换（`op=set_paused`）
- [x] 8 个 Windows 方案包升级 `pime-clipboard` 版本钉至 `2.1.0`，通过 `check_plugins`、`ctest --test-dir build/native` 并重新打包 `pime_schemes`
- [x] 宿主异步采集与离线 OCR（`clipboard_io`）：剪贴板序号去重 + 防抖合并 + 后台线程编码图片/缩略图/落盘与相同内容哈希零重编码快路径；接入 Windows 原生 `Windows.Media.Ocr` 离线图片文字识别；扩展文本转换（JSON、全平台链接去追踪、PDF 断行修复、空白清理、大小写、Base64、URL 编解码）与 CSS 颜色解析；修复修饰键驻留导致的 `Shift+粘贴` 冲突
- [x] 宿主全局呼出与交互控制器（`engine_clipboard` / `engine_main`）：支持热键开关（Toggle）、`RegisterHotKey` 冲突（`err=1409`）自动回退键盘钩子接管，以及无 TSF 焦点场景（桌面、资源管理器、终端、英文键盘）独立焦点呼出及回贴；`GetGUIThreadInfo` 智能光标定位；延迟安全回贴消除 IPC 竞态；搜索词非空时空格多词检索、`Shift+Enter`/`Shift+1..9` 纯文本粘贴、`Ctrl+C` 仅复制、删除/固定保持选中行、`Alt+Enter`/`F2` 详情预览、点击外部自动收起
- [x] Direct2D 面板视觉与详情视图重构（`candidate_window`）：修复 `thumbnails_` 跨 RenderTarget 域导致 `EndDraw` 失败冻结的 bug，改为内存 WIC 位图 LRU + 容量池化渲染目标；全套像素对齐 D2D 矢量图标、分段胶囊页签与计数、语义标签配色、搜索词高亮、透明色块棋盘格、独立滚轮视口滚动与可拖拽滚动条、顶栏拖拽移动、内联高清大图/长文本详情预览与一键 OCR 提取
- [x] 设置页修复与端到端回归测试（`settings_*` / `pime_win_tests`）：修复「剪贴板」设置页整数滑块拖拽坐标遗漏 `Page::Clipboard` 的 bug，支持 `--page clipboard` 直达剪贴板页，补充打开缓存目录与缓存统计展示，扩充 `pime_win_tests` 全链路自动化回归测试（6/6 套件 100% 通过）并重启引擎实测生效

## 本轮：Enter 恢复「原样上屏」（2026-12-06）

环境：Windows 11 / pime-core + pime-win。用户反馈「拼音没上屏时按 Enter 应该
只保留拼音、输入啥就是啥」，现在有候选时却出了候选词。

- [x] 定位：`5727d04` 把宿主的 Enter 原文提交搬进链时，`pime-candidates-format`
      写成了「提交首候选」，原样上屏只剩「无候选」分支
- [x] format 1.5.5：`enter` 一律提交组合原文（有候选也一样），空格才是选首候选
- [x] rank 1.4.12：`enter` 不再按页首槽位学习（否则回车会被记成一次首候选选择）
- [x] 用例：format `013-enter-commits-raw`、rank `022-enter-does-not-learn`
- [x] 8 个 Windows 方案包版本钉、全部链锁重新生成、`dist/schemes` 重新装配
- [x] native 用例 351/351；`check_plugins` 0 error / 2 warning；conformance ok
- [x] 真实引擎探针：`nihao{ENTER}` → `[commit] nihao`（有候选也不选词）；
      `nihao{SPACE}` → `[commit] 你好`；回车后用户词典仍 0 条

## 本轮：全量词表按需读取（2026-12-05）

环境：Windows 11 / pime-core + pime-win。用户要求只做内存优化第 1 项：
`pinyin.full.dict` 不再整块映射进 WASM 线性内存，改为 `asset.open/read(offset)`
按需读取，降低引擎内存占用。

- [x] 新增 `pinyin.full.idx` 稀疏索引：每 4 KB 块记录首行偏移与读音键，
      11,526 条 / 829,888 字节
- [x] `tools/pinyin_merge --index-out` 随全量词表生成索引，格式与插件一致
- [x] `pime-pinyin-translate` 1.7.3：索引内存二分 + 单块 `asset.read` +
      滑动窗口；命中行复制到每次 compose 复位的静态 arena
- [x] `memory_mb` 96 → 16；全量词表 47 MB 不再进入 guest 线性内存
- [x] core：取消固定 8 MB app heap floor，改为插件 `memory_mb` 上限内的按需
      grow 分配器；新增 `pime_host_alloc/free`，插件自管理动态内存
- [x] `pinyin-translate` 静态缓冲按资产收紧（搭配表 560 KB、LM 1.2 MB）
- [x] 5 个 Windows 方案包版本钉、拼音/双拼链锁重新生成
- [x] native 用例 39/39；三种基准场景输出逐字节一致
- [x] 真实引擎头探针：进程 private commit 287 MB → **48.7 MB**
- [x] README / CHANGELOG / SOURCES / tools 文档同步

## 本轮：剪贴板富功能对齐 DeskBox（2026-12-04）

环境：Windows 11 / pime-core + pime-win。用户要求对照 `_refs/DeskBox` 的剪贴板
功能补齐除 OCR、全局搜索合并、桌面格子之外的全部能力。

- [x] 插件 2.0.0：富条目（文本/HTML-RTF/图片/文件）、`store_schema` 2、旧数据迁移
- [x] 采集策略与保留：类型开关、图片上限、条数、保留天数、内联正文上限
- [x] 敏感模式（脱敏/不记录/正常）、备注/编辑、复用计数、来源应用与时间
- [x] 6 类页签、点击行为、列表密度、页签开关、自定义热键、暂停、连续复制固定
- [x] COMMAND 动作（action 7）：note/edit/used/batch/clear_unpinned/set_title/import/refresh
- [x] 宿主：WIC 图片转码与缩略图、HTML/RTF 字节缓存、CF_HDROP 写回、按内容哈希去重
- [x] 宿主：来源应用、排除应用、双击复制钩子、自定义热键、URL 标题抓取
- [x] 面板：缩略图、颜色块、来源/时间/大小、备注、多选、右键菜单、暂停横幅
- [x] 动作：复制/粘贴、纯文本、文件路径、打开链接、图片另存为、资源管理器定位
- [x] 文本转换：JSON 格式化/压缩、去跟踪参数、修复 PDF 换行
- [x] 批量固定/删除、清空未固定、连续粘贴队列、拖放导入
- [x] 备份导出/导入/清空（设置窗口新增「剪贴板」页）
- [x] `pime.exe --clipboard` 覆盖记录与 COMMAND；方案钉 2.0.0 并重装配
- [x] 端到端：文本/图片/富文本采集、面板缩略图、图片与文本复制回剪贴板

## 本轮：剪贴板历史插件（2026-12-03）

环境：Windows 11 / pime-core + pime-win + NDK WASM。用户要求用 Lua 写剪贴板插件，
按 Win+V 打开历史。

- [x] 新插件 `pime-clipboard`（Lua，predict）：JSON 历史、单行预览、按索引提交原文
- [x] 对齐 DeskBox 的可用部分：输入即过滤、网址/邮箱/颜色/路径/文件/代码标注、
      敏感 token 预览打码；文件按路径文本记录；隐私格式与 Cut 不采集
- [x] 独立剪贴板面板：搜索框、全部/文本/链接/文件/置顶页签、↑↓/数字/回车/
      鼠标选词、Del 删除、Ctrl+P 置顶；置顶/删除/页签走 PIN/DELETE/FILTER 事件
- [x] 8 个 Windows 方案链加入插件并重新装配 `dist/schemes`
- [x] 宿主侧：监听剪贴板、隐藏会话记录、注册 Win+V、数字/空格/回车/点击选词
- [x] `pime.exe --clipboard` 探针：UPDATE / OPEN / Select 输出正确
- [x] 端到端：demo 编辑器按 Win+V 出候选，按 1 提交剪贴板原文
- [x] `check_plugins` 0 error；`tests/conformance/run.py` ok

> 提醒：上一轮「直配候选按预算排序」仍有 4 项未勾选，本轮未改动。

## 本轮：补齐「嗯 / 嗯嗯」（2026-12-03）

环境：Windows 11 / NDK WASM。用户反馈 `en`、`enen` 打不出「嗯」「嗯嗯」。

- [x] 定位：`pinyin.dict` / `pinyin.full.dict` 均无「嗯」；wanxiang 源读音
      （`n`/`ng`）不在 413 音节表内，生成时被过滤，rank 的热词表只能加分
      不能造词
- [x] `extra.txt` 补 `en 嗯 120000`、`en en 嗯嗯 60000`，合并精简与全量词表
- [x] 重建 `collocations.tsv` / `lm.tsv`，同步 `pime-pinyin-translate/assets`
- [x] `pime-pinyin-translate` 1.7.1 → 1.7.2；5 个 Windows 方案包版本钉、
      拼音/双拼链锁重新生成
- [x] WASM 包与 `dist/schemes` 重新装配，宿主 `build/dist` 重新 stage
- [x] native 349/349；`check_plugins` 0 error / 2 warning；两条拼音链
      `chainc --check` 通过
- [x] Notepad4 实测：干净学习库下 `en` → 嗯、`enen` → 嗯嗯；已有学习历史时
      嗯/嗯嗯 分别在第 2/第 3 位，选择后会按学习上移

> 提醒：上一轮「直配候选按预算排序」仍有 4 项未勾选，本轮未改动。

## 本轮：直配候选按预算排序（2026-12-02）

环境：Windows 11 / MinGW Release / NDK WASM；用户要求继续优化拼音插件性能。
保留既有 CI 待办，本轮不处理。目标：候选、分数、稳定顺序与纠错决策不变。

- [x] 保存 1.6.3 原生模拟器基线
- [ ] 直配池按有效预算选择稳定 Top-K；纠错试算只求最高分
- [ ] 补齐预算、模糊音初始化、短码和纠错基准；逐字节对比
- [ ] 原生回归、真实 WASM 构建、方案链锁和 Windows smoke test
- [ ] 版本、文档及实测数据同步

> 用户已确认：保留既有 CI 待办，并推进拼音长输入性能优化。

## 本轮：拼音长输入性能极限优化（效果不变）

环境：当前 Windows 工作区；实现位于 `pime-public-plugin` 的拼音翻译插件，
由 `pime-core` 承载并与 `pime-win` 组合运行。
需求：不改变候选集合、候选得分和稳定排序、简拼/半音节/模糊音语义及插件架构，
尽可能降低长输入按键耗时；先建立可复现基线，再按热点优化并用回归用例验证。

- [x] 建立长输入全拼、简拼、混输的耗时及候选输出基线
- [x] 优化 `build_edges` / `align` 热路径，不改变可观察结果
- [x] 运行拼音插件及整仓关键测试，并比较优化前后候选与性能
- [x] 记录优化原理、性能数据及边界到 CHANGELOG / README / TASK

结果：原生模拟器固定种子 0xD1FF 的 1,251 帧 15 轮中位数 5.831 s → 2.375 s
（约 2.46×）；新旧输出逐字节一致，SHA-256 为
`cf3216389d7b7d83160d223ed0b60e2617afced94768446ff6f4115b884b713a`。
基准脚本：`tests/perf/pinyin_translate_bench.py`。全仓 native 338/338；
WASM 方案构建、拼音/双拼链锁校验及 Windows `--keys` 长输入提交 smoke test 通过。
原生结果不替代真实设备 WASM 延迟测量；CI 遗留待办本轮未处理。

> 开工前检查：上一轮 6 项全部勾选。遗留 2 项未完成（CI 接入、模型权重未入库），
> 其中 CI 一项按用户要求撤回，仍在待办；本轮不处理。

## 本轮：全量拼音词表（完整版）

环境：Windows 11；Python 3.13 + PyYAML；NDK clang/wasm-ld；MSVC + Ninja。

需求：用户反映有词「别的输入法能打、本输入法打不出来」，明确要求「不要裁剪，
要完整版」。全量词表 161 万条 / 47 MB，不可能逐条进 `Entry` 表做每键扫描，
因此保留精简词表做简拼/束搜索，另加全量词表做完整音节的二分精确查找。

- [x] `tools/pinyin_dictgen` 不限条数生成全量词表，`pinyin_merge` 并入
      `extra.txt`，落盘 `data/pinyin/pinyin.full.dict`
- [x] `pime-pinyin-translate` 1.5.0：`pinyin.full.dict` 资产按 4 MB 分块
      读入 48 MB 只读缓冲；完整音节切分枚举 + 有序词表二分查找 + 前缀剪枝
- [x] manifest：资产清单加 `pinyin.full.dict`，`memory_mb` 32 → 96
- [x] 5 个 Windows 方案包版本钉、`dist/schemes` 重新生成、拼音/双拼链锁重新生成
- [x] 宿主 pime-win 重新 stage，`--keys` 复核仅全量词表存在的词（僭越/氤氲/
      缱绻/魑魅/忸怩/茕茕孑立/魑魅魍魉）可出，按键耗时与 1.4.0 持平
- [x] 用例：新增 `032-full-dict-rare-word`；调整 `nihaoma` 两条整词排序用例
- [x] native 用例 306/306；`check_plugins` 0 error；拼音两条链 `--check` 通过
- [x] README / CHANGELOG / SOURCES / data / tools 文档同步

结果：全量词表 1,612,327 条 / 47,208,214 字节，生成 13 s；插件只读入不建表。
`jianyue` → 僭越（第 4）、`chimeiwangliang` → 魑魅魍魉（第 1）等仅全量词表
存在的词可出。启动时多读约 45 MB（一次性，`--keys` 每次新起引擎可见约 +1.2 s），
按键斜率与 1.4.0 相同（长输入约 0.2 s/键，来自既有束搜索，不是全量词表）。

## 上一轮：基于上下文的后续词联想

环境：Windows 11；Python 3.13 + PyYAML；MinGW-w64（native 用例）。
需求：用户提出「优化插件的后续词学习能力，最好能够基于上下文进行联想」，并选择
「插件 + 主机一起动」「扩到几十 KB 全量」。即：

- 学习与预测都应以光标前真实文本为准，而不是会话里「上一次提交」的记忆；
  光标移走、删字后不能再用错上下文。
- 联想表从手写小样扩到由 17 万词词表生成的全量数据（几十 KB 量级）。

- [x] `tools/predict_assets/build.py`：从词表生成接续表、二字搭配、三字搭配
- [x] `pime-learn-user-dict` 1.1.0：记住宿主上报的光标前文本；二元组改以
      光标前尾词为键；预测按上下文取词；撤销记下当时的键
- [x] `pime-predict-context` 1.2.0：校验用户二元组与当前上下文一致；新增
      三字搭配档；静态缓冲扩到能装下全量资产
- [x] 链工作区契约补 `pime-learn-user-dict/next_key`
- [x] 5 个 Windows 方案包的版本钉与 `dist/schemes` 重新生成
- [x] 宿主 pime-win：TSF 空闲轮询光标前后文本，变化时重报 surrounding
- [x] 用例：上下文键二元组、陈旧上下文抑制、三字搭配、大表命中、空宿主报告
- [x] `pime-predict-context` 1.2.1：空宿主报告按「光标前无文本」处理，不再
      回退 `learn/last`；上下文比 `next_key` 短时也丢弃用户二元组
- [x] README / CHANGELOG / 文档同步
- [x] native 用例、`check_plugins`、`chainc --check` 全绿
- [x] 记事本端到端复核：提交「你好」后光标在行尾显示联想条，移到开头联想条消失

结果：native 用例 **305** 条全过；`check_plugins` 0 error / 2 warning（既有
模型权重告警）；两条拼音链 `chainc --check --allow-missing` rc=0；资产
continuation 53,370B/3000 行、trigrams 42,641B/2653 行、collocations
148,332B/11991 行。宿主侧：TSF 无光标 sink，改用 500ms 空闲轮询
（`OnSurroundingTick`），仅在光标前文本变化时上报，并顺带刷新候选条位置；
组合进行中与英文模式不轮询。端到端在 Notepad（RichEditD2DPT）验证：光标
在「你好」之后出现 `我 联想 / 吗 接续 / 的 搭配 …`，Home 到 0..0 后候选条
消失，Ctrl+End 回到行尾恢复。

## 上一轮：单前驱 + 方案链记录

环境：Windows 11；Python 3.13 + PyYAML。
需求：插件顺序要能保证；加第 1 个、第 2 个插件都不能回头改已有插件；不需要
排序 UI；删插件后记录仍然正确。

- [x] 41 个插件 manifest 与 `_template`：删除 `after` / `before` role 白名单，
      改成单个默认前驱 `after: <plugin-id>`（`null` = 链头，省略 = role 兜底）
- [x] 11 条产品链与 8 个 Windows 方案链：按现有顺序给每个条目补 `after`，行为零变化
- [x] `chainc`：数组即执行顺序；跳过 `disabled` 墓碑；只校验锚点更早、存在、无环
- [x] `check_plugins`：同步校验；索引展示 role 与默认前驱
- [x] 新增 `tools/scheme_plugins.py add/remove`：只改目标条目，按前驱/role 兜底插入
- [x] 文档：README、`docs/plugin.md`、`docs/chains.md`、`docs/authoring.md`、
      `docs/structure.md`、`schemes/README.md`、`plugins/README.md`

## 上一轮：方案包组装（Windows 宿主）

环境：Windows 11 + Visual Studio 2022 / NDK wasm32；Python 3.13 + PyYAML。
需求：用户指出方案包（链 + 插件副本）应由插件仓库组织，最终随本仓库 release
发布；现在不发 release，先产出本地组装产物，Windows 宿主从 `dist/schemes` 取包。

- [x] `schemes/win/<id>/`：`chain.yaml` + `scheme.yaml`（pinyin/english 默认；
      双拼四方案、五笔 86、仓颉可选）
- [x] `tools/pack_schemes.py`：chainc 编译链 + 拷插件副本；缺包直接失败
- [x] `pime_schemes` 目标，产物 `dist/schemes/`
- [x] 文档：`schemes/README.md`、README、`docs/structure.md`
- [x] 宿主 pime-win 改为从 `../pime-public-plugin/dist/schemes` 取默认两包

## 更早：收尾 WeaveText 迁移的 5 项遗留

- [x] 全拼音节图、整句、双拼四方案、九键/14 键、五笔 86、仓颉、英文、中英混输
- [x] 排序、学习、联想四档、表情联想、快捷短语
- [x] 繁简、v 模式、日期时间、成对标点、候选格式、u 模式、验证码
- [x] 手写、语音、词库包、模型管理、云端热词、个人资料合并、在线翻译
- [x] 工程：manifest / README / CHANGELOG / 用例 / 链 lock / 校验

## 当前规模

- 插件 **41** 个，产品链 **11** 条（含 1 条可选服务链）。
- native 用例 **305** 条；`check_plugins` 0 error / 2 warning
  （手写、语音模型权重未入库）。

## 遗留 / 已知限制

- [ ] CI 接入 NDK wasm32 工具链与真实包构建：上一轮提交过的
      `.github/workflows/ci.yml` 已按用户要求撤回，仓库当前没有 CI；需要时重新设计
- Lua 插件无运行时模拟器，`pime-cloud-hotwords` / `pime-translate-online` 只做
  静态检查，网络与签名路径由宿主联调覆盖
- 热词/用户词/学习数据都落在各插件自己的 `store.kv`；跨插件共享靠
  workspace 事件（`hotword.update`）而不是共享存储
- 文本数据以仓库内可复现的小型资产为源；大词表、OpenCC、Unihan 形状表由
  `tools/` 生成或按 lock 拉取，不提交生成物
- 语音/手写模型权重不提交，按 `models.lock` 拉取
