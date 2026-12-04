# Oyama's HRT Tracker — 全项目审计报告

- 日期：2026-12-03
- 审计对象：`/home/haiyan/git/Oyama-s-HRT-Tracker_linux-desktop`，HEAD `bd3f705`
- 上游对照：`SmirnovaOyama/Oyama-s-HRT-Tracker` 本地 checkout `d1a356e`，GitHub HEAD `a593f85`
- 方法：6 个只读并行审计（安全、PK、存储/CLI、Qt/QML、头文件、BSD 清单）；动态 PoC 只在 `/tmp` 的临时 PostgreSQL 集群和合成数据上运行；未修改源码。
- 过程说明：Qt/QML 审计子任务在探测 `--help` 时误用真实配置启动了 GUI（应用没有 `--help` 处理器），拉起并随后停止了托管 PostgreSQL 集群；没有解锁 vault、没有读取健康记录，但启动过程可能应用了待执行的 schema migration。

---

## 0. 结论摘要

1. **静态加密核心成立**：Argon2id KEK、AEAD 包裹 DEK、逐记录 AEAD、AAD 绑定 UUID/版本/算法、KDF 参数绑定、备份信封都按设计实现；动态篡改/降级 PoC 全部被拒。
2. **数据完整性/合并层是坏的**：本地删除不写 tombstone，删除会从备份/另一台设备复活；merge 冲突处理会静默丢弃更新并跨类别回滚；时间戳域、UUID 大小写、legacy tombstone kind 都存在可复现的数据损坏/覆盖路径。
3. **`full` 配置的恐慌锁不可用**：`panicLock()` 没有生产调用方，没有热键，`OYAMA_PANIC_X11` 从未定义，`oyama_panic_start()` 在无后端时仍返回成功。
4. **PK 对齐声明不成立**：发布的对齐数字可复现，但 oral TU 在 C 中恒为 0；compare harness 是 fail-open，不比较 BICA，也没有 oral T 场景。
5. **头文件/API/ABI 有多处契约缺陷**：`pk/api.h` 不能单独编译且没有 `extern "C"`；`compat/algorithm.h` 缺 `<iterator>`；`Error` 不是所有 storage 异常的基类；storage 公共 ABI 随 C++ 标准变化。
6. **文档普遍高估**：PK parity、panic lock、Xen key isolation、备份合并、校准、状态栏、~700 曲线点、C++11 基线都与实现不符。
7. **测试/CI 缺口大**：仓库没有任何 CI workflow；无 ASan/UBSan preset；`pk_smoke_test` 在 Debug/ASan 下 SIGALRM；备份测试没有覆盖冲突/删除传播。

### 严重度统计

| 领域 | Critical | High | Medium | Low | 备注 |
|---|---|---|---|---|---|
| 安全模型 | 0 | 1 | 2 | 9 | 另有 ~13 Info |
| PK 上游对齐 | 0 | 1 | 3 | 6 | — |
| 存储/CLI | 0 | 6 | 12 | 17 | 多数有端到端 PoC |
| Qt/QML | 0 | 7 | 8 | 5 | H1 与安全 H1 重复 |
| 头文件/ABI | 0 | 5 系统性 | ~10 | ~20 | 含编译/ABI 验证 |

---

## 1. Top 发现（跨领域，按风险排序）

### T1. 删除不写 tombstone，已删除数据会复活
- CLI `doses remove` 只调用 `repository.remove()`：`cli/main.cpp:1717-1736`。
- GUI `AppController::removeDose` 同样只调用 `VaultDoseEventRepository::remove`：`app/src/app_controller.cpp:1291-1298`。
- `VaultTombstoneRepository::record()` / `record_many()` 在 CLI/app 中没有调用；tombstone 只在 legacy 导入和 backup 导入时写入。
- 端到端：A 加药 → 导出 → B 导入 → A 删除 → A 再导出（`deletions={}`）→ B 导入，B 上的剂量仍在。
- 影响：README/SECURITY 宣称的 LWW/tombstone 合并对本地删除不成立；删除无法通过备份传播。

### T2. merge 冲突静默且跨类别回滚
- 所有 stamped 类别共用一个 `bool blocked`：`storage/src/backup.cpp:1199`。
- `merge_stamped` 遇到等 stamp 不同内容时只设置 `blocked=true` 并 `return`，不把类别写入 `preview.blocked`：`backup.cpp:1029-1044`。
- events 冲突后，代码把 labs/templates 也恢复成快照（`backup.cpp:1233-1286`），即使它们已经成功合并；统计仍报告 `updated`。
- 影响：导入可能静默丢弃 lab/template 更新，用户看不到冲突；与 README“每类独立验证”相反。

### T3. blocked 类别的 tombstone 回滚是自赋值
- `const auto& original_tomb = state.tombstones;` 是引用，不是拷贝：`backup.cpp:1198`。
- `state.tombstones = original_tomb;`（1241/1263/1285）是自赋值，空操作。
- 被标记 blocked 的类别仍然写入 incoming 删除标记，记录和 tombstone 同时存在；下一次成功合并会把记录删掉。
- 影响：“blocked 类别保持本地数据不变”不成立，删除会延迟生效。

### T4. 时间戳域不一致，CLI 可写入自己读不出的记录
- 编码端允许负/0/未来时间：`storage/src/vault_codec.cpp:380-399, 551-554, 610-613`；CLI 直接透传：`cli/main.cpp:1467-1474, 1695-1700`。
- 解码端拒绝负数：`vault_codec.cpp:127-142`；备份导入要求 `>0` 且 `<= now+5min`：`storage/src/backup.cpp:208-233`。
- 复现：`doses add --updated-at -1` 返回成功，之后 `doses list`/`backup export` 失败；`--updated-at 0` 能导出但自己的导入器拒绝；`settings set --updated-at -1` 会让 settings 永久不可解码。
- 影响：可造成 vault 不可用、备份不可导入；与安全审计的 L6 是同一问题。

### T5. UUID 大小写绕过 LWW
- `is_uuid` 接受大写十六进制：`storage/src/uuid.cpp:45-59`；合并 key 按原始字符串比较：`backup.cpp:1002-1044`；PostgreSQL 的 `uuid` 主键大小写不敏感，`ON CONFLICT (id) DO UPDATE`：`vault/src/vault.c:1012-1016`。
- 结果：大小写不同的同一条 UUID 不会触发 `updatedAt` 比较，后写入的记录直接覆盖；端到端探针里 stamp 1000 的旧记录覆盖了 stamp 4000 的新记录。
- 影响：LWW 完整性可被一个大小写变体绕过；tombstone 也可能匹配不上。

