# Batch A — Vault Data-Integrity Fixes Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make deletion propagate through backups, make merge conflicts truthful and category-local, and reject timestamp/UUID/JSON inputs that currently corrupt or poison the vault.

**Architecture:** Canonicalize UUIDs at every boundary (codec, backup parser, repositories). Make delete + tombstone one vault transaction. Give each stamped merge category its own conflict flag, tombstone snapshot, stats snapshot, and blocked entry. Unify the timestamp domain on the write side with the backup importer. Put one shared JSON depth/size guard in front of both the backup parser and the vault codec. Validate everything the importer will later encode before it clears the vault.

**Tech Stack:** C++20 build (C++11 compat checks remain green for storage headers), libpq, libsodium, nlohmann/json, CMake/CTest, PostgreSQL integration scripts under `storage/tests/` and `cli/tests/`.

**Spec:** `docs/audit/2026-12-03-full-audit.md` — sections 1 (T1–T6), 4 (H1–H6, M1–M5, M11), and 5 (relevant codec/header constraints). Design context: `docs/superpowers/specs/2026-10-31-encrypted-vault-design.md`.

## Global Constraints

- **Do not commit or push.** The user has not asked for commits; leave all changes in the working tree. Each task ends with focused tests, not a commit.
- Keep the C++20 build green. Do not add new C++17-only types to public storage headers; Batch D owns the C++11/17 ABI decision.
- Use `oyama::optional`, `oyama::string_view`, and `oyama::fs` in storage headers, matching the existing compat layer.
- Timestamps are epoch milliseconds. Unit tests use the explicit `now_ms` value they pass; never read the wall clock in codec/merge tests.
- No secret, phrase, or plaintext record may be added to logs, argv, or error text.
- Error messages name the field and value class, e.g. `dose_event <id> field updatedAt: must be positive`.
- PostgreSQL integration tests must use the existing `run_*_test.sh` throwaway-cluster scripts; never the user's real config or database.
- Focused loop: `cmake --build build2 --target <targets>` then `ctest --test-dir build2 -R '<regex>' --output-on-failure`.

## Review Focus

- A dose deleted in vault A, exported, and imported into vault B must stay deleted on B; the export must contain `deletions.events`.
- An equal-`updatedAt` conflict in `events` must block only `events`; a newer `labResults` update in the same backup must still apply, and `preview.blocked` must name `transfem.events`.
- A blocked category must not persist incoming deletion tombstones; restoring the category must restore its tombstone map too.
- An uppercase UUID must not bypass LWW; the older record must never overwrite the newer one, and `get(upper)` must work.
- `updatedAt`/settings stamps of `0` or negative and `createdAt` negative must be rejected at or before write time; a zero optional stamp must never produce an unimportable backup.
- Deep or oversized extras/pkParams must fail with an error, not SIGSEGV/OOM; the CLI must not read an unbounded `@FILE`.
- A backup with the same UUID in two modes/categories must be rejected before `vault.clear()`.
- Preview must not say `ok` for a record that import's encoder will reject (`doseMG > 10000`, malformed supply pack).

---

### Task 1: Canonical UUIDs at every boundary

**Files:**
- Modify: `storage/include/oyama/storage/uuid.h`
- Modify: `storage/src/uuid.cpp`
- Modify: `storage/src/vault_codec.cpp`
- Modify: `storage/src/backup.cpp`
- Modify: `storage/src/vault_dose_event_repository.cpp`
- Modify: `storage/src/vault_tombstone_repository.cpp`
- Test: `storage/tests/vault_codec_test.cpp`
- Test: `storage/tests/vault_repository_test.cpp`

**Interfaces:**
- Produces: `std::string canonical_uuid(oyama::string_view text)` — returns the lowercase 36-character form when `is_uuid(text)` is true, otherwise an empty string. Does not throw.
- Consumes: existing `is_uuid`.

- [ ] **Step 1: Write the failing codec test**

In `storage/tests/vault_codec_test.cpp`, add to `test_dose()`:

```cpp
DoseEvent upper;
upper.id = "AAAAAAAA-AAAA-4AAA-8AAA-AAAAAAAAAAAA";
upper.mode = Mode::Transfem;
upper.route = "oral";
upper.ester = "E2";
upper.time_h = 1.0;
upper.dose_mg = 1.0;
const auto upper_decoded = decode_dose_event(encode_dose_event(upper));
check(upper_decoded.id == "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa",
      "codec canonicalizes an uppercase UUID");
```

- [ ] **Step 2: Run it and verify it fails**

Run: `cmake --build build2 --target vault_codec_test && ./build2/vault_codec_test`
Expected: FAIL with `codec canonicalizes an uppercase UUID`.

- [ ] **Step 3: Implement `canonical_uuid` and use it**

In `uuid.h` add the declaration; in `uuid.cpp`:

```cpp
std::string canonical_uuid(oyama::string_view text) {
    if (!is_uuid(text)) return {};
    std::string result(text.begin(), text.end());
    for (char& c : result) {
        if (c >= 'A' && c <= 'F') c = static_cast<char>(c - 'A' + 'a');
    }
    return result;
}
```

In `vault_codec.cpp`:
- `id_field` returns `canonical_uuid(id)` and fails when it is empty.
- `encode_dose_event` / `encode_lab_result` / `encode_json_record` validate `canonical_uuid(event.id) == event.id` (or canonicalize the value they write; prefer rejecting non-canonical input with `field id: must be a canonical UUID`, so callers cannot silently change identity).

In `backup.cpp`:
- After `id_ok(value, event.id)`, set `event.id = canonical_uuid(event.id)`; same for labs, templates, quick, supplies, plan.
- In `parse_deletions`, store `canonical_uuid(id)` as the key; reject if empty.
- Local record IDs loaded from the vault are already canonical; `merge_stamped` keys are then comparable.

In `vault_dose_event_repository.cpp` and `vault_tombstone_repository.cpp`: canonicalize the incoming id before `vault_.get`/`remove`/`put` comparisons, so `get(upper)` and tombstone matching work.

- [ ] **Step 4: Add the LWW regression test**

In `storage/tests/vault_repository_test.cpp`, after the lab checks, add a local lab with lowercase id and stamp 4000, then call `labs.get` with the uppercase form and assert it returns the record. In `storage/tests/backup_test.cpp`, add a merge test with uppercase incoming id and stamp 1000 against a lowercase local stamp 4000; assert `updated == 0` and the local value survives.

- [ ] **Step 5: Run the focused tests**

Run: `cmake --build build2 --target vault_codec_test vault_repository_test backup_test && ctest --test-dir build2 -R 'vault_codec_test|vault_repository_integration|backup_test|backup_integration' --output-on-failure`
Expected: all pass.

---

### Task 2: Atomic delete + tombstone in the dose repository

**Files:**
- Modify: `storage/include/oyama/storage/vault_dose_event_repository.h`
- Modify: `storage/src/vault_dose_event_repository.cpp`
- Modify: `cli/main.cpp` (`doses remove`)
- Modify: `app/src/app_controller.cpp` (`removeDose`)
- Test: `storage/tests/vault_repository_test.cpp`
- Test: `cli/tests/run_cli_integration.sh`

**Interfaces:**
- Produces: `bool VaultDoseEventRepository::remove_with_tombstone(oyama::string_view id, std::int64_t deleted_at_ms);`
- Consumes: `VaultStore::begin/commit/rollback`, `VaultTombstoneRepository::record`, `canonical_uuid`.

- [ ] **Step 1: Write the failing repository test**

In `storage/tests/vault_repository_test.cpp`, after `doses.remove(dose_a.id)` (or replacing that check), add:

```cpp
DoseEvent doomed{"00000000-0000-0000-0000-000000000099",
                 Mode::Transfem, "oral", "E2", 30.0, 1.0, "{}", 1, 1};
doses.upsert(doomed);
check(doses.remove_with_tombstone(doomed.id, 777), "dose delete writes a tombstone");
check(!doses.get(doomed.id).has_value(), "deleted dose is gone");
auto tombstones = tombs.list();
check(std::any_of(tombstones.begin(), tombstones.end(), [&](const Tombstone& t) {
    return t.kind == "events" && t.record_id == doomed.id && t.deleted_at == 777;
}), "delete records deletions.events");
```

