# Astia package format (schema 2)

This is the format the native `pkg` implements.  The Python script in this
directory is the schema-1 prototype and stays as a host-side oracle; where they
disagree, this document and `pkg/src/` win.

## Repository layout

```
<repo>/<arch>/index.json
<repo>/<arch>/<name>.<version>.tar.gz
```

The architecture lives in the URL path, so every entry in an index is for that
architecture by construction and no package or index entry carries an `arch`
field.  The client resolves `<repo>` to `<repo>/<arch>/index.json` unless the
repository value already names an `index.json`.  Archives are always next to the
index and their names are derived, never stored:

```
<index dir>/<name>.<version>.tar.gz
```

## index.json

```json
{
  "schema": 2,
  "arch": "x86_64",
  "generated_at": "2026-11-30T19:30:00Z",
  "repository": {"name": "astia", "channel": "stable"},
  "packages": {
    "hello": {
      "versions": {
        "1.0.1": {
          "compression": "gzip",
          "sha256": "64 lowercase hex",
          "size": 456,
          "dependencies": [{"name": "libc", "constraint": ">=1.0.0, <2.0.0"}],
          "drives": [{"bus": "pci", "vendor": "0x8086", "device": "0x24fd"}]
        }
      }
    }
  }
}
```

`arch` is echoed so a mirror that serves the wrong tree is rejected at sync.
`compression` is `gzip` today (the only decoder the image ships); an unknown
value is an error, not a guess.  `size` and `sha256` describe the compressed
archive.

### Hardware matches

An optional `drives` array marks a driver package as matching hardware.  The
entries use the module manifest `match` schema: entries are alternatives,
fields inside one entry are ANDed, omitted fields are wildcards, and
`modalias` is exclusive with the structured fields.  Values are strings
(`"0x8086"`, `"0x24fd"`, `"0xff"`) or integers, normalized to lowercase
hexadecimal strings when published.  `astia-install` can compare detected
PCI/USB/platform devices against these entries to choose driver packages.

### Groups

An index may publish named groups, so that one command installs a whole
system:

```json
"groups": {
  "astia": ["kernel", "init", "libc", "coreutils", "pkg"],
  "devel": ["gcc", "make", "binutils"]
}
```

`pkg -i <group>` installs every member exactly as if it had been named on
the command line: each member is explicit in the installed state and its
dependencies resolve normally.  A version operand does not apply to a group
(`pkg -i astia 1.0.0` is rejected); name a member to pin a version.
Groups are metadata only: no state entry records the group itself, so the
installed system is indistinguishable from one built by listing the members.
Group names follow package name rules and are limited to 31 bytes; members
must be packages in the same index.  `tools/make-index.py` in
[astia-packages](https://github.com/arlirad/astia-packages) reads
`groups.yaml` and validates both.

## package.json (inside the archive)

```json
{
  "format_schema": 2,
  "name": "hello",
  "version": "1.0.1",
  "summary": "Hello world for Astia",
  "license": "MIT",
  "installed_size": 456,
  "dependencies": [{"name": "libc", "constraint": ">=1.0.0"}],
  "drives": [{"bus": "pci", "vendor": "0x8086", "device": "0x24fd"}],
  "files": [
    {"path": "bin/hello", "type": "file", "mode": 493, "size": 40,
     "sha256": "64 lowercase hex"},
    {"path": "etc/hello.conf", "type": "file", "mode": 420, "size": 5,
     "sha256": "64 lowercase hex", "config": true}
  ],
  "users": [
    {"name": "hellod", "group": "hellod", "home": "/var/empty",
     "shell": "/sbin/nologin", "system": true}
  ]
}
```

Rules enforced by the client:

- `package.json` is the first archive member.
- Paths are relative POSIX paths; `//` collapses, a trailing `/` is accepted
  for directories only.  `.`, `..`, backslashes, control characters, absolute
  paths and the `var/pkg` namespace are rejected.
- Members are regular files and directories.  Symlinks, hard links, devices,
  FIFOs, setuid/setgid/sticky modes and GNU long-name headers are rejected.
- `mode` is 0..0777; `size` and `sha256` must match the payload after
  extraction.
- Duplicate paths are rejected (also after normalization).
- `config: true` is only allowed under `etc/`.
- `users` declares the accounts the package needs.  On install the client
  creates the named group and user in `<root>/etc/group` and `<root>/etc/passwd`
  when they are missing.  System accounts take the first free id in 100..999;
  ordinary accounts the first free id in 1000..60000.  An existing name keeps
  its current id and is never rewritten, so reinstalling is idempotent.  The
  home directory is created (recursively, mode 0755) when it is absent.  Names
  are `[a-z_][a-z0-9_-]*`, at most 31 bytes, and `home`/`shell` must be
  absolute paths.  Removing a package leaves its accounts in place: file
  ownership depends on those ids, so the client never deletes them.

## Constraints

```
range      := op? version            ; no operator means exactly this version
op         := ">=" | ">" | "<=" | "<" | "="
constraint := range ("," range)*     ; AND, whitespace ignored
```

Versions follow SemVer 2.0.0, including section 11 precedence; build metadata
is parsed but ignored for ordering.  No OR, no wildcards, no `~`/`^`.

## Determinism

The same payload must produce the same archive bytes:

- members sorted by path, `uid`/`gid` 0, empty `uname`/`gname`, `mtime` 0;
- one gzip member, header `mtime=0`, no file name, `OS=255`;
- `package.json` serialized with sorted keys and no spaces.

`tools/make-package.py` and `tools/make-index.py` in the
[astia-packages](https://github.com/arlirad/astia-packages) repository implement
this.

## Installed state

`<root>/var/pkg/db.db` is a SQLite database (`user_version` 3) recording the
architecture and index URL (`meta`), every installed package
(`packages.version`, `packages.explicit`, `package_users`), and every owned
file (`files.package`, `files.sha256`, `files.mode`, `files.config`).
`explicit` distinguishes a requested install from a dependency; dependencies
are removed automatically when no installed package requires them, unless
`--keep-deps` is used.

A new database is written as `var/pkg/db.db.tmp` and renamed over the old one,
so the durable commit point stays a single atomic rename.  Roots installed by
pkg releases that used the old JSON format still have
`<root>/var/pkg/state.json`; it is imported on read and replaced by the database
on the next save.

`--purge` also removes configuration files; without it they are kept.

## Repositories

`/etc/pkg.yaml` lists repositories in priority order:

```yaml
repos:
  - name: core-github
    url: https://raw.githubusercontent.com/arlirad/astia-packages/refs/heads/main/
  - name: local
    url: /srv/packages
```

`pkg -s` syncs every entry, or only the one named by `--repo`; `--repo` also
accepts a URL or a directory.  The indexes are merged into
`<root>/var/pkg/index.json`, keeping the repository order as the tie-break: when
two repositories publish the same package version, the earlier entry wins.
Each cached version records the index it came from, so its archive is
downloaded from the repository that published the entry.

## Limits

| Limit | Value |
|---|---|
| archive download | 256 MiB |
| decompressed stream | 256 MiB |
| `package.json` | 1 MiB |
| files per package | 4096 |
| PAX extended header | 8 KiB |
