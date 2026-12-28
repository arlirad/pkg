<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 Arlirad -->

# Astia package manager

The native implementation lives in `src/` (C11, `pkg/build.sh` for the Astia
cross build) and implements **schema 2**: see [FORMAT.md](FORMAT.md).  It links
`libcurl.so` directly and ships in the image as `/bin/pkg`.

Everything below describes the original Python prototype, kept as a host-side
oracle for the CLI grammar and the schema-1 behaviour.

# Prototype

`pkg` is a host-Linux prototype for the future Astia package manager. It is
deliberately sandboxed: the default root is `build/tmp/pkg-root`, and a root of
`/` or `/usr` is rejected. Tests create temporary roots and repositories and
never modify a host system.

## Commands and target CPU architecture

The compact interface follows a deliberately small pacman-like grammar, with
one short operation flag per command:

* `-s` syncs every configured repository (or the one named by `--repo`):
  it validates and atomically caches `index.json`.
* `-i NAME [VERSION]` installs the selected version from the cached index.
* `-r NAME` removes one installed package.
* `-si NAME [VERSION]` syncs, then installs, in that order.
* `-u` upgrades every package already installed to the newest compatible
  version from the cached repository; it is intentionally offline and does not
  take `--repo`. Each package is a separate transactional upgrade; a later
  failure does not undo an earlier package transaction.
* `-su` syncs, then performs the `-u` upgrade.
* `-U` syncs every configured repository (or the one named by `--repo`), then
  upgrades every installed package; it takes no operands.
* `-l` lists installed packages.
* `-q` shows the package root status.

Short operation flags are parsed character by character. Repeated flags are
normalized away, and `-si`, `-is`, `-s -i`, and `-i -s` all mean sync followed
by install; `-u` uses the cached repository without syncing, while `-su`,
`-us`, and `-U` mean sync followed by upgrade. `-U` is a standalone operation:
combining it with another operation flag conflicts. Conflicting or unknown
flags and extra operands fail before any package operation. There are no
full-word operation commands: `install`, `sync`, `list` and friends are
ordinary package names.

Options may follow operands (GNU permutation). Everything after `--` is an
operand verbatim; this also covers operands that begin with `-`. Package names
and versions still must satisfy their respective syntax. `--help` prints the
grammar and `--version` the release.

The CLI grammar can be provided by the C `pkg_cli_parser` helper. `pkg` uses
`PKG_GETOPT_HELPER` when set (failing if it is not an executable file),
otherwise an executable helper installed next to the script, and otherwise the
built-in Python parser. It never searches the working directory for a helper.

The target is a CPU architecture, not a generic ABI: `x86_64`, `aarch64`,
and `riscv64` are examples. The prototype detects the host CPU through
`platform.machine()` (or the `ASTIA_MACHINE_ARCH` integration hook), but
`--arch ARCH` is required for cross-architecture sandbox tests and fixes the
target architecture for that root. It refuses to silently fall back to
another artifact. ABI/libc/OS variants are intentionally future metadata
dimensions, not architecture fallbacks.

```sh
./pkg/pkg --root build/tmp/pkg-root -s --repo ./repository
./pkg/pkg --root build/tmp/pkg-root -i hello [1.2.3]
./pkg/pkg --root build/tmp/pkg-root -si hello --repo ./repository
./pkg/pkg --root build/tmp/pkg-root -u
./pkg/pkg --root build/tmp/pkg-root -su --repo ./repository
./pkg/pkg --root build/tmp/pkg-root -U --repo ./repository
./pkg/pkg --root build/tmp/pkg-root -l
./pkg/pkg --root build/tmp/pkg-root -q
./pkg/pkg --root build/tmp/pkg-root -r hello
```

`--repo` accepts either a local directory containing `index.json` or a static
HTTP(S) repository URL. A URL ending in `index.json` is used directly;
otherwise `/index.json` is appended. An HTTPS index may use only HTTPS archive
URLs, and redirects may not downgrade HTTPS to HTTP or change to another
transport such as FTP. FTP transport is disabled entirely. `-s` validates and
atomically replaces the cached index. Package archives are fetched only by
`-i`, then checked for both indexed size and SHA-256.

## Static repository format

The repository is static JSON plus immutable gzip-compressed tar archives:

```json
{
  "schema": 1,
  "generated_at": "2026-01-01T00:00:00Z",
  "repository": {
    "name": "example",
    "channel": "stable",
    "architectures": ["x86_64", "aarch64"]
  },
  "packages": {
    "hello": {
      "versions": {
        "1.0.0": {
          "artifacts": {
            "x86_64": {
              "archive": "packages/hello-1.0.0-x86_64.tar.gz",
              "sha256": "64 lowercase hexadecimal characters",
              "size": 1234
            },
            "aarch64": {
              "archive": "packages/hello-1.0.0-aarch64.tar.gz",
              "sha256": "64 lowercase hexadecimal characters",
              "size": 1256
            }
          },
          "dependencies": []
        }
      }
    }
  }
}
```

Versions use `major.minor.patch` with an optional SemVer 2.0.0 prerelease
and build metadata.
Each archive contains a root `package.json`:

```json
{
  "format_schema": 1,
  "name": "hello",
  "version": "1.0.0",
  "files": [
    {"path": "bin/hello", "sha256": "64 lowercase hexadecimal characters", "mode": 493}
  ]
}
```

Only regular files and directories are accepted. A member is a directory when
the archive marks it as one (tar type `5`), and the conventional trailing `/`
is optional: `bin/` and `bin` both name the directory `bin`. A trailing `/` is
accepted on directory members only; a non-directory member whose name ends in
`/` is rejected instead of being silently treated as a directory. Paths are
relative, normalized POSIX paths; `..` and `.` segments, absolute paths,
backslashes, symlinks, hard links, devices, duplicate members (also after
trailing-slash normalization), and `var/pkg` paths are rejected. An entry that
normalizes to the package root (`/` or `./`) is rejected. Archive order does
not matter: a directory member may appear before or after the files beneath
it. Explicit directory members are created with mode `0755` when missing, an
existing directory of the same name is accepted unchanged, and a non-directory
at that path is rejected. Directory members are not recorded in ownership
state, so removing a package leaves the directories it created in place.
Package scripts are never executed. Dependencies are validated as metadata but
installation is deferred when a non-empty dependency list is encountered.

## Hooks

Administrators can run commands after a successful install or upgrade from
`/etc/pkg/hooks/*.yaml`:

```yaml
description: "Rebuild the initrd"
command: "mkinitrd"
on:
  - kernel
  - "path:/mod"
```

- Files run in file-name order, once per `pkg` invocation, after the
  transaction is committed.
- An `on` entry matches a changed package name; `path:<dir>` matches any
  changed package that owns an installed file under that directory.
- The command sees `PKG_HOOK_PACKAGES` and `PKG_HOOK_ACTION` (`install` or
  `upgrade`). `PKG_HOOKS=0` is set while it runs, so a hook cannot recurse.
- A failing hook does not roll the packages back: `pkg` reports it and exits
  non-zero.
- Hooks only run when the package root is `/` (never for `--root` image
  builds) and can be disabled with `--no-hooks` or `PKG_HOOKS=0`.

These are administrator hooks, not package scripts: an archive still cannot
run anything.

## Trust and transactions

This MVP uses a local unsigned index and package digests. HTTPS protects
transport, not package authenticity, and is not a substitute for signatures.
An existing `name@version` cannot silently change archive URL, size, or
digest in a root's cache. Future work should add signed index/package
metadata, preferably an Ed25519/TUF-like root of trust with expiry,
rollback/freeze protection, key rotation, and delegation. The current
transport boundary is intentionally small so Astia's native HTTP stack can
replace Python's host `urllib` implementation.

Installation extracts into a transaction staging directory, checks every
manifest and target, and commits ownership state only after all file moves
succeed. The previous `var/pkg/db.db` is left in place until the freshly built
database is renamed over it, so a failure after the state write restores the
old state and files together; a new install with no prior state removes the
new state on rollback. Files owned by another package or unmanaged
files are never clobbered. Remove and upgrades use the same
backup-and-rollback behavior. Recovery is fail-closed: journal evidence is
retained until state restoration, file restoration, and their directory syncs
succeed, so an injected or real recovery failure cannot be reported as a
successful transaction. Completed transactions are first renamed to a cleanup
tombstone and parent-synced; startup retries tombstone removal, so a cleanup
fsync failure cannot leave a journal-less active transaction.

Reinstalling the already-installed version, architecture, and archive does not
trust the installed bytes blindly. Every installed target is compared with its
archive manifest entry by file length and SHA-256; matching files are left
untouched (their inode and timestamps are preserved), while missing or
mismatched files are replaced through the normal transaction and the repaired
paths are reported. A reinstall therefore reports either `repaired 0 file(s)`
or the exact paths it restored.
Ownership and installed-package state
live in `/var/pkg/db.db`; `/var/pkg` also holds the index cache, downloads
and transaction staging, and package paths cannot use either namespace.

The transaction is crash-consistent rather than crash-atomic in the
distributed-transaction sense: the durable commit point is the atomic rename
of `var/pkg/db.db`, performed only after every file move and backup is synced. A
crash before that rename rolls files back; a crash after it keeps the new
state and files. A crash in between can leave either the old or the new state,
and recovery rolls the remaining files back whenever the durable state is not
the journaled new state. In-process failures roll both state and files back
before reporting the error; if that rollback itself fails, the journal is
retained and the transaction is rolled back on the next locked invocation.

The supported root trust boundary requires the package root and mutable
package descendants to be owned by the effective process UID and not writable
by group/other. An ancestor is accepted only when it is process-owned or an
explicitly trusted system directory owned by UID 0. Sticky mode does not grant
trust to a foreign owner; root-owned sticky system directories are accepted,
but all other foreign-owned ancestors, including read-only ones, are rejected
before the root is opened to prevent ownership/mode TOCTOU changes. This prevents other-user
directory-rename races; a same-UID process that can mutate the trusted root
concurrently is outside the threat model. The prototype does not claim hostile
shared-root safety.

The prototype is not yet an Astia-native utility. Its intended next
integration step is to reuse the format, verifier, ownership model, and
transaction protocol behind Astia's filesystem, process, and HTTP APIs.