- [ ] **Step 2: Run it and verify it fails**

Run: `cmake --build build2 --target vault_repository_test && ctest --test-dir build2 -R vault_repository_integration --output-on-failure`
Expected: FAIL / compile error: `remove_with_tombstone` is not a member.

- [ ] **Step 3: Implement the atomic method**

In `vault_dose_event_repository.cpp`:

```cpp
bool VaultDoseEventRepository::remove_with_tombstone(
    oyama::string_view id, std::int64_t deleted_at_ms) {
    const std::string canonical = canonical_uuid(id);
    if (canonical.empty()) return false;
    const auto record = vault_.get(canonical);
    if (!record.has_value() || record->kind != kDoseKind) return false;
    vault_.begin();
    try {
        if (!vault_.remove(canonical)) {
            vault_.rollback();
            return false;
        }
        VaultTombstoneRepository(vault_).record(
            Tombstone{"events", canonical, deleted_at_ms});
        vault_.commit();
        return true;
    } catch (...) {
        try { vault_.rollback(); } catch (...) {}
        throw;
    }
}
```

Include `vault_tombstone_repository.h` and `uuid.h`. Keep `remove()` for callers that explicitly do not want a tombstone (tests/import internals), but switch CLI and app to the new method.

- [ ] **Step 4: Wire CLI and app**

`cli/main.cpp` `doses remove`: replace `repository.remove(id)` with `repository.remove_with_tombstone(id, now_ms())`.
`app/src/app_controller.cpp::removeDose`: replace `(void)VaultDoseEventRepository(*vault_).remove(...)` with `(void)VaultDoseEventRepository(*vault_).remove_with_tombstone(..., now_ms())`, using the existing `now_ms()` helper at `app/src/app_controller.cpp:231`.

- [ ] **Step 5: Extend the CLI integration test**

In `cli/tests/run_cli_integration.sh`, after the existing remove block, export and assert the deletion is present:

```sh
backup_path="$work_dir/after-delete.json"
printf '%s\n' "$phrase" | run_cli --phrase-stdin backup export "$backup_path"
grep -q '"deletions"' "$backup_path"
grep -q '"events"' "$backup_path"
# The two-database scenario below is the authoritative resurrection check.
```

In `cli/tests/run_cli_backup_integration.sh`, add the two-database scenario: add a dose in A, export A, import into B, remove the dose in A, export A again, import into B, assert `doses list --mode transfem` on B no longer contains the id.

- [ ] **Step 6: Run the focused tests**

Run: `cmake --build build2 --target vault_repository_test oyama-hrt-cli && ctest --test-dir build2 -R 'vault_repository_integration|cli_integration|cli_backup_integration' --output-on-failure`
Expected: all pass.

---

### Task 3: Category-local merge blocking and tombstone rollback

**Files:**
- Modify: `storage/src/backup.cpp` (`merge_bundle` caller, `merge_stamped` callers)
- Test: `storage/tests/backup_test.cpp`

**Interfaces:**
- No public API change. `merge_stamped` keeps `bool& blocked`; each caller passes its own local flag.

- [ ] **Step 1: Write the failing cross-category test**

In `storage/tests/backup_test.cpp`, add a function `test_merge_conflicts()` that runs inside the PostgreSQL integration path (it needs a vault). Use a local vault with:
- event `kEventA` stamp 4000, dose 2.0;
- lab `kLab` stamp 100, value 10.0.

Build a backup JSON with:
- incoming event `kEventA` stamp 4000, dose 9.0 (equal stamp, different content);
- incoming lab `kLab` stamp 200, value 20.0 (newer, no conflict).

Call `preview_backup` and `import_backup`. Assert:
```cpp
check(std::find(imported.preview.blocked.begin(),
                imported.preview.blocked.end(),
                "transfem.events") != imported.preview.blocked.end(),
      "event conflict is reported in preview.blocked");
check(imported.preview.stats.updated == 1,
      "only the lab update is counted");
check(labs.get(kLab).has_value() && labs.get(kLab)->value == 20.0,
      "lab update applied despite event conflict");
check(events.get(kEventA).has_value() && events.get(kEventA)->dose_mg == 2.0,
      "event conflict keeps local");
```

