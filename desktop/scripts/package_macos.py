# SPDX-License-Identifier: AGPL-3.0-only
"""Package an already signed, notarized and stapled SPARC DSP.app on macOS."""
import argparse
import os
from pathlib import Path
import plistlib
import re
import subprocess
import sys
import tempfile

import package as common
from package import require

APP = "SPARC DSP.app"
BINARY = "Contents/MacOS/SPARC DSP"
OUTPUT = "SPARC-DSP-macOS-arm64.zip"


def inventory(folder):
    result = {}
    for path in folder.rglob("*"):
        require(not path.is_symlink(), f"Unexpected link: {path}")
        if not path.is_dir():
            require(path.is_file(), f"Unexpected file type: {path}")
            result[path.relative_to(folder).as_posix()] = common.sha(path.read_bytes())
    return result


def resources():
    files = {common.sofa: common.desktop / common.sofa}
    files.update({"mimo/" + k: path for k, path in common.mimo_assets().items()})
    return {"Contents/Resources/" + key: common.sha(path.read_bytes()) for key, path in files.items()}


def check_bundle(app, expected):
    require(app.name == APP and app.is_dir() and not app.is_symlink(), f"Expected {APP}")
    files = inventory(app)
    required = {"Contents/Info.plist", BINARY, "Contents/_CodeSignature/CodeResources"}
    optional = {"Contents/CodeResources", "Contents/PkgInfo", "Contents/Resources/Icon.icns",
                "Contents/Resources/RecentFilesMenuTemplate.nib"}
    require(required <= files.keys(), "Incomplete signed app")
    require(all(files.get(k) == v for k, v in expected.items()), "Missing or stale SOFA/MIMO resources")
    extra = files.keys() - required - optional - expected.keys()
    require(not extra, f"Unexpected app payload: {sorted(extra)}")
    info = plistlib.loads((app / "Contents/Info.plist").read_bytes())
    require(info.get("CFBundleIdentifier") == "com.sparcdsp.app"
            and info.get("CFBundleExecutable") == "SPARC DSP"
            and info.get("CFBundlePackageType") == "APPL", "Wrong app identity")
    for key in ("NSMicrophoneUsageDescription", "NSAudioCaptureUsageDescription"):
        require(isinstance(info.get(key), str) and info[key].strip(), f"Missing {key}")


def verify_macos(app):
    for command in (
        ["/usr/bin/lipo", app / BINARY, "-verify_arch", "arm64"],
        ["/usr/bin/codesign", "--verify", "--deep", "--strict", app],
        ["/usr/bin/xcrun", "stapler", "validate", app],
        ["/usr/sbin/spctl", "--assess", "--type", "execute", "--verbose", app],
    ):
        subprocess.run(command, check=True)


def package(app, juce, revision, output):
    require(sys.platform == "darwin", "macOS is required")
    require(output.name == OUTPUT and not output.exists() and not output.is_symlink(),
            f"Supply a new {OUTPUT} path")
    require(app.resolve() not in output.resolve().parents, "Keep the output outside the signed app")
    git = ["git", "-C", common.root]
    require(re.fullmatch("[0-9a-f]{40}", revision)
            and subprocess.check_output(git + ["rev-parse", "HEAD"]).decode().strip() == revision
            and not subprocess.check_output(git + ["status", "--porcelain"]), "Use a clean matching checkout")
    expected = resources()
    check_bundle(app, expected)
    verify_macos(app)
    with tempfile.TemporaryDirectory(dir=output.parent) as temp:
        stage = Path(temp) / "SPARC DSP"
        stage.mkdir()
        subprocess.run(["/usr/bin/ditto", app, stage / APP], check=True)
        for name, data in common.distribution_files(juce, revision).items():
            path = stage / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
        archive = Path(temp) / OUTPUT
        subprocess.run(["/usr/bin/ditto", "-c", "-k", "--sequesterRsrc", "--keepParent",
                        stage, archive], check=True)
        extracted = Path(temp) / "extracted"
        subprocess.run(["/usr/bin/ditto", "-x", "-k", archive, extracted], check=True)
        restored = extracted / stage.name
        require(inventory(restored) == inventory(stage), "ZIP inventory mismatch")
        check_bundle(restored / APP, expected)
        verify_macos(restored / APP)
        os.link(archive, output)  # Atomic publication on the same volume, never overwrite.
    print(common.sha(output.read_bytes()), output.name)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", type=Path)
    parser.add_argument("juce", type=Path)
    parser.add_argument("revision")
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    package(args.app.absolute(), args.juce, args.revision, args.output.absolute())
