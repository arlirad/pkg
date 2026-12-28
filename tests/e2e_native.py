#!/usr/bin/env python3
"""End-to-end checks for the native pkg against a local schema-2 repository.

Host-only: the binary is pkg_host, the repository and roots are temporary.
"""

import gzip
import hashlib
import io
import json
import os
import pathlib
import shutil
import sqlite3
import stat
import subprocess
import sys
import tarfile
import tempfile

BINARY = os.environ.get("PKG_BINARY", "")
ARCH = "x86_64"


def fail(message):
    print(f"e2e: {message}", file=sys.stderr)
    sys.exit(1)


def check(condition, message):
    if not condition:
        fail(message)


def run(root, *arguments):
    result = subprocess.run(
        [BINARY, "--root", str(root), *arguments],
        text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
    )
    return result


def build_package(repo, name, version, files, dependencies=(), config=(), users=()):
    manifest = {
        "format_schema": 2,
        "name": name,
        "version": version,
        "dependencies": [{"name": dep, "constraint": c} for dep, c in dependencies],
        "files": [],
        "installed_size": 0,
    }

    if users:
        manifest["users"] = list(users)

    entries = []
    for path, data in files:
        info = tarfile.TarInfo(path)
        info.mode = 0o644
        info.mtime = 0
        info.uid = info.gid = 0
        info.size = len(data)
        entries.append((info, data))
        manifest["files"].append({
            "path": path, "type": "file", "mode": 0o644, "size": len(data),
            "sha256": hashlib.sha256(data).hexdigest(), "config": path in config,
        })
        manifest["installed_size"] += len(data)

    document = json.dumps(manifest, sort_keys=True, separators=(",", ":")).encode() + b"\n"

    archive = os.path.join(repo, ARCH, f"{name}.{version}.tar.gz")
    with open(archive, "wb") as raw:
        with gzip.GzipFile(fileobj=raw, mode="wb", mtime=0, filename="") as compressed:
            with tarfile.open(fileobj=compressed, mode="w", format=tarfile.USTAR_FORMAT) as tar:
                info = tarfile.TarInfo("package.json")
                info.size = len(document)
                info.mode = 0o644
                info.mtime = 0
                info.uid = info.gid = 0
                tar.addfile(info, io.BytesIO(document))

                for info, data in entries:
                    tar.addfile(info, io.BytesIO(data))

    with open(archive, "rb") as handle:
        payload = handle.read()

    return {
        "compression": "gzip",
        "sha256": hashlib.sha256(payload).hexdigest(),
        "size": len(payload),
        "dependencies": manifest["dependencies"],
    }


def write_index(repo, packages, groups=None):
    index = {
        "schema": 2,
        "arch": ARCH,
        "generated_at": "2026-01-01T00:00:00Z",
        "repository": {"name": "test", "channel": "stable"},
        "packages": {},
    }

    for name, version, entry in packages:
        index["packages"].setdefault(name, {"versions": {}})["versions"][version] = entry

    if groups:
        index["groups"] = groups

    path = os.path.join(repo, ARCH, "index.json")
    with open(path, "w", encoding="utf-8") as handle:
        json.dump(index, handle, sort_keys=True, indent=2)
        handle.write("\n")


