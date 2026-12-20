# SPDX-License-Identifier: AGPL-3.0-only
"""Portable fixture checks. No native signatures or macOS tools are simulated as valid."""
from pathlib import Path
import plistlib
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import package_macos as mac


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
        for name in (mac.common.sofa, "mimo/setup.py", "mimo/app_schema.json"):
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
        self.assertIn("Contents/Resources/mimo/tools/lowband_mimo_generator/app_worker.py", expected)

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
