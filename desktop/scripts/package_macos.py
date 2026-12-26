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
TAG = "Contents/Resources/RELEASE-TAG.txt"
# Without these the hardened runtime blocks measurement input and plug-ins from other vendors.
ENTITLEMENTS = ("com.apple.security.device.audio-input",
                "com.apple.security.cs.disable-library-validation")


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


def check_bundle(app, expected, tag=None):
    require(app.name == APP and app.is_dir() and not app.is_symlink(), f"Expected {APP}")
    files = inventory(app)
    required = {"Contents/Info.plist", BINARY, "Contents/_CodeSignature/CodeResources",
                "Contents/Resources/Icon.icns"}
    optional = {"Contents/CodeResources", "Contents/PkgInfo",
                "Contents/Resources/RecentFilesMenuTemplate.nib"}
    require(required <= files.keys(), "Incomplete signed app")
    require(all(files.get(k) == v for k, v in expected.items()), "Missing or stale SOFA/MIMO resources")
    # The app compares this file with the published releases. It must be there before signing.
    require(files.get(TAG) == (common.sha(tag.encode("ascii")) if tag else None),
            f"{TAG} must name the release tag, or be absent without --release-tag")
    extra = files.keys() - required - optional - expected.keys() - {TAG}
    require(not extra, f"Unexpected app payload: {sorted(extra)}")
    info = plistlib.loads((app / "Contents/Info.plist").read_bytes())
    require(info.get("CFBundleIdentifier") == "com.sparcdsp.app"
            and info.get("CFBundleExecutable") == "SPARC DSP"
            and info.get("CFBundlePackageType") == "APPL", "Wrong app identity")
    for key in ("NSMicrophoneUsageDescription", "NSAudioCaptureUsageDescription"):
        require(isinstance(info.get(key), str) and info[key].strip(), f"Missing {key}")
    require(str(info.get("CFBundleIconFile", "")).strip(), "Missing app icon")
    require(info.get("CFBundleShortVersionString") == source_version(), "App version differs from the source")
    supported_minimum(info.get("LSMinimumSystemVersion"))


def source_version():
    text = (common.desktop / "CMakeLists.txt").read_text(encoding="utf-8")
    return re.search(r"^project\(SPARCDSP VERSION ([0-9.]+)", text, re.M)[1]


def version(text):
    require(isinstance(text, str) and re.fullmatch(r"[0-9]+(\.[0-9]+){1,2}", text), "Missing minimum macOS version")
    return tuple(int(n) for n in (text + ".0").split(".")[:3])


def supported_minimum(text):
    minimum = version(text)
    require(minimum <= (14, 2, 0), "The release must support macOS 14.2")
    return minimum


def check_runtime(entitlements, signature, build, minimum):
    """Judge codesign and vtool output. Kept apart from the tools so that tests can run anywhere."""
    granted = plistlib.loads(entitlements) if entitlements.strip() else {}
    for key in ENTITLEMENTS:
        require(granted.get(key) is True, f"Missing entitlement: {key}")
    flags = re.search(r"flags=0x[0-9a-f]+\(([^)]*)\)", signature)
    require(flags and "runtime" in flags[1].split(","), "Sign with the hardened runtime")
    promised = supported_minimum(minimum)
    targets = re.findall(r"^\s*minos\s+(\S+)", build, re.M)
    require(targets and all(version(target) <= promised for target in targets),
            "The executable needs a newer macOS than Info.plist promises")

def verify_macos(app):
    for command in (
        ["/usr/bin/lipo", app / BINARY, "-verify_arch", "arm64"],
        ["/usr/bin/codesign", "--verify", "--deep", "--strict", app],
        ["/usr/bin/xcrun", "stapler", "validate", app],
        ["/usr/sbin/spctl", "--assess", "--type", "execute", "--verbose", app],
    ):
        subprocess.run(command, check=True)


def verify_runtime(app):
    def read(*command):
        return subprocess.run(command, check=True, capture_output=True)
    info = plistlib.loads((app / "Contents/Info.plist").read_bytes())
    check_runtime(read("/usr/bin/codesign", "-d", "--entitlements", "-", "--xml", app).stdout,
                  read("/usr/bin/codesign", "-d", "--verbose=2", app).stderr.decode(),
                  read("/usr/bin/xcrun", "vtool", "-show-build", app / BINARY).stdout.decode(),
                  info.get("LSMinimumSystemVersion"))


def package(app, juce, revision, output, tag=None):
    require(sys.platform == "darwin", "macOS is required")
    require(output.name == OUTPUT and not output.exists() and not output.is_symlink(),
            f"Supply a new {OUTPUT} path")
    require(app.resolve() not in output.resolve().parents, "Keep the output outside the signed app")
    require(not tag or re.fullmatch("[A-Za-z0-9_-][A-Za-z0-9._-]{0,119}", tag), "Invalid release tag")
    git = ["git", "-C", common.root]
    require(re.fullmatch("[0-9a-f]{40}", revision)
            and subprocess.check_output(git + ["rev-parse", "HEAD"]).decode().strip() == revision
            and not subprocess.check_output(git + ["status", "--porcelain"]), "Use a clean matching checkout")
    expected = resources()
    check_bundle(app, expected, tag)
    verify_runtime(app)
    verify_macos(app)
    with tempfile.TemporaryDirectory(dir=output.parent) as temp:
        stage = Path(temp) / "SPARC DSP"
        stage.mkdir()
        subprocess.run(["/usr/bin/ditto", app, stage / APP], check=True)
        files = common.distribution_files(juce, revision)
        files["START.ko.txt"] = (common.desktop / "START.mac.ko.txt").read_bytes()
        for name, data in files.items():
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
        check_bundle(restored / APP, expected, tag)
        verify_runtime(restored / APP)
        verify_macos(restored / APP)
        common.check(restored / APP / BINARY)
        os.link(archive, output)  # Atomic publication on the same volume, never overwrite.
    print(common.sha(output.read_bytes()), output.name)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", type=Path)
    parser.add_argument("juce", type=Path)
    parser.add_argument("revision")
    parser.add_argument("output", type=Path)
    parser.add_argument("--release-tag", help="GitHub release tag, already stored in the signed app")
    args = parser.parse_args()
    package(args.app.absolute(), args.juce, args.revision, args.output.absolute(), args.release_tag)
