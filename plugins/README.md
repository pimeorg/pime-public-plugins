# 插件索引

> 由 `python tools/check_plugins --write-index` 生成，不要手改。

执行顺序以方案链记录为准。「前驱」只是导入插件时的默认落点；前驱不存在或未声明时，按 role 落到该 role 的最后一条之后。

| role | 前驱 | id | runtime | version | 说明 |
|---|---|---|---|---|---|
| `format` | `pime-clip-code` | `pime-candidates-format` | wasm | 1.7.9 | 候选与组合收尾：展示候选、空格/数字选词、Esc 取消 |
| `learn` | `pime-predict-context` | `pime-app-mode` | wasm | 1.0.4 | 学习：按应用记忆中/英输入模式 |
| `learn` | `pime-app-mode` | `pime-learn-frequency` | lua | 1.0.0 | 学习：按提交记录词频，写入插件私有 KV |
| `learn` | `pime-candidates-format` | `pime-learn-user-dict` | wasm | 1.2.2 | 用户学习：追加日志、衰减、近期选择、退格撤销、连续造词、上下文二元组 |
| `parse` | `pime-keymap-default` | `pime-cangjie-parse` | wasm | 1.0.4 | 仓颉：累积字母码并写入 workspace |
| `parse` | `pime-keymap-default` | `pime-english-parse` | wasm | 1.0.4 | 英文：累积字母与撇号，保留原码大小写 |
| `parse` | `pime-keymap-default` | `pime-pinyin-parse` | wasm | 1.10.4 | 全拼解析：音节切分、按音节预算的多处纠错、触点邻键纠正、预编辑音节跳光标、内联数字标点与网址模式 |
| `parse` | `pime-pinyin-parse` | `pime-shape-parse` | wasm | 1.0.2 | 解析：识别 u 拆字前缀与反引号字形筛选前缀 |
| `parse` | `pime-keymap-default` | `pime-t9-parse` | wasm | 1.0.4 | 九键/14 键：累积键码（1 为音节分隔）并写入 workspace |
| `parse` | `pime-keymap-default` | `pime-wubi-parse` | wasm | 1.1.4 | 五笔：累积字母码并写入 workspace 供词表翻译 |
| `predict` | `pime-emoji-suggest` | `pime-clip-code` | wasm | 1.0.2 | 预测：从光标周边/剪贴板提取 4-8 位短信验证码 |
| `predict` | `pime-clip-code` | `pime-clipboard` | lua | 2.4.0 | 预测：智能剪贴板与百宝箱（Fluent 2 多态卡片流/高清横幅图片/代码凹槽/离线OCR/连续粘贴队列/百宝箱），支持拼音首字母检索 |
| `predict` | `pime-shape-translate` | `pime-emoji-suggest` | wasm | 1.0.2 | 预测：按上下文末词联想表情 |
| `predict` | `pime-learn-user-dict` | `pime-predict-context` | wasm | 1.3.2 | 预测：用户二元组、接续表、三字搭配、字符搭配、末字续字五档联想 |
| `preprocess` | 链头 | `pime-keymap-default` | wasm | 1.5.3 | 默认键位：把控制键映射为链内动作，文本键放行 |
| `preprocess` | `pime-keymap-default` | `pime-punctuation-zh` | wasm | 2.5.0 | 中文标点：中文模式默认中文符号（小数/网址/路径内部保持半角），支持 Alt / Alt+Shift 直出英文半角符号与组词内联混输 |
| `preprocess` | `pime-keymap-default` | `pime-shuangpin-standard` | wasm | 1.2.4 | 双拼四方案（小鹤/自然码/微软/搜狗）：两键合成音节 |
| `rank` | `pime-special-candidates` | `pime-neural-context` | lua | 2.4.6 | V5 Apex-MoE-50M 端到端神经整句混拼/中英混输流式解码 + 1M PQ16 Engram + 3-Head MTP + PDI1 百万词库融合、分层逐词选择、全串纠错、模糊音、光标 FIM 与千人千面动态用户词库 |
| `rank` | `pime-pinyin-translate` | `pime-pinyin-rank` | wasm | 1.6.2 | 拼音候选重排：短词加权后按分数降序 |
| `rank` | `pime-wubi-translate` | `pime-rank-default` | wasm | 1.0.3 | 通用重排：按分数降序、过滤低分、截断 |
| `recognize` | — | `pime-asr-funasr` | lua | 1.0.0 | 语音识别：阿里百炼 FunASR 实时流式识别（DashScope WebSocket） |
| `recognize` | — | `pime-asr-tencent` | lua | 1.0.0 | 语音识别：腾讯云实时语音识别 V2（WebSocket） |
| `recognize` | — | `pime-asr-volc` | lua | 1.0.0 | 语音识别：火山引擎 bigmodel_async 在线流式识别 |
| `recognize` | — | `pime-handwriting-ncnn` | wasm | 1.1.2 | 手写识别：笔迹点经 ml.infer 得到候选（离线） |
| `recognize` | — | `pime-speech-ncnn` | wasm | 1.1.2 | 语音识别：PCM 经 ml.infer 得到候选（离线） |
| `recognize` | — | `pime-speech-sherpa` | native | 1.0.0 | 语音识别：WeaveText 同款 sherpa-onnx 离线识别（流式模型，边说边出字） |
| `service` | `pime-model-manager` | `pime-cloud-hotwords` | lua | 1.0.0 | 服务：Ed25519 签名热词，只下载不上传 |
| `service` | — | `pime-cloud-sync` | lua | 1.0.0 | 服务：词频表增量同步（HTTP，可关闭） |
| `service` | `pime-user-dict` | `pime-dict-packs` | wasm | 1.0.2 | 服务：专业词库包按需启停 |
| `service` | `pime-personal-merge` | `pime-model-manager` | wasm | 1.0.2 | 服务：语音/手写/语言模型目录、启停与声明哈希校验 |
| `service` | `pime-dict-packs` | `pime-personal-merge` | wasm | 1.0.2 | 服务：个人资料跨设备合并（Lamport 版本） |
| `service` | `pime-cloud-hotwords` | `pime-translate-online` | lua | 1.0.0 | 服务：在线翻译能力接入 |
| `service` | — | `pime-update` | lua | 1.0.0 | 服务：检查新版本（HTTP 源，包签名由 core 校验） |
| `service` | `pime-learn-frequency` | `pime-user-dict` | lua | 1.0.0 | 服务：用户词库记录、查询与删除 |
| `translate` | `pime-cangjie-parse` | `pime-cangjie-translate` | wasm | 1.0.2 | 仓颉词典翻译：字母码查词表，整码在前、补全在后 |
| `translate` | `pime-shape-translate` | `pime-english-translate` | wasm | 1.2.3 | 英文翻译：原码在前，前缀补全与拼写建议；中文链内追加英文候选 |
| `translate` | `pime-shortcuts` | `pime-hans-hant` | wasm | 1.0.4 | 简→繁转换：词组优先最长匹配，重写候选文本 |
| `translate` | `pime-shape-parse` | `pime-pinyin-translate` | wasm | 1.10.2 | 全拼词典翻译：分页二进制词库与词级语言模型，产出候选与分数 |
| `translate` | `pime-hans-hant` | `pime-shape-translate` | wasm | 1.0.3 | 拆字查字与字形筛选：u 模式部件码、反引号同组字 |
| `translate` | `pime-special-candidates` | `pime-shortcuts` | wasm | 1.0.3 | 快捷短语与 {date} {time} {weekday} 模板展开 |
| `translate` | `pime-pinyin-rank` | `pime-special-candidates` | wasm | 1.0.3 | 特殊候选：v 数字/算式、日期时间星期、正文算式直接出结果 |
| `translate` | `pime-t9-parse` | `pime-t9-translate` | wasm | 1.0.3 | 九键/14 键翻译：键码串按音节编码匹配词表，产出候选 |
| `translate` | `pime-wubi-parse` | `pime-wubi-translate` | wasm | 1.1.2 | 五笔词典翻译：字母码查词表，产出候选与分数 |