### T6. legacy tombstone kind 与备份合并词表不一致
- legacy 迁移原样复制 `tombstones.kind`（测试种子是 `dose_events`）：`storage/src/legacy_migration.cpp:239-250`。
- 备份合并只认 `events`/`labResults`/`doseTemplates`：`backup.cpp:788-812, 1220, 1244, 1266`；导出原样写 kind：`1544-1549`。
- 影响：旧库的删除标记既不抑制复活，也不随备份传播。

### T7. `full` 恐慌锁不可用
- `AppController::panicLock()` 存在（`app/src/app_controller.h:79`，`app_controller.cpp:737-753`），但只有测试调用：`app/tests/app_controller_test.cpp:335`。
- QML 没有 `app.panicLock()` 调用、没有 `Shortcut`、没有菜单动作；`Main.qml` 只显示 panic 页面。
- `CMakeLists.txt:105-114` 编译了 `security/src/panic*.c`，但从未定义 `OYAMA_PANIC_X11`；`oyama_panic_start()` 在无后端时仍 `started=1; return OK`（`security/src/panic.c:97-124`）。
- 即使定义，`panic_x11.c` 是占位实现，`panic->keycode = 0; /* would parse hotkey; simplified */`（`panic.c:107-112`）。
- 文档把它描述成 `full` 的可用响应路径：`docs/security/panic.md:10-22`、`docs/security/profiles.md:18`、`SECURITY.md:107-108`。
- 影响：被胁迫场景下用户以为有 panic，实际没有；这是本次最严重的“声明与实现不符”。

### T8. PK oral TU 恒为 0
- C 的 `core/src/transmasc/t_oral.c:25-29` 拥有所有口服 T ester，但 `:31-40` 返回 `F=0`，`:53` 把 `k1_fast` 设为 0；`analytic2c` 对 `ka <= 0` 返回 0（`core/src/pk_common.c:66-71`）。
- 上游 `src/domain/transmasc/t-oral.ts:21-46` 对 TU 使用 `F=0.05×toE2`、`Frac_fast=1.0`、`k1_fast=0.4`、`k2=0`。
- 端到端：40 mg oral TU @70 kg，上游峰值约 **591.04 ng/dL**，C 为 **0**。
- `docs/spec/divergences.md:26-28` 声称这是“与上游共享的简化”，与上游代码不符；`docs/spec/pk-model-review.md` 的 10/10 被推翻。

### T9. compare harness fail-open
- `tools/compare/compare.py:19` 只比较 time/E2/CPA/T，不比较 `concPGmL_BICA`；`:68-75` 对 null/error 只打印不计数、不失败。
- 60 场景向量没有 oral T/TU 场景（`tools/compare/upstream-dumper.test.ts:53-195`），但 README 说“every modelled route/ester”。
- 交叉验证生成器也没有 oral T（`tools/pk-crossval/generate.py:195-200`），比较器不检查 CPA。
- 影响：584,865/0 的结果对它的向量是真的，但不能证明 route/ester 全覆盖。

### T10. 明文 HRT 模式落盘
- `UiPreferences::setMode` 写 `QSettings` 的 `ui/mode`：`app/src/ui_preferences.cpp:37-40, 89-95`。
- QSettings 默认目录 0755、文件 0644（动态验证）；模式跨 lock 持久化，会被家目录备份/云同步带走。
- 设计明确说 `mode` 应加密在 vault 记录里（`docs/superpowers/specs/2026-10-31-encrypted-vault-design.md:12-18`）。
- 影响：泄露跨性别方向/HRT 模式，是一个健康相关属性。

### T11. `/tmp` socket 自动发现可被抢占
- `ConnectionConfig::candidate_socket_dirs` 把 `/tmp` 放在最后：`storage/src/connection.cpp:98-117`；`find_socket_dir` 只检查存在性，不检查 owner/类型（119-129）。
- 当真实 socket 不在 `$XDG_RUNTIME_DIR`、`/run/postgresql`、`/var/run/postgresql` 时，另一本地用户可绑定 `/tmp/.s.PGSQL.5432`，在 `db setup` 时接收 vault metadata/密文（拿不到助记词/DEK，但可中间人/DoS/完整性攻击）。
- 影响：跨本地用户边界的 setup 劫持；修复应移除 `/tmp` 或要求显式 `--socket-dir` 并校验 socket owner。

### T12. 普通校验错误清空可见数据
- `AppController::fail()` 清空 `doses_`、`curve_` 和当前读数：`app/src/app_controller.cpp:402-411`。
- 它被用于普通校验失败（Invalid dose `1104-1107`、settings `1194-1200`、remove `1302-1307`），不只是致命 DB 错误。
- 影响：输入一个超大剂量或移除失败，History/Overview 看起来像数据丢了；解锁后没有全局状态栏（`Main.qml:114-135` 没有状态区）。

### T13. 逗号小数 locale 静默截断
- `DoseForm.save()`/extras、`WeightSettings`、`ParamsSettings` 都用 `parseFloat`：`app/qml/DoseForm.qml:98,104,108,120`、`WeightSettings.qml:11`、`ParamsSettings.qml:52`。
- `DoubleValidator` 没有设置 locale；ru_RU 下接受 `2,5`、拒绝 `2.5`；QML `parseFloat("2,5")` 返回 `2`。
- 影响：2.5 mg 静默存成 2 mg；健康数据正确性问题。

### T14. 头文件/API/ABI 契约缺陷
- `core/include/oyama/pk/api.h` 使用 `oyama_pk_params`/`oyama_pk_result`/`oyama_pk_status` 但没有 include `types.h`/`<stddef.h>`；单独 C99/C++11/C++20 编译失败、重复包含失败；没有 `extern "C"`。
- `include/oyama/compat/algorithm.h` 在 C++17+ 使用 `std::size`/`std::data` 但缺 `<iterator>`；单独编译失败。
- `storage/include/oyama/storage/error.h` 声称是“所有 storage 异常的基类”，但 `VaultError`/`LegacyMigrationError`/`VaultCodecError` 直接继承 `std::runtime_error`。
- `oyama::optional`/`string_view`/`fs::path` 在 C++11 是自定义类型、C++17+ 是 std 别名；公共 storage 函数在两种标准下 mangled name 相同但布局不同，混编会静默损坏。
- `include/oyama/security/capture.h` 的 `err` 参数是 `void*`，实现完全忽略；`vchan`/`panic` 是 stub；`string_view::npos` 没有 out-of-class 定义；`vault_crypto.h` 的 wrap nonce 容量契约不清。
- 详见第 5 节。

### T15. 文档/测试/CI 高估
- README 的“machine precision / every route/ester”被 T8/T9 推翻。
- SECURITY/docs 的 panic、Xen key isolation、backup merge、校准、状态栏、~700 曲线点、C++11 基线与实现不符。
- 仓库没有 `.github/workflows`；`CMakePresets.json` 有 3 个 FreeBSD configure/build preset、0 个 FreeBSD test preset；`pk_smoke_test` 在 Debug/ASan 下 SIGALRM；`linux-cxx11` preset 被 `CMAKE_CXX_STANDARD 20` 覆盖。

