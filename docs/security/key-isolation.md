# Key isolation (non-functional stub)

The `full` profile ships a **reference scaffold** for isolating the vault key
in a separate Xen guest. It is not a working key-isolation product, it is not
part of the vault's security boundary, and it must not be deployed as a
security control.

## 0.6.0 status

Do not treat the presence of `oyama-keyd` in a `full` archive as proof that a
deployment is hardened. In 0.6.0:

- `oyama-keyd` accepts one Unix-socket connection, reads up to 16 bytes,
  validates the frame header, echoes the header back, and exits. It ignores its
  `--db` argument, never loads a DEK, and implements no `UNLOCK`, `PUT`, `GET`,
  or `SCAN` operation. It performs no peer authentication and does not mlock or
  mark any key `MADV_DONTDUMP`.
- The vchan transport is a local `socketpair` stub. `oyama_vchan_connect`
  ignores its endpoint argument and closes the peer end; `oyama_vchan_send`
  fails with `EPIPE` and `oyama_vchan_recv` returns an error immediately (the
  read sees EOF). It does not use xenstore, grant references, or libxenvchan.
- The desktop application does not route any key operation through
  `oyama-keyd`; unlocking, record decryption, and backups stay in-process.
- The versioned key-protocol codec (`security/src/keyproto.c`) is implemented
  and tested on its own, but it has no working transport or server behind it.

The topology below describes the intended design, not a shipped capability.

## Intended topology

- UI guest (`oyama-ui`): app, Qt, PostgreSQL client, capture guard. Intended to
  hold no DEK.
- Key guest (`oyama-key`): `oyama-keyd`, minimal rootfs. Intended to own the
  DEK and `vault_meta`. No network, no display, no shell.

## Limits

- The daemon and transport are stubs, so there is no key isolation today.
- dom0 can read guest memory. Real dom0 resistance requires SEV-SNP or TDX.
- The reference Xen files under `deploy/xen/` are a scaffold, not a tested
  deployment.

## Wire protocol

See spec §5.4. The codec is versioned, little-endian, with a fixed 16-byte
header (`OKEY` magic, version, op, request_id, payload_len). Max frame size is
1 MiB. Bad magic, wrong version, oversized payload, and truncated headers are
rejected. The codec is the only part of the design that is functional.

## Deployment

Do not deploy. `deploy/xen/README.md` is kept as a design reference only.
