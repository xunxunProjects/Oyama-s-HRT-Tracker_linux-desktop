# Batch F — Page Parity Milestone 1 (Export / Import / Lab / Settings Data)

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans. This plan records the implemented Milestone 1 and the remaining review/verification steps.

**Goal:** Expose the existing encrypted backup and vault-backed lab data through four local-only pages: Export, Import, Lab (read-only), and the Settings Data tab.

**Architecture:** `AppController` gains backup/lab invokables and a `labResults` property; the QML shell adds a Data tab and three subpages. The controller calls the already-tested storage backup and lab repositories; the pages do not reimplement merge or encryption rules. The design is in `docs/superpowers/specs/2026-12-04-local-page-parity-design.md`.

**Spec:** `docs/audit/2026-12-03-full-audit.md` section 7 (local page parity) and the Milestone 1 scope chosen by the user.

## Global Constraints

- No commits or pushes.
- No cloud/account/share pages.
- Lab is read-only in this milestone.
- Every UI string has en/zh/ru/fa translations.
- Backup encryption and merge semantics stay in the storage layer.

## Review Focus

- Export/import controller calls cannot silently bypass the plaintext warning, phrase requirement, or 64 MiB/depth limits.
- Import preview and import operate on the same file path and phrase; import cannot run without a successful preview.
- Lab results are filtered by the active mode and cannot be edited from the read-only page.
- The Data tab/pages load in every locale; the Qt self-test opens all three pages.
- The controller tests prove export→preview→import round-trips for plaintext and encrypted files and that lab rows reach QML.

---

### Task 1: Controller API and tests

**Files:** `app/src/app_controller.h`, `app/src/app_controller.cpp`, `app/tests/app_controller_test.cpp`

- [x] Add `labResults`, `exportBackup`, `previewBackup`, `importBackup`, `backupFileIsEncrypted`, `defaultBackupPath`; load labs in `load_data` (newest first).
- [x] Test: plaintext and encrypted export→preview→import round-trips; wrong phrase fails; lab seed → `labResults` reaches QML.
- [x] Run `app_controller_test` → PASS.

### Task 2: Settings Data tab

**Files:** `app/qml/SettingsPage.qml`

- [x] Add the Data tab and rows for Export, Import, Lab (count) and the backup format; route to the three pages.
- [x] Verify the tab appears in the shell smoke test.

### Task 3: Export page

**Files:** `app/qml/ExportPage.qml`

- [x] Path field prefilled by `defaultBackupPath`, encrypted by default, plaintext toggle + warning, phrase field for encrypted export, inline error/status.
- [x] Register the page in `CMakeLists.txt`.

### Task 4: Import page

**Files:** `app/qml/ImportPage.qml`

- [x] Path/phrase fields, plaintext acknowledgement, preview before import, per-mode counts and blocked-category display, import stats.
- [x] Import is disabled until preview succeeds.

### Task 5: Lab read-only page

**Files:** `app/qml/LabPage.qml`

- [x] Read-only note, empty state, newest-first rows with date/value/unit/assay.

### Task 6: i18n and shell coverage

**Files:** `app/i18n/{en,zh,ru,fa}.json`, `app/src/main.cpp`

- [x] Add every key in four locales.
- [x] Extend `--self-test` to open Export, Import and Lab from Settings and fail if the Loader does not produce the page.

### Task 7: Regression and fresh review

- [ ] Run `cmake --build build2 -j4`; focused `qt_shell_smoke*`, `app_controller_test`; full ctest → 45/46 expected (pre-existing `bip39_vault_integration`; supply_chain skip).
- [ ] Dispatch a fresh reviewer with the design, this plan and the working-tree diff; fix Critical/Important findings with RED→GREEN tests; ledger Minors.
- [ ] Report the four pages, the controller API, tests, and deferred items (native file picker, lab editing, share/cloud pages).
