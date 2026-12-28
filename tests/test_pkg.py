#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Arlirad

import fcntl
import hashlib
import importlib.machinery
import importlib.util
import io
import json
import os
import shutil
import stat
import subprocess
import tarfile
import tempfile
import urllib.error
import urllib.request
import unittest
from pathlib import Path


PKG = Path(__file__).resolve().parents[1] / "pkg"
ARCH = "x86_64"
ABI = "linux-gnu"
LOCALES = ("C", "de_DE.UTF-8", "fr_FR.UTF-8")


def locale_env(locale):
    return {"LC_ALL": locale, "LANG": locale}


def write_archive(path, manifest, entries, directories=(), extra_members=(), directories_first=False):
    def add_directories(archive):
        for name in directories:
            info = tarfile.TarInfo(name)
            info.type = tarfile.DIRTYPE
            info.mode = 0o755
            archive.addfile(info)

    def add_entries(archive):
        for entry in entries:
            info = tarfile.TarInfo(entry["path"])
            info.mode = entry["mode"]
            info.size = len(entry["data"])
            archive.addfile(info, io.BytesIO(entry["data"]))

    with tarfile.open(path, "w:gz") as archive:
        manifest_data = json.dumps(manifest, sort_keys=True).encode()
        info = tarfile.TarInfo("package.json")
        info.size = len(manifest_data)
        archive.addfile(info, io.BytesIO(manifest_data))
        if directories_first:
            add_directories(archive)
        add_entries(archive)
        if not directories_first:
            add_directories(archive)
        for info, data in extra_members:
            archive.addfile(info, io.BytesIO(data) if data is not None else None)


def make_archive(repo, name, version, files, bad_manifest_path=None, archive_name=None, directories=(), extra_members=(), directories_first=False):
    payload = []
    for path, content in files.items():
        data = content.encode()
        payload.append({
            "path": path,
            "sha256": hashlib.sha256(data).hexdigest(),
            "mode": 0o755 if path.startswith("bin/") else 0o644,
            "data": data,
        })
    manifest = {
        "format_schema": 1,
        "name": name,
        "version": version,
        "files": [{key: entry[key] for key in ("path", "sha256", "mode")} for entry in payload],
    }
    if bad_manifest_path:
        manifest = {**manifest, "files": [{**manifest["files"][0], "path": bad_manifest_path}]}
    path = repo / f"{archive_name or name}-{version}.tar.gz"
    write_archive(path, manifest, payload, directories, extra_members, directories_first)
    return path


def write_index(repo, packages):
    index = {
        "schema": 1,
        "generated_at": "2026-01-01T00:00:00Z",
        "repository": {
            "name": "test",
            "channel": "stable",
            "architectures": ["x86_64", "aarch64"],
        },
        "packages": packages,
    }
    (repo / "index.json").write_text(json.dumps(index), encoding="utf-8")


def load_pkg_module():
    loader = importlib.machinery.SourceFileLoader("pkg_impl", str(PKG))
    spec = importlib.util.spec_from_loader(loader.name, loader)
    module = importlib.util.module_from_spec(spec)
    loader.exec_module(module)
    return module


def package_entry(repo, name, version, archive=None, dependencies=None, architecture=ARCH):
    archive = archive or make_archive(repo, name, version, {"bin/" + name: f"{name} {version}\n"})
    return {
        "artifacts": {
            architecture: {
                "archive": archive.name,
                "sha256": hashlib.sha256(archive.read_bytes()).hexdigest(),
                "size": archive.stat().st_size,
            }
        },
        "dependencies": dependencies or [],
    }


class PackageManagerTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name) / "root"
        self.repo = Path(self.temp.name) / "repo"
        self.repo.mkdir()

    def tearDown(self):
        self.temp.cleanup()

    def run_pkg(self, *args, env=None):
        return self.run_pkg_at(self.root, *args, env=env)

    def run_pkg_at(self, root, *args, env=None, cwd=None, program=PKG):
        environment = None
        if env is not None:
            environment = os.environ.copy()
            environment.update(env)
        return subprocess.run(
            [str(program), "--root", str(root), *args],
            text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=environment, cwd=cwd,
        )

    def write_fake_helper(self, path, marker):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(
            "#!/usr/bin/env python3\n"
            "import sys\n"
            f"open({str(marker)!r}, 'w').close()\n"
            "root = sys.argv[sys.argv.index('--root') + 1]\n"
            "sys.stdout.write('list\\0' + root + '\\0\\0\\0')\n"
        )
        path.chmod(0o755)
        return path

    def sync_package(self, name="hello", version="1.0.0", **kwargs):
        entry = package_entry(self.repo, name, version, **kwargs)
        write_index(self.repo, {name: {"versions": {version: entry}}})
        result = self.run_pkg("-s", "--repo", str(self.repo))
        self.assertEqual(result.returncode, 0, result.stderr)

    def install_hello(self, files=None):
        if files is None:
            self.sync_package()
        else:
            archive = make_archive(self.repo, "hello", "1.0.0", files)
            entry = package_entry(self.repo, "hello", "1.0.0", archive=archive)
            write_index(self.repo, {"hello": {"versions": {"1.0.0": entry}}})
            result = self.run_pkg("-s", "--repo", str(self.repo))
            self.assertEqual(result.returncode, 0, result.stderr)
        result = self.run_pkg("-i", "hello")
        self.assertEqual(result.returncode, 0, result.stderr)
        return json.loads((self.root / "var/pkg/state.json").read_text())

    def make_crash_transaction(self):
        self.sync_package()
        self.assertEqual(self.run_pkg("-i", "hello").returncode, 0)
        self.assertEqual(self.run_pkg("-q").returncode, 0)
        state = json.loads((self.root / "var/pkg/state.json").read_text())
        transaction = self.root / "var/pkg/.txn-crash"
        backup = transaction / "backup"
        backup.mkdir(parents=True)
        target = self.root / "bin/hello"
        target.replace(backup / "0")
        journal = {
            "schema": 1,
            "new_state": {"schema": 1, "installed": {}, "owners": {}},
            "backups": [{"name": "0", "path": "bin/hello"}],
            "placed": [],
        }
        (transaction / "journal.json").write_text(json.dumps(journal))
        return state, transaction, backup, target

    def test_sync_install_list_remove_and_idempotency(self):
        self.sync_package()
        result = self.run_pkg("-i", "hello")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual((self.root / "bin/hello").read_text(), "hello 1.0.0\n")
        result = self.run_pkg("-l")
        self.assertEqual(result.stdout.strip(), "hello 1.0.0")
        result = self.run_pkg("-i", "hello", "1.0.0")
        self.assertIn("already installed", result.stdout)
        result = self.run_pkg("-r", "hello")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse((self.root / "bin/hello").exists())

    def test_version_selection(self):
        one = package_entry(self.repo, "hello", "1.0.0")
        two = package_entry(self.repo, "hello", "2.0.0")
        write_index(self.repo, {"hello": {"versions": {"1.0.0": one, "2.0.0": two}}})
        result = self.run_pkg("-s", "--repo", str(self.repo))
        self.assertEqual(result.returncode, 0, result.stderr)
        result = self.run_pkg("-i", "hello")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("2.0.0", result.stdout)

    def test_checksum_mismatch(self):
        archive = make_archive(self.repo, "bad", "1.0.0", {"bin/bad": "bad"})
        entry = package_entry(self.repo, "bad", "1.0.0", archive=archive)
        entry["artifacts"][ARCH]["sha256"] = "0" * 64
        write_index(self.repo, {"bad": {"versions": {"1.0.0": entry}}})
        result = self.run_pkg("-s", "--repo", str(self.repo))
        self.assertEqual(result.returncode, 0, result.stderr)
        result = self.run_pkg("-i", "bad")
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse((self.root / "bin/bad").exists())

    def test_traversal_and_symlink_rejected(self):
        archive = make_archive(self.repo, "evil", "1.0.0", {"../escape": "bad"})
        entry = package_entry(self.repo, "evil", "1.0.0", archive=archive, dependencies=[])
        write_index(self.repo, {"evil": {"versions": {"1.0.0": entry}}})
        result = self.run_pkg("-s", "--repo", str(self.repo))
        self.assertEqual(result.returncode, 0, result.stderr)
        result = self.run_pkg("-i", "evil")
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse((Path(self.temp.name) / "escape").exists())

    def test_directory_members_install(self):
        archive = make_archive(
            self.repo, "hello", "1.0.0", {"bin/hello": "hello\n", "share/doc/readme": "doc\n"},
            directories=("bin/", "share/"), directories_first=True,
        )
        entry = package_entry(self.repo, "hello", "1.0.0", archive=archive)
        write_index(self.repo, {"hello": {"versions": {"1.0.0": entry}}})
        self.assertEqual(self.run_pkg("-s", "--repo", str(self.repo)).returncode, 0)
        result = self.run_pkg("-i", "hello")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue((self.root / "bin/hello").is_file())
        self.assertTrue((self.root / "share/doc/readme").is_file())

    def test_directory_member_after_child_file_installs(self):
        archive = make_archive(
            self.repo, "hello", "1.0.0", {"bin/hello": "hello\n"},
            directories=("bin/",),
        )
        entry = package_entry(self.repo, "hello", "1.0.0", archive=archive)
        write_index(self.repo, {"hello": {"versions": {"1.0.0": entry}}})
        self.assertEqual(self.run_pkg("-s", "--repo", str(self.repo)).returncode, 0)
        result = self.run_pkg("-i", "hello")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue((self.root / "bin/hello").is_file())

    def test_explicit_empty_directory_member_installs(self):
        (self.root / "existing").mkdir(parents=True)
        archive = make_archive(
            self.repo, "hello", "1.0.0", {"bin/hello": "hello\n"},
            directories=("empty/nested/", "existing/"),
        )
        entry = package_entry(self.repo, "hello", "1.0.0", archive=archive)
        write_index(self.repo, {"hello": {"versions": {"1.0.0": entry}}})
        self.assertEqual(self.run_pkg("-s", "--repo", str(self.repo)).returncode, 0)
        result = self.run_pkg("-i", "hello")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue((self.root / "empty/nested").is_dir())
        self.assertTrue((self.root / "existing").is_dir())

    def test_directory_member_with_file_type_is_rejected(self):
        data = b"evil\n"
        info = tarfile.TarInfo("bin/")
        info.size = len(data)
        archive = make_archive(
            self.repo, "evil", "1.0.0", {"bin/evil": "evil\n"}, extra_members=[(info, data)],
        )
        entry = package_entry(self.repo, "evil", "1.0.0", archive=archive)
        write_index(self.repo, {"evil": {"versions": {"1.0.0": entry}}})
        self.assertEqual(self.run_pkg("-s", "--repo", str(self.repo)).returncode, 0)
        result = self.run_pkg("-i", "evil")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("trailing slash but is not a directory", result.stderr)
        self.assertFalse((self.root / "bin/evil").exists())

    def test_unsafe_directory_members_are_rejected(self):
        cases = {
            "/": "invalid archive member",
            "./": "unsafe archive member",
            "/etc/": "unsafe archive member",
            "../escape/": "unsafe archive member",
            "bin\\evil/": "unsafe archive member",
        }
        for index, (member, expected) in enumerate(cases.items()):
            with self.subTest(member=member):
                package = f"evil{index}"
                archive = make_archive(
                    self.repo, package, "1.0.0", {"bin/evil": "evil\n"}, directories=(member,),
                )
                entry = package_entry(self.repo, package, "1.0.0", archive=archive)
                write_index(self.repo, {package: {"versions": {"1.0.0": entry}}})
                self.assertEqual(self.run_pkg("-s", "--repo", str(self.repo)).returncode, 0)
                result = self.run_pkg("-i", package)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(expected, result.stderr)
                self.assertFalse((self.root / "bin/evil").exists())
                self.assertFalse((Path(self.temp.name) / "escape").exists())

    def test_duplicate_directory_member_is_rejected(self):
        for index, directories in enumerate((("bin/", "bin/"), ("bin/", "bin"))):
            with self.subTest(directories=directories):
                package = f"evil{index}"
                archive = make_archive(
                    self.repo, package, "1.0.0", {"bin/evil": "evil\n"}, directories=directories,
                )
                entry = package_entry(self.repo, package, "1.0.0", archive=archive)
                write_index(self.repo, {package: {"versions": {"1.0.0": entry}}})
                self.assertEqual(self.run_pkg("-s", "--repo", str(self.repo)).returncode, 0)
                result = self.run_pkg("-i", package)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("duplicate archive member", result.stderr)
                self.assertFalse((self.root / "bin/evil").exists())

    def test_clobber_and_rollback(self):
        self.sync_package()
        target = self.root / "bin/hello"
        target.parent.mkdir(parents=True)
        target.write_text("unmanaged")
        result = self.run_pkg("-i", "hello")
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(target.read_text(), "unmanaged")
        target.unlink()
        self.assertTrue(self.run_pkg("-i", "hello").returncode == 0)
        target.write_text("modified but still owned")
        result = self.run_pkg("-r", "hello")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse(target.exists())

    def test_malformed_and_atomic_sync(self):
        self.sync_package()
        cached = self.root / "var/pkg/cache.json"
        old = cached.read_bytes()
        (self.repo / "index.json").write_text("{", encoding="utf-8")
        result = self.run_pkg("-s", "--repo", str(self.repo))
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(cached.read_bytes(), old)

    def test_missing_state_and_cache_initialise_across_locales(self):
        self.sync_package()
        for locale in LOCALES:
            with self.subTest(locale=locale):
                root = Path(self.temp.name) / f"missing-{locale.split('.')[0]}"
                result = self.run_pkg_at(root, "-l", env=locale_env(locale))
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(result.stdout.strip(), "")
                result = self.run_pkg_at(root, "-s", "--repo", str(self.repo), env=locale_env(locale))
                self.assertEqual(result.returncode, 0, result.stderr)

    def test_state_file_content_is_classified_structurally(self):
        internal = self.root / "var/pkg"
        internal.mkdir(parents=True, mode=0o700)
        os.chmod(internal, 0o700)
        state_file = internal / "state.json"
        valid = json.dumps({"schema": 1, "installed": {}, "owners": {}})
        cases = (
            ("empty", "", "malformed package state"),
            ("malformed", "{", "malformed package state"),
            ("invalid", json.dumps({"schema": 2, "installed": {}, "owners": {}}), "malformed package state"),
            ("valid", valid, None),
        )
        for name, content, error in cases:
            for locale in LOCALES:
                with self.subTest(case=name, locale=locale):
                    state_file.write_text(content)
                    result = self.run_pkg("-l", env=locale_env(locale))
                    if error is None:
                        self.assertEqual(result.returncode, 0, result.stderr)
                        self.assertEqual(result.stdout.strip(), "")
                    else:
                        self.assertNotEqual(result.returncode, 0)
                        self.assertIn(error, result.stderr)

    def test_corrupt_state_file_fails_cleanly_and_is_preserved(self):
        internal = self.root / "var/pkg"
        internal.mkdir(parents=True, mode=0o700)
        os.chmod(internal, 0o700)
        state_file = internal / "state.json"
        cases = (
            ("invalid-json", b"not json"),
            ("truncated", b'{"schema": 1, "installed": {'),
            ("non-object", b"[]"),
            ("null", b"null"),
            ("wrong-schema", json.dumps({"schema": 2, "installed": {}, "owners": {}}).encode()),
            ("missing-owners", json.dumps({"schema": 1, "installed": {}}).encode()),
            ("missing-installed-field", json.dumps({"schema": 1, "installed": {"hello": {}}, "owners": {}}).encode()),
            ("invalid-installed-field", json.dumps({
                "schema": 1,
                "installed": {"hello": {"version": "1.0.0", "architecture": ARCH, "sha256": "0" * 64, "files": "bad"}},
                "owners": {},
            }).encode()),
        )
        for name, content in cases:
            with self.subTest(case=name):
                state_file.write_bytes(content)
                result = self.run_pkg("-l")
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("malformed package state", result.stderr)
                self.assertIn("left unchanged", result.stderr)
                self.assertIn("transaction backup", result.stderr)
                self.assertNotIn("Traceback (most recent call last)", result.stderr)
                self.assertEqual(state_file.read_bytes(), content)
                self.assertFalse((internal / "state.json.corrupt").exists())

    def test_valid_state_with_installed_record_loads(self):
        internal = self.root / "var/pkg"
        internal.mkdir(parents=True, mode=0o700)
        os.chmod(internal, 0o700)
        state = {
            "schema": 1,
            "installed": {
                "hello": {
                    "version": "1.0.0",
                    "architecture": ARCH,
                    "sha256": "0" * 64,
                    "files": [{"path": "bin/hello", "mode": 0o755}],
                },
            },
            "owners": {"bin/hello": "hello"},
        }
        (internal / "state.json").write_text(json.dumps(state))
        result = self.run_pkg("-l")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout.strip(), "hello 1.0.0")

    def test_corrupt_transaction_journal_fails_cleanly_and_is_preserved(self):
        internal = self.root / "var/pkg"
        internal.mkdir(parents=True, mode=0o700)
        os.chmod(internal, 0o700)
        transaction = internal / ".txn-corrupt"
        transaction.mkdir()
        journal = transaction / "journal.json"
        empty_state = {"schema": 1, "installed": {}, "owners": {}}
        cases = (
            ("invalid-json", b"{"),
            ("missing-state-backup", json.dumps({
                "schema": 2,
                "new_state": empty_state,
                "backups": [],
                "placed": [],
            }).encode()),
            ("invalid-new-state", json.dumps({
                "schema": 2,
                "new_state": {"schema": 1, "installed": {"hello": {}}, "owners": {}},
                "backups": [],
                "placed": [],
                "state_backup": None,
            }).encode()),
        )
        for name, content in cases:
            with self.subTest(case=name):
                journal.write_bytes(content)
                result = self.run_pkg("-l")
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("transaction journal", result.stderr)
                self.assertNotIn("Traceback (most recent call last)", result.stderr)
                self.assertEqual(journal.read_bytes(), content)
                self.assertTrue(transaction.exists())

    def test_unreadable_state_file_fails_closed(self):
        internal = self.root / "var/pkg"
        internal.mkdir(parents=True, mode=0o700)
        os.chmod(internal, 0o700)
        state_file = internal / "state.json"
        state_file.mkdir()
        result = self.run_pkg("-l")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("package state is not a regular file", result.stderr)
        state_file.rmdir()
        state_file.write_text(json.dumps({"schema": 1, "installed": {}, "owners": {}}))
        state_file.chmod(0o000)
        if os.geteuid() != 0:
            result = self.run_pkg("-l")
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("cannot read package state", result.stderr)

    def test_state_loader_does_not_match_error_text(self):
        module = load_pkg_module()
        self.root.mkdir(parents=True)
        state = module.State(self.root)
        original = module.read_file_at

        def raise_with_missing_text(*_args, **_kwargs):
            raise module.PkgError("cannot read package state: No such file or directory")

        module.read_file_at = raise_with_missing_text
        try:
            with self.assertRaises(module.PkgError):
                state.load()
            with self.assertRaises(module.PkgError):
                state.load_optional("cache.json", "package cache")
        finally:
            module.read_file_at = original

    def test_immutable_version_and_dependencies_deferred(self):
        self.sync_package()
        entry = package_entry(self.repo, "hello", "1.0.0")
        entry["artifacts"][ARCH]["archive"] = "changed.tar.gz"
        write_index(self.repo, {"hello": {"versions": {"1.0.0": entry}}})
        result = self.run_pkg("-s", "--repo", str(self.repo))
        self.assertNotEqual(result.returncode, 0)
        entry = package_entry(self.repo, "dep", "1.0.0", dependencies=["other >= 1.0.0"])
        write_index(self.repo, {"dep": {"versions": {"1.0.0": entry}}})
        result = self.run_pkg("-s", "--repo", str(self.repo))
        self.assertEqual(result.returncode, 0, result.stderr)
        result = self.run_pkg("-i", "dep")
        self.assertNotEqual(result.returncode, 0)

    def test_multi_arch_selection_and_target_lock(self):
        x86 = package_entry(self.repo, "hello", "1.0.0")
        arm_archive = make_archive(self.repo, "hello", "1.0.0", {"bin/hello": "aarch64\n"}, archive_name="hello-arm")
        arm = package_entry(self.repo, "hello", "1.0.0", archive=arm_archive, architecture="aarch64")
        x86["artifacts"].update(arm["artifacts"])
        write_index(self.repo, {"hello": {"versions": {"1.0.0": x86}}})
        result = self.run_pkg("--arch", "aarch64", "-is", "hello", "--repo", str(self.repo))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual((self.root / "bin/hello").read_text(), "aarch64\n")
        result = self.run_pkg("--arch", "x86_64", "-i", "hello")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("targets aarch64", result.stderr)

    def test_architecture_configuration_waits_for_lock(self):
        internal = self.root / "var/pkg"
        internal.mkdir(parents=True, mode=0o700)
        os.chmod(internal, 0o700)
        config = internal / "config.json"
        process = None
        try:
            with open(internal / "lock", "a+") as held:
                fcntl.flock(held.fileno(), fcntl.LOCK_EX)
                try:
                    process = subprocess.Popen(
                        [str(PKG), "--root", str(self.root), "--arch", "aarch64", "-i", "hello"],
                        text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                    )
                    with self.assertRaises(subprocess.TimeoutExpired):
                        process.wait(timeout=2)
                    self.assertFalse(config.exists())
                finally:
                    fcntl.flock(held.fileno(), fcntl.LOCK_UN)
            _, stderr = process.communicate(timeout=10)
            self.assertNotEqual(process.returncode, 0)
            self.assertIn("no synced repository", stderr)
            self.assertEqual(json.loads(config.read_text())["architecture"], "aarch64")
            self.assertFalse((self.root / "var/pkg/state.json").exists())
        finally:
            if process is not None and process.poll() is None:
                process.kill()
                process.communicate()

    def test_install_rejects_architecture_changed_under_lock(self):
        module = load_pkg_module()
        self.sync_package()
        self.assertEqual(self.run_pkg("--arch", "x86_64", "-i", "hello").returncode, 0)
        config = self.root / "var/pkg/config.json"
        config.write_text(json.dumps({"schema": 1, "architecture": "aarch64"}))
        state_before = (self.root / "var/pkg/state.json").read_bytes()
        state = module.State(self.root)
        with state.lock():
            with self.assertRaises(module.PkgError):
                module.install_locked(state, "hello", None, "x86_64")
        self.assertEqual(json.loads(config.read_text())["architecture"], "aarch64")
        self.assertEqual((self.root / "var/pkg/state.json").read_bytes(), state_before)
        self.assertEqual((self.root / "bin/hello").read_text(), "hello 1.0.0\n")

    def test_incompatible_architecture_is_rejected(self):
        entry = package_entry(self.repo, "arm-only", "1.0.0", architecture="aarch64")
        write_index(self.repo, {"arm-only": {"versions": {"1.0.0": entry}}})
        result = self.run_pkg("-s", "--repo", str(self.repo))
        self.assertEqual(result.returncode, 0, result.stderr)
        result = self.run_pkg("-i", "arm-only")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("no artifact for CPU architecture x86_64", result.stderr)

    def test_sync_upgrade_and_invalid_combinations(self):
        old = package_entry(self.repo, "hello", "1.0.0")
        write_index(self.repo, {"hello": {"versions": {"1.0.0": old}}})
        result = self.run_pkg("-is", "hello", "--repo", str(self.repo))
        self.assertEqual(result.returncode, 0, result.stderr)
        new = package_entry(self.repo, "hello", "2.0.0")
        write_index(self.repo, {"hello": {"versions": {"1.0.0": old, "2.0.0": new}}})
        result = self.run_pkg("-su", "--repo", str(self.repo))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("2.0.0", result.stdout)
        newer = package_entry(self.repo, "hello", "3.0.0")
        write_index(self.repo, {"hello": {"versions": {"1.0.0": old, "2.0.0": new, "3.0.0": newer}}})
        result = self.run_pkg("-us", "--repo", str(self.repo))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("3.0.0", result.stdout)
        result = self.run_pkg("-is", "hello", "1.0.0", "extra", "--repo", str(self.repo))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("requires NAME", result.stderr)

    def test_update_system_syncs_and_upgrades_and_rejects_operands(self):
        old = package_entry(self.repo, "hello", "1.0.0")
        write_index(self.repo, {"hello": {"versions": {"1.0.0": old}}})
        result = self.run_pkg("-is", "hello", "--repo", str(self.repo))
        self.assertEqual(result.returncode, 0, result.stderr)
        new = package_entry(self.repo, "hello", "2.0.0")
        write_index(self.repo, {"hello": {"versions": {"1.0.0": old, "2.0.0": new}}})
        result = self.run_pkg("-U", "--repo", str(self.repo))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("2.0.0", result.stdout)
        newer = package_entry(self.repo, "hello", "3.0.0")
        write_index(
            self.repo,
            {"hello": {"versions": {"1.0.0": old, "2.0.0": new, "3.0.0": newer}}},
        )
        result = self.run_pkg("-UU", "--repo", str(self.repo))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("3.0.0", result.stdout)
        result = self.run_pkg("-U", "hello", "--repo", str(self.repo))
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("-U does not take package names", result.stderr)

    def test_short_flag_permutations_and_repeats(self):
        archive = package_entry(self.repo, "hello", "1.0.0")
        write_index(self.repo, {"hello": {"versions": {"1.0.0": archive}}})
        for number, flags in enumerate(("-si", "-is", "-ssi", "-iis", "-sis", "-s -i", "-i -s", "hello -s -i")):
            root = Path(self.temp.name) / f"root-{number}"
            flag_args = flags.split()
            if flag_args[0] == "hello":
                command = (*flag_args, "--repo", str(self.repo))
            else:
                command = (*flag_args, "hello", "--repo", str(self.repo))
            result = self.run_pkg_at(root, *command)
            self.assertEqual(result.returncode, 0, f"{flags}: {result.stderr}")
            self.assertEqual((root / "bin/hello").read_text(), "hello 1.0.0\n")
        sync_root = Path(self.temp.name) / "sync-root"
        result = self.run_pkg_at(sync_root, "-s", "--repo", str(self.repo))
        self.assertEqual(result.returncode, 0, result.stderr)
        install_root = Path(self.temp.name) / "install-root"
        result = self.run_pkg_at(install_root, "-s", "--repo", str(self.repo))
        self.assertEqual(result.returncode, 0, result.stderr)
        result = self.run_pkg_at(install_root, "-i", "hello")
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_short_flag_conflicts_and_unknown_flags_are_deterministic(self):
        cases = (
            (("-iu",), "conflicting short flags: -iu"),
            (("-ir",), "conflicting short flags: -ir"),
            (("-siu",), "conflicting short flags: -siu"),
            (("-Ui",), "conflicting short flags: -iU"),
            (("-Us",), "conflicting short flags: -sU"),
            (("-Uu",), "conflicting short flags: -uU"),
            (("-x",), "invalid option -- 'x'"),
            (("-sxx",), "invalid option -- 'x'"),
        )
        for number, (flags, message) in enumerate(cases):
            root = Path(self.temp.name) / f"invalid-root-{number}"
            result = self.run_pkg_at(root, *flags, "--repo", str(self.repo))
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(message, result.stderr)
            self.assertFalse(root.exists())

    def test_package_arguments_are_validated_and_dash_names_need_separator(self):
        self.sync_package()
        result = self.run_pkg("-i", "--", "-hello")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("invalid package name", result.stderr)
        result = self.run_pkg("-i", "hello", "not-a-version")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("invalid version", result.stderr)
        for version in ("1.0.0-01", "1.0.0-", "1.0.0-a..b", "1.0.0-a_b"):
            result = self.run_pkg("-i", "hello", version)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("invalid version", result.stderr)
            self.assertIn(version, result.stderr)
        result = self.run_pkg("-i", "-hello")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("invalid option -- 'e'", result.stderr)

    def sync_operation_named_packages(self):
        names = ("sync", "install", "remove", "list", "status", "upgrade")
        packages = {
            name: {"versions": {"1.0.0": package_entry(self.repo, name, "1.0.0")}}
            for name in names
        }
        write_index(self.repo, packages)
        result = self.run_pkg("-s", "--repo", str(self.repo))
        self.assertEqual(result.returncode, 0, result.stderr)
        return names

    def test_operation_words_are_plain_package_names(self):
        names = self.sync_operation_named_packages()
        for name in names:
            with self.subTest(name=name):
                result = self.run_pkg("-i", name)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn(f"installed {name} 1.0.0", result.stdout)
                self.assertEqual((self.root / "bin" / name).read_text(), f"{name} 1.0.0\n")
        listed = self.run_pkg("-l")
        self.assertEqual(listed.returncode, 0, listed.stderr)
        self.assertEqual(listed.stdout.splitlines(), [f"{name} 1.0.0" for name in sorted(names)])
        for name in names:
            with self.subTest(name=name):
                result = self.run_pkg("-r", name)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertFalse((self.root / "bin" / name).exists())
        state = json.loads((self.root / "var/pkg/state.json").read_text())
        self.assertEqual(state["installed"], {})

    def test_separator_terminates_options(self):
        self.sync_package()
        result = self.run_pkg("-i", "--")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("-i requires NAME", result.stderr)
        result = self.run_pkg("-l", "--")
        self.assertEqual(result.returncode, 0, result.stderr)
        result = self.run_pkg("--")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("an operation is required", result.stderr)
        result = self.run_pkg("-i", "hello", "--")
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_help_documents_the_grammar(self):
        result = self.run_pkg("--help")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("Usage: pkg [OPTION]... OPERATION [OPERAND]...", result.stdout)
        self.assertIn("pkg -i hello 1.2.3", result.stdout)
        self.assertIn("'--' is an operand verbatim", result.stdout)
        self.assertFalse(self.root.exists())
        result = self.run_pkg("-i", "--", "--help")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("invalid package name", result.stderr)

    def test_parent_symlink_escape_is_rejected(self):
        self.sync_package()
        outside = Path(self.temp.name) / "outside"
        outside.mkdir()
        (self.root / "bin").symlink_to(outside, target_is_directory=True)
        result = self.run_pkg("-i", "hello")
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse((outside / "hello").exists())

    def test_crash_recovery_restores_backup(self):
        state, transaction, backup, target = self.make_crash_transaction()
        result = self.run_pkg("-l")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(target.read_text(), "hello 1.0.0\n")
        self.assertEqual(json.loads((self.root / "var/pkg/state.json").read_text()), state)
        self.assertFalse(transaction.exists())

    def test_recovery_restore_failure_preserves_journal(self):
        state, transaction, backup, target = self.make_crash_transaction()
        result = self.run_pkg("-q", env={"PKG_TEST_FAIL_RECOVERY_RESTORE": "1"})
        self.assertNotEqual(result.returncode, 0)
        self.assertTrue(transaction.exists())
        self.assertTrue((transaction / "journal.json").exists())
        self.assertTrue((backup / "0").exists())
        self.assertFalse(target.exists())
        self.assertEqual(json.loads((self.root / "var/pkg/state.json").read_text()), state)
        result = self.run_pkg("-q")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(target.read_text(), "hello 1.0.0\n")
        self.assertFalse(transaction.exists())

    def test_recovery_fsync_failure_preserves_journal(self):
        state, transaction, backup, target = self.make_crash_transaction()
        result = self.run_pkg("-q", env={"PKG_TEST_FAIL_RECOVERY_FSYNC": "1"})
        self.assertNotEqual(result.returncode, 0)
        self.assertTrue(transaction.exists())
        self.assertTrue((transaction / "journal.json").exists())
        self.assertTrue(target.exists())
        self.assertEqual(target.read_text(), "hello 1.0.0\n")
        self.assertEqual(json.loads((self.root / "var/pkg/state.json").read_text()), state)
        result = self.run_pkg("-q")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse(transaction.exists())

    def test_install_commit_fsync_failure_rolls_back_new_state_and_files(self):
        self.sync_package()
        result = self.run_pkg("-i", "hello", env={"PKG_TEST_FAIL_STATE_COMMIT_FSYNC": "1"})
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("injected state commit fsync failure", result.stderr)
        self.assertFalse((self.root / "bin/hello").exists())
        self.assertFalse((self.root / "var/pkg/state.json").exists())
        self.assertFalse(list((self.root / "var/pkg").glob(".txn-*")))

    def test_install_commit_fsync_failure_keeps_old_state_and_files(self):
        one = package_entry(self.repo, "hello", "1.0.0")
        write_index(self.repo, {"hello": {"versions": {"1.0.0": one}}})
        self.assertEqual(self.run_pkg("-s", "--repo", str(self.repo)).returncode, 0)
        self.assertEqual(self.run_pkg("-i", "hello").returncode, 0)
        state_before = (self.root / "var/pkg/state.json").read_bytes()
        new = package_entry(self.repo, "hello", "2.0.0")
        write_index(self.repo, {"hello": {"versions": {"1.0.0": one, "2.0.0": new}}})
        self.assertEqual(self.run_pkg("-s", "--repo", str(self.repo)).returncode, 0)
        result = self.run_pkg("-i", "hello", "2.0.0", env={"PKG_TEST_FAIL_STATE_COMMIT_FSYNC": "1"})
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual((self.root / "var/pkg/state.json").read_bytes(), state_before)
        self.assertEqual((self.root / "bin/hello").read_text(), "hello 1.0.0\n")
        self.assertFalse(list((self.root / "var/pkg").glob(".txn-*")))

    def test_install_rollback_failure_is_reported_and_recoverable(self):
        one = package_entry(self.repo, "hello", "1.0.0")
        write_index(self.repo, {"hello": {"versions": {"1.0.0": one}}})
        self.assertEqual(self.run_pkg("-s", "--repo", str(self.repo)).returncode, 0)
        self.assertEqual(self.run_pkg("-i", "hello").returncode, 0)
        state_before = (self.root / "var/pkg/state.json").read_bytes()
        new = package_entry(self.repo, "hello", "2.0.0")
        write_index(self.repo, {"hello": {"versions": {"1.0.0": one, "2.0.0": new}}})
        self.assertEqual(self.run_pkg("-s", "--repo", str(self.repo)).returncode, 0)
        result = self.run_pkg(
            "-i", "hello", "2.0.0",
            env={"PKG_TEST_FAIL_STATE_COMMIT_FSYNC": "1", "PKG_TEST_FAIL_RECOVERY_RESTORE": "1"},
        )
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("rollback failed and was retained for recovery", result.stderr)
        self.assertEqual((self.root / "var/pkg/state.json").read_bytes(), state_before)
        self.assertFalse((self.root / "bin/hello").exists())
        transactions = list((self.root / "var/pkg").glob(".txn-*"))
        self.assertEqual(len(transactions), 1)
        self.assertTrue((transactions[0] / "journal.json").exists())
        result = self.run_pkg("-q")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual((self.root / "var/pkg/state.json").read_bytes(), state_before)
        self.assertEqual((self.root / "bin/hello").read_text(), "hello 1.0.0\n")
        self.assertFalse(transactions[0].exists())

    def test_install_rollback_removes_created_directories(self):
        archive = make_archive(
            self.repo, "hello", "1.0.0", {"bin/hello": "hello\n"},
            directories=("bin/", "empty/nested/"),
        )
        entry = package_entry(self.repo, "hello", "1.0.0", archive=archive)
        write_index(self.repo, {"hello": {"versions": {"1.0.0": entry}}})
        self.assertEqual(self.run_pkg("-s", "--repo", str(self.repo)).returncode, 0)
        result = self.run_pkg("-i", "hello", env={"PKG_TEST_FAIL_STATE_COMMIT_FSYNC": "1"})
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse((self.root / "bin").exists())
        self.assertFalse((self.root / "empty").exists())
        self.assertFalse((self.root / "var/pkg/state.json").exists())
        self.assertFalse(list((self.root / "var/pkg").glob(".txn-*")))

    def test_install_commits_state_and_files_together(self):
        self.sync_package()
        result = self.run_pkg("-i", "hello")
        self.assertEqual(result.returncode, 0, result.stderr)
        state = json.loads((self.root / "var/pkg/state.json").read_text())
        self.assertEqual(state["installed"]["hello"]["version"], "1.0.0")
        self.assertEqual(state["owners"]["bin/hello"], "hello")
        self.assertEqual((self.root / "bin/hello").read_text(), "hello 1.0.0\n")
        self.assertFalse(list((self.root / "var/pkg").glob(".txn-*")))
        result = self.run_pkg("-i", "hello", "1.0.0")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("already installed", result.stdout)
        self.assertEqual((self.root / "var/pkg/state.json").read_text(), json.dumps(state, sort_keys=True, indent=2) + "\n")

    def test_reinstall_repairs_modified_file(self):
        state = self.install_hello()
        target = self.root / "bin/hello"
        target.write_text("hello 9.9.9\n")
        result = self.run_pkg("-i", "hello")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("already installed", result.stdout)
        self.assertIn("repaired 1 file(s): bin/hello", result.stdout)
        self.assertEqual(target.read_text(), "hello 1.0.0\n")
        self.assertEqual(json.loads((self.root / "var/pkg/state.json").read_text()), state)

    def test_reinstall_restores_deleted_file(self):
        state = self.install_hello()
        target = self.root / "bin/hello"
        target.unlink()
        result = self.run_pkg("-i", "hello")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("repaired 1 file(s): bin/hello", result.stdout)
        self.assertEqual(target.read_text(), "hello 1.0.0\n")
        self.assertEqual(json.loads((self.root / "var/pkg/state.json").read_text()), state)

    def test_reinstall_unchanged_package_does_not_rewrite_files(self):
        state = self.install_hello()
        target = self.root / "bin/hello"
        before = target.stat()
        state_before = (self.root / "var/pkg/state.json").read_text()
        result = self.run_pkg("-i", "hello")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("repaired 0 file(s)", result.stdout)
        after = target.stat()
        self.assertEqual(after.st_ino, before.st_ino)
        self.assertEqual(after.st_mtime_ns, before.st_mtime_ns)
        self.assertEqual((self.root / "var/pkg/state.json").read_text(), state_before)
        self.assertEqual(json.loads(state_before), state)

    def test_reinstall_reports_only_hash_mismatched_files(self):
        state = self.install_hello({"bin/hello": "hello 1.0.0\n", "share/hello.txt": "data\n"})
        modified = self.root / "bin/hello"
        untouched = self.root / "share/hello.txt"
        untouched_inode = untouched.stat().st_ino
        modified.write_text("hello 9.9.9\n")
        result = self.run_pkg("-i", "hello")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("repaired 1 file(s): bin/hello", result.stdout)
        self.assertNotIn("share/hello.txt", result.stdout)
        self.assertEqual(modified.read_text(), "hello 1.0.0\n")
        self.assertEqual(untouched.stat().st_ino, untouched_inode)
        self.assertEqual(json.loads((self.root / "var/pkg/state.json").read_text()), state)

    def test_recovery_rolls_back_uncommitted_repair(self):
        state = self.install_hello()
        target = self.root / "bin/hello"
        target.write_text("hello 9.9.9\n")
        transaction = self.root / "var/pkg/.txn-crash-repair"
        backup = transaction / "backup"
        backup.mkdir(parents=True)
        target.replace(backup / "0")
        (transaction / "journal.json").write_text(json.dumps({
            "schema": 2,
            "new_state": state,
            "backups": [{"name": "0", "path": "bin/hello"}],
            "placed": [],
            "state_backup": "state.json",
            "repair": ["bin/hello"],
        }))
        result = self.run_pkg("-q")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(target.read_text(), "hello 9.9.9\n")
        self.assertEqual(json.loads((self.root / "var/pkg/state.json").read_text()), state)
        self.assertFalse(transaction.exists())
        result = self.run_pkg("-i", "hello")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("repaired 1 file(s): bin/hello", result.stdout)
        self.assertEqual(target.read_text(), "hello 1.0.0\n")

    def test_recovery_completes_committed_repair(self):
        state = self.install_hello()
        target = self.root / "bin/hello"
        target.write_text("hello 9.9.9\n")
        transaction = self.root / "var/pkg/.txn-crash-repair"
        backup = transaction / "backup"
        backup.mkdir(parents=True)
        target.replace(backup / "0")
        target.write_text("hello 1.0.0\n")
        (transaction / "journal.json").write_text(json.dumps({
            "schema": 2,
            "new_state": state,
            "backups": [{"name": "0", "path": "bin/hello"}],
            "placed": ["bin/hello"],
            "state_backup": "state.json",
            "repair": ["bin/hello"],
            "repair_committed": True,
        }))
        result = self.run_pkg("-q")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(target.read_text(), "hello 1.0.0\n")
        self.assertEqual(json.loads((self.root / "var/pkg/state.json").read_text()), state)
        self.assertFalse(transaction.exists())

    def test_crash_after_file_placement_rolls_back_state_and_files(self):
        self.sync_package()
        self.assertEqual(self.run_pkg("-i", "hello").returncode, 0)
        state = json.loads((self.root / "var/pkg/state.json").read_text())
        transaction = self.root / "var/pkg/.txn-crash-state"
        backup = transaction / "backup"
        backup.mkdir(parents=True)
        target = self.root / "bin/hello"
        target.replace(backup / "0")
        target.write_text("hello 2.0.0\n")
        new_state = json.loads(json.dumps(state))
        new_state["installed"]["hello"]["version"] = "2.0.0"
        (transaction / "journal.json").write_text(json.dumps({
            "schema": 2,
            "new_state": new_state,
            "backups": [{"name": "0", "path": "bin/hello"}],
            "placed": ["bin/hello"],
            "state_backup": "state.json",
        }))
        result = self.run_pkg("-q")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual((self.root / "bin/hello").read_text(), "hello 1.0.0\n")
        self.assertEqual(json.loads((self.root / "var/pkg/state.json").read_text()), state)
        self.assertFalse(transaction.exists())

    def test_cleanup_fsync_failure_leaves_recoverable_tombstone(self):
        state, transaction, backup, target = self.make_crash_transaction()
        result = self.run_pkg("-q", env={"PKG_TEST_FAIL_CLEANUP_FSYNC": "1"})
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(transaction.exists())
        tombstones = sorted((self.root / "var/pkg").glob("pkg-cleanup-*"))
        self.assertEqual(len(tombstones), 1)
        self.assertTrue((tombstones[0] / "journal.json").exists())
        self.assertEqual(target.read_text(), "hello 1.0.0\n")
        result = self.run_pkg("-q")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse(list((self.root / "var/pkg").glob("pkg-cleanup-*")))

    def test_backup_directory_loss_fails_closed(self):
        self.sync_package()
        self.assertEqual(self.run_pkg("-i", "hello").returncode, 0)
        transaction = self.root / "var/pkg/.txn-missing-backup"
        transaction.mkdir()
        (transaction / "journal.json").write_text(json.dumps({
            "schema": 1,
            "new_state": {"schema": 1, "installed": {}, "owners": {}},
            "backups": [{"name": "0", "path": "bin/hello"}],
            "placed": [],
        }))
        result = self.run_pkg("-q")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("backup directory is missing", result.stderr)
        self.assertEqual((self.root / "bin/hello").read_text(), "hello 1.0.0\n")

    def test_mutable_root_ancestry_is_rejected(self):
        parent = Path(self.temp.name) / "mutable-parent"
        parent.mkdir()
        parent.chmod(0o777)
        self.root = parent / "root"
        try:
            result = self.run_pkg("-q")
        finally:
            parent.chmod(0o700)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("mutable by an untrusted user", result.stderr)

    def test_root_ancestry_owner_and_sticky_trust_rules(self):
        module = load_pkg_module()
        effective_uid = os.geteuid()
        root = Path("/pkg/root")

        def check(parent_uid, parent_mode, expected_error=None):
            metadata = {
                Path("/"): type("Metadata", (), {"st_mode": stat.S_IFDIR | 0o755, "st_uid": 0})(),
                Path("/pkg"): type("Metadata", (), {"st_mode": stat.S_IFDIR | parent_mode, "st_uid": parent_uid})(),
                root: type("Metadata", (), {"st_mode": stat.S_IFDIR | 0o755, "st_uid": effective_uid})(),
            }
            original = module.directory_metadata
            module.directory_metadata = lambda path: metadata[Path(path)]
            try:
                if expected_error is None:
                    module.validate_root_ancestry(root)
                else:
                    with self.assertRaises(module.PkgError) as raised:
                        module.validate_root_ancestry(root)
                    self.assertIn(expected_error, str(raised.exception))
            finally:
                module.directory_metadata = original

        check(effective_uid, 0o755)
        check(effective_uid, 0o1777)
        check(0, 0o755)
        check(0, 0o1777)
        check(2000, 0o1777, "not owned by a trusted UID")
        check(2000, 0o555, "not owned by a trusted UID")

    def test_archive_expansion_limit(self):
        archive_path = self.repo / "huge-members.tar.gz"
        with tarfile.open(archive_path, "w:gz") as archive:
            for index in range(4097):
                info = tarfile.TarInfo(f"directory-{index}")
                info.type = tarfile.DIRTYPE
                archive.addfile(info)
        entry = package_entry(self.repo, "huge", "1.0.0", archive=archive_path)
        write_index(self.repo, {"huge": {"versions": {"1.0.0": entry}}})
        self.assertEqual(self.run_pkg("-s", "--repo", str(self.repo)).returncode, 0)
        result = self.run_pkg("-i", "huge")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("too many members", result.stderr)

    def test_https_index_rejects_absolute_http_archive(self):
        module = load_pkg_module()
        archive = make_archive(self.repo, "secure", "1.0.0", {"bin/secure": "secure\n"})
        entry = package_entry(self.repo, "secure", "1.0.0", archive=archive)
        entry["artifacts"][ARCH]["archive"] = "http://mirror.test/secure.tar.gz"
        index = {
            "schema": 1,
            "generated_at": "2026-01-01T00:00:00Z",
            "repository": {"name": "test", "channel": "stable", "architectures": ["x86_64"]},
            "packages": {"secure": {"versions": {"1.0.0": entry}}},
        }
        with self.assertRaises(module.PkgError):
            module.validate_index(index, "remote", "https")

    def test_non_http_redirects_and_ftp_transport_are_rejected(self):
        module = load_pkg_module()
        handler = module.NoDowngradeRedirectHandler()
        request = urllib.request.Request("https://example.test/index.json")
        for target in ("http://example.test/index.json", "ftp://example.test/index.json", "file:///tmp/index.json", "gopher://example.test/index"):
            with self.assertRaises(module.PkgError):
                handler.redirect_request(request, object(), 302, "Found", {}, target)
        with self.assertRaises(urllib.error.URLError):
            module.open_url(urllib.request.Request("ftp://example.test/index.json"), 1)

    def test_standalone_upgrade_uses_cached_repository(self):
        old = package_entry(self.repo, "hello", "1.0.0")
        write_index(self.repo, {"hello": {"versions": {"1.0.0": old}}})
        result = self.run_pkg("-is", "hello", "--repo", str(self.repo))
        self.assertEqual(result.returncode, 0, result.stderr)
        new = package_entry(self.repo, "hello", "2.0.0")
        write_index(self.repo, {"hello": {"versions": {"1.0.0": old, "2.0.0": new}}})
        result = self.run_pkg("-s", "--repo", str(self.repo))
        self.assertEqual(result.returncode, 0, result.stderr)
        result = self.run_pkg("-u")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("2.0.0", result.stdout)
        result = self.run_pkg("-u")
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_cwd_build_glob_helper_is_not_executed(self):
        marker = Path(self.temp.name) / "cwd-helper-ran"
        self.write_fake_helper(Path(self.temp.name) / "build-evil/pkg/pkg_cli_parser", marker)
        result = self.run_pkg_at(
            self.root, "-l", env={"PKG_GETOPT_HELPER": ""}, cwd=Path(self.temp.name)
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse(marker.exists())

    def test_explicit_helper_path_is_used(self):
        marker = Path(self.temp.name) / "explicit-helper-ran"
        helper = self.write_fake_helper(Path(self.temp.name) / "tools/pkg_cli_parser", marker)
        result = self.run_pkg("-l", env={"PKG_GETOPT_HELPER": str(helper)})
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue(marker.exists())

    def test_installed_sibling_helper_is_used(self):
        install = Path(self.temp.name) / "install"
        install.mkdir()
        program = install / "pkg"
        shutil.copy2(PKG, program)
        program.chmod(0o755)
        marker = Path(self.temp.name) / "sibling-ran"
        self.write_fake_helper(install / "pkg_cli_parser", marker)
        result = self.run_pkg_at(
            self.root, "-l", env={"PKG_GETOPT_HELPER": ""}, cwd=install, program=program
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue(marker.exists())

    def test_missing_explicit_helper_fails_without_fallback(self):
        marker = Path(self.temp.name) / "cwd-helper-ran"
        self.write_fake_helper(Path(self.temp.name) / "build-evil/pkg/pkg_cli_parser", marker)
        missing = Path(self.temp.name) / "missing/pkg_cli_parser"
        result = self.run_pkg_at(
            self.root, "-l",
            env={"PKG_GETOPT_HELPER": str(missing)}, cwd=Path(self.temp.name),
        )
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("configured getopt helper", result.stderr)
        self.assertIn("not an executable file", result.stderr)
        self.assertFalse(marker.exists())

    def test_explicit_helper_wins_over_installed_sibling(self):
        install = Path(self.temp.name) / "install"
        install.mkdir()
        program = install / "pkg"
        shutil.copy2(PKG, program)
        program.chmod(0o755)
        sibling_marker = Path(self.temp.name) / "sibling-ran"
        explicit_marker = Path(self.temp.name) / "explicit-ran"
        self.write_fake_helper(install / "pkg_cli_parser", sibling_marker)
        explicit = self.write_fake_helper(Path(self.temp.name) / "explicit/pkg_cli_parser", explicit_marker)
        environment = os.environ.copy()
        environment["PKG_GETOPT_HELPER"] = str(explicit)
        result = subprocess.run(
            [str(program), "--root", str(self.root), "-l"],
            text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            env=environment, cwd=install,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue(explicit_marker.exists())
        self.assertFalse(sibling_marker.exists())

    def test_python_parser_upgrade_matches_stacked_flags(self):
        module = load_pkg_module()
        values, operation, operands = module.parse_python_cli(["-u"])
        self.assertEqual(operation, "upgrade")
        self.assertIsNone(values["repo"])
        self.assertEqual(operands, [])
        values, operation, operands = module.parse_python_cli(["-us", "--repo", "repo"])
        self.assertEqual(operation, "sync-upgrade")
        self.assertEqual(values["repo"], "repo")
        self.assertEqual(operands, [])
        values, operation, operands = module.parse_python_cli(["-U", "--repo", "repo"])
        self.assertEqual(operation, "update-system")
        self.assertEqual(values["repo"], "repo")
        self.assertEqual(operands, [])
        values, operation, operands = module.parse_python_cli(["-UU", "--repo", "repo"])
        self.assertEqual(operation, "update-system")
        self.assertEqual(operands, [])
        for flags, message in (
            (("-Ui", "--repo", "repo"), "conflicting short flags: -iU"),
            (("-Us", "--repo", "repo"), "conflicting short flags: -sU"),
            (("-U", "hello", "--repo", "repo"), "-U does not take package names"),
        ):
            with self.subTest(flags=flags):
                with self.assertRaises(module.PkgError) as caught:
                    module.parse_python_cli(list(flags))
                self.assertIn(message, str(caught.exception))


class VersionValidationTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.module = load_pkg_module()

    def assert_rejected(self, version, *fragments):
        with self.assertRaises(self.module.PkgError) as caught:
            self.module.version_key(version)
        message = str(caught.exception)
        self.assertIn("invalid version", message)
        for fragment in fragments:
            self.assertIn(fragment, message)

    def test_valid_prereleases_and_build_metadata_are_accepted(self):
        versions = (
            "1.0.0-0",
            "1.0.0-alpha",
            "1.0.0-alpha.1",
            "1.0.0-0.3.7",
            "1.0.0-x.7.z.92",
            "1.0.0-0A",
            "1.0.0+001",
            "1.0.0-alpha.1+build.001",
        )
        for version in versions:
            with self.subTest(version=version):
                self.assertIsInstance(self.module.version_key(version), tuple)

    def test_prerelease_precedence_ignores_build_metadata(self):
        ordered = (
            "1.0.0-alpha",
            "1.0.0-alpha.1",
            "1.0.0-alpha.beta",
            "1.0.0-beta",
            "1.0.0-beta.2",
            "1.0.0-beta.11",
            "1.0.0-rc.1",
            "1.0.0",
        )
        keys = [self.module.version_key(version) for version in ordered]
        self.assertEqual(keys, sorted(keys))
        self.assertEqual(self.module.version_key("1.0.0+001"), self.module.version_key("1.0.0"))

    def test_invalid_prerelease_identifiers_are_rejected(self):
        cases = (
            ("1.0.0-01", "numeric prerelease identifier '01'", "leading zeros"),
            ("1.0.0-", "empty prerelease identifier"),
            ("1.0.0-a..b", "empty prerelease identifier"),
            ("1.0.0-a_b", "invalid prerelease identifier 'a_b'"),
            ("1.0.0-α", "invalid prerelease identifier 'α'"),
        )
        for version, *fragments in cases:
            with self.subTest(version=version):
                self.assert_rejected(version, *fragments)

    def test_invalid_build_metadata_identifiers_are_rejected(self):
        for version in ("1.0.0+", "1.0.0+a..b", "1.0.0+a_b"):
            with self.subTest(version=version):
                self.assert_rejected(version, "build metadata identifier")


if __name__ == "__main__":
    unittest.main()