---

## 2. 安全模型审计

> **Batch B1 status (2026-12-04):** Security H1 (panic lock), M1 (plaintext
> mode), and M2 (`/tmp` socket discovery) are fixed on the working branch
> on this branch. The in-app `Ctrl+Alt+Escape` shortcut works in every
> profile; the full profile adds a real X11 global grab when X11 is available
> and logs the limitation on Wayland/XWayland. The HRT mode is an encrypted
> vault preference (`ui-mode`) with a one-time migration from the legacy
> QSettings key. Socket discovery excludes `/tmp` and accepts only
> `S_ISSOCK`. The B1 review's two Important findings (upgrade mode loss and
> Wayland false success) were fixed with regression tests. Focused B1 matrix
> 12/12; full `build2` ctest 41/42 (only the pre-existing
> `bip39_vault_integration`). Deferred B2: capture guard comm truncation,
> secret zeroization, weak KDF warning, migration directory hardening, silent
> `-migrate` deletion, keyd/vchan docs, backup TOCTOU, config symlink.
>
> **Batch B2 status (2026-12-04):** The B2 security findings are fixed on the
> working branch: capture identity/heartbeat, secret wiping,
> `--allow-weak-kdf`, migration-directory trust/order, config portability and
> permission checks, and honest keyd/vchan docs. The fresh B2 review's two
> Important findings were fixed: config loading now opens with
> `O_NOFOLLOW`/`fstat` and reads from that descriptor (no lstat/open race), and
> migrations use an opened directory plus `openat` per file, require an owner
> of the current user or root, and reject symlinked directories/files; env and
> `--migrations` paths must be absolute. Cheap review minors were also closed
> (wipe-test sensitivity, bad-port fixture, negative KDF parsing plus a
> runtime warning, capture-guard/migration/vchan/man-page documentation).
> Focused matrix 19/19; full `build2` ctest 41/42 (only the pre-existing
> `bip39_vault_integration`). Deferred minors: passphrase intermediate copies,
> backup read error-path plaintext wipe, caller challenge-answer copies,
> capture scan cost and test depth; L5/L8 remain deferred as planned.

### 已验证正确的部分
- KEK：Argon2id13，16-byte 随机 salt，生产参数 3 ops / 64 MiB，范围校验 1..10 / 8..256 MiB；KDF 参数在 meta AAD 中，降级会 unwrap 失败。
- DEK：32-byte 随机，`sodium_malloc`，lock/close `sodium_memzero` + `sodium_free`；从不落盘、不进 argv/env/SQL。
- 记录：逐记录 AEAD，fresh random nonce；AAD = 域前缀 || UUID || version || alg；row swap/header edit 失败。
- 备份：独立 salt，`OYAMAEBK` v1 信封，AAD 覆盖 header+nonce，`mkstemp`+`fchmod 0600`+`fsync`+`rename`，读 `O_NOFOLLOW`；篡改/降级/截断/版本升级全部被拒。
- SQL：vault 查询全部 `PQexecParams`；数据库标识符用 `PQescapeIdentifier`；PostgreSQL 工具用绝对路径 `execv`；托管集群 `--auth-local=peer --auth-host=reject`、`listen_addresses=''`、socket 0700、数据目录 0700、config 0600。
- QML 数据文本使用 `Text.PlainText`；未发现 rich-text/JS 注入路径；无剪贴板调用；密码字段复制为空。

### High
- **H1 panic lock 不可用**（见 T7）。

### Medium
- **M1 明文 HRT 模式**（见 T10）。
- **M2 `/tmp` socket 自动发现**（见 T11）。

### Low（9）
- **L1 capture guard `/proc/comm` 15 字节截断**：`gnome-screenshot` 显示为 `gnome-screensho`，不匹配默认工具表；持久守护进程只检测一次，overlay 2 秒后消失。`security/src/capture.c:15,41-46,64-91`；测试用完整名称掩盖了问题（`security/tests/capture_test.c:43,103-105`）。
- **L2 助记词/备份明文未清零**：`VaultStore::setup/unlock/change_phrase` 的 normalized `std::string`、`Passphrase::normalize`、`read_backup_file`/`decrypt_backup_json` 返回的普通 `std::string` 都没有擦除；与 `SecretString`/`SensitiveString` 的良好实践不一致。
- **L3 弱 KDF 参数无警告**：CLI `--kdf-ops 1 --kdf-mem 8388608` + 任意非空短语可创建 vault；帮助文本没有警告；集成测试自己用弱参数。
- **L4 迁移 SQL 路径可替换**：`OYAMA_MIGRATIONS_DIR` → 构建期源码树 → 安装目录 → 相对 `storage/migrations`，新文件没有 pin；`migration.cpp:117-180` 用 FNV-1a-64 校验。
- **L5 启动时静默删除 `<data_dir>-migrate`**：`app_controller.cpp:285-306,308-325` 的 `discard_failed_target()` 会 `remove_all`，没有设计要求的“精确路径 + 输入确认”。
- **L6 负时间戳可让 settings 永久不可解码**（与 T4 同一根因）。
- **L7 `oyama-keyd`/vchan 是 stub**：daemon 只读 16 字节并 echo，不处理 UNLOCK/PUT/GET/SCAN，不检查 `SO_PEERCRED`，socket 权限默认；没有 install target；`oyama_vchan_connect` 忽略 endpoint、立即关闭 peer，send/recv 必失败；Xen configs 有 stray `EOF`。`keyd/server.c:13-66`、`security/src/vchan.c:15-42`、`deploy/xen/*`。
- **L8 备份导入 TOCTOU**：`backup_file_is_encrypted(file)` 打开一次判断 magic，`parse_backup_file(file)` 再打开解析；两次之间替换文件可让明文绕过 `--plaintext` 保护。
- **L9 config 加载信任 symlink**：`load_app_config()` 用 `ifstream` 读 `$OYAMA_CONFIG_FILE`/XDG 路径，无 `lstat`/owner/mode 检查；保存端有 0700/0600 硬化，加载端没有；可导致 `server_bin_dir` 指向攻击者目录并被 `execv`。

