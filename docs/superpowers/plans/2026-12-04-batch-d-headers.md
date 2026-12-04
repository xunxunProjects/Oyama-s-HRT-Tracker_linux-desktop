# Batch D — Header, API, and ABI Cleanup

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task.

**Goal:** Make the public headers self-consistent and honest: one storage exception hierarchy, standalone-compilable PK headers, and C++20-only compat aliases instead of a dual C++11/C++20 ABI. Close the remaining capture/export/memory contract gaps found by the header audit.

**Architecture:** Keep `oyama/compat/*` as the single include point but make it thin aliases over the C++20 standard library; the project already forces `CMAKE_CXX_STANDARD 20`, so the C++11 fallbacks are dead code with a different ABI. Make all storage exceptions derive from `Error`. Make `pk/api.h` self-contained with `extern "C"`. Turn the ignored `void *err` in `capture.h` into a typed `oyama_error *` and document the remaining C capacity contracts.

**Spec:** `docs/audit/2026-12-03-full-audit.md` section 5 and Batch D; `docs/audit/2026-12-03-full-audit.md` M10 (C++11 preset) as supporting evidence.

## Global Constraints

- No commits or pushes; changes stay in the working tree.
- The project already builds as C++20; no new language requirement is introduced.
- C99 security/PK modules stay warning-clean.
- Do not change the storage database schema or the PK numerical outputs.

## Rulings

- **C++ standard:** require C++20 and delete the C++11 compat branches/targets/presets. The audit recommends one standard over a dual ABI; Qt 6.4 already requires C++17 and the tree forces C++20 today.
- **`string_view(nullptr, n)`:** after the collapse this is `std::string_view(nullptr, n)`, which is still undefined by the standard. Document “never construct from a null pointer with n > 0” rather than adding a wrapper that changes the type.
- **`optional::value()`:** now throws `std::bad_optional_access` (standard) instead of the old custom `std::runtime_error`. This is a behavior change for the removed C++11 branch only; C++20 builds already used `std::optional`.

## Review Focus

- Every storage exception is catchable as `Error`, including `VaultError`, `VaultCodecError`, and `LegacyMigrationError`.
- `#include <oyama/pk/api.h>` compiles alone as C99 and C++20 and links against the C core.
- `#include <oyama/compat/all.h>` compiles alone under C++20; no C++11 branch remains; `<iterator>` is available from `compat/algorithm.h`.
- `capture_guard_create` sets `*out = NULL` on failure and fills a typed `oyama_error`; existing C/C++ callers still compile.
- No header defines `OYAMA_NODISCARD` twice with different values.

---

### Task 1: One storage exception hierarchy

**Files:** `storage/include/oyama/storage/vault_store.h`, `vault_codec.h`, `legacy_migration.h`, `storage/src/vault_store.cpp`, `storage/src/vault_codec.cpp`, `storage/src/legacy_migration.cpp`, `storage/tests/storage_test.cpp`

- [ ] **Test:** In `storage_test.cpp`, add `test_error_hierarchy`: throw `VaultError(1, "x")`, `VaultCodecError("kind","id","field","x")`, and `LegacyMigrationError("kind","id","field","x")`; each must be caught by `catch (const oyama::storage::Error&)`. Run `storage_test` → FAIL (not derived).
- [ ] **Implement:** Include `error.h` in the three headers and derive each class from `Error`; constructors call `Error(message)` and keep their existing fields/methods.
- [ ] **Run:** `storage_test` → PASS.

### Task 2: Standalone PK public headers

**Files:** `core/include/oyama/pk/api.h`, `core/tests/pk_api_header_test.c` (new), `core/tests/pk_api_header_test.cpp` (new), `CMakeLists.txt`

- [ ] **Test:** Add a C99 source and a C++20 source that each include only `<oyama/pk/api.h>` and call `oyama_pk_params_defaults`/`oyama_pk_result_init`; add executables and CTest entries. Run the new targets → FAIL (unknown types / missing declarations).
- [ ] **Implement:** In `api.h`, include `<stddef.h>` and `"types.h"`, wrap declarations in `extern "C"`, and keep the current status documentation. Ensure the umbrella `pk.h` still compiles when it includes `api.h` inside its own `extern "C"` block (nested guards are harmless).
- [ ] **Run:** both header tests, `pk_smoke_test`, and `compat_test` → PASS.

### Task 3: C++20-only compat aliases

**Files:** `include/oyama/compat/all.h`, `optional.h`, `string_view.h`, `filesystem.h`, `algorithm.h`, `attributes.h`, `make_unique.h`, `storage/tests/compat_test.cpp`, `CMakeLists.txt`, `CMakePresets.json`, `docs/dependencies.md`, `README.md`

- [ ] **Test:** Rewrite `compat_test.cpp` to include only `<oyama/compat/all.h>` under C++20 and assert `oyama::optional<int>`, `oyama::string_view`, `oyama::fs::path`, `oyama::clamp`, and `oyama::size` behave like their std counterparts. Add `#error` under `__cplusplus < 202002L` in `all.h`. Run → FAIL (old compile flags force C++11 / fallback code still present).
- [ ] **Implement:** Replace the fallback branches in each compat header with the std aliases (the C++17 branch), add `<iterator>` to `algorithm.h` for `std::size`/`std::data`, remove the C++11-only code, and delete `storage_cxx11_compile`/`app_cxx11_compile` targets and the `linux-cxx11` presets. Update the docs to say C++20 is required. Keep `make_unique.h` as a thin `<memory>` alias.
- [ ] **Run:** `compat_test`, `storage_test`, `app_controller_test`, full build → PASS.

### Task 4: Remaining header contracts

**Files:** `include/oyama/security/capture.h`, `security/src/capture.c`, `include/oyama/security/export.h`, `include/oyama/bip39.h`, `include/oyama/security/mem.h`, `include/oyama/security/keyproto.h`, `include/oyama/vault_crypto.h` (or the actual path), `app/src/capture_guard.cpp`

- [ ] **Test:** In `security/tests/capture_test.c`, call `oyama_capture_guard_create` with an invalid/null callback and assert it returns an error, sets `*out = NULL`, and fills the `oyama_error` message. Run → FAIL (void* ignored / out not cleared).
- [ ] **Implement:** Change the error parameter to `oyama_error *err` (include `oyama/vault.h`), set `*out = NULL` on every failure, and fill the error message. Guard `OYAMA_NODISCARD`/`OYAMA_API` in `export.h` with `#ifndef` so including it with `compat/attributes.h` does not redefine them. Document the exact capacities/requirements in `bip39.h`, `mem.h` (`oyama_secure_free` length must match), `keyproto.h` (little-endian 16-byte layout and op range), and `vault_crypto.h` (buffer capacities).
- [ ] **Run:** `capture_test`, `storage_test`, `vault_crypto_test`, `app_controller_test` → PASS.

### Task 5: Regression and fresh review

- [ ] **Run:** full `cmake --build build2 -j4`; focused `compat_test`, `pk_api_header_test*`, `capture_test`, `storage_test`, `app_controller_test`, `cli_integration`; full `ctest --test-dir build2 --output-on-failure` → 42/44 expected (pre-existing `bip39_vault_integration`, supply_chain skip).
- [ ] **Review:** dispatch a fresh reviewer with this plan and the working-tree diff; fix Critical/Important findings with RED→GREEN tests; ledger Minors.
- [ ] **Report:** exception hierarchy, standalone headers, C++20 cleanup, capture error typing, remaining contracts, and the commit/PR summary.
