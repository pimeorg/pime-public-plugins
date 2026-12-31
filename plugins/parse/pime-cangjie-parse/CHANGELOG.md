# Changelog

## 1.1.0

- 满码溢出与空码保护：挂载 `assets/cangjie.dict` 与 `auto_commit` 设置，输满 `max_code`（默认 5 码）再按字母键时自动顶屏首选字并起新字第 1 码；若为空码则保持原码并发出 `beep`（`handled = true`），消除 TSF 静默吞键死锁。

## 1.0.3

- 随共享 SDK (`pimeplug`) 底层性能优化重编译：非递归 CBOR 跳过与单遍游标、内联字节比较、O(1) 音节哈希表与零额外拷贝分页缓存。

## 1.0.0

- 首个版本：仓颉码累积、退格/清空、`code` workspace 契约。