Add a second case with an incoming deletion for a different lab id in the same blocked backup; assert that deletion does not persist (`tombs.list()` has no `labResults` entry for that id) and the record is still present.

- [ ] **Step 2: Run it and verify it fails**

Run: `cmake --build build2 --target backup_test && ctest --test-dir build2 -R backup_integration --output-on-failure`
Expected: FAIL on the blocked/stats/lab checks.

- [ ] **Step 3: Change the caller to per-category state**

In `merge_bundle`, inside the per-mode loop:
- Replace the single `const auto& original_tomb = state.tombstones;` and `bool blocked = false;` with, for each stamped category:
  - `auto event_tomb_before = state.tombstones["events"];`
  - `auto event_stats_before = state.preview.stats;`
  - `auto event_removed_before = state.preview.removed_ids.size();`
  - `bool events_blocked = false;`
  - after `merge_events(...)`, if `events_blocked`: restore the events vector from `event_by_id`, restore `state.tombstones["events"] = event_tomb_before;`, restore stats/removed_ids, and `state.preview.blocked.push_back(key + ".events");`.
- Repeat with independent snapshots for `labResults` and `doseTemplates`.
- Do **not** restore other categories' tombstones when one category blocks.

- [ ] **Step 4: Ensure `merge_stamped` never leaves a half-applied category**

On `blocked = true`, `merge_stamped` currently returns before clearing/rebuilding `local`. The caller restores from `by_id`, so that is safe; keep it, but add an explicit comment and assert in the test that both the vector and tombstone map are restored.

- [ ] **Step 5: Run the focused tests**

Run: `cmake --build build2 --target backup_test && ctest --test-dir build2 -R backup_integration --output-on-failure`
Expected: all pass, including the existing self-import and preference checks.

---

### Task 4: Unify the timestamp domain

**Files:**
- Modify: `storage/src/vault_codec.cpp`
- Modify: `cli/main.cpp`
- Test: `storage/tests/vault_codec_test.cpp`
- Test: `cli/tests/run_cli_integration.sh`

**Interfaces:**
- No public API change. Add internal `check_created_at(std::int64_t, field, kind, id)` and `write_optional_stamp(json&, key, optional<int64_t>)` in `vault_codec.cpp`.
- Add CLI helper `std::int64_t parse_stamp(const std::string&, option, bool require_positive)`.

- [ ] **Step 1: Write the failing codec tests**

In `vault_codec_test.cpp`:
```cpp
DoseEvent zero_stamp;
zero_stamp.id = "00000000-0000-0000-0000-0000000000aa";
zero_stamp.route = "oral"; zero_stamp.ester = "E2";
zero_stamp.time_h = 1; zero_stamp.dose_mg = 1;
zero_stamp.updated_at = 0;
const auto zero_encoded = encode_dose_event(zero_stamp);
check(zero_encoded.find("updatedAt") == std::string::npos,
      "zero updatedAt is omitted");
check(!decode_dose_event(zero_encoded).updated_at.has_value(),
      "zero updatedAt round-trips as absent");

DoseEvent negative_created = zero_stamp;
negative_created.created_at = -1;
check(throws_field([&] { (void)encode_dose_event(negative_created); },
                   "createdAt"),
      "negative createdAt is rejected");
```

- [ ] **Step 2: Run it and verify it fails**

Run: `cmake --build build2 --target vault_codec_test && ./build2/vault_codec_test`
Expected: FAIL on the zero-stamp and negative-created checks.

- [ ] **Step 3: Implement the codec rules**

- `encode_settings`: only write `weightUpdatedAt`/`birthYearUpdatedAt`/`pkParamsUpdatedAt` when the value is `> 0`; throw on negative with `must not be negative`.
- `encode_dose_event` / `encode_lab_result` / `encode_json_record`: only write `updatedAt` when `> 0`; throw on negative. Always write `createdAt`, requiring `>= 0` (0 = unknown/legacy).
- Keep `decode_*` accepting `>= 0` for backward compatibility; a zero optional stamp decodes as `nullopt` if the field is absent, and as `0` if explicitly present (but export will omit it next time).

