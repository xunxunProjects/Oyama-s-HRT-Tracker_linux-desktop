# Panic lock

The in-app panic lock is available in every profile; the full profile adds the
X11 global hotkey. `AppController::panicLock()`
immediately locks the vault, zeroes the in-memory phrase buffers, clears the
loaded doses and curve, and replaces the window with a solid `#808080` screen.
The vault phrase is required to unlock.

## How it works

1. The app installs an in-app `Shortcut`: `Ctrl+Alt+Escape` calls
   `AppController::panicLock()` while the application has focus. This is
   available in every profile.
2. The full profile also builds the X11 hotkey backend and registers the same
   sequence as an X11 global hotkey at startup when X11 is available.
3. On trigger, `oyama_vault_lock` runs, `sodium_memzero` clears every phrase
   buffer, the controller clears the loaded models, and the UI switches to
   `PanicLockPage`. The memory helpers also provide
   `oyama_release_free_pages` for callers that return freed pages to the OS.
4. The user types the recovery phrase to unlock. A wrong phrase keeps the gray
   screen visible.

The entry point is `AppController::panicLock()`. The in-app shortcut is the
supported Wayland path; Wayland has no portable global hotkey in this design,
and an XWayland passive grab is not desktop-wide. The app detects a Wayland
session and logs that the global hotkey is unavailable instead of claiming
success. If the X11 grab fails or the session is headless, the full profile
logs the same warning and the in-app shortcut still works.
`oyama_panic_start()` reports `UNSUPPORTED` in that case rather than a false
success.

## Limits

- The X11 global hotkey is best-effort: a minimal session or another client
  holding the grab can make it unavailable. The in-app shortcut remains.
- Memory wiping cannot reach every copy: swap, hibernation images, kernel
  buffers, and copies made by Qt or libpq may survive.
- The vault phrase is required to recover; there is no separate app password.
- Pressing the action while the vault is already locked is idempotent.
- The panic lock is a response path, not a screenshot prevention mechanism.
