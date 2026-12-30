#!/usr/bin/env python3

import importlib.util
import json
import os
import signal
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock


# Loading the script normally would leave a __pycache__ next to it.
sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "scripts" / "update_release_manifest.py"


def load_script():
    spec = importlib.util.spec_from_file_location("update_release_manifest", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class WriteManifestsTests(unittest.TestCase):
    def setUp(self):
        self.script = load_script()
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.scene = self.root / "update.json"
        self.web = self.root / "update-web.json"
        self.scene.write_text('{"version": "0.4.2", "types": ["scene"]}\n', encoding="utf-8")
        self.web.write_text('{"version": "0.4.2", "types": ["web"]}\n', encoding="utf-8")
        self.manifests = [
            (self.scene, {"version": "0.5.0", "types": ["scene"]}),
            (self.web, {"version": "0.5.0", "types": ["web"]}),
        ]

    def names(self):
        return sorted(path.name for path in self.root.iterdir())

    def patch_second_replace(self, on_replace=None):
        real_replace = os.replace

        def fail_on_web(source, target):
            if Path(target) == self.web:
                raise OSError("simulated failure replacing update-web.json")
            real_replace(source, target)
            if on_replace is not None:
                on_replace(Path(target))

        return mock.patch.object(self.script.os, "replace", side_effect=fail_on_web)

    def test_replaces_every_manifest(self):
        self.script.write_manifests(self.manifests)
        for path, manifest in self.manifests:
            self.assertEqual(path.read_text(encoding="utf-8"), json.dumps(manifest, indent=2) + "\n")
        self.assertEqual(self.names(), ["update-web.json", "update.json"])

    def test_sigint_while_creating_hidden_file_cleans_it_up(self):
        old_scene = self.scene.read_text(encoding="utf-8")
        old_web = self.web.read_text(encoding="utf-8")
        for suffix in (".new", ".bak"):
            with self.subTest(suffix=suffix):
                real_open = os.open
                interrupted = False

                def open_then_interrupt(path, flags, mode=0o777, *args, **kwargs):
                    nonlocal interrupted
                    descriptor = real_open(path, flags, mode, *args, **kwargs)
                    if not interrupted and str(path).endswith(suffix):
                        interrupted = True
                        try:
                            os.kill(os.getpid(), signal.SIGINT)
                        finally:
                            os.close(descriptor)
                    return descriptor

                with mock.patch.object(self.script.os, "open", side_effect=open_then_interrupt):
                    with self.assertRaises(KeyboardInterrupt):
                        self.script.write_manifests(self.manifests)
                self.assertTrue(interrupted)
                self.assertEqual(self.scene.read_text(encoding="utf-8"), old_scene)
                self.assertEqual(self.web.read_text(encoding="utf-8"), old_web)
                self.assertEqual(self.names(), ["update-web.json", "update.json"])

    def test_existing_hidden_name_is_left_alone(self):
        old_scene = self.scene.read_text(encoding="utf-8")
        old_web = self.web.read_text(encoding="utf-8")
        token = b"\x01" * 8
        for suffix in (".new", ".bak"):
            with self.subTest(suffix=suffix):
                hidden = self.root / f".{self.scene.name}.{os.getpid()}.{token.hex()}{suffix}"
                hidden.write_text("keep\n", encoding="utf-8")
                with mock.patch.object(self.script.os, "urandom", return_value=token):
                    with self.assertRaises(FileExistsError):
                        self.script.write_manifests(self.manifests)
                self.assertEqual(hidden.read_text(encoding="utf-8"), "keep\n")
                self.assertEqual(self.scene.read_text(encoding="utf-8"), old_scene)
                self.assertEqual(self.web.read_text(encoding="utf-8"), old_web)
                self.assertEqual(
                    self.names(),
                    [hidden.name, "update-web.json", "update.json"],
                )
                hidden.unlink()

    def test_replaces_symlink_with_regular_manifest(self):
        scene_target = self.root / "scene-target.json"
        old_scene = self.scene.read_text(encoding="utf-8")
        scene_target.write_text(old_scene, encoding="utf-8")
        self.scene.unlink()
        self.scene.symlink_to(scene_target)

        self.script.write_manifests(self.manifests)

        self.assertFalse(self.scene.is_symlink())
        self.assertEqual(
            self.scene.read_text(encoding="utf-8"),
            json.dumps(self.manifests[0][1], indent=2) + "\n",
        )
        self.assertEqual(scene_target.read_text(encoding="utf-8"), old_scene)

    def test_sigint_after_replace_restores_symlinked_manifests(self):
        old_scene = self.scene.read_text(encoding="utf-8")
        scene_target = self.root / "scene-target.json"
        scene_target.write_text(old_scene, encoding="utf-8")
        self.scene.unlink()
        self.scene.symlink_to(scene_target)
        web_target = self.root / "missing-web.json"
        self.web.unlink()
        self.web.symlink_to(web_target)
        real_replace = os.replace
        interrupted = False

        def replace_then_interrupt(source, target):
            nonlocal interrupted
            real_replace(source, target)
            if Path(target) == self.web and not interrupted:
                interrupted = True
                os.kill(os.getpid(), signal.SIGINT)

        with mock.patch.object(self.script.os, "replace", side_effect=replace_then_interrupt):
            with self.assertRaises(KeyboardInterrupt):
                self.script.write_manifests(self.manifests)

        self.assertTrue(interrupted)
        self.assertTrue(self.scene.is_symlink())
        self.assertEqual(os.readlink(self.scene), str(scene_target))
        self.assertEqual(scene_target.read_text(encoding="utf-8"), old_scene)
        self.assertTrue(self.web.is_symlink())
        self.assertEqual(os.readlink(self.web), str(web_target))
        self.assertFalse(web_target.exists())
        self.assertEqual(
            self.names(), ["scene-target.json", "update-web.json", "update.json"]
        )

    def test_sigint_after_replace_restores_both_manifests(self):
        old_scene = self.scene.read_text(encoding="utf-8")
        old_web = self.web.read_text(encoding="utf-8")
        real_replace = os.replace
        interrupted = False

        def replace_then_interrupt(source, target):
            nonlocal interrupted
            real_replace(source, target)
            if Path(target) == self.scene and not interrupted:
                interrupted = True
                os.kill(os.getpid(), signal.SIGINT)

        with mock.patch.object(self.script.os, "replace", side_effect=replace_then_interrupt):
            with self.assertRaises(KeyboardInterrupt):
                self.script.write_manifests(self.manifests)
        self.assertTrue(interrupted)
        self.assertEqual(self.scene.read_text(encoding="utf-8"), old_scene)
        self.assertEqual(self.web.read_text(encoding="utf-8"), old_web)
        self.assertEqual(self.names(), ["update-web.json", "update.json"])

    def test_second_replace_failure_restores_both_manifests(self):
        old_scene = self.scene.read_text(encoding="utf-8")
        old_web = self.web.read_text(encoding="utf-8")
        new_scene = json.dumps(self.manifests[0][1], indent=2) + "\n"
        replaced_scene = []

        def record_scene(target):
            if target == self.scene and not replaced_scene:
                replaced_scene.append(target.read_text(encoding="utf-8"))

        with self.patch_second_replace(record_scene), self.assertRaises(OSError):
            self.script.write_manifests(self.manifests)
        # The first replace really happened before the rollback restored the
        # old manifest.
        self.assertEqual(replaced_scene, [new_scene])
        self.assertEqual(self.scene.read_text(encoding="utf-8"), old_scene)
        self.assertEqual(self.web.read_text(encoding="utf-8"), old_web)
        self.assertEqual(self.names(), ["update-web.json", "update.json"])

    def test_failed_write_removes_manifest_that_did_not_exist(self):
        old_scene = self.scene.read_text(encoding="utf-8")
        self.web.unlink()
        with self.patch_second_replace(), self.assertRaises(OSError):
            self.script.write_manifests(self.manifests)
        self.assertEqual(self.scene.read_text(encoding="utf-8"), old_scene)
        self.assertFalse(self.web.exists())
        self.assertEqual(self.names(), ["update.json"])

    def test_backups_do_not_overwrite_unrelated_files(self):
        neighbor_bak = self.root / "update.json.bak"
        neighbor_bak.write_text("keep bak\n", encoding="utf-8")
        neighbor_new = self.root / "update.json.new"
        neighbor_new.write_text("keep new\n", encoding="utf-8")
        self.script.write_manifests(self.manifests)
        self.assertEqual(neighbor_bak.read_text(encoding="utf-8"), "keep bak\n")
        self.assertEqual(neighbor_new.read_text(encoding="utf-8"), "keep new\n")
        self.assertEqual(
            self.names(),
            ["update-web.json", "update.json", "update.json.bak", "update.json.new"],
        )


if __name__ == "__main__":
    unittest.main()