### Info（摘要）
- legacy 迁移的 source/target hash 在 target commit 之后计算；失败不会回滚已提交 target，但 promotion 会拒绝。
- `oyama_secure_alloc` 只 mlock `len`，没有 guard page；vault DEK 实际用 `sodium_malloc`，与 spec 的 guard page 描述不符。
- UUID 用 `std::random_device`+`mt19937_64`，非密码学随机（仅作 AAD 标识，可接受）。
- BIP39 entropy hook 是进程级可变全局状态，已导出到安装 API。
- `Passphrase::normalize` 用 locale 相关 `tolower`/`isspace`，spec 说 ASCII。
- 旧 7-word EFF `Passphrase::generate` 仍在公共 storage API。
- `change-phrase` 没有二次确认/BIP39 校验。
- `--pk-params @FILE`/`--extras @FILE` 无大小上限（与存储 M1 同源）。
- CMake 的 `_FORTIFY_SOURCE` 在没有优化时无效；PIE 未显式强制。
- `app/src/main.cpp` 忽略 `prctl`/`setrlimit` 失败；CLI 会记录。
- `oyama_vault_get_state`/`VaultStore::is_unlocked` 可能在 `require_unlocked()` 内抛异常，越过 Qt meta-call 边界。
- 文档/功能漂移：man page 说 GUI 支持备份导入/导出但 QML 没有；capture guard 的窗口标题清空未实现；`--self-test`/`--screenshot` 会启动真实集群并应用迁移。
- 没有 session lock/suspend 集成；只有 15 分钟 idle + `aboutToQuit`。

---

## 3. PK 模型与上游对齐

### 结论
- **发布数字可复现**：60 场景、584,865 字段、0 个 >1e-6、最差 1.526e-15；200 场景/403,187 点交叉验证 max abs 3.638e-11 pg/mL。
- **但“no intentional numerical deviations / every route/ester”不成立**：153 个 route×ester 全扫只在 oral TU 上出现非零差异；BICA 缺失；nasal/SC/pellet 不可达。
- **上游无 PK 漂移**：`766e3cb..d1a356e` 只有 TS strict 类型注解（`e2-injection.ts` 的 `?? 1` 无数值变化）；`d1a356e..a593f85` 只改 UI/i18n/css，不碰 `src/domain`。

### High
- **H1 oral TU 恒为 0**（见 T8）。影响 C API、CLI/导入数据、未来 UI/ModelGuide；当前 Qt 表单没有 oral T，所以 GUI 里是潜伏的。

### Medium
- **M1 compare harness fail-open/覆盖不足**（见 T9）。
- **M2 BICA 缺失**：上游 `src/domain/transfem/bica-oral.ts:13-65`，50 mg 峰值约 266.72 ng/mL；C 无字段、无 enable flag；`docs/spec/divergences.md:36-39` 的“unless explicitly enabled”不成立；CHANGELOG/plan 声称有 BICA 工作，但没有 `bica_oral.c`。
- **M3 nasal/SC/pellet 在 C 中实现但 app/storage 不可达**：`app_controller.cpp:80-101` 的 `route_from` 没有 nasal/sc/pellet；`storage/src/vault_codec.cpp:27-30` 只有 6 个 route；`app/qml/Doses.js:13-17` 跨性别男性只有 injection/gel。导入这些 route 会被拒绝。

### Low
- `now_h` 超大时 `(int)floor(1970 + now_h/8766)` 是 float→int UB：`core/src/pk.c:374-380`；`-fsanitize=float-cast-overflow` 可复现。
- CPA 非口服 fallback 的 k3 没有乘 weight factor：`pk_dispatch.c:185-190`、`pk.c:490-497`；400 kg CPA gel 的 grid 长度 2012 vs 2011。
- `malloc` 失败时 stable merge sort 静默返回未排序，patch pairing 留下 NAN，但继续返回 `OYAMA_PK_OK`：`pk_common.c:158-188, 269-272`。
- 极端有限输入（weight `1e-307`）返回 OK 但浓度 Inf/NaN；上游常量（20–400 kg、0–1e4 mg）没有在 C core 强制。
- `pk_smoke_test` 的 `OYAMA_PK_MAX_WORK=100M` 与 `alarm(10)`/elapsed-5s 检查不符：Release 6.78–9.0 s，Debug/ASan SIGALRM。
- `pk_common.h:44` guard 在最后两个声明前关闭；`pk/api.h` 文档说 invalid request 返回 `NO_RESULT`，实现返回 `ERR_INVALID_ARGUMENT`；Qt `compute_curve` 对 `INVALID_ARGUMENT`/`INTERNAL` 静默返回 true。

> **Batch C status (2026-12-04):** oral testosterone undecanoate now follows
> upstream (`F = 0.05 * to-T`, `frac_fast = 1`, `k1_fast = 0.4`), and the
> fail-closed harness exposed and fixed two more real mismatches: non-oral CPA
> weight scaling and the pellet release/wear defaults (current upstream
> `aa3f0a0` uses 0.65%/day and a 154-day wear). The comparison now covers 62
> scenarios / 594,936 fields with 0 above `1e-6`; BICA is explicitly
> unsupported and skipped through a checked allowlist. Core validation rejects
> out-of-range weight/dose/`now_h`, allocation failure returns
> `ERR_INTERNAL` instead of unsorted success, and `pk_common.h`'s include guard
> covers all declarations. Nasal/SC/pellet remain C-core-only until the page
> batch. Full `build2` ctest 42/43 (only the pre-existing
> `bip39_vault_integration`); ASan `pk_smoke_test` passes.

---

> **Batch A status (2026-12-03):** H1–H6 and M1–M5 were fixed on branch
> `audit/batch-a-data-integrity`; M11's transaction wrapping
> is fixed, but `prune_before` still has no production caller. The final
> whole-branch review found and the fix pass closed: C1 (the exporter's
> per-mode duplicate deletion map defeated blocked-category rollback), I1
> (parse-blocked categories persisted deletions), I2 (zero optional stamps
> still exported and poisoned backups), I3/M3 (negative or missing
> `createdAt` in templates/quicks), and M2 (unbounded CLI `@FILE` read).
> Deferred minors: M1 (decode-side caps reject pre-existing oversized/deep
> records), M4 (prune), M5 (size-error identity), M6 (silent invalid
> tombstone id). Regression coverage: `vault_codec_test`,
> `vault_repository_integration`, `backup_integration`,
> `legacy_migration_integration`, `cli_integration`, and
> `cli_backup_integration`, including delete→export→second-device import,
> equal-stamp event conflict plus newer lab, blocked-category deletion
> duplication across both mode blocks, parse-blocked deletion, uppercase-UUID
> LWW, zero/negative timestamps, zero-stamp export repair, deep/oversized
> JSON, `createdAt` round-trip, duplicate UUIDs, export size, and tombstone
> transaction joining. Full `build2` ctest is 41/42; the only failure is the
> pre-existing `bip39_vault_integration` test, which writes `"r1"` into a
> `uuid` column. Existing pre-fix deletions cannot be retroactively
> tombstoned; only new deletions propagate.

