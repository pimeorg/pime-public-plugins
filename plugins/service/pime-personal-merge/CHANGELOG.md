# Changelog

## 1.0.2

- 随共享 SDK (`pimeplug`) 底层性能优化重编译：非递归 CBOR 跳过与单遍游标、内联字节比较、O(1) 音节哈希表与零额外拷贝分页缓存。

# CHANGELOG

## 1.0.0

- 新增：Lamport 版本合并，相同版本按值字节序收敛并计冲突。
- 新增：`merged` / `conflicts` / `total` workspace 输出。
