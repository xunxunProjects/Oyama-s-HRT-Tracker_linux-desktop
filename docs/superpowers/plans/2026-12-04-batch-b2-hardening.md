# Batch B2 — Low-Severity Security Hardening Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task.

**Goal:** Close the remaining B2 security findings: capture-guard process identity, secret-copy wiping, weak-KDF opt-in, migration-directory safety/order, config-file symlink/permission checks, and honest keyd/vchan documentation.

**Architecture:** Match screenshot tools by `/proc/<pid>/exe` and `/proc/<pid>/cmdline` in addition to the 15-byte `comm`, and refresh the overlay while a tool remains alive. Wipe normalized phrases and decrypted backup plaintext with libsodium. Require `--allow-weak-kdf` for test KDF parameters. Reject migration directories writable by group/others and prefer the install directory over the build tree. `lstat` the config file, reject symlinks/non-regular files, require owner and no group/world access. Mark `oyama-keyd`/vchan as non-functional stubs.

**Spec:** `docs/audit/2026-12-03-full-audit.md` security L1, L2, L3, L4, L7, L9. L5 (silent `-migrate` delete) and L8 (backup TOCTOU) are deferred: L5 needs a UI confirmation flow, L8 needs a single-read backup API refactor.

## Global Constraints

- No commits or pushes; changes remain in the working tree.
- Keep the C++20 build and C99 security modules warning-clean.
- Tests must not touch the user's real config/database; use temp dirs and the existing throwaway-cluster scripts.
- Focused loop: `cmake --build build2 --target <targets>` then `ctest --test-dir build2 -R '<regex>' --output-on-failure`.

## Review Focus

- `gnome-screenshot` is detected even though `comm` truncates at 15 bytes; a long-lived screenshot daemon keeps the overlay active; the callback reports the full tool name.
- Normalized phrases and decrypted backup plaintext are wiped on both success and failure paths.
- `vault setup --kdf-ops 1 --kdf-mem 8388608` fails without `--allow-weak-kdf`; the tests pass with it.
- A group/world-writable migration directory is rejected; the install directory wins over the build tree; no relative fallback.
- A symlinked or 0644 config file is rejected; a 0600 owner-owned regular file loads.
- `docs/security/key-isolation.md` and `deploy/xen/README.md` do not claim a working key-isolation product.

---

### Task 1: Capture guard process identity and heartbeat

**Files:** `security/src/capture.c`, `app/src/capture_guard.cpp`, `security/tests/capture_test.c`

- [ ] **Test:** In `capture_test.c`, change PID 1234's `comm` to `gnome-screensho` (15 bytes) and create `1234/exe` as a symlink whose target ends in `/gnome-screenshot`; the existing test must still fire and report `gnome-screenshot`. Then reset the callback and wait 1200 ms while PID 1234 remains; expect a second callback (heartbeat).
- [ ] **Run:** `cmake --build build2 --target capture_test && ctest --test-dir build2 -R '^capture_test$' --output-on-failure` → FAIL (no match; no second callback).
- [ ] **Implement:** In `capture.c`, resolve the tool name from `exe` basename, then the first `cmdline` token basename, then `comm`; accept the 15-byte `comm` prefix of a longer configured name. Add a monotonic `last_report_ms` to the guard and emit at most once per second while the same PID remains; reset on exit. Use `__atomic` for `stop_flag`.
- [ ] **Implement:** In `capture_guard.cpp`, replace the per-callback `QTimer::singleShot` with one owned single-shot `QTimer` that each detection restarts for 2000 ms; keep `active_` true while detections continue.
- [ ] **Run:** `capture_test` → PASS.

### Task 2: Wipe secret copies

**Files:** create `storage/include/oyama/storage/secret.h`; modify `storage/src/vault_store.cpp`, `storage/src/passphrase.cpp`, `storage/src/backup.cpp`; test `storage/tests/storage_test.cpp`

- [ ] **Test:** Include `oyama/storage/secret.h` in `storage_test.cpp`; set a string, call `oyama::storage::wipe_string`, and check it is empty and its old bytes are zero (check the backing storage before clearing with a copy of the pointer? Use a small fixed buffer string and inspect `data()` after wipe; `wipe_string` must zero before clear).
- [ ] **Run:** `cmake --build build2 --target storage_test && ctest -R '^storage_test$'` → FAIL (header missing).
- [ ] **Implement:** `inline void wipe_string(std::string& value)` uses `sodium_memzero(value.data(), value.size())` then `clear()`. Use a scope guard in `VaultStore::setup/unlock/change_phrase` for the normalized phrase. In `Passphrase::normalize`/`verify_challenge`, wipe the split-word copies after use. In `parse_backup_file`, make `bytes` mutable and wipe both `bytes` and `plaintext` after `json::parse` (success and failure).
- [ ] **Run:** `storage_test`, `vault_codec_test`, `backup_integration`, `cli_integration` → PASS.