### High（6）
- **H1 删除不写 tombstone**（见 T1）。
- **H2 merge blocked 共享/跨类别回滚**（见 T2）。
- **H3 tombstone 回滚自赋值**（见 T3）。
- **H4 时间戳域不一致**（见 T4）。
- **H5 UUID 大小写 LWW 绕过**（见 T5）。
- **H6 legacy tombstone kind 不匹配**（见 T6）。

### Medium（12）
- **M1 JSON 深度/大小无上限**：`vault_codec.cpp:69-76` 直接 `json::parse`；CLI `@FILE` 无上限（`cli/main.cpp:215-229`）；深 100k SIGSEGV、深 20k 生成 ~800MB 字符串。
- **M2 `createdAt` 导出丢失**：`backup.cpp:1381-1402` 不写，parse 时置 0（448/494）。
- **M3 导出无 64MiB 上限，导入拒绝**：`backup.h:19`、`backup.cpp:1592-1596, 1679-1776`。
- **M4 跨 mode/类别重复 UUID 静默折叠**：`backup.cpp:356-365` 只按类别/mode 查重，`vault_records` 单个 PK。
- **M5 preview 说 ok，import 才抛错**：`parse_template`/`parse_plan` 只要求 dose>=0，vault codec 拒绝 >10000；`parse_supply` 原样复制 pack；import 先 `vault.clear()` 再 encode。
- **M6 legacy 迁移源快照不一致**：`legacy_migration.cpp:647-651` 不在事务/快照里读；CLI 让旧集群继续运行；target commit 后再算 hash（704/713-717）。
- **M7 fork 后 exec 前分配内存**：`local_cluster.cpp:135-157` 在可能多线程的 app 里 fork，child 用 `std::vector`/`std::string`。
- **M8 无 SQL statement/lock timeout、import 用 READ COMMITTED 无 advisory lock**：`connection.cpp:321-342`、`backup.cpp:1824-1839`。
- **M9 `pk_smoke_test` 在 Debug/ASan 下失败**（与 PK Low 重复）。
- **M10 `linux-cxx11` preset 实际不生效**：`CMakeLists.txt:18` 强制 C++20；`app_cxx11_compile` 实际 `-std=c++17`。
- **M11 tombstone 仓库非事务、`prune_before` 从不调用**：`vault_tombstone_repository.cpp:29-74,111-123`；header 声称一个事务。
- **M12 nlohmann `type_error` 逃逸 `Error` 契约**：`backup.cpp:737` 的 `root.value("format", std::string())` 在 `format` 是数字时抛 `type_error.302`。

### Low（17，摘要）
- 导出不强制 5000 tombstone/kind 上限（导入会截断）。
- weight/birthYear/pkParams 的“清除”无法表示；`pkParams:null` 可导入但不导出。
- `merge_stamped` 先按本地 tombstone 删除记录，再比较 stamp；更新过的记录会被删。
- `/tmp` socket（与安全 M2 重复）。
- `version` 等命令依赖 HOME/config。
- `ensure_private_dir` 会把已有父目录 chmod 0700（例如 `$HOME`）。
- `Passphrase::challenge` 的 `word_count` 转 uint32 后可能死循环。
- `VaultStore::scan` 回调里分配 C++ 对象，bad_alloc 会穿过 C 层。
- 迁移 checksum 是 64-bit FNV-1a，不是密码学。
- `db status` 打印 MISMATCH 仍 exit 0。
- 备份时间戳接受小数并截断；`formatVersion` 接受浮点。
- 非对象 `preferences` 被静默忽略。
- 解密后的备份 JSON 未清零。
- promotion target-only 边界会先 rename 再报错。
- `record_many` 把负 stamp clamp 到 0。
- core 的 float→int UB 和 malloc 失败（与 PK Low 重复）。
- `compat/filesystem.h` 在 `compat/all.h` 已拉入 libc 头后才定义 feature-test macros。

---

## 5. 头文件 / API / ABI

### 系统性 High
- **S1 storage ABI 随 C++ 标准变化**：`oyama::optional`/`string_view`/`fs::path` 在 C++11 是自定义类型、C++17+ 是 std 别名；`ConnectionConfig::find_socket_dir`、`default_config_path`、`VaultSettingsRepository::get/save` 的 mangled name 相同但布局不同。`storage_cxx11_compile` 是 OBJECT target，从不链接，所以项目测不到。建议统一要求 C++17+，或做 ABI-stable 包装并加链接测试。
- **S2 `compat/filesystem` 语义偏离 `std::filesystem`**：`exists(p,ec)` 在 ENOENT 时设置 `ec`（libstdc++ 清空）；`is_regular_file` 用 `lstat` 不跟随 symlink；`operator/` 拼接绝对 RHS 而不是替换；`lexically_normal` 边界不同；便利重载吞 `error_code`。这会让 C++11 和 C++20 行为不同。
- **S3 `compat/algorithm.h` 缺 `<iterator>`**：C++17/20 单独包含失败；只因为 `filesystem.h` 传递包含 `<iterator>` 才在 `compat/all.h` 里能用。
- **S4 `compat/filesystem.h` 在 GCC C++11/14 下硬错误**：`directory_entry::path()` 触发 `-Wchanges-meaning`；项目对内部 target 加了 `-Wno-changes-meaning`，外部消费者不知道。
- **S5 `Error` 不是所有 storage 异常的基类**：`error.h` 的注释是假的；`catch (const Error&)` 漏掉 `VaultError`/`VaultCodecError`/`LegacyMigrationError`。

### 其他重要 Medium
- **`pk/api.h`**：不 self-contained、无 `extern "C"`、文档返回码不一致。
- **`pk_common.h`**：guard 提前关闭；无 `extern "C"`；`bioavailability`/`amount` vtable 槽从未 dispatch；`amount=NULL` 普遍。
- **`bip39.h`**：`oyama_bip39_generate` 要求 512 字节输出但未文档化；normalize 失败可能写部分输出不 NUL 终止。
- **`string_view.h`**：`npos` 无 out-of-class 定义（ODR-use 链接失败）；`(nullptr, n)` 制造 n 字节视图。
- **`capture.h`**：`err` 是 `void*` 且被忽略；失败不设置 `*out=NULL`；返回 `OYAMA_VAULT_ERR_*` 但不 include `vault.h`。
- **`export.h`**：`OYAMA_API` 从未使用；`OYAMA_NODISCARD` 与 `compat/attributes.h` 定义冲突（`-Werror` 下致命）。
- **`keyproto.h`**：wire format（小端、16 字节布局、padding）只存在于 `.c`；`oyama_key_frame_valid` 硬编码 op 1..9。
- **`mem.h`**：`oyama_secure_free(ptr,len)` 必须传精确长度，否则 unmap 错范围；`len+page` 未检查 sysconf/overflow。
- **`vault.h`**：没有 ownership/thread-safety/scan 回调文档；`setup_generated` 的 512 字节要求未文档化；`id[37]`/`kind[64]` 无宏/static assert。
- **`connection.h`**：doc 说 Result 一定有 command/tuples，但默认构造是空的；`candidate_socket_dirs(int port)` 忽略 port；`find_socket_dir` 只查存在性。
- **`vault_tombstone_repository.h`**：声称一个事务，实际 N 次独立 put。
- **`vault_crypto.h`**：wrap DEK 声明 24-byte nonce 但 AES 只写 12；`out/out_len` 无容量契约；seal/open 返回必须 `sodium_free` 的缓冲区但未文档化。

