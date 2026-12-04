# Changelog

## Unreleased

- Modularize the C99 PK core into route modules (`transfem/*`, `transmasc/*`),
  with a shared kernel, dispatch registry, and split public headers, while
  preserving numerical parity with upstream.
- Add nasal, subcutaneous, and pellet testosterone routes; bicalutamide remains
  unsupported in the C result struct and is skipped by the comparison harness.
- Model oral testosterone undecanoate, align pellet release/wear with upstream,
  and make the PK comparison fail closed on missing or errored scenarios.
- Require C++20 (the compat headers are now thin standard aliases) and unify the
  storage exceptions under `Error`.

## 0.6.0 — 2026-11-03

- Pin Qt, PostgreSQL, libsodium, nlohmann/json, and Xen to checksum-verified
  source archives, with an offline bootstrap script and a CycloneDX SBOM.
- Add `off`, `standard`, and `full` security profiles. `standard` is the
  default; `oyama-hrt-cli version --verbose` reports the active profile.
- Generate new vault recovery phrases as 24-word BIP39 mnemonics (256 bits of
  entropy); existing vaults keep their original phrase.  Add memory hygiene
  primitives and a panic lock (full profile) that wipes phrase buffers and
  shows a solid gray screen.  Add a best-effort capture guard (full profile)
  that blacks out the window on screenshot detection.  Add a versioned key
  protocol codec and a reference Xen key-isolation deployment (full profile).
- C++11 baseline with Qt 6.4 default and Qt 5.15.2 compatibility.
- 9 cross-platform binaries (Linux, FreeBSD, OpenBSD × 3 profiles). NetBSD is
  not built for this release because the NetBSD build machine was unavailable.
- Rebuild the vault screens (setup, unlock, migration, unavailable, panic) on
  the app's design system: they follow the light and dark themes (the setup
  page was unreadable in light), are translated, and lay the 24 words out in
  four numbered columns. A wrong phrase on the panic screen keeps the grey
  screen. Field lines are straight, as on the web.

## 0.5.1 — 2026-11-01

- Align vault pages with the PR #10 design system.
- Add a Makefile security-mode switch (`SECURITY=0/1`).
- Add cross-platform man pages.
- Add XFCE/KDE desktop integration.
- Add NetBSD build and packaging support.
- Harden backup handling and CLI secret exposure.
- Complete OpenBSD build and test support.

## 0.5.0 — 2026-11-01

- First release with the application-layer encrypted vault.
- Argon2id KEK, AES-256-GCM/XChaCha20-Poly1305 records, UUID-bound AAD.
- Seven-word EFF paper recovery phrase.
- Legacy plaintext migration with SHA-256 verification and atomic promotion.
- Encrypted `OYAMAEBK` backups by default.
- Vault-gated Qt/QML shell.

## 0.1.2 — 2026-10-30

- Support Qt 6.4 and clear settings hover state.

## 0.1.1 — 2026-10-30

- Desktop UI overhaul with i18n, warm theme, and E2 chart.

## 0.1.0 — 2026-10-30

- First desktop-interface milestone.