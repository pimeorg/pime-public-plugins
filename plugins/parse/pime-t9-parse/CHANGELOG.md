# Changelog

## 1.0.4

- 随共享 SDK (`pimeplug`) 底层性能优化重编译：非递归 CBOR 跳过与单遍游标、内联字节比较、O(1) 音节哈希表与零额外拷贝分页缓存。

## 1.0.0

- 首个版本：九键（2–9，`1` 为音节分隔）与 14 键（a–n）键码累积。
- 提交阶段契约：`state` 清空、workspace 保留键码。
- `settings.grouping` / `settings.max_codes`。
