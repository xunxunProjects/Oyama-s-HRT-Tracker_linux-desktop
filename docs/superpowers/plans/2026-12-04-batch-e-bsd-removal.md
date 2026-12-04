# Batch E — Remove BSD Support (Approved Scope)

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task.

**Goal:** Make the repository Linux-only in code, build files, and current documentation. Keep historical documents and released artifacts, but mark the historical docs with a banner and a credential-rotation warning.

**Architecture:** Delete the dead BSD code paths and presets, rewrite current docs to Linux-only, and add a standard historical banner to the old design/plan documents that mention BSD. Do not rewrite CHANGELOG history, release assets, the BIP39 word list (`dragonfly`), or Windows guards.

**Spec:** `docs/audit/2026-12-03-full-audit.md` Batch E and the user-approved scope: current code/build/current docs Linux-only; historical docs keep their text plus a banner; historical CHANGELOG and released assets stay; credentials in historical docs must be rotated.

## Global Constraints

- No commits or pushes.
- Linux build/tests must stay green.
- Do not touch `CHANGELOG.md` history or `docs/audit/2026-12-03-full-audit.md` (audit record).
- Historical files under `docs/superpowers/` get only a banner, no content rewrite.
- Keep the BIP39 word `dragonfly`, Windows `_WIN32` guards, and already-published release assets.

## Review Focus

- No FreeBSD/OpenBSD code path, configure preset, build preset, or current-doc instruction remains.
- The Linux entropy path still works (`bip39_test` and the vault tests).
- Current docs do not promise BSD support or BSD package commands.
- Every historical doc that mentions BSD has the banner; the banner tells readers not to reuse test credentials.
- CHANGELOG and release assets are untouched.

---

### Task 1: Code and build files

**Files:** `CMakeLists.txt`, `CMakePresets.json`, `Makefile`, `vault/src/bip39.c`, `storage/src/local_cluster.cpp`, `scripts/bootstrap-third-party.sh`, `third_party/README.md`, `app/tests/run_app_controller_test.sh`

- [ ] **Build evidence first:** run `cmake -S . -B build2 && cmake --build build2 --target bip39_test -j4 && ctest --test-dir build2 -R '^(bip39_test|vault_crypto_test)$'` → PASS before the edit (baseline).
- [ ] **Implement:** Change the project description to Linux; delete the OpenBSD CMake block; delete every `freebsd-*` configure/build/test preset; rewrite the Makefile header and any BSD branches; keep only the Linux `getrandom` + `/dev/urandom` entropy path in `bip39.c`; remove the FreeBSD/OpenBSD package lines from `postgres_install_hint`; remove the `shasum` fallback from `bootstrap-third-party.sh` (require `sha256sum`); remove BSD verification text from `third_party/README.md`; remove any BSD `stat` fallback in the app test script.
- [ ] **Run:** rebuild `bip39_test`, `vault_crypto_test`, `oyama-hrt-app`, `oyama-hrt-cli`; run `cmake --list-presets` and confirm no FreeBSD preset. Then `grep -rn "FreeBSD\\|OpenBSD\\|freebsd"` over code/build paths (excluding `CHANGELOG.md`, `docs/audit/`, `docs/superpowers/`) → only allowed historical references remain.

### Task 2: Current documentation

**Files:** `README.md`, `SECURITY.md`, `app/README.md`, `docs/README.md`, `docs/dependencies.md`, `docs/SUPPORT.md`, `docs/security/recovery-phrase.md`, `docs/security/vulnerability-report-template.md`, `docs/next-pr-handoff.md`, `man/oyama-hrt-app.1`, `man/oyama-hrt-cli.1`

- [ ] **Update:** Replace “Linux/BSD”, “Linux and BSD”, FreeBSD/OpenBSD instructions, package names, and CI/release matrix mentions with Linux-only wording. Remove the BSD rows/sections rather than saying “BSD is untested”. Keep Linux distribution package lists.
- [ ] **Verify:** `grep -rn "FreeBSD\\|OpenBSD\\|NetBSD\\|Linux/BSD\\|Linux and BSD"` over the current docs/man pages (excluding `docs/audit/`, `docs/superpowers/`, `CHANGELOG.md`) → no hits.

### Task 3: Historical-document banner

**Files:** every file under `docs/superpowers/` that mentions BSD: `plans/2026-10-30-desktop-ui-overhaul.md`, `plans/2026-11-02-phase-0-supply-chain.md`, `plans/2026-11-02-security-hardening-roadmap.md`, `specs/2026-10-29-linux-desktop-design.md`, `specs/2026-10-30-desktop-ui-overhaul-design.md`, `specs/2026-10-31-encrypted-vault-design.md`, `specs/2026-11-02-security-architecture-design.md` (extend the list if grep finds more)

- [ ] **Add** this banner as the first block of each file, above the existing title:

```markdown
> **Historical document.** BSD support was removed on 2026-12-04; Linux is the
> only supported platform. Any test-VM accounts or plaintext credentials in
> this document are historical: do not reuse them, and rotate any account that
> ever used them.
```

- [ ] **Verify:** every `docs/superpowers/` file with `FreeBSD`, `OpenBSD`, `NetBSD`, or `Linux/BSD` starts with the banner; no other content in those files changed (`git diff` review).

### Task 4: Regression and fresh review

- [ ] **Run:** `cmake -S . -B build2 -G Ninja`, `cmake --build build2 -j4`, full `ctest --test-dir build2 --output-on-failure` → 44/45 expected (pre-existing `bip39_vault_integration`; `supply_chain_hashes` skipped). `cmake --list-presets` succeeds.
- [ ] **Review:** dispatch a fresh reviewer with this plan and the working-tree diff; fix Critical/Important findings, ledger Minors.
- [ ] **Report:** code/build deletions, current-doc rewrite, historical banners, unchanged CHANGELOG/assets, credential-rotation recommendation.