### 编译矩阵结果
- C99：15/16 C 头通过，`pk/api.h` 失败。
- C++20：除 `pk/api.h`、`compat/algorithm.h` 外全部通过。
- C++11（带项目 `-Wno-changes-meaning`）：除 `pk/api.h` 和 Qt6 app 头（Qt 要求 C++17）外通过。
- 双包含：除 `pk/api.h`、`compat/algorithm.h` 外通过；无 include cycle、无重复 guard。

> **Batch D status (2026-12-04):** the storage exception hierarchy now has one
> base (`VaultError`, `VaultCodecError`, and `LegacyMigrationError` derive from
> `Error`). `pk/api.h` is self-contained and wrapped in `extern "C"`, with C99
> and C++20 standalone compile tests. The project now requires C++20: the
> compat headers are thin standard aliases (with an `#error` below C++20), the
> C++11 object targets and `linux-cxx11` presets are deleted, and the docs say
> so. `capture_guard_create` takes a typed `oyama_error *`, rejects a NULL
> callback, and clears `*out`. `bip39_normalize` clears its output on failure;
> `mem.c` guards page-size overflow; `export.h` no longer redefines
> `OYAMA_NODISCARD`. Full `build2` ctest 44/45 (only the pre-existing
> `bip39_vault_integration`); the C++20 cleanup means there is no dual-standard
> ABI left to mix.

---

### High（7）
- **H1 panic 不可达**（与安全 H1 重复）。
- **H2 首次启动语言选择被 vault gate 挡住**：`FirstRun` 在 shell 内（`Main.qml:61-65,138-142`），`VaultGate` 在未解锁时覆盖它（`Main.qml:145-151`）；`firstRun = Ui.needsLanguage`，选语言即持久化，未完成引导的标记缺失。
- **H3 药物/路由覆盖不足**：`Doses.js` 跨性别男性只有 injection/gel；`route_from` 无 nasal/sc/pellet；storage 白名单只有 6 route；SPIRO/BICA/MPA/LEUP/TRIP/RLX 有 ester 白名单但无 UI/i18n；`extras_to_json` 丢 `concentrationMGmL`/`areaCM2`。
- **H4 普通错误清空界面数据**（见 T12）。
- **H5 逗号小数 locale 截断**（见 T13）。
- **H6 校准/年龄/参数与声明不符**：校准方法只存不用；年龄修正无条件开启（上游默认关）；PK 参数超出 C 范围时 UI 显示已自定义但模型 clamp；`ParamsSettings.fmt` 会把 1000 变 1。
- **H7 DB/Argon2/模拟在 GUI 线程**：`unlockVault` 同步 Argon2 + `load_data`；每次 add/update/settings/remove 全量重载；批量删除 N 次全量重载；曲线降采样 `n/10000`（~10,000 点，不是 README 的 ~700）；busy 状态来不及绘制。

### Medium（8）
- **M1 RTL 只做了一半**：`LayoutMirroring` 开了，但没有 `ApplicationWindow.layoutDirection`；`UiText`/`AppTextField` 硬编码 `Text.AlignLeft`。
- **M2 Qt5 构建缺资源**：Qt5 分支只嵌入 QML；`:/i18n/*.json`、`:/fonts/*.ttf`、图标、desktop/metainfo 安装都缺。
- **M3 失败/不可用状态无恢复**：unavailable 页没有 Retry；setup 成功但 load 失败会报“Could not create”；迁移失败停在 `migrating`，idle lock 停了，恢复短语留在内存；关闭会 join 阻塞；迁移不可取消。
- **M4 History 模型重置/批量删除非事务**：每次 `app.changed` 都 `clear()` 重建，编辑中的表单可能被销毁；批量删除忽略每项返回值；`openFirst` 的 `askFirst` 从不重置。
- **M5 密钥副本未清零**：`VaultStore`/`Passphrase` 的 `std::string` 副本；QML/JS 副本是已知残余风险；无剪贴板调用（好）。
- **M6 测试不覆盖页面**：`qt_shell_smoke*` 只测 unavailable gate；`qml_components` 只测几个组件；没有 Main/VaultGate/Setup/Unlock/Panic/Overview/History/Settings/RTL/Qt5 测试；worker test 直接调 `run()` 不走线程。
- **M7 CaptureGuard 生命周期**：`captureGuard` 在 `engine` 之后声明，逆序析构时 QML context 仍持有指针；full profile 关闭时可能悬垂。
- **M8 模式/语言/主题在明文 QSettings**（与安全 M1 重复）。

### Low（摘要）
- 图表对非有限值只在 domain 过滤，仍喂 `lineTo`/`arc`/`fmt`；`valueAt` 只查 null；`compute_curve` 对 `INVALID_ARGUMENT`/`INTERNAL` 静默成功；`formatTime` 直接 `qint64` 转换；`extras_from_json` 的 `llround` 可溢出。
- 数据 round-trip 有损：extras 丢弃、route/ester 大小写/padding 不一致、`addDose` 把 `time_h<=0` 改成“现在”。
- 文档漂移：app README 说 5 条 recent doses、~700 点、status bar，都跟实现不符；OFL 未安装；CJK 字体无缺失警告。
- 注入面干净：PlainText、无 eval/Function/fetch/XMLHttpRequest；残留 `__proto__` 类对象 key 风险需要篡改加密 DB。
- capture guard overlay 定时器重叠；standard/off profile 不显示（符合预期）。

---

## 7. 页面复刻清单（仅本地相关）

按你的决定，排除账户/云端页（Account、ChangePassword/DeleteAccount/EditProfile/EditAvatar、Sessions、TwoFactor、F2F、CommunityVote、PublicShare/ShareSettings、admin、Updates 等）。

