# Local Page Parity — Milestone 1 Design

**Status:** proposed, not implemented.

**Scope:** the first four local-only pages chosen for replication: Export,
Import, Lab (read-only), and the Settings → Data section. Cloud-dependent
upstream pages (account, sharing, community vote, two-factor, sessions) are
excluded.

## Why this shape

The upstream web app puts Export, Import, and Lab behind settings. The desktop
app already has the encrypted vault, the backup engine, and a vault-backed lab
repository, but no UI for any of them. Milestone 1 exposes the existing,
already-tested storage operations; it does not add new backup or lab semantics.

## Navigation

- Settings gets a **Data** tab with three rows:
  - **Export backup** → Export page.
  - **Import backup** → Import page.
  - **Lab results** → Lab page (shows the count for the current mode).
- A back action returns to Settings; the Data tab stays selected. The existing
  sidebar/tab model is kept.
- The rows show a short description and are disabled while the vault is locked
  or a backup operation is running.

## Export page

- A path field prefilled with
  `~/Downloads/oyama-hrt-backup-YYYYMMDD.oyamaebk` (or `.json` for plaintext).
  A native picker is deferred so the Qt 5.15 compatibility build does not need
  a different dialog API.
- Encryption is on by default. The user enters the vault phrase (the same one
  used to unlock) to derive the backup key; the phrase is never stored.
- A plaintext export toggle repeats the CLI warning: the file contains health
  data in clear text and is written 0600.
- The page verifies the phrase before writing and shows success with the path.
- Errors (wrong phrase, permission denied, oversized export) stay inline.

## Import page

- Path field; encrypted files are detected by the `OYAMAEBK` magic.
- Encrypted files ask for the backup phrase; plaintext files require the
  explicit plaintext confirmation.
- **Preview first:** show per-category counts, issues, blocked categories, and
  deletions that will be applied. The import button is disabled until a
  successful preview.
- Import uses the existing LWW/tombstone merge; show added/updated/skipped/
  removed counts afterwards.
- The page warns that a regular import replaces records and that a complete
  backup merges; link to Export to take a backup first.

## Lab page (read-only)

- Lists `LabResult` rows for the current mode, newest first: date/time, value,
  unit, assay, and an optional note if the storage gains one.
- Empty state explains that lab results arrive through backup import or legacy
  migration in this milestone.
- No edit/delete controls in Milestone 1; those follow when the lab form is
  ported. A visually explicit “read-only” note prevents the expectation.
- Values are shown with `Text.PlainText`; no chart or calibration comparison.

## Settings → Data

- Shows the vault state, the current backup format version
  (`oyama-hrt-complete-backup` v1), and the lab count.
- Links to the three pages above. No database path or key material is shown.

## Data/API additions

New `AppController` members (names may be adjusted during implementation):

- `QVariantList labResults` (read-only property, refreshed on unlock/mode
  change).
- `Q_INVOKABLE bool exportBackup(const QString& path, bool plaintext,
  const QString& phrase);`
- `Q_INVOKABLE QVariantMap previewBackup(const QString& path,
  const QString& phrase);`
- `Q_INVOKABLE QVariantMap importBackup(const QString& path,
  const QString& phrase);`
- `Q_INVOKABLE bool backupFileIsEncrypted(const QString& path);`
- `bool backupBusy` and a status/error string for the UI.

The controller calls the existing `export_backup`/`export_encrypted_backup`,
`backup_file_is_encrypted`, `preview_backup`, and `import_backup`. It does not
reimplement merge rules. All operations run off the GUI thread where the
existing worker/thread pattern allows; otherwise they are bounded by the
storage caps (64 MiB, depth 64) and a busy state.

## i18n

Every string goes through `T`/the existing translation JSON files (`en`, `zh`,
`ru`, `fa`). The pages use the existing `PageHeader`, `PageColumn`,
`SettingsRow`, `AppButton`, `AppTextField`, and `InlinePrompt` components.

## Security rules

- The vault phrase and backup phrase are never logged, stored, placed in argv,
  or copied to the clipboard.
- Plaintext export requires an explicit toggle and shows the existing CLI
  warning.
- Encrypted export/import use the existing `OYAMAEBK` v1 envelope and 0600 file
  mode.
- File paths come from the file picker; no shell interpolation.
- The Lab page is read-only and uses `Text.PlainText`.

## Acceptance

- Export writes a backup that the CLI can preview/import; an encrypted export
  cannot be imported without its phrase.
- Import preview matches the CLI counts for the same file; a blocked category
  is shown and does not roll back other categories.
- Lab list shows the imported rows for the current mode and no rows for the
  other mode.
- All four pages have en/zh/ru/fa strings and pass the Qt shell smoke tests.
- Focused tests: controller export/preview/import round-trip with synthetic
  temp files; QML smoke checks for the new pages and Data rows.

## Deferred

- Lab add/edit/delete and calibration comparison.
- Export/import progress bars for very large files.
- Share/cloud pages, plan, supplies, forecast.
- Native portal integration beyond `QtQuick.Dialogs`; a path fallback may be
  added if a Qt5 build lacks the dialog.