- [ ] **Step 4: Reject bad CLI stamps before writing**

In `cli/main.cpp`, replace raw `parse_i64` for:
- `doses add --updated-at`: require `> 0`.
- `doses add --created-at`: require `>= 0`.
- `settings set --updated-at`: require `> 0`.
- `settings set --pk-params-updated-at`: require `> 0`.
Also reject values `> now_ms() + 5 * 60 * 1000` with `is out of range`.
Do not change `--id` parsing here.

- [ ] **Step 5: Add CLI regression checks**

In `cli/tests/run_cli_integration.sh`:
```sh
if printf '%s\n' "$phrase" | run_cli --phrase-stdin doses add --mode transfem \
    --route oral --ester E2 --dose-mg 1 --time-h 1 --updated-at 0; then
    echo "zero updatedAt was accepted" >&2; exit 1
fi
if printf '%s\n' "$phrase" | run_cli --phrase-stdin doses add --mode transfem \
    --route oral --ester E2 --dose-mg 1 --time-h 1 --created-at -5; then
    echo "negative createdAt was accepted" >&2; exit 1
fi
```
Add the analogous `settings set --updated-at 0` case.

- [ ] **Step 6: Run the focused tests**

Run: `cmake --build build2 --target vault_codec_test oyama-hrt-cli && ctest --test-dir build2 -R 'vault_codec_test|cli_integration|cli_vault_integration' --output-on-failure`
Expected: all pass.

---

### Task 5: Normalize legacy tombstone kinds

**Files:**
- Modify: `storage/src/legacy_migration.cpp`
- Test: `storage/tests/legacy_migration_test.cpp`

**Interfaces:**
- Produces (internal): `std::string normalize_tombstone_kind(std::string kind)` — maps `dose_events`→`events`, `lab_results`→`labResults`, `dose_templates`→`doseTemplates`; returns other kinds unchanged.

- [ ] **Step 1: Update the failing migration expectation**

In `legacy_migration_test.cpp`, change the expected tombstone kind/payload from `dose_events` to `events`. Keep the count assertion.

- [ ] **Step 2: Run it and verify it fails**

Run: `cmake --build build2 --target legacy_migration_test && ctest --test-dir build2 -R legacy_migration_integration --output-on-failure`
Expected: FAIL showing `dose_events` still stored.

- [ ] **Step 3: Implement the mapping**

In `legacy_migration.cpp`, when reading tombstones in `read_tombstones`, apply `normalize_tombstone_kind(result.text(row, 0))` before constructing `Tombstone`. Keep `deleted_at` and `record_id` unchanged. Unknown kinds are preserved so the migration does not silently drop data.

- [ ] **Step 4: Add an export-propagation check**

In `legacy_migration_test.cpp`, after migration, call `VaultTombstoneRepository(vault).list()` and assert the kind is `events`; then call `export_backup_json(vault, now)` and assert `"deletions"` contains an `"events"` object. (If the test does not already include `backup.h`, add the include and link `oyama_storage` is already present.)

- [ ] **Step 5: Run the focused test**

Run: `cmake --build build2 --target legacy_migration_test && ctest --test-dir build2 -R legacy_migration_integration --output-on-failure`
Expected: pass.

---

### Task 6: Shared JSON depth/size guard for the vault codec and CLI `@FILE`

**Files:**
- Create: `storage/include/oyama/storage/json_limits.h`
- Modify: `storage/src/backup.cpp` (use the shared `depth_within`)
- Modify: `storage/src/vault_codec.cpp`
- Modify: `cli/main.cpp` (`read_json_argument`)
- Test: `storage/tests/vault_codec_test.cpp`
- Test: `cli/tests/run_cli_integration.sh`

**Interfaces:**
- `json_limits.h` (public, `namespace oyama::storage`):
  - `constexpr std::size_t kMaxJsonDepth = 64;`
  - `constexpr std::size_t kMaxRecordJsonBytes = 1U * 1024U * 1024U;`
  - `bool depth_within(oyama::string_view text, std::size_t max_depth);` (inline)
