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
                     "NSAudioCaptureUsageDescription": "Capture system audio", "CFBundleIconFile": "Icon.icns",
                     "CFBundleShortVersionString": mac.source_version(), "LSMinimumSystemVersion": "14.2"}
        self.expected = {}
        for name in (mac.BINARY, "Contents/_CodeSignature/CodeResources", "Contents/PkgInfo",
                     "Contents/Resources/Icon.icns"):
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

    def test_release_tag(self):
        self.validate()
        with self.assertRaisesRegex(RuntimeError, "RELEASE-TAG"):
            mac.check_bundle(self.app, self.expected, "desktop-preview-20261225")
        self.put(mac.TAG, b"desktop-preview-20261225")
        mac.check_bundle(self.app, self.expected, "desktop-preview-20261225")
        for tag in (None, "desktop-preview-20261226"):
            with self.subTest(tag=tag), self.assertRaisesRegex(RuntimeError, "RELEASE-TAG"):
                mac.check_bundle(self.app, self.expected, tag)

    def test_missing_icon(self):
        (self.app / "Contents/Resources/Icon.icns").unlink()
        with self.assertRaisesRegex(RuntimeError, "Incomplete"):
            self.validate()

    def test_stale_version(self):
        self.info["CFBundleShortVersionString"] = "0.0.1"
        with self.assertRaisesRegex(RuntimeError, "version"):
            self.validate()

    def test_minimum_system_version(self):
        for target in ("14.1", "14.2.0"):
            self.info["LSMinimumSystemVersion"] = target
            self.validate()
        for target in ("14.2.1", "15.0"):
            self.info["LSMinimumSystemVersion"] = target
            with self.subTest(target=target), self.assertRaisesRegex(RuntimeError, "14[.]2"):
                self.validate()

    def test_hardened_runtime(self):
        both = dict.fromkeys(mac.ENTITLEMENTS, True)
        signed = "CodeDirectory v=20500 size=1 flags=0x10000(runtime) hashes=1+7 location=embedded\n"
        build = "Load command 9\n      cmd LC_BUILD_VERSION\n platform MACOS\n    minos 14.2\n      sdk 27.2\n"
        mac.check_runtime(plistlib.dumps(both), signed, build, "14.2")
        mac.check_runtime(plistlib.dumps(both), signed.replace("(runtime)", "(adhoc,runtime)"), build, "14.2.0")
        mac.check_runtime(plistlib.dumps(both), signed, build.replace("14.2", "14.1"), "14.2")
        bad = [(b"", signed, build, "14.2"),
               (plistlib.dumps(both), signed, build, "15.0"),
               (plistlib.dumps(both), signed, build.replace("14.2", "15.0"), "15.0"),
               (plistlib.dumps(both), signed, build + "    minos 14.2.1\n", "14.2"),
               (plistlib.dumps(both), signed, build, "14.1"),
               (plistlib.dumps(both), signed.replace("(runtime)", "(none)"), build, "14.2"),
               (plistlib.dumps(both), "", build, "14.2"),
               (plistlib.dumps(both), signed, build.replace("14.2", "27.2"), "14.2"),
               (plistlib.dumps(both), signed, build, None),
               (plistlib.dumps(both), signed, "", "14.2")]
        for key in both:
            bad += [(plistlib.dumps({k: v for k, v in both.items() if k != key}), signed, build, "14.2"),
                    (plistlib.dumps({**both, key: False}), signed, build, "14.2")]
        for index, values in enumerate(bad):
            with self.subTest(case=index), self.assertRaises(RuntimeError):
                mac.check_runtime(*values)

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
