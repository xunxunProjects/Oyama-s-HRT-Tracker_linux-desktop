# Extreme security test results — 2026-12-04

**Scope:** the existing test suite under AddressSanitizer and UndefinedBehaviorSanitizer, plus the focused CLI/app/security tests. Per the user's decision, no new fuzzing harness or dynamic test suite was added.

**Build:** `build-asan/`, `CMAKE_BUILD_TYPE=Debug`, `CMAKE_C_FLAGS`/`CMAKE_CXX_FLAGS` = `-fsanitize=address,undefined -fno-omit-frame-pointer`, security profile `standard`.

**Environment variables:** `ASAN_OPTIONS=detect_leaks=0:abort_on_error=1`, `UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`. Leak detection was disabled because Qt/PostgreSQL libraries report their own process-exit allocations; memory errors and UBSan traps remained enabled.

## Results

| Matrix | Tests | Result |
| --- | --- | --- |
| Security/storage/PK: bip39, vault crypto/meta/records/store/codec/repository, storage, legacy migration/promotion, backup crypto/unit/integration, capture, keyproto, vchan, mem, panic, process hardening, pk smoke/compare/header, compat, export attributes | 26 | 26 passed |
| CLI integration: version, profile, data, vault, managed cluster, backup, migration | 7 | 7 passed |
| App/worker/shell: `app_controller_test`, `legacy_migration_worker_test`, `qt_shell_smoke` | 3 | 3 passed |

No ASan report, UBSan trap, or sanitizer abort occurred in these runs.

Non-sanitized full suite: 45/46, with only the pre-existing `bip39_vault_integration` failure (`"r1"` written into a uuid column) and `supply_chain_hashes` skipped. That failure pre-dates this audit and is not a sanitizer finding.

## What this covers

- Vault key derivation/unwrap, record AEAD, backup envelopes, backup import/export merge and tombstone logic.
- JSON depth/size limits, strict codecs, migration/promotion paths.
- CLI phrase handling, managed PostgreSQL lifecycle, backup and migration integration.
- Capture guard, panic lock, memory wiping, key protocol codec, vchan stub.
- PK allocation-failure injection, extreme inputs, and the 100M-work budget.
- Storage/config/migration file checks added in Batch A/B2/B4.

## Not covered / deferred

- No fuzzing campaign, no new dynamic harness, and no network-facing attack surface (the app is local-only).
- L5 (silent `-migrate` target deletion) and L8 (backup single-read TOCTOU) remain deferred; both need product/API changes, not a test.
- Valgrind was not available; ASan/UBSan covered the same test matrix.
- The pre-existing `bip39_vault_integration` failure should be fixed in a later storage/test batch.
