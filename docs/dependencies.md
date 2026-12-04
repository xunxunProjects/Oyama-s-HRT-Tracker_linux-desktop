# Dependencies

Oyama's HRT Tracker is a native Qt 6 / PostgreSQL desktop application for
Linux. This page explains the dependencies used by the top-level `Makefile`;
the finer CMake options are in the main [`README.md`](../README.md).

## Common requirements

| Dependency | Version | Purpose |
| --- | --- | --- |
| CMake | 3.21+ | Configure and build |
| Ninja | A current release | Default `Makefile` generator |
| C compiler | C99 | PK core |
| C++ compiler | C++20 (required) | Desktop app, storage layer, and compatibility check |
| PostgreSQL | 14+ | Database server and libpq |
| libsodium | 1.0.18+ | Vault encryption (Argon2id, AES-GCM, XChaCha20-Poly1305) |
| nlohmann/json | 3.11+ | Storage and backup JSON parsing |
| Bash | 4+ | Integration test scripts only |
| Qt | 6.4+ | Core, Qml, Quick, QuickControls2 |

`initdb`, `pg_ctl`, and `postgres` are needed for the application-managed local
cluster and for integration tests. If they are not on `PATH`, pass the server
binary directory explicitly:

```sh
make test PG_BINDIR=/usr/local/pgsql/bin
```

If Qt is missing, the desktop shell is skipped automatically. To build only the
CLI, disable it explicitly:

```sh
cmake -S . -B build -DOYAMA_BUILD_QT_SHELL=OFF
```

## Package names

Package names change between releases; verify them with the platform's package
manager. These are known-good starting points.

### Gentoo

```sh
sudo emerge --ask dev-build/cmake dev-build/ninja dev-db/postgresql \
  dev-libs/libsodium dev-cpp/nlohmann_json media-fonts/noto-cjk \
  dev-qt/qtbase:6 dev-qt/qtdeclarative:6
```

### Arch Linux

```sh
sudo pacman -S --needed cmake ninja postgresql postgresql-libs \
  libsodium nlohmann-json noto-fonts-cjk \
  qt6-base qt6-declarative
```

### Debian / Ubuntu

```sh
sudo apt install cmake ninja-build build-essential libpq-dev \
  libsodium-dev nlohmann-json3-dev fonts-noto-cjk postgresql \
  qt6-base-dev qt6-declarative-dev
```

Do not build or test as root: `initdb` refuses to run with root privileges.
The full integration suite starts several PostgreSQL clusters at once; raise
the SysV semaphore limits first if your distribution ships small defaults:

```sh
sudo sysctl -w kernel.sem="250 32000 32 128"
```

Persist that in `/etc/sysctl.d/` if the machine will run the suite repeatedly.

## Build and install

The top-level `Makefile` wraps the normal CMake workflow:

```sh
make                 # configure and build the default target
make JOBS=2          # limit parallel compilation
make test            # run CTest
make SECURITY=0      # security profile off (debug only)
make test-both       # build and test both security variants
sudo make install    # install under /usr/local by default
make PREFIX=/opt/oyama-hrt
make package PACKAGE=dist/oyama-hrt-linux-amd64.tar.gz
make clean
```

`make package` stages the files under `STAGE_DIR` (default `dist/stage`) using
`DESTDIR`, then writes a gzip tarball. Set `PACKAGE` to a platform-specific
artifact name; the default is `dist/oyama-hrt.tar.gz`.

### Security profiles

`OYAMA_SECURITY_PROFILE` selects `off`, `standard`, or `full`; the default is
`standard`. `standard` and `full` enable stack protection,
`_FORTIFY_SOURCE=2`, and linker hardening (`-Wl,-z,relro,-z,now`). `off`
disables those extra modules for a debug build but still uses the vault. See
`docs/security/profiles.md` for the full feature table.

The Makefile defaults to `SECURITY=1`, which selects `standard`. Set
`SECURITY=0` to select `off`. `OYAMA_SECURITY_MODE` is derived from the profile
and no longer needs to be passed directly.

### Build profiles

The default build uses Qt 6.4 (`OYAMA_QT_MAJOR=6`) and requires C++20.
`compat_test` checks that the `oyama::` aliases are the standard-library types.
Select the Qt major with `-DOYAMA_QT_MAJOR=5` for the optional Qt 5.15.2
compatibility build. See `docs/security/profiles.md` for the security profiles
and `CMakePresets.json` for the named configurations.

The equivalent direct CMake commands are:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DOYAMA_BUILD_QT_SHELL=ON
cmake --build build -j2
ctest --test-dir build --output-on-failure
sudo cmake --install build
```

`-j2` is deliberately conservative; raise it only when the host has enough
memory, because each integration test can start a PostgreSQL cluster.

The suite includes unit, integration, CLI, Qt, and security tests. Integration
tests return `77` (skip) when the PostgreSQL server tools are unavailable.

The integration tests create their own throwaway clusters under `TMPDIR` and
set their own XDG paths. If they fail with state-related messages such as
`schema_migrations already exists` or `managed legacy data must start
uninitialized`, rerun with a clean `TMPDIR` and make sure `OYAMA_CONFIG_FILE` is
not exported in your shell; a stale value from manual testing can override the
test configuration. Use `ctest --test-dir build -V` to capture the exact
scenario and cluster path.

### Vendored build

The default build uses the system packages listed above. To build the large
dependencies from the pinned sources instead:

```sh
scripts/bootstrap-third-party.sh           # online, verifies every hash
scripts/bootstrap-third-party.sh --offline # from third_party/cache
cmake -S . -B build-vendored -G Ninja \
  -DOYAMA_THIRD_PARTY=vendored -DCMAKE_BUILD_TYPE=Release
```

The vendored prefix lives in `third_party/prefix` and is not committed.
`OYAMA_THIRD_PARTY=system` remains the default for distribution packaging.

## Runtime requirements

- glibc, Qt 6 runtime libraries, libpq 14+, and a local PostgreSQL server.
- An X11 or Wayland session for the desktop shell.

The application is local-only: it has no account system, telemetry, or cloud
sync. The managed cluster listens only on a Unix socket and does not open a TCP
port.

Migrations are located in this order:

1. `OYAMA_MIGRATIONS_DIR` (must be absolute)
2. `share/oyama-hrt/migrations` under the install prefix
3. the source-tree path recorded at build time

There is no CWD-relative fallback. The selected directory must be a real
directory (not a symlink), owned by the current user or root, and must not be
writable by group or others; otherwise `MigrationRunner` refuses to load it.
`--migrations DIR` also requires an absolute path.

For a relocatable release directory, set the variable explicitly:

```sh
export OYAMA_MIGRATIONS_DIR="$PWD/share/oyama-hrt/migrations"
```