- CLI `read_json_argument` uses `kMaxRecordJsonBytes` as the file cap; `vault_codec.cpp` uses both constants.

- [ ] **Step 1: Write the failing codec tests**

In `vault_codec_test.cpp`:
```cpp
const auto make_dose = [] {
    DoseEvent dose;
    dose.id = "00000000-0000-0000-0000-0000000000ab";
    dose.mode = Mode::Transfem;
    dose.route = "oral";
    dose.ester = "E2";
    dose.time_h = 1.0;
    dose.dose_mg = 1.0;
    dose.created_at = 1;
    return dose;
};
std::string deep(50000, '[');
deep.append(50000, ']');
DoseEvent deep_dose = make_dose();
deep_dose.extras_json = R"({"x":)" + deep + "}";
check(throws_field([&] { (void)encode_dose_event(deep_dose); }, "payload"),
      "deep extras are rejected without crashing");

const std::string huge =
    R"({"x":")" + std::string(1024U * 1024U + 1U, 'a') + R"("})";
DoseEvent huge_dose = make_dose();
huge_dose.extras_json = huge;
check(throws_field([&] { (void)encode_dose_event(huge_dose); }, "payload"),
      "oversized extras are rejected");
```

- [ ] **Step 2: Run it and verify it fails**

Run: `cmake --build build2 --target vault_codec_test && ./build2/vault_codec_test`
Expected: FAIL (deep test crashes or does not throw; huge test does not throw).

- [ ] **Step 3: Implement the guard**

- Add `storage/include/oyama/storage/json_limits.h` with an iterative, string/escape-aware `inline bool depth_within(...)` copied from `backup.cpp`'s `depth_within`, plus `kMaxJsonDepth` and `kMaxRecordJsonBytes`.
- In `vault_codec.cpp::parse_object`, before `json::parse`:
  - if `text.size() > kMaxRecordJsonBytes` → `fail(kind, id, "payload", "is too large")`;
  - if `!depth_within(text, kMaxJsonDepth)` → `fail(kind, id, "payload", "is nested too deeply")`.
- In `canonical()`, after `dump`, if the size exceeds `kMaxRecordJsonBytes` → `fail(kind, id, "payload", "is too large")`. The helper needs the kind/id; use a `canonical_checked(value, kind, id)` wrapper for encoders.
- In `backup.cpp`, replace the local `depth_within` with the shared one; pass `kMaxBackupJsonDepth` (keep the public backup constant).
- In `cli/main.cpp::read_json_argument`, check `contents.size() > kMaxRecordJsonBytes` after reading (or use `tellg` before reading) and throw `Error("JSON file is too large")`.

- [ ] **Step 4: Add the CLI file-size test**

In `cli/tests/run_cli_integration.sh`, create a file of `kMaxRecordJsonBytes + 1` bytes (a loop with `dd`/`head -c`), pass it as `--extras @file`, and assert non-zero exit.

- [ ] **Step 5: Run the focused tests**

Run: `cmake --build build2 --target vault_codec_test oyama-hrt-cli && ctest --test-dir build2 -R 'vault_codec_test|cli_integration' --output-on-failure`
Expected: pass; the deep test exits cleanly, no SIGSEGV.

---

### Task 7: Preserve `createdAt` through export/import

**Files:**
- Modify: `storage/src/backup.cpp` (`parse_event`, `parse_lab`, `event_json`, `lab_json`)
- Test: `storage/tests/backup_test.cpp`

**Interfaces:**
- Backup event/lab JSON gains `createdAt` on export; import reads it when present (default 0 when absent for older bundles).

- [ ] **Step 1: Write the failing round-trip test**

In `run_vault_backup_checks`, set `dose.created_at = 1234;` and `lab.created_at = 2345;`. After `export_backup_json`, parse `exported_root` and assert:
```cpp
check(exported_root["modes"]["transfem"]["events"][0]["createdAt"] == 1234,
      "event createdAt is exported");
check(exported_root["modes"]["transfem"]["labResults"][0]["createdAt"] == 2345,
      "lab createdAt is exported");
```
After import into a cleared vault, assert `events.list(...)[0].created_at == 1234` and `labs.list(...)[0].created_at == 2345`.

