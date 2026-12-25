# SPDX-License-Identifier: AGPL-3.0-only
"""Synthetic release folders and links in packed documents. No tools or network."""
import contextlib
import io
from pathlib import Path
import re
import tempfile
import unittest
from zipfile import ZipFile

import package as common
import verify_windows_release as windows

REVISION, TAG = "a" * 40, "desktop-preview-20261225"


class ReleaseFiles(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.folder = Path(temp.name)
        files = {"SPARC DSP.exe": b"app", "START.ko.txt": b"start", "LICENSE": b"license",
                 "SOURCE.txt": f"{common.url}/tree/{REVISION}\n".encode(), "RELEASE-TAG.txt": TAG.encode()}
        files["SHA256SUMS"] = self.sums(files)
        with ZipFile(self.folder / windows.PORTABLE, "w") as archive:
            for name, data in files.items():
                archive.writestr(name, data)
        (self.folder / windows.SETUP).write_bytes(b"MZ" + (self.folder / windows.PORTABLE).read_bytes())
        (self.folder / windows.MAC).write_bytes(b"mac archive")

    @staticmethod
    def sums(files):
        return "".join(f"{common.sha(data)}  {name}\n" for name, data in files.items()).encode()

    def verify(self, *names, **changed):
        files = {name: (self.folder / name).read_bytes() for name in names}
        (self.folder / "SHA256SUMS").write_bytes(self.sums({**files, **changed}))
        with contextlib.redirect_stdout(io.StringIO()):
            windows.verify(self.folder, REVISION, TAG)

    def test_checksum_list(self):
        self.verify(windows.SETUP, windows.PORTABLE)
        self.verify(windows.SETUP, windows.PORTABLE, windows.MAC)
        for names, changed in (((windows.SETUP, windows.MAC), {}),
                               ((windows.SETUP, windows.PORTABLE), {"other.zip": b"?"}),
                               ((windows.SETUP, windows.PORTABLE), {windows.MAC: b"damaged"})):
            with self.subTest(names=names, changed=changed), self.assertRaises(ValueError):
                self.verify(*names, **changed)

    def test_packed_links(self):
        guide = common.build_guide(REVISION).decode()
        links = re.findall(r"\]\(([^)]+)\)", guide)
        prefix = f"{common.url}/blob/{REVISION}/"
        local = [link[len(prefix):] for link in links if link.startswith(prefix)]
        self.assertIn("desktop/driver/TESTING.ko.md", local)
        for link in links:
            self.assertRegex(link, "^(https://|#)")
        for name in local:
            self.assertTrue((common.root / name.split("#")[0]).is_file(), name)


if __name__ == "__main__":
    unittest.main()
