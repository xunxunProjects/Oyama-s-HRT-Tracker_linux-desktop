# Batch B1 — Security High/Medium Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make the full-profile panic lock actually reachable (in-app shortcut plus X11 global hotkey), move the HRT mode out of plaintext QSettings into the encrypted vault, and remove `/tmp` from PostgreSQL socket auto-discovery.

**Architecture:** The panic module gets a real X11 backend only when X11 is available, and reports "unsupported" instead of a false success when it cannot register. The app registers the global hotkey in the full profile and always exposes an in-app `Shortcut`. The mode becomes an encrypted `VaultPreferencesRepository` entry (`ui-mode`) read on unlock; `UiPreferences` stops reading/writing `ui/mode` and removes the old key. Socket discovery drops `/tmp` and accepts only a Unix socket inode.

**Tech Stack:** C99 panic module + Xlib/pthreads, Qt 6/QML, C++20 storage, libpq, CMake/CTest, PostgreSQL integration scripts.

**Spec:** `docs/audit/2026-12-03-full-audit.md` — security H1, M1, M2; `docs/security/panic.md`; `docs/security/profiles.md`.

## Global Constraints

- **Do not commit or push.** The user has not asked for commits; Batch A and B changes remain in the working tree.
- Keep the C++20 build green and the C99 panic module warning-clean.
- The X11 backend is optional at build time (`find_package(X11 QUIET)`); without it, `oyama_panic_start()` must return `OYAMA_VAULT_ERR_UNSUPPORTED`, never false success.
- Wayland has no portable global hotkey in this design; the in-app shortcut is the Wayland path. Document it.
- The mode is sensitive metadata: no new plaintext copy may be written. Remove the old `ui/mode` QSettings key on startup.
- Socket discovery must not include `/tmp`; only `S_ISSOCK` files count as sockets.
- Tests must not use the user's real config/database. The mode test uses the existing throwaway cluster fixture; the socket test uses a temp directory and a random high port.
- Focused loop: `cmake --build build2 --target <targets>` then `ctest --test-dir build2 -R '<regex>' --output-on-failure`.

## Review Focus

- Panic is reachable while unlocked from both the in-app shortcut and (on X11/full) the global hotkey; `oyama_panic_start()` never returns OK when no backend registered.
- The panic page still requires the phrase and wrong phrases keep the gray screen.
- `ui/mode` disappears from QSettings; the selected mode survives lock/unlock through the encrypted vault; backups carry `ui-mode`.
- Socket discovery excludes `/tmp` and ignores a regular file named `.s.PGSQL.<port>`; a real Unix socket is accepted.
- No regression in the vault gate, capture guard, CLI, or the existing app-controller scenarios.

---

### Task 1: Real X11 panic backend

**Files:**
- Modify: `security/src/panic.c`
- Modify: `CMakeLists.txt` (security-full target)
- Modify: `security/tests/panic_test.c`
- Test: `security/tests/panic_test.c`

**Interfaces:**
- `oyama_panic_start()` returns `OYAMA_VAULT_OK` only when a backend registered; otherwise `OYAMA_VAULT_ERR_UNSUPPORTED` (or an argument/callback error).
- `oyama_panic_stop()` is idempotent; `oyama_panic_create()` sets `*out = NULL` on failure.
- Supported accelerator tokens: `ctrl`/`control`, `alt`, `shift`, `super`/`meta`, and a key name (`escape`, `space`, `return`, `tab`, `backspace`, `delete`, or one character).

- [ ] **Step 1: Write the failing panic test**

In `security/tests/panic_test.c`, replace the unconditional start/stop checks with:

