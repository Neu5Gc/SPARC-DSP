# SPDX-License-Identifier: AGPL-3.0-only
"""Portable fixture checks. No native signatures or macOS tools are simulated as valid."""
import os
from pathlib import Path
import plistlib
import subprocess
import tempfile
import unittest
from unittest.mock import patch
from zipfile import ZipFile

import package as common
import package_macos as mac
import verify_windows_release as windows


class WindowsArchiveTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.folder = Path(temp.name)
        self.revision = "a" * 40
        self.files = {name: b"fixture" for name in ("SPARC DSP.exe", "START.ko.txt", "LICENSE",
                                                   "AizuEleWOF@48000.sofa", "mimo/app_schema.json")}
        self.files["SOURCE.txt"] = (common.url + "/tree/" + self.revision).encode()
        self.files["RELEASE-TAG.txt"] = b"preview"

    def verify(self, files):
        portable = self.folder / windows.PORTABLE
        setup = self.folder / windows.SETUP
        with ZipFile(portable, "w") as archive:
            for name, data in files.items():
                archive.writestr(name, data)
            archive.writestr("SHA256SUMS", "".join(
                f"{common.sha(data)}  {name}\n" for name, data in files.items()))
        setup.write_bytes(b"fixture" + portable.read_bytes())
        (self.folder / "SHA256SUMS").write_bytes("".join(
            f"{common.sha(path.read_bytes())}  {path.name}\n" for path in (portable, setup)).encode())
        windows.verify(self.folder, self.revision, "preview")

    def test_portable_inventory(self):
        self.verify(self.files)
        for name in ("SPARC DSP.exe", "AizuEleWOF@48000.sofa", "mimo/app_schema.json"):
            with self.subTest(missing=name), self.assertRaisesRegex(ValueError, "Missing"):
                self.verify({k: v for k, v in self.files.items() if k != name})
            with self.subTest(empty=name), self.assertRaisesRegex(ValueError, "Empty"):
                self.verify({**self.files, name: b""})
        with self.assertRaisesRegex(ValueError, "test driver"):
            self.verify({**self.files, "Virtual AVR Test/SPARCACX.sys": b"fixture"})

    def test_archive_reproducible(self):
        archives = []
        for epoch in (1700000000, 1800000000):
            path = self.folder / f"{epoch}.zip"
            with patch.dict(os.environ, SOURCE_DATE_EPOCH=""), patch("time.time", return_value=epoch):
                common.write_archive(path, self.files)
            with ZipFile(path) as archive:
                self.assertEqual({k: archive.read(k) for k in archive.namelist()}, self.files)
            archives.append(path.read_bytes())
        self.assertEqual(*archives)


class MacBundleTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.app = Path(temp.name) / mac.APP
        self.info = {"CFBundleIdentifier": "com.sparcdsp.app", "CFBundleExecutable": "SPARC DSP",
                     "CFBundlePackageType": "APPL", "NSMicrophoneUsageDescription": "Measure audio",
                     "NSAudioCaptureUsageDescription": "Capture system audio"}
        self.expected = {}
        for name in (mac.BINARY, "Contents/_CodeSignature/CodeResources", "Contents/PkgInfo"):
            self.put(name, b"fixture")
        for name in (mac.common.sofa, "mimo/app_schema.json"):
            path = "Contents/Resources/" + name
            self.put(path, b"expected")
            self.expected[path] = mac.common.sha(b"expected")

    def put(self, name, data):
        path = self.app / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)

    def validate(self):
        self.put("Contents/Info.plist", plistlib.dumps(self.info))
        mac.check_bundle(self.app, self.expected)

    def test_layout(self):
        self.validate()
        expected = mac.resources()
        self.assertTrue(self.expected.keys() <= expected.keys())
        self.assertFalse(any(name.endswith(".py") for name in expected))

    def test_metadata(self):
        for name in self.info:
            with self.subTest(key=name):
                old = self.info[name]
                self.info[name] = " "
                with self.assertRaises(RuntimeError):
                    self.validate()
                self.info[name] = old

    def test_stale_resource(self):
        for name in self.expected:
            with self.subTest(name=name):
                self.put(name, b"stale")
                with self.assertRaisesRegex(RuntimeError, "stale"):
                    self.validate()
                self.put(name, b"expected")

    def test_extra_runtime(self):
        self.put("Contents/Resources/mimo/runtime/bin/python3", b"local")
        with self.assertRaisesRegex(RuntimeError, "Unexpected app payload"):
            self.validate()

    def test_missing_signature(self):
        (self.app / "Contents/_CodeSignature/CodeResources").unlink()
        with self.assertRaisesRegex(RuntimeError, "Incomplete"):
            self.validate()

    def test_native_rejection_stops_packaging(self):
        for index in range(4):
            with self.subTest(gate=index), patch.object(subprocess, "run") as run:
                run.side_effect = [None] * index + [subprocess.CalledProcessError(1, "rejected")]
                with self.assertRaises(subprocess.CalledProcessError):
                    mac.verify_macos(self.app)
                self.assertEqual(run.call_count, index + 1)
                self.assertTrue(all(call.kwargs["check"] for call in run.call_args_list))


if __name__ == "__main__":
    unittest.main()