### 现状
- 已有：Overview/History/Settings 及子页、PKParams、CalibrationSettings、Age/Appearance/Mode/Language/Weight、Disclaimer、FirstRun（不完整）。
- 缺失：Lab、Plan、Supplies、Forecast、Export、Import、完整 Onboarding、ModelGuide、CalibrationGuide、PKDemos、PKVisualization、PKCalculationSandbox、OpSec、Credits。
- storage 已实现但 app 没用：`VaultLabResultRepository`、`VaultJsonRecordRepository`（DoseTemplate/QuickDose/Supply/PlanItem）、`VaultPreferencesRepository`、backup API、tombstone repo。
- 缺失后端：AppController 的 labs/plan/supply/prediction/advisory 属性与 invokable；C++ 校准/regimen/plan/supply/advisory 层；lab 单位换算/模型对比；文件对话框；~300+ i18n key。

### 建议批次
1. **Milestone 1（数据可见性与可携带性）**：Export / Import / Lab 只读 / Settings Data。
   - storage 的 backup 与 Lab repository 已经齐全，不需要新 PK 模型；但 **必须先修 T1-T6 的合并/删除 bug**，否则 Export/Import 会传播数据损坏。
   - 验收：加密导出无短语不可读；导入事务性；Lab 加密存储；UI 测试能到达这些页面。
2. **Milestone 2**：Plan + Supplies + History 模板/快速剂量（VJR repo 已存在；移植 `src/utils/plan.ts`/`regimen.ts`）。
3. **Milestone 3**：Forecast + 校准引擎 + Overview 对齐（prediction、lab markers、advisories、plan/supply strips）。
4. **Milestone 4**：完整 Onboarding、ModelGuide/CalibrationGuide/PKDemos、OpSec、Credits、可选彩蛋。

### 规格冲突
`docs/superpowers/specs/2026-10-30-desktop-ui-overhaul-design.md:42-48` 把 Labs/Plan/Supplies 列为 web-only non-goals；页面复刻前需要把这份设计改成“本地相关页也做”。

> **Batch F Milestone 1 status (2026-12-04):** Export, Import, Lab (read-only),
> and the Settings Data tab are implemented. `AppController` exposes backup
> export/preview/import and a mode-filtered, newest-first `labResults` model;
> encrypted export verifies the phrase; backup errors no longer clear the
> visible models; lock/panic clears the lab model. The Import page shows
> per-category counts, deletions, issues, missing entries, and blocked
> categories before the user can import. The Qt self-test opens all three pages
> and checks Loader.status in every locale. Deferred: native file picker (path
> field for Qt5), lab editing, controller-level plaintext acknowledgement,
> asynchronous backup, and warning that an imported `ui-mode` preference can
> switch the active mode.

---

这是本次审计里最确定的结论之一：**继续维护 Linux + FreeBSD + OpenBSD + NetBSD 对单人开发者不可持续，而且现有工程并没有真正验证多平台。**

### 事实
- 仓库没有任何 CI workflow（`.github/` 只有 issue template）。所有平台验证都是手工的。
- `CMakePresets.json` 有 3 个 FreeBSD configure preset、3 个 FreeBSD build preset，**0 个 FreeBSD test preset**；Linux 有 debug/release/Qt6/Qt5/C++11/C++20 多个 preset。
- 0.6.0 发布过 9 个平台包（Linux/FreeBSD/OpenBSD × off/standard/full），加上 `.sig`、`SHA512SUMS`、`VERIFYING.md`、release notes、wiki；每次安全修复都要重新走一遍。
- 本地还有 `debug/openbsd`、`platform/netbsd`、`docs/openbsd-build-fixes`、`web-parity-openbsd` 等分支。
- BSD 不是交叉编译：文档要求在各原生 host/VM 上重建；`docs/dependencies.md` 有 FreeBSD/NetBSD/OpenBSD 三套包名、`PKG_PATH`、`pkg_add`、`/usr/local/include`、NetBSD `sysctl kern.ipc.semmni/semmns/semmnu` 调参、CJK 字体、Plasma/X11 差异。
- BSD 独有的代码/行为：`vault/src/bip39.c` 的 `arc4random_buf` 分支；core dump/`procctl` 差异；`/usr/local` 路径；Qt/字体/包版本差异。
- 多平台矩阵名义上是 4 OS × 2 Qt major × 3 security profile × X11/Wayland；实际上 Qt5 构建缺 i18n/fonts/assets，C++11 preset 被 C++20 覆盖，`pk_smoke_test` 在 Debug/ASan 下失败，也没有 BSD test preset。**多平台承诺已经超过可验证能力。**
- 安全修复的连锁成本：每个 CVE/加固改动都要在 4 个 OS、3 个 profile、2 个 Qt 版本上重建、测试、签名、写 release 文档；单人没有 CI 时，这是线性甚至平方级的负担。
- 支持成本：self-service 政策、wiki、man pages、`docs/dependencies.md` 的每个平台段落都要同步维护；历史文档里甚至留着明文测试 VM 凭据。

### 结论
- **Linux-only 是理性选择**：保留 Linux 发行版矩阵（Qt6 为主，Qt5 作为兼容）、X11/Wayland、PostgreSQL 14+；把 BSD 降级为“community port, unsupported”。
- 代码层保留可移植的 C/C++ 没有坏处，但不要承诺构建/发布/测试；删除 BSD presets、BSD-only 分支、BSD 安装提示、BSD 发布包承诺。
- 建议在 README/CONTRIBUTING 加一段 Platform Support Policy：Linux = supported；其他 Unix = community, best-effort, no release artifacts；安全修复只保证 Linux。
- 建议加 Linux CI（至少 build + ctest + ASan/UBSan），否则连 Linux-only 的质量承诺也没有证据。

---

### Batch A — P0 数据完整性（最优先）
1. 删除时写 tombstone（CLI + GUI + repository 层），加删除→导出→另一设备导入的回归测试。
2. 修 merge 的 `blocked` 作用域（每类别独立）、tombstone 回滚用拷贝、冲突写入 `preview.blocked`。
3. 统一时间戳域：编码/CLI/备份导入都要求 `>0 && <= now+skew`；拒绝负数/0/未来。
4. UUID 统一小写 canonical 化后再做 key 比较/写入。
5. legacy tombstone kind 映射到 `events`/`labResults`/`doseTemplates`。
6. JSON 深度/大小上限（CLI `@FILE` 也走备份同款限制）；`createdAt` round-trip；导出 64MiB 上限；重复 UUID 检测；preview/import 一致性。
7. 加端到端测试：删除传播、等 stamp 冲突、blocked 类别、大小写 UUID、负/零/未来 stamp、legacy kind。