```c
const int started = oyama_panic_start(p);
check(started == OYAMA_VAULT_OK ||
          started == OYAMA_VAULT_ERR_UNSUPPORTED,
      "start returns OK or UNSUPPORTED");
if (started == OYAMA_VAULT_OK) {
    check(oyama_panic_start(p) == OYAMA_VAULT_OK, "start idempotent");
    check(oyama_panic_stop(p) == OYAMA_VAULT_OK, "stop");
    check(oyama_panic_stop(p) == OYAMA_VAULT_OK, "stop idempotent");
} else {
    check(oyama_panic_stop(p) == OYAMA_VAULT_OK,
          "stop after unsupported start");
}

injected = 0;
oyama_panic_test_inject(p);
check(injected == 1, "inject fires callback");
```

Keep the callback, empty-hotkey, and `valid hotkey accepted` checks.

- [ ] **Step 2: Run it and verify it fails**

Run: `cmake --build build2 --target panic_test && ctest --test-dir build2 -R '^panic_test$' --output-on-failure`
Expected: FAIL because the current backend returns `OK` without registering, and the test no longer calls start before injection.

- [ ] **Step 3: Add the X11 build option**

In `CMakeLists.txt`, before `add_library(oyama_security_full ...)`:

```cmake
find_package(X11 QUIET)
```

After the `oyama_security_full` target and its include/link lines:

```cmake
if(X11_FOUND)
    target_compile_definitions(oyama_security_full PRIVATE OYAMA_PANIC_X11=1)
    target_link_libraries(oyama_security_full PUBLIC X11::X11)
    target_link_libraries(oyama_security_full PUBLIC pthread)
endif()
```

- [ ] **Step 4: Implement the backend in `panic.c`**

- Add `#include <stdatomic.h>`? Use `volatile sig_atomic_t stop_flag` (C99) instead.
- `oyama_panic_create`: set `*out = NULL` before allocating.
- `oyama_panic_start`: if `started`, return OK. Without `OYAMA_PANIC_X11`, return `OYAMA_VAULT_ERR_UNSUPPORTED`.
- With X11:
  - `XOpenDisplay(NULL)`; on failure return `OYAMA_VAULT_ERR_UNSUPPORTED`.
  - Parse `hotkey` (default `ctrl+alt+escape` when empty) into keycode and modifier mask. Map `escape` → `XK_Escape`, etc.; otherwise `XStringToKeysym`. Sum modifiers: ControlMask, Mod1Mask (alt), ShiftMask, Mod4Mask (super).
  - Install a temporary X error handler, call `XGrabKey` for `{0, LockMask, Mod2Mask, LockMask|Mod2Mask}` (if the masks differ, include each), `XSync`, restore the handler. On an error, close the display and return `OYAMA_VAULT_ERR_UNSUPPORTED`.
  - Start `panic_thread`; on `pthread_create` failure close the display and return `OYAMA_VAULT_ERR_CALLBACK`.
  - Set `started = 1` only after the thread starts.
- `oyama_panic_stop`: if not started, return OK. With X11, set the stop flag, join, ungrab the key with each mask, close the display. Set `started = 0`.
- Keep the callback invocation on the panic thread.

- [ ] **Step 5: Run the focused test**

Run: `cmake --build build2 --target panic_test && ctest --test-dir build2 -R '^panic_test$' --output-on-failure`
Expected: PASS with `started == OK` on the X11 session, or `UNSUPPORTED` in a headless session; no crash.

---

### Task 2: Wire panic into the app and docs

**Files:**
- Modify: `app/src/main.cpp`
- Modify: `app/qml/Main.qml`
- Modify: `docs/security/panic.md`
- Test: `app/qml/Main.qml` via `--self-test`

**Interfaces:**
- QML root gains an object named `panicShortcut` with sequence `Ctrl+Alt+Escape` calling `app.panicLock()`.
- Full-profile `main.cpp` creates a panic guard, sets the callback to a queued `panicLock`, sets `ctrl+alt+escape`, and starts it; it logs a warning when unsupported.
- `--self-test` fails when `panicShortcut` is missing.

- [ ] **Step 1: Add the self-test failure**

In `app/src/main.cpp`, inside the `--self-test` block after the shell check:

```cpp
QObject* panicShortcut =
    root->findChild<QObject*>(QStringLiteral("panicShortcut"));
if (panicShortcut == nullptr) {
    qCritical("self-test: panic shortcut was not found");
    return 1;
}
```

Run: `cmake --build build2 --target oyama-hrt-app && ctest --test-dir build2 -R 'qt_shell_smoke$' --output-on-failure`
Expected: FAIL with `panic shortcut was not found`.

- [ ] **Step 2: Add the QML shortcut**

In `app/qml/Main.qml`, near the top-level `ApplicationWindow` properties:

```qml
Shortcut {
    objectName: "panicShortcut"
    sequences: ["Ctrl+Alt+Escape"]
    context: Qt.ApplicationShortcut
    onActivated: app.panicLock()
}
```

- [ ] **Step 3: Register the full-profile global hotkey**

In `app/src/main.cpp`:
- Add `#include <QMetaObject>` and, under `#if OYAMA_SECURITY_PROFILE_FULL`, `#include "oyama/security/panic.h"`.
- Add a static callback:

```cpp
#if OYAMA_SECURITY_PROFILE_FULL
static void panic_callback(void* user_data) {
    auto* controller = static_cast<AppController*>(user_data);
    QMetaObject::invokeMethod(controller, "panicLock",
                              Qt::QueuedConnection);
}
#endif
```

- After `AppController controller;` declare a small RAII guard that destroys the panic object at scope exit (after the controller is still alive). Create, set callback, set hotkey, start:

```cpp
if (oyama_panic_create(&panic_guard.panic, &panic_error) == OYAMA_VAULT_OK) {
    oyama_panic_set_callback(panic_guard.panic, panic_callback, &controller);
    (void)oyama_panic_set_hotkey(panic_guard.panic, "ctrl+alt+escape");
    if (oyama_panic_start(panic_guard.panic) != OYAMA_VAULT_OK) {
        qWarning() << "Panic hotkey unavailable; the in-app shortcut still works";
    }
}
```

- Ensure the guard is declared before `QQmlApplicationEngine` and after `AppController`, so the panic thread stops before the controller is destroyed.

- [ ] **Step 4: Update the docs**

In `docs/security/panic.md`, replace the “tested entry point” paragraph with:
- The in-app shortcut `Ctrl+Alt+Escape` works whenever the app has focus, in every profile.
- The full profile registers the same sequence as an X11 global hotkey at startup when X11 is available; if the grab fails or the session is Wayland, it logs that the global hotkey is unavailable.
- No false success: an unsupported backend is reported as such.
- The panic screen and phrase unlock are unchanged.

- [ ] **Step 5: Run the focused tests**

Run: `cmake --build build2 --target oyama-hrt-app && ctest --test-dir build2 -R 'qt_shell_smoke' --output-on-failure`
Expected: PASS; the shortcut object exists.

---

### Task 3: Move the HRT mode into the encrypted vault

**Files:**
- Modify: `app/src/app_controller.cpp` (`load_data`, `setMode`)
- Modify: `app/src/ui_preferences.h`, `app/src/ui_preferences.cpp`
- Modify: `app/qml/Main.qml`
- Modify: `storage/src/backup.cpp` (`kPreferences`)
- Test: `app/tests/app_controller_test.cpp`
- Test: `app/tests/ui_preferences_test.cpp`

**Interfaces:**
- Vault preference key `ui-mode`, value JSON string `"transfem"` or `"transmasc"`.
- `AppController::load_data()` reads it after unlock; `setMode()` writes it when unlocked.
- `UiPreferences` no longer has a `mode` property and removes any legacy `ui/mode` key on construction.

- [ ] **Step 1: Write the failing app-controller test**

In `app/tests/app_controller_test.cpp`, after the settings round-trip (while unlocked) add:

```cpp
controller.setMode("transmasc");
REQUIRE(controller.mode() == "transmasc", "mode changed while unlocked");
controller.lockVault();
REQUIRE(controller.unlockVault(phrase), "unlock after mode change");
REQUIRE(controller.mode() == "transmasc",
        "mode must persist through the encrypted vault");
controller.setMode("transfem");
REQUIRE(controller.mode() == "transfem", "mode changed back");
```

Run: `cmake --build build2 --target app_controller_test && ctest --test-dir build2 -R '^app_controller_test$' --output-on-failure`
Expected: FAIL because the mode is only in QSettings and is not restored from the vault.

- [ ] **Step 2: Write the failing UI-preferences cleanup test**

In `app/tests/ui_preferences_test.cpp`, after `QSettings().clear()`:

```cpp
QSettings().setValue("ui/mode", "transmasc");
{
    UiPreferences ui;
    (void)ui;
}
if (QSettings().contains("ui/mode")) {
    return fail("legacy ui/mode QSettings key was not removed");
}
```

Run: `cmake --build build2 --target ui_preferences_test && ctest --test-dir build2 -R '^ui_preferences_test$' --output-on-failure`
Expected: FAIL (the key survives).

- [ ] **Step 3: Implement the vault preference**

- `storage/src/backup.cpp`: add `"ui-mode"` to `kPreferences` (size becomes 6).
- `app/src/app_controller.cpp`:
  - Include `oyama/storage/vault_preferences_repository.h`.
  - In `load_data()`, after settings load:

```cpp
const auto mode_pref =
    oyama::storage::VaultPreferencesRepository(*vault_).get("ui-mode");
if (mode_pref.has_value()) {
    QString candidate = QString::fromStdString(mode_pref->value_json).trimmed();
    if (candidate.startsWith('"') && candidate.endsWith('"') &&
        candidate.size() >= 2) {
        candidate = candidate.mid(1, candidate.size() - 2);
    }
    if ((candidate == "transfem" || candidate == "transmasc") &&
        candidate != mode_) {
        mode_ = candidate;
        emit modeChanged();
    }
}
```

  - In `setMode()`, when unlocked, write

```cpp
oyama::storage::VaultPreferencesRepository(*vault_).set(
    oyama::storage::Preference{
        "ui-mode", "\"" + mode.toStdString() + "\"", now_ms()});
```

  before `load_data()`; on failure, report the database error and do not change `mode_`.

- [ ] **Step 4: Remove the plaintext mode path**

- `app/src/ui_preferences.h`: remove the `mode` Q_PROPERTY, `mode()`, `setMode()`, `modeChanged`, and `mode_`.
- `app/src/ui_preferences.cpp`: remove the constructor's `ui/mode` read and `setMode`; add `QSettings().remove("ui/mode");` in the constructor before reading language/theme (one-time cleanup).
- `app/qml/Main.qml`: remove `if (Ui.mode !== "") app.mode = Ui.mode` and the `Connections { target: app; function onModeChanged() { Ui.mode = app.mode } }` block.
- `app/qml/FirstRun.qml` and `ModeSettings.qml` already use `app.mode`; no change.

- [ ] **Step 5: Run the focused tests**

Run: `cmake --build build2 --target app_controller_test ui_preferences_test oyama-hrt-app && ctest --test-dir build2 -R 'ui_preferences_test|app_controller_test|qt_shell_smoke' --output-on-failure`
Expected: PASS; the mode survives lock/unlock and `ui/mode` is gone.

---

### Task 4: Remove `/tmp` socket auto-discovery and require a real socket

**Files:**
- Modify: `storage/src/connection.cpp`
- Modify: `storage/include/oyama/storage/connection.h` (documentation)
- Test: `storage/tests/storage_test.cpp`

**Interfaces:**
- `ConnectionConfig::candidate_socket_dirs()` no longer contains `/tmp`.
- `ConnectionConfig::find_socket_dir(port)` accepts only `S_ISSOCK` files.

- [ ] **Step 1: Write the failing socket test**

In `storage/tests/storage_test.cpp`, add a unit test before `main()`:

```cpp
void test_socket_discovery() {
    const auto dir = make_temp_dir();
    const int port = 50000 + (::getpid() % 10000);
    (void)setenv("OYAMA_PG_SOCKET", dir.c_str(), 1);
    (void)unsetenv("PGHOST");

    const auto dirs = ConnectionConfig::candidate_socket_dirs(port);
    check(std::find(dirs.begin(), dirs.end(), "/tmp") == dirs.end(),
          "socket candidates exclude /tmp");

    write_file(dir / (".s.PGSQL." + std::to_string(port)),
               "not a socket");
    check(!ConnectionConfig::find_socket_dir(port).has_value(),
          "a regular file is not a socket");

    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    check(fd >= 0, "test socket created");
    if (fd >= 0) {
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        const std::string path =
            (dir / (".s.PGSQL." + std::to_string(port))).string();
        std::snprintf(address.sun_path, sizeof(address.sun_path), "%s",
                      path.c_str());
        check(::bind(fd, reinterpret_cast<sockaddr*>(&address),
                     sizeof(address)) == 0,
              "test socket bound");
        const auto found = ConnectionConfig::find_socket_dir(port);
        check(found.has_value() && *found == dir.string(),
              "a Unix socket is accepted");
        (void)::close(fd);
    }
    oyama::fs::remove_all(dir);
}
```

Add the includes `<sys/socket.h>`, `<sys/un.h>`, `<algorithm>`, `<cstdio>`, and call `test_socket_discovery()` in `main()`.

- [ ] **Step 2: Run it and verify it fails**

Run: `cmake --build build2 --target storage_test && ctest --test-dir build2 -R '^storage_test$' --output-on-failure`
Expected: FAIL on `/tmp` inclusion and/or the regular-file check.

- [ ] **Step 3: Implement**

In `connection.cpp`:
- Remove `append_unique(dirs, "/tmp");`.
- Replace `oyama::fs::exists(socket, error)` with:

```cpp
struct stat metadata {};
if (::lstat(socket.c_str(), &metadata) == 0 && S_ISSOCK(metadata.st_mode)) {
    return directory;
}
```

Include `<sys/stat.h>`.
- Update the `connection.h` comment: only Unix socket inodes count; `/tmp` is never auto-discovered.

- [ ] **Step 4: Run the focused test**

Run: `cmake --build build2 --target storage_test && ctest --test-dir build2 -R '^storage_test$' --output-on-failure`
Expected: PASS.

---

### Task 5: Batch B1 regression and hand-off

- [ ] **Step 1: Build and run the focused matrix**

```sh
cmake --build build2 --target panic_test storage_test ui_preferences_test app_controller_test oyama-hrt-app -j4
ctest --test-dir build2 -R 'panic_test|storage_test|ui_preferences_test|app_controller_test|qt_shell_smoke' --output-on-failure
```

Expected: all pass; `panic_test` accepts `UNSUPPORTED` in a headless session and `OK` on an X11 session.

- [ ] **Step 2: Run the full suite**

```sh
ctest --test-dir build2 --output-on-failure
```

Expected: 41/42; only the pre-existing `bip39_vault_integration` failure remains.

- [ ] **Step 3: Verify the original security PoCs**

- `QSettings().contains("ui/mode")` is false after constructing `UiPreferences`.
- A regular file named `.s.PGSQL.<port>` is ignored; a real socket is found; `/tmp` is not in the candidates.
- `oyama_panic_start()` returns `UNSUPPORTED` without X11/DISPLAY, never a false `OK`.
- The QML root contains `panicShortcut`; `--self-test` finds it.
- The mode survives lock/unlock through the vault and is absent from QSettings.

- [ ] **Step 4: Report**

Summarize fixed findings, tests/results, and deferred Batch B2 items (capture guard, zeroization, weak KDF, migration path, silent `-migrate` delete, keyd/vchan docs, backup TOCTOU, config symlink). Do not commit.