- [ ] **Step 2: Run it and verify it fails**

Run: `cmake --build build2 --target backup_test && ctest --test-dir build2 -R backup_integration --output-on-failure`
Expected: FAIL (keys missing / values 0).

- [ ] **Step 3: Implement the fields**

- `event_json`: add `{"createdAt", event.created_at}`.
- `lab_json`: add `{"createdAt", lab.created_at}`.
- `parse_event`: after `read_stamp`, if `value.contains("createdAt")`, use `required_integer`-like validation (`is_number_integer`, `>= 0`); on failure set `error`; otherwise `event.created_at = value.at("createdAt").get<std::int64_t>()`.
- `parse_lab`: same, assigning `lab.created_at`.
- If the key is absent, keep 0 (legacy compatibility) and do not add an error.

- [ ] **Step 4: Run the focused test**

Run: `cmake --build build2 --target backup_test && ctest --test-dir build2 -R backup_integration --output-on-failure`
Expected: pass.

---

### Task 8: Export cap, duplicate UUIDs, and preview/import agreement

**Files:**
- Modify: `storage/src/backup.cpp`
- Test: `storage/tests/backup_test.cpp`

**Interfaces:**
- `export_backup_json` and `write_backup_file` throw `Error` when the payload exceeds `kMaxBackupFileBytes`.
- `parse_bundle` rejects the same UUID appearing in more than one mode/category.
- `parse_template`/`parse_plan` enforce `doseMG <= 10000`; `parse_supply` validates the pack fields the codec validates.

- [ ] **Step 1: Write the failing tests**

In `test_input_limits` (or a new `test_export_limits`):
```cpp
const std::string huge(kMaxBackupFileBytes + 1, 'x');
bool threw = false;
try { write_backup_file(make_temp_dir() / "huge.json", huge); }
catch (const Error&) { threw = true; }
check(threw, "export refuses a payload above the backup cap");
```
In `run_vault_backup_checks` or a new `test_duplicate_ids`, build a bundle JSON with `kEventA` in both `modes.transfem.events` and `modes.transmasc.events`; write it; call `preview_backup`; assert `!preview.ok` and an error contains `duplicate`.
Add a template with `doseMG: 20000` and a supply with `pack: {"kind": "vial"}` (missing `ml`); assert preview is not ok / blocked and import throws, rather than preview ok then import throwing.

- [ ] **Step 2: Run and verify failure**

Run: `cmake --build build2 --target backup_test && ctest --test-dir build2 -R backup_integration --output-on-failure`
Expected: FAIL on the three checks.

- [ ] **Step 3: Implement the guards**

- `export_backup_json`: after `build_export(...).dump()`, if `text.size() > kMaxBackupFileBytes`, throw `Error("backup JSON is too large")`.
- `write_backup_file`: at entry, if `contents.size() > kMaxBackupFileBytes`, throw `Error("backup is too large")`.
- `parse_bundle`: create `std::set<std::string> seen_ids;` before the mode loop; pass a reference into `ParseArrayFn`; in `parse_array`, after `record.id` is canonical, if `!seen_ids.insert(record.id).second`, push `parsed.errors.push_back(key + "." + name + ": duplicate id across backup")` and set `parsed.valid=false` (via the existing error path).
- `parse_template`: add `dose > kDoseMax` to the invalid-template condition.
- `parse_plan`: add `dose > kDoseMax` to the invalid-plan condition.
- `parse_supply`: validate the pack object with the same rules as `validate_pack` in `vault_codec.cpp` (allowed keys, positive `ml`/`mgPerMl`/`mg`, known kinds) and require `startedAt > 0`. Reuse a local `validate_pack(const json&, std::string&)` helper to avoid duplicating the codec's logic.

- [ ] **Step 4: Run the focused test**

Run: `cmake --build build2 --target backup_test && ctest --test-dir build2 -R backup_integration --output-on-failure`
Expected: pass; existing self-import/preference checks stay green.

---

### Task 9: Make `VaultTombstoneRepository::record_many` actually transactional

