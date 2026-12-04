# Xen deployment (reference scaffold, not functional)

This directory is a **design scaffold** for a two-guest topology: UI guest
(`oyama-ui`) and key guest (`oyama-key`). It is not a working deployment and
must not be used as a security control. See
[`docs/security/key-isolation.md`](../../docs/security/key-isolation.md).

## Intended topology

- `oyama-ui`: runs `oyama-hrt-app`, Qt, PostgreSQL client, capture guard. No DEK.
- `oyama-key`: runs `oyama-keyd` with a minimal rootfs. Intended to own the DEK
  and `vault_meta`. No network, no display, no shell.

dom0 runs the Xen toolstack only. The display server may run in dom0 or be
passed through to the UI guest.

## What the shipped code actually does

- `oyama-keyd` accepts one Unix-socket connection, reads up to 16 bytes,
  validates and echoes the frame header, then exits. It ignores `--db`, never
  loads a DEK, implements no key operations, and does not authenticate peers.
- The vchan transport is a local `socketpair` stub: the endpoint argument is
  ignored, the peer end is closed, send fails, and receive returns an error
  immediately (EOF). Xenstore and grant references are not used.
- The application never routes key operations through the daemon.
- No process mlocks a DEK "in the key guest"; that claim was aspirational.

## vchan setup

`vchan-setup.sh` and the guest configs are placeholders kept with the design.
They do not establish a working transport.

## Limits

- There is no key isolation in 0.6.0.
- dom0 can read guest memory. Real dom0 resistance requires SEV-SNP or TDX.
- The key guest's rootfs is read-only; no networking.

## Files

- `oyama-ui.cfg`: UI guest configuration template.
- `oyama-key.cfg`: key guest configuration template.
- `vchan-setup.sh`: placeholder grant/vchan setup helper.
- `keyd.config`: key daemon configuration template.
