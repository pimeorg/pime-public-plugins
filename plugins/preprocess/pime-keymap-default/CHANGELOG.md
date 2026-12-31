# Changelog

## 1.5.3

- `Alt` 与 `Alt + Shift` 英文符号联动完善：按住 `Alt + Shift` 时严格优先输出对应上档英文半角符号（`! @ # $ % ^ & * ( ) : + < _ > ? ~ { | } "`），不被宿主未上档字符文本覆盖。

## 1.5.2

- 组词内联直插增强：按住 `Alt` 配合功能键（空格、回车、Tab、`-`/`=`、`` ` ``）、主键盘/小键盘数字键 `0-9` 及半角标点运算符时，统一输出 `inline_text`（数字键同步输出 `inline_digit`）直接混入候选栏预编辑，不触发上屏、翻页或字形过滤。

## 1.4.2

- 随共享 SDK (`pimeplug`) 底层性能优化重编译：非递归 CBOR 跳过与单遍游标、内联字节比较、O(1) 音节哈希表与零额外拷贝分页缓存。

## 1.3.0

- 翻页别名：主键盘 `-`/`=` 与数字键盘 `-`/`+` 分别映射为 `pageup`/`pagedown`，
  与大多数桌面输入法一致。v 模式表达式里的 `-`/`+` 仍作为运算符（由 format 判定）。

## 1.2.0

- `digit` 动作同时发布 `digit` 键值（0–9），format 可据此做数字选词。

## 1.0.0

- 首个版本：默认键位到链内动作的映射（backspace/delete/enter/escape/space/tab）。

## 1.1.0

- 新增候选导航动作：方向键、PageUp/PageDown、Home/End。
- 新增 `digit`、`shift`、`capslock`、`backtick` 动作。
- 新增设置 `candidate_keys`、`number_selects_candidate`。
- 修正 README 中 `handled` 的描述：键位映射不吞键，`handled` 恒为 false。