**Files:**
- Modify: `storage/include/oyama/storage/vault_store.h`
- Modify: `storage/src/vault_store.cpp`
- Modify: `storage/src/vault_tombstone_repository.cpp`
- Test: `storage/tests/vault_repository_test.cpp`

**Interfaces:**
- Produces: `bool VaultStore::in_transaction() const;`
- `record_many` begins/commits only when `!vault_.in_transaction()`; when called inside an existing transaction it joins it.

- [ ] **Step 1: Write the failing test**

In `vault_repository_test.cpp`:
```cpp
check(!vault.in_transaction(), "vault starts outside a transaction");
tombs.record_many({{"events", {{tombstone_id, 99}}}});
check(!vault.in_transaction(), "record_many closes its own transaction");
vault.begin();
tombs.record(Tombstone{"events", "eeeeeeee-eeee-4eee-8eee-eeeeeeeeeeee", 100});
vault.commit();
check(tombs.list().size() >= 2, "record_many/record join an open transaction");
```

- [ ] **Step 2: Run and verify failure**

Run: `cmake --build build2 --target vault_repository_test && ctest --test-dir build2 -R vault_repository_integration --output-on-failure`
Expected: compile error (`in_transaction` missing).

- [ ] **Step 3: Implement transaction tracking and wrapping**

- In `VaultStore::Impl` add `bool transaction_active{false};`; set true in `begin()`, false in `commit()`/`rollback()` after success; `in_transaction()` returns it.
- In `record_many`:
```cpp
const bool own_transaction = !vault_.in_transaction();
if (own_transaction) vault_.begin();
try {
    // existing scan + merge + put body
    if (own_transaction) vault_.commit();
} catch (...) {
    if (own_transaction) { try { vault_.rollback(); } catch (...) {} }
    throw;
}
```
- Do not change `record`/`remove`/`prune_before` beyond using the same store.

- [ ] **Step 4: Run the focused test**

Run: `cmake --build build2 --target vault_repository_test && ctest --test-dir build2 -R vault_repository_integration --output-on-failure`
Expected: pass.

---

### Task 10: Full Batch A regression and hand-off

**Files:**
- Modify (tests only if a gap is found): `storage/tests/backup_test.cpp`, `storage/tests/vault_codec_test.cpp`, `storage/tests/vault_repository_test.cpp`, `cli/tests/run_cli_integration.sh`, `cli/tests/run_cli_backup_integration.sh`
- Modify: `docs/audit/2026-12-03-full-audit.md` (mark Batch A items verified; do not rewrite history)

**Interfaces:** none.

- [ ] **Step 1: Run the full focused matrix**

Run:
```sh
cmake --build build2 --target vault_codec_test vault_repository_test backup_test legacy_migration_test oyama-hrt-cli
ctest --test-dir build2 -R 'vault_codec_test|vault_repository_integration|backup_test|backup_integration|legacy_migration_integration|cli_integration|cli_vault_integration|cli_backup_integration' --output-on-failure
```
Expected: all pass (or SKIP 77 only when PostgreSQL tools are unavailable).

- [ ] **Step 2: Verify the original audit PoCs**

Re-run the exact scenarios from the storage audit:
- delete → export → second-device import: deleted dose absent, `deletions.events` present.
- equal-stamp event conflict + newer lab: lab updated, event kept, `blocked` names `events`.
- blocked category + deletion: no tombstone persisted, record still present.
- uppercase UUID older record: newer local value survives.
- `--updated-at -1` / `0`, `--created-at -5`: non-zero exit, no record written.
- `--extras @FILE` deep/oversized: error, no crash.
- export >63 MiB: error before writing.

- [ ] **Step 3: Update the audit status**

In `docs/audit/2026-12-03-full-audit.md`, add a short “Batch A status” note at the top of section 4 listing which findings are fixed and which tests pin them. Do not delete the original findings.

- [ ] **Step 4: Report**

Summarize for the user: fixed findings, test commands/results, remaining Batch A caveats (existing pre-fix deletions cannot be retroactively tombstoned; merge of missing-stamp records still blocks by design), and ask whether to proceed to Batch B. Do not commit.
