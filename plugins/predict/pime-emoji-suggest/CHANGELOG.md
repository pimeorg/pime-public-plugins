# Changelog

## 1.0.2

- 缓存最近上下文后缀匹配结果，避免每键重复扫描 `emoji.tsv`。

# CHANGELOG

## 1.0.0

- 新增：按上下文末词最长后缀匹配表情，starter 表 `assets/emoji.tsv`。
- 新增：无 surrounding 时退回 `pime-learn-user-dict/last`。
