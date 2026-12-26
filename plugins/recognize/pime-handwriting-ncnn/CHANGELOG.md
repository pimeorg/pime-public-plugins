# Changelog

## 1.1.2

- 随共享 SDK (`pimeplug`) 底层性能优化重编译：非递归 CBOR 跳过与单遍游标、内联字节比较、O(1) 音节哈希表与零额外拷贝分页缓存。

# CHANGELOG

## 1.1.0

- 新增：字槽分组（`touch.group`），多字连写/叠写各自推理并生成拼接候选。
- 新增：包围盒归一化到 0..255。
- 新增：纠正样本学习（`handwriting.correct` → `fix/<wrong>\x1f<right>`）。
- 新增：`groups` workspace 输出；state 增补 `groups`（schema 2）。

## 1.0.0

- 初版：采集笔迹点、调用 ml.infer、id → 字符候选。