def main():
    if not BINARY or not os.path.exists(BINARY):
        fail("PKG_BINARY is not set to a built binary")

    work = tempfile.mkdtemp(prefix="pkg-e2e-")
    repo = os.path.join(work, "repo")
    root = os.path.join(work, "root")
    os.makedirs(os.path.join(repo, ARCH))
    os.makedirs(root)

    config = os.path.join(work, "pkg.yaml")
    with open(config, "w", encoding="utf-8") as handle:
        handle.write("repos:\n  - name: local\n    url: %s\n" % repo)

    packages = []
    packages.append(("libgreet", "1.0.0",
                     build_package(repo, "libgreet", "1.0.0",
                                   [("usr/lib/greet.txt", b"greetings\n")])))
    packages.append(("hello", "1.0.0",
                     build_package(repo, "hello", "1.0.0",
                                   [("bin/hello", b"#!/bin/sh\necho hello\n"),
                                    ("etc/hello.conf", b"mode=fast\n")],
                                   dependencies=[("libgreet", ">=1.0.0")],
                                   config=("etc/hello.conf",))))
    packages.append(("unconstrained", "1.0.0",
                     build_package(repo, "unconstrained", "1.0.0",
                                   [("share/unconstrained.txt", b"any\n")],
                                   dependencies=[("libgreet", "")])))
    write_index(repo, packages)

    # no cached index yet
    result = run(root, "--config", config, "-i", "hello")
    check(result.returncode != 0, "install without sync must fail")

    result = run(root, "--config", config, "--arch", ARCH, "-s", "--repo", "local")
    check(result.returncode == 0, f"sync failed: {result.stderr}")

    result = run(root, "-i", "hello")
    check(result.returncode == 0, f"install failed: {result.stderr}")
    check(os.path.exists(os.path.join(root, "bin/hello")), "bin/hello missing")

    # The installed state lives in a SQLite database under /var, not in the
    # cache directory.
    database = os.path.join(root, "var/pkg/db.db")
    check(os.path.exists(database), "state database missing")
    check(not os.path.exists(os.path.join(root, "var/pkg/state.json")),
          "legacy JSON state was written")
    connection = sqlite3.connect(database)
    check(connection.execute("SELECT count(*) FROM packages").fetchone()[0] == 2,
          "state database does not list both packages")
    connection.close()

    # A dependency written with an empty constraint means "any version"; the
    # cached index round-trips that spelling.
    result = run(root, "-i", "unconstrained")
    check(result.returncode == 0, f"install with an empty constraint failed: {result.stderr}")
    check(os.path.exists(os.path.join(root, "share/unconstrained.txt")),
          "unconstrained dependency install missing a file")

    result = run(root, "-r", "unconstrained")
    check(result.returncode == 0, f"remove of the probe package failed: {result.stderr}")
    check(os.path.exists(os.path.join(root, "usr/lib/greet.txt")), "dependency missing")
    check(os.path.exists(os.path.join(root, "etc/hello.conf")), "config missing")

    result = run(root, "-l")
    listing = result.stdout
    check("hello 1.0.0" in listing, f"list lacks hello: {listing}")
    check("libgreet 1.0.0 (dependency)" in listing, f"list lacks dependency: {listing}")

    result = run(root, "-q")
    check("packages: 2" in result.stdout, f"status wrong: {result.stdout}")

    # A user edit must survive reinstall and upgrade.
    with open(os.path.join(root, "etc/hello.conf"), "w", encoding="utf-8") as handle:
        handle.write("mode=slow\n")

    result = run(root, "-i", "hello")
    check(result.returncode == 0, f"reinstall failed: {result.stderr}")
    with open(os.path.join(root, "etc/hello.conf"), encoding="utf-8") as handle:
        check(handle.read() == "mode=slow\n", "config was overwritten by reinstall")

    # Removing the explicit package keeps the config and autoremoves the dep.
    result = run(root, "-r", "hello")
    check(result.returncode == 0, f"remove failed: {result.stderr}")
    check(os.path.exists(os.path.join(root, "etc/hello.conf")), "config removed without purge")
    check(not os.path.exists(os.path.join(root, "bin/hello")), "bin/hello not removed")
    check(not os.path.exists(os.path.join(root, "usr/lib/greet.txt")),
          "dependency not autoremoved")

    result = run(root, "-l")
    check(result.stdout.strip() == "", f"list not empty after remove: {result.stdout}")

    # --purge removes configuration files too.
    result = run(root, "-i", "hello")
    check(result.returncode == 0, f"install failed: {result.stderr}")
    result = run(root, "-r", "--purge", "hello")
    check(result.returncode == 0, f"purge failed: {result.stderr}")
    check(not os.path.exists(os.path.join(root, "etc/hello.conf")), "purge kept the config")

    # Every configured repository is synced by default, and each version keeps
    # the index it came from so its archive downloads from the right place.
    extra_repo = os.path.join(work, "extra-repo")
    os.makedirs(os.path.join(extra_repo, ARCH))
    write_index(extra_repo, [
        ("extra", "2.0.0",
         build_package(extra_repo, "extra", "2.0.0",
                       [("share/extra.txt", b"extra\n")])),
    ])

    two_repos = os.path.join(work, "two-repos.yaml")
    with open(two_repos, "w", encoding="utf-8") as handle:
        handle.write("repos:\n"
                     "  - name: local\n    url: %s\n"
                     "  - name: extra\n    url: %s\n" % (repo, extra_repo))

    shutil.rmtree(os.path.join(root, "var/pkg"))

    result = run(root, "--config", two_repos, "--arch", ARCH, "-s")
    check(result.returncode == 0, f"multi-repo sync failed: {result.stderr}")
    check(result.stdout.count("synced ") == 2,
          f"sync did not visit both repositories: {result.stdout}")

    result = run(root, "--config", two_repos, "-i", "extra")
    check(result.returncode == 0, f"install from the second repository failed: {result.stderr}")
    check(os.path.exists(os.path.join(root, "share/extra.txt")),
          "archive not fetched from the repository that published it")

    result = run(root, "--config", two_repos, "--arch", ARCH, "-s", "--repo", "local")
    check(result.returncode == 0, f"named sync failed: {result.stderr}")
    check(result.stdout.count("synced ") == 1,
          f"named sync visited more than one repository: {result.stdout}")

    # A package can declare the accounts it needs; they are created on install
    # and left alone when they already exist.
    adduser = build_package(
        repo, "greeter", "1.0.0", [("bin/greeter", b"#!/bin/sh\ntrue\n")],
        users=[{"name": "greeter", "group": "greeter", "home": "/var/empty",
                "shell": "/bin/false", "system": True}])
    write_index(repo, [
        ("greeter", "1.0.0", adduser),
        ("libgreet", "1.0.0", build_package(
            repo, "libgreet", "1.0.0", [("usr/lib/greet.txt", b"greetings\n")])),
    ])

    result = run(root, "--config", config, "--arch", ARCH, "-s", "--repo", "local")
    check(result.returncode == 0, f"sync failed: {result.stderr}")
    result = run(root, "-i", "greeter")
    check(result.returncode == 0, f"install with a user failed: {result.stderr}")

    passwd_path = os.path.join(root, "etc/passwd")
    group_path = os.path.join(root, "etc/group")
    check(os.path.exists(passwd_path), "install did not create /etc/passwd")
    check(os.path.exists(group_path), "install did not create /etc/group")
    with open(passwd_path, encoding="utf-8") as handle:
        passwd = handle.read().splitlines()
    with open(group_path, encoding="utf-8") as handle:
        group = handle.read().splitlines()
    entries = [line for line in passwd if line.startswith("greeter:")]
    check(len(entries) == 1, f"greeter account wrong: {passwd}")
    fields = entries[0].split(":")
    check(fields[2].isdigit() and 100 <= int(fields[2]) <= 999,
          f"system uid out of range: {entries[0]}")
    group_lines = [line for line in group if line.startswith("greeter:")]
    check(len(group_lines) == 1, f"greeter group wrong: {group}")
    check(group_lines[0].split(":")[2] == fields[3],
          f"account gid does not match its group: {entries[0]} / {group_lines[0]}")
    check(fields[5] == "/var/empty", f"bad home: {entries[0]}")
    check(fields[6] == "/bin/false", f"bad shell: {entries[0]}")
    check(any(line.startswith("greeter:") for line in group),
          f"greeter group missing: {group}")
    check(os.path.isdir(os.path.join(root, "var/empty")), "home directory missing")

    # Reinstalling keeps the same account and does not duplicate it.
    result = run(root, "-i", "greeter")
    check(result.returncode == 0, f"reinstall failed: {result.stderr}")
    with open(passwd_path, encoding="utf-8") as handle:
        again = [line for line in handle.read().splitlines() if line.startswith("greeter:")]
    check(again == entries, f"reinstall changed the account: {again}")

    # An account that already exists with a different id is reused, not moved.
    with open(passwd_path, "a", encoding="utf-8") as handle:
        handle.write("preexisting:x:4242:4242::/home/preexisting:/bin/sh\n")
    with open(group_path, "a", encoding="utf-8") as handle:
        handle.write("preexisting:x:4242:\n")
    write_index(repo, [
        ("greeter", "1.0.0", adduser),
        ("preexisting-user", "1.0.0", build_package(
            repo, "preexisting-user", "1.0.0", [("share/preexisting.txt", b"x\n")],
            users=[{"name": "preexisting", "group": "preexisting",
                    "home": "/home/preexisting", "shell": "/bin/sh",
                    "system": True}])),
    ])
    result = run(root, "--config", config, "--arch", ARCH, "-s", "--repo", "local")
    check(result.returncode == 0, f"sync failed: {result.stderr}")
    result = run(root, "-i", "preexisting-user")
    check(result.returncode == 0, f"install over an existing account failed: {result.stderr}")
    with open(passwd_path, encoding="utf-8") as handle:
        lines = [line for line in handle.read().splitlines()
                 if line.startswith("preexisting:")]
    check(lines == ["preexisting:x:4242:4242::/home/preexisting:/bin/sh"],
          f"existing account was rewritten: {lines}")

    # A root written by the old JSON backend is read once and converted on the
    # next save.
    migration_root = os.path.join(work, "migration-root")
    os.makedirs(os.path.join(migration_root, "bin"))
    with open(os.path.join(migration_root, "bin/hello"), "w", encoding="utf-8") as handle:
        handle.write("hello 1.0.0\n")
    os.makedirs(os.path.join(migration_root, "var/pkg"))
    legacy = {
        "schema": 2,
        "arch": "",
        "repo": "",
        "packages": {"hello": {"version": "1.0.0", "explicit": True, "users": []}},
        "files": {"bin/hello": {"package": "hello", "sha256": "0" * 64,
                                "mode": 0o755, "config": False}},
    }
    with open(os.path.join(migration_root, "var/pkg/state.json"), "w",
              encoding="utf-8") as handle:
        json.dump(legacy, handle)

    result = run(migration_root, "-l")
    check(result.returncode == 0, f"legacy state migration read failed: {result.stderr}")
    check(result.stdout.strip() == "hello 1.0.0",
          f"legacy state not read: {result.stdout}")

    result = run(migration_root, "-r", "hello")
    check(result.returncode == 0, f"legacy state removal failed: {result.stderr}")
    check(os.path.exists(os.path.join(migration_root, "var/pkg/db.db")),
          "legacy state was not converted to SQLite")

    # A group installs every member explicitly, like pacman groups: the state
    # records them as requested, not as dependencies.
    group_root = os.path.join(work, "group-root")
    os.makedirs(group_root)

    group_packages = [
        ("group-one", "1.0.0",
         build_package(repo, "group-one", "1.0.0",
                       [("share/group-one.txt", b"one\n")])),
        ("group-two", "1.0.0",
         build_package(repo, "group-two", "1.0.0",
                       [("share/group-two.txt", b"two\n")])),
    ]
    write_index(repo, group_packages, groups={"tools": ["group-one", "group-two"]})

    result = run(group_root, "--config", config, "--arch", ARCH, "-s", "--repo", "local")
    check(result.returncode == 0, f"group sync failed: {result.stderr}")

    result = run(group_root, "-i", "tools")
    check(result.returncode == 0, f"group install failed: {result.stderr}")
    check(result.stdout.startswith("Installing packages:\n"),
          f"install report missing: {result.stdout}")
    for name in ("group-one", "group-two"):
        check(f"{name}-1.0.0" in result.stdout,
              f"group member {name} missing from the report")
        check(os.path.exists(os.path.join(group_root, "share", name + ".txt")),
              f"group member {name} missing")

    result = run(group_root, "-l")
    check("group-one 1.0.0" in result.stdout and "(dependency)" not in result.stdout,
          f"group members were not explicit: {result.stdout}")

    # Only a bare name names a group; asking for a version of one is an error.
    result = run(group_root, "-i", "tools", "1.0.0")
    check(result.returncode != 0, "a versioned group install must fail")

    # A file that cannot be deleted keeps its ownership record and fails the
    # removal instead of being silently forgotten.
    blocked = os.path.join(group_root, "share", "group-one.txt")
    os.remove(blocked)
    os.makedirs(blocked)
    with open(os.path.join(blocked, "keep"), "w", encoding="utf-8") as handle:
        handle.write("x")

    result = run(group_root, "-r", "group-one")
    check(result.returncode != 0, "removal of an undeletable path must fail")

    result = run(group_root, "-l")
    check("group-one 1.0.0" in result.stdout,
          f"failed removal dropped the package record: {result.stdout}")

    # A pre-created var/pkg/tmp symlink must not redirect staging/extraction.
    symlink_root = os.path.join(work, "symlink-root")
    victim = os.path.join(work, "victim")
    os.makedirs(symlink_root)
    os.makedirs(victim)
    os.makedirs(os.path.join(symlink_root, "var/pkg"))
    os.symlink(victim, os.path.join(symlink_root, "var/pkg", "tmp"))

    result = run(symlink_root, "--config", config, "--arch", ARCH, "-s", "--repo",
                 "local")
    check(result.returncode == 0, f"symlink-root sync failed: {result.stderr}")

    result = run(symlink_root, "-i", "group-one")
    check(result.returncode != 0, "install through a symlinked var/pkg/tmp must fail")
    check(not os.path.exists(os.path.join(victim, "share", "group-one.txt")),
          "package contents were written through the symlinked staging parent")

    # Upgrading a package replaces its files.  The staging directory holds
    # the new file, so it must not double as the backup location for the old
    # one: the backup rename would restore the old file over the new.
    upgrade_root = os.path.join(work, "upgrade-root")
    os.makedirs(upgrade_root)
    upgrade_packages = [
        ("tool", "1.0.0",
         build_package(repo, "tool", "1.0.0", [("bin/tool", b"one\n")])),
    ]
    write_index(repo, upgrade_packages)
    result = run(upgrade_root, "--config", config, "--arch", ARCH, "-s", "--repo",
                 "local")
    check(result.returncode == 0, f"upgrade sync failed: {result.stderr}")
    result = run(upgrade_root, "-i", "tool")
    check(result.returncode == 0, f"tool install failed: {result.stderr}")
    upgrade_packages.append(
        ("tool", "2.0.0",
         build_package(repo, "tool", "2.0.0", [("bin/tool", b"two\n")])))
    write_index(repo, upgrade_packages)
    result = run(upgrade_root, "--config", config, "--arch", ARCH, "-s", "--repo",
                 "local")
    check(result.returncode == 0, f"upgrade sync failed: {result.stderr}")
    result = run(upgrade_root, "-i", "tool", "2.0.0")
    check(result.returncode == 0, f"tool upgrade failed: {result.stderr}")
    with open(os.path.join(upgrade_root, "bin/tool"), encoding="utf-8") as handle:
        check(handle.read() == "two\n", "upgrade kept the old file content")

    # -U syncs the repositories and upgrades every installed package.
    update_root = os.path.join(work, "update-root")
    os.makedirs(update_root)
    update_packages = [
        ("tool", "1.0.0",
         build_package(repo, "tool", "1.0.0", [("bin/tool", b"one\n")])),
        ("helper", "1.0.0",
         build_package(repo, "helper", "1.0.0", [("bin/helper", b"v1\n")])),
    ]
    write_index(repo, update_packages)
    result = run(update_root, "--config", config, "--arch", ARCH, "-s", "--repo",
                 "local")
    check(result.returncode == 0, f"update-root sync failed: {result.stderr}")
    result = run(update_root, "-i", "tool")
    check(result.returncode == 0, f"tool install failed: {result.stderr}")
    result = run(update_root, "-i", "helper")
    check(result.returncode == 0, f"helper install failed: {result.stderr}")
    update_packages = [
        ("tool", "2.0.0",
         build_package(repo, "tool", "2.0.0", [("bin/tool", b"two\n")])),
        ("helper", "2.0.0",
         build_package(repo, "helper", "2.0.0", [("bin/helper", b"v2\n")])),
    ]
    write_index(repo, update_packages)
    result = run(update_root, "--config", config, "--arch", ARCH, "-U", "--repo",
                 "local")
    check(result.returncode == 0, f"-U update failed: {result.stderr}")
    with open(os.path.join(update_root, "bin/tool"), encoding="utf-8") as handle:
        check(handle.read() == "two\n", "-U did not upgrade tool")
    with open(os.path.join(update_root, "bin/helper"), encoding="utf-8") as handle:
        check(handle.read() == "v2\n", "-U did not upgrade helper")
    update_packages.append(
        ("tool", "3.0.0",
         build_package(repo, "tool", "3.0.0", [("bin/tool", b"three\n")])))
    write_index(repo, update_packages)
    result = run(update_root, "--config", config, "--arch", ARCH, "-UU")
    check(result.returncode == 0, f"-UU update failed: {result.stderr}")
    with open(os.path.join(update_root, "bin/tool"), encoding="utf-8") as handle:
        check(handle.read() == "three\n", "-UU did not upgrade tool")
    result = run(update_root, "--config", config, "--arch", ARCH, "-U", "tool")
    check(result.returncode != 0, "-U must reject package operands")
    check("-U does not take package names" in result.stderr,
          f"wrong -U operand diagnostic: {result.stderr}")
    result = run(update_root, "--config", config, "--arch", ARCH, "-Ui")
    check(result.returncode != 0, "-Ui must conflict")
    check("conflicting short flags: -iU" in result.stderr,
          f"wrong -Ui diagnostic: {result.stderr}")
    result = run(update_root, "--config", config, "--arch", ARCH, "-Us")
    check(result.returncode != 0, "-Us must conflict")
    check("conflicting short flags: -sU" in result.stderr,
          f"wrong -Us diagnostic: {result.stderr}")

    print("e2e: ok")
    shutil.rmtree(work)


if __name__ == "__main__":
    main()