### Batch B — 安全 High/Medium
1. panic：实现应用内 `Shortcut` + UI 动作，X11 下实现全局热键；Wayland 明确文档限制；或按你的选择降级文档。
2. `ui/mode` 移入 vault settings（或至少 0700/0600 + 文档）。
3. 移除 `/tmp` socket 自动发现；显式 `--socket-dir` + owner/type 校验。
4. capture guard 用 `/proc/<pid>/exe`/`cmdline` 前缀匹配；overlay 在工具运行期间保持。
5. 助记词/备份明文用 wiping string；`VaultStore`/`Passphrase` 副本清零。
6. 弱 KDF 参数要 `--allow-weak-kdf` + 警告；`change-phrase` 二次确认 + BIP39 校验。
7. 迁移目录优先级改为安装目录优先；拒绝 group/world-writable；校验和改 SHA-256。
8. 启动时不要静默删除 `-migrate`；要求精确路径 + 确认。
9. 备份导入单次读取、单次解析；config `lstat` + owner/mode 检查。
10. keyd/vchan：要么实现（peer cred + nonce + framing + 0700 socket + install target），要么文档明确 stub 并从 `full` 声明里移除。

### Batch C — PK
1. oral TU：按上游 `t-oral.ts` 实现 `F=0.05×toE2`、`Frac_fast=1.0`、`k1_fast=0.4`、`k2=0`；T/TC/TE 保持零/fallback。
2. compare.py fail-closed；加 `concPGmL_BICA`；加 oral TU/BICA/400kg CPA 场景；更新 README 覆盖声明。
3. BICA：决定实现 `bica_oral.c` 还是明确“不支持”并从 CHANGELOG/plan 删除声明。
4. nasal/SC/pellet：接 `route_from`、storage 白名单、QML 菜单；或明确 C-core-only。
5. `now_h` 范围检查；CPA fallback weight；OOM 返回错误；极端输入边界；smoke test alarm/工作预算；`pk_common.h` guard；`api.h` 状态码文档。

### Batch D — 头文件/ABI
1. `pk/api.h` self-contained + `extern "C"` + 返回码文档。
2. `compat/algorithm.h` 加 `<iterator>`；加 standalone C++17/20 编译测试。
3. `compat/filesystem.h` 对齐 `std::filesystem` 语义；feature-test macros 移到 build flags；修 GCC `-Wchanges-meaning`。
4. `Error` 作为所有 storage 异常的基类；或改文档并加公共基类。
5. C++ 标准决策：建议统一 C++17+（Qt6 已要求），删除 C++11 ABI 分支；或保留 C++11 但加链接/ABI 测试。
6. `string_view::npos`、nullptr+size、`optional::value()` 异常类型；`capture.h` `oyama_error*`；`vault_crypto.h` 容量契约；`pk_common.h` guard/`extern "C"`；`export.h`/`attributes.h` 的 `OYAMA_NODISCARD` 统一。

### Batch E — BSD 移除（已批准范围）
- 代码/构建：删 FreeBSD presets、OpenBSD CMake 块、`bip39.c` BSD 分支、`local_cluster` BSD 提示、Linux guard 简化、脚本 `shasum` fallback。
- 现行文档：README/SECURITY/app README/docs/dependencies/docs/README/docs/SUPPORT/man 相关段落改 Linux-only。
- 历史 docs/superpowers：保留原文，顶部加 banner「BSD support removed; Linux is the only supported platform」；建议 banner 注明历史测试凭据勿复用（明文密码仍在 git 历史里，需改 VM 密码）。
- 保留：历史 CHANGELOG、已发布 release 资产、BSD 分支（除非另行确认）、BIP39 词表里的 `dragonfly`、Windows guard。

### Batch F — 页面复刻
- 先写设计文档（本地页面范围、数据模型、交互、i18n、验收），再按 Milestone 1 → 4 实施。
- Milestone 1 必须在 Batch A 之后，因为 Export/Import 依赖正确的合并/删除语义。

### Batch G — 极端安全测试
- 见第 10 节；在 Batch A-D 之后跑，验证修复。

---

## 10. 极端安全测试计划

### 构建/静态
- ASan + UBSan + `-fsanitize=float-cast-overflow` 的 Debug 构建跑完整 ctest；TSan 跑迁移 worker/UI 线程；Valgrind（可选）。
- semgrep 规则（SQL、crypto、secret、path）+ clang-tidy（`.clang-tidy` 已存在但未接入）。
- 头文件 standalone 编译矩阵 + C++11/17/20 链接/ABI 测试。

### 数据/备份攻击面
- 备份 JSON：深度/大小炸弹、类型混淆、重复 UUID、大小写 UUID、负/零/未来 stamp、`createdAt`、跨 mode/类别重复、tombstone kind、blocked 类别、等 stamp 冲突。
- vault codec：截断/篡改/降级、KDF 参数、算法字节、AAD、nonce、UUID 大小写。
- CLI：`--extras @FILE`/`--pk-params @FILE` 大文件、负时间戳、`--phrase-stdin` 弱参数、`--id` 大小写、`--created-at`。
- 文件系统：backup TOCTOU、symlink config、migration 目录替换、`-migrate` 静默删除、`/tmp` socket 抢占、socket owner。
- 并发：GUI + CLI 同时 import/migrate；SQL lock timeout；fork/exec 在多线程 app 中。

### 应用/安全控制
- panic：无触发、无热键、X11/Wayland、锁屏/空闲交互。
- capture guard：`gnome-screenshot` 截断、守护进程、overlay 定时器、standard/off profile。
- 内存/秘密：core dump、swap、QSettings、QML 副本、剪贴板、日志、argv/env。
- 加密：错误短语、算法/参数降级、备份篡改、nonce 重用、AAD 域分离。
- QML：PlainText、动态 key、`__proto__`、locale 小数、NaN/Inf 图表。

### 验收
- 不允许删除复活、旧记录覆盖新记录、blocked 类别被改、未加密导入绕过、助记词/DEK 出现在日志/argv/剪贴板。
- 所有攻击输入必须返回错误或保持 vault 不变，不能 SIGSEGV/OOM/静默成功。

---

## 11. 限制与未验证

- 未跑完整 ASan/UBSan ctest（只跑了 pk_smoke 的 ASan）；未跑 Qt5、BSD、MSVC、libc++、32-bit。
- 未跑完整 50M 交叉验证（读取了提交的 summary）；未跑 >64MiB 导出；未做并发多进程 import/migration。
- legacy tombstone 跨路径（H6）和重复 UUID 折叠（M4）只做了源码确认，未全部运行。
- `vault/src` C 内部只做了状态/事务/upsert 语义核对，未做完整密码学审计（安全 agent 覆盖了主要路径）。
- Qt/QML 审计误启动真实配置 GUI 的过程副作用见文首。

---

## 12. 建议的下一步

1. 先按 Batch A 修数据完整性，并加端到端回归测试。
2. 按 Batch B 修安全 High/Medium（panic 方案需要你确认）。
3. Batch C/D 修 PK 与头文件/ABI。
4. 执行 BSD 移除（已批准范围）。
5. 写页面复刻设计，按 Milestone 1 → 4。
6. 最后跑极端安全测试并更新文档，让所有“已支持/已实现”的声明与代码一致。
