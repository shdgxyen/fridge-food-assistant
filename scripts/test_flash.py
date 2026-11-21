#!/usr/bin/env python3
"""Exercise flash safety without a connected device or invoking esptool."""
from contextlib import redirect_stderr, redirect_stdout
import hashlib
import importlib.util
import io
import json
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

SPEC = importlib.util.spec_from_file_location("fridge_flash", Path(__file__).with_name("flash.py"))
FLASH = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(FLASH)


class FlashSafetyTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.directory = Path(self.temp.name)
        self.previous_directory = Path.cwd()
        os.chdir(self.directory)
        self.addCleanup(os.chdir, self.previous_directory)
        files = []
        for name, offset in (("merged-binary.bin", "0x0"), ("xiaozhi.bin", "0x20000")):
            payload = name.encode()
            (self.directory / name).write_bytes(payload)
            files.append({"path": name, "offset": offset, "sha256": hashlib.sha256(payload).hexdigest()})
        (self.directory / "manifest.json").write_text(json.dumps({"board": "fridge-bread-s3", "flash_mb": 16, "files": files}))
        self.commands = []

    def invoke(self, *arguments, backup_size=0x40000):
        def fake_run(command, **kwargs):
            self.commands.append(command)
            if "read-flash" in command:
                Path(command[-1]).write_bytes(b"\xff" * backup_size)
        with patch.object(FLASH.sys, "argv", ["flash.py", "--port", "/dev/fake", "--directory", str(self.directory), *arguments]), patch.object(FLASH.subprocess, "run", side_effect=fake_run), redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
            FLASH.main()

    def test_default_initial_does_not_erase(self):
        self.invoke("--mode", "initial")
        self.assertEqual(len(self.commands), 1)
        self.assertIn("write-flash", self.commands[0])
        self.assertEqual(self.commands[0][-2], "0x0")

    def test_update_writes_only_application(self):
        self.invoke("--mode", "update")
        self.assertEqual(len(self.commands), 1)
        self.assertEqual(self.commands[0][-2], "0x20000")

    def test_explicit_initialization_backs_up_before_bounded_erase(self):
        self.invoke("--mode", "initial", "--initialize-ledger")
        self.assertEqual([command[9] for command in self.commands], ["read-flash", "erase-region", "write-flash"])
        self.assertEqual(self.commands[1][-2:], ["0xfc0000", "0x40000"])
        self.assertEqual(len(list((self.directory / "device_data").glob("*.bin"))), 1)

    def test_truncated_backup_prevents_erase_and_flash(self):
        with self.assertRaises(SystemExit):
            self.invoke("--mode", "initial", "--initialize-ledger", backup_size=12)
        self.assertEqual(len(self.commands), 1)
        self.assertIn("read-flash", self.commands[0])

    def test_update_cannot_clear_ledger(self):
        with self.assertRaises(SystemExit):
            self.invoke("--mode", "update", "--initialize-ledger")
        self.assertEqual(self.commands, [])

    def test_bad_checksum_prevents_flash(self):
        (self.directory / "xiaozhi.bin").write_bytes(b"damaged")
        with self.assertRaises(SystemExit):
            self.invoke("--mode", "update")
        self.assertEqual(self.commands, [])


if __name__ == "__main__":
    unittest.main()