### Task 3: Weak-KDF opt-in

**Files:** `cli/main.cpp`, `cli/tests/run_cli_integration.sh`, other `cli/tests/*.sh` that use weak parameters, `man/oyama-hrt-cli.1`

- [ ] **Test:** In `run_cli_integration.sh`, before the existing setup, a weak `vault setup` without `--allow-weak-kdf` must exit non-zero; the existing setup adds `--allow-weak-kdf` and succeeds.
- [ ] **Run:** `cmake --build build2 --target oyama-hrt-cli && ctest -R '^cli_integration$'` → FAIL (weak setup currently succeeds).
- [ ] **Implement:** Parse `--allow-weak-kdf`; after parsing, reject `opslimit < 3 || memlimit < 64 MiB` unless allowed. Update help and man page. Add `--allow-weak-kdf` to every test script that passes weak values.
- [ ] **Run:** `cli_integration`, `cli_vault_integration`, `cli_backup_integration`, `cli_managed_integration`, `cli_migration_integration` → PASS.

### Task 4: Migration-directory safety and order

**Files:** `storage/include/oyama/storage/migration.h`, `storage/src/migration.cpp`, `app/src/app_controller.cpp`, `app/src/legacy_migration_worker.cpp`, `cli/main.cpp`, `storage/tests/storage_test.cpp`

- [ ] **Test:** In `storage_test.cpp`, create a 0777 temp migration dir and expect `MigrationRunner` to throw; a 0700 dir still loads. The existing missing-dir test still reports a missing directory.
- [ ] **Run:** `cmake --build build2 --target storage_test && ctest -R '^storage_test$'` → FAIL (0777 accepted).
- [ ] **Implement:** Add `bool migrations_directory_is_safe(const fs::path&)`: missing is allowed, existing must be a directory with `(mode & 0022) == 0`; `MigrationRunner` throws on an unsafe existing dir. Reorder `migrations_dir()` in the app, worker, and CLI to env → install → build/source; remove the relative `storage/migrations` fallback.
- [ ] **Run:** `storage_test`, `storage_integration`, `app_controller_test`, CLI integration → PASS.

### Task 5: Config-file symlink and permission checks

**Files:** `storage/src/app_config.cpp`, `storage/tests/storage_test.cpp`

- [ ] **Test:** In `storage_test.cpp`, save a config with `save_app_config` in a 0700 temp dir, load it, then replace it with a symlink and expect `load_app_config` to throw; chmod 0644 and expect a throw; 0600 loads.
- [ ] **Run:** `storage_test` → FAIL (symlink/0644 currently load).
- [ ] **Implement:** In `load_app_config`, `lstat` the path; reject symlink/non-regular, owner != euid, or `(mode & 0077) != 0`. Keep the ENOENT → nullopt behavior.
- [ ] **Run:** `storage_test`, `app_controller_test`, CLI integration → PASS.

### Task 6: Honest keyd/vchan documentation

**Files:** `docs/security/key-isolation.md`, `deploy/xen/README.md`, `docs/security/profiles.md`, `SECURITY.md`

- [ ] **Update:** State exactly that `oyama-keyd` and the vchan transport are non-functional stubs: the daemon accepts one connection, reads a 16-byte header, echoes it, and exits; it does not implement UNLOCK/PUT/GET/SCAN or peer authentication; `oyama_vchan_connect` cannot send/receive; the UI never routes key operations through it; do not deploy it as a security control. Remove the “DEK is mlocked in the key guest” claim. The `full` profile table row says “reference stub, not functional”.
- [ ] **Verify:** `grep -n "stub\\|not functional" docs/security/key-isolation.md deploy/xen/README.md docs/security/profiles.md`.

### Task 7: B2 regression

- [ ] **Run:** `cmake --build build2 --target capture_test storage_test oyama-hrt-cli oyama-hrt-app -j4` and the focused ctest regex for capture/storage/cli/app/qt smoke; then full `ctest --test-dir build2 --output-on-failure`.
- [ ] **Expected:** focused green; full 41/42 with the pre-existing `bip39_vault_integration` (and the known `pk_smoke_test` timing flake, which passes alone).
- [ ] **Report:** fixed findings, tests, deferred L5 (target-confirmation UI) and L8 (backup single-read API). Do not commit.
