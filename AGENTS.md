# AGENTS.md

pime-public-plugin 是 PIME 的**插件与方案包仓库**：所有输入法能力都由 `plugins/<role>/<id>` 下的插件实现，`chains/` 与 `schemes/` 只负责把它们组装成可安装的方案包。契约以实现为准（`pime-core/src/codec/manifest.cpp`、`pime-core/src/host/package.cpp`、`pime-core/schema/cbor/*.cddl`），结构详见 `docs/structure.md`，插件规格见 `docs/plugin.md`。

## 第一原则：插件就是一切

**插件就是一切。** 产品的全部输入法业务都在插件里实现；不在插件之外实现任何输入法逻辑，新能力一律以新插件或插件 `settings` 的形式加入，并遵循「一个插件 = 一个目录 = 一个包 = 一个 id + SemVer」。

## 不可违反

1. **一个插件 = 一个目录 = 一个包 = 一个 `id` + SemVer**：目录名必须等于 manifest `id`（以 `pime-` 开头），父目录名必须等于 `role`。
2. **role / runtime 受 core 约束**：`role` 只能是 `preprocess / parse / translate / rank / format / recognize / learn / predict / service`；`runtime` 只能是 `wasm / lua / native`（默认 WASM；native 仅作可信逃生舱，必须 `trusted: true` 且默认构建关闭）。
3. **包自包含**：运行时不读包外文件；包内只允许 `manifest.yaml`、`plugin.wasm|.lua|.dll|.so|.dylib`、`assets/**`、`models/**`、`SIGNATURE`。跨插件数据走 `workspace`，持久数据走 `store.kv`。
4. **产品是链，不是目录**：产品组合只改 `chains/`（配方 + 锁），不改插件；方案包由 `schemes/` 经 `tools/pack_schemes.py` 组装，不手工拼包。
5. **代配置只认 core 字段**：`{plugins:[{id, version?, alias?, role, settings}]}`，数组顺序即执行顺序；`after` / `workspace` 等仅是仓库元数据，不发给 core。
6. **平台无分支**：插件源码不出现 `#ifdef _WIN32` 一类代码；平台差异由 core 与 manifest `platforms` 承担。
7. **能力显式最小化**：只用 `capabilities` 声明的 host 函数，不直接开 socket / `dlopen` / 读密钥；未声明即被拒绝。
8. **插件间不静态耦合**：依赖别的插件只写 `requires: pime-xxx@^1.2` 并经 `workspace`/`ctx` 通信；禁止 include 或链接另一个插件的源码/二进制。
9. **设置项在 manifest 声明**：`settings`（含 `label`/`description`/`scope`/`order`/`value_labels`）由插件声明、宿主渲染，不在宿主/core 硬编码。
10. **改插件必须 bump 版本**：同一 `(id, version)` 的 `code_hash` 必须稳定；改了代码不升版本，引擎会按 hash 缓存判 `CORRUPT / startup failed`。升级后需重新生成链锁并更新方案里 pin 的版本。
11. **版本与 schema 语义**：`MAJOR` 改动 state/store/config/能力，`MINOR` 兼容新增，`PATCH` 修复；`state_schema` / `store_schema` 迁移时递增。
12. **测试与产物纪律**：每个插件 `tests/cases/` 至少一个用例，无测试不进发布；不提交 `dist/`、`package/`、`*.wasm/*.dll/*.so/*.dylib`、`SIGNATURE`、模型权重、私钥；`trust/` 只放公钥。

## 文档编写要求

- 记录在xxx环境下用户提出了xxx合理需求
- 记录xxx模块的大致设计思路
- 项目根目录下记录xxx当前项目进度
- 当一个任务开工时，先在项目根目录下重新生成TASK.md（检查TASK是否全勾，否则先提醒我），每完成一个TASK，其勾选项应该被勾选

## 构建与测试

- 顶层聚合构建：`cmake -S . -B build -DPIME_CORE_DIR=../pime-core -DPIME_BUILD_TESTS=ON && cmake --build build -j && ctest --test-dir build`。单个插件也可独立构建（`cmake -S plugins/<role>/<id> -B build/<id> -DPIME_CORE_DIR=../pime-core`）。
- 仓库级校验工具：`tools/check_plugins`（目录/清单/包布局/链引用；`--write-index` 生成并校验 `plugins/README.md`）、`tools/chainc`（链 YAML→core CBOR；`--lock` 生成锁、`--check` 校验）、`tools/pack_schemes.py`（组装 `schemes/` 方案包）。
- 改插件的标准流程：改代码 → **bump 版本** → 更新 `schemes/` 里 pin 的 `(id, version)` → `chainc --lock` 重生成链锁 → 由宿主重新构建/装配。
- WASM 插件：freestanding，不得依赖未导入的 host 符号（如 `env.memset`，需自带实现），否则 WAMR 调用即 trap；native 模拟器测不出此类问题，用宿主 `--keys` 复现。
- 测试：单插件 `tests/cases/*.yaml`；一致性/链级见 `tests/`；预算用 `pimebench` 对照 manifest `budget`。

## 提交时机

当是个很大的目标时，自主在做的时候就自主提交；当是个小任务时，必须用户说才提交。
