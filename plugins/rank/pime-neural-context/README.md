# pime-neural-context

神经上下文选词重排、光标中间补全（FIM）与每用户动态个性化插件（Lua + `ml.infer` `ime@1`）。

## 职责

- 挂接在 `pime-english-translate` 之后、`pime-candidates-format` 之前，读取上游候选词及 `context.surrounding_before` / `surrounding_after`，通过原生 `pime_ml_ime` 后端调用本地 `IME-5.5M-Nano V2`（3.86 MB `Q4_G32`）模型执行上下文选词重排与光标中间 FIM 消歧。
- 为每个用户维护完全隔离的三层动态个人习惯档案（L1A 个人词库 + L1B 词级搭配与中英空格习惯 + L2 64 维 INT8 情景语义 kNN-LM），支持退格即时撤销，并通过 `pime.store` 持久化为紧凑二进制块（`IMEP0001`）。
- 无光标上下文且无个人习惯数据时代价为 0（直接透传上游候选，不影响冷启动拼写纠错与单字基准）。

## 模型权重

本地构建前将 `ime_5m_q4.imebin` 放入 `models/ime_5m_q4.imebin`（已被 `.gitignore` 忽略，不提交权重到仓库）。
