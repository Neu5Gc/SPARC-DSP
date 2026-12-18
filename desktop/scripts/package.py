# SPDX-License-Identifier: AGPL-3.0-only
"""Build an allowlisted Windows archive and exercise the extracted app without devices."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tempfile
import zipfile

desktop = Path(__file__).resolve().parents[1]
root = desktop.parent
exe = "SPARC DSP.exe"
sofa = "AizuEleWOF@48000.sofa"
juce_revision = "29396c22c93392d6738e021b83196283d6e4d850"
url = "https://github.com/Neu5Gc/SPARC-DSP"


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def notices(juce):
    files = {}
    for name in ("libmysofa_minimal", "libear-coordinate-reference"):
        files[f"licenses/{name}/LICENSE"] = (desktop / "third_party" / name / "LICENSE").read_bytes()
    sources = desktop / "third_party/libmysofa_minimal/src"
    for path in [sources / "hrtf/kdtree.c", *sorted((sources / "resampler").glob("*"))]:
        header = re.match(r"(?:\s*/\*.*?\*/)+", path.read_text(encoding="utf-8"), re.S)
        require(header and "Redistribution" in header[0], str(path))
        files[f"licenses/libmysofa_minimal/{path.name}.txt"] = header[0].encode()
    files["licenses/JUCE/LICENSE.md"] = (juce / "LICENSE.md").read_bytes()
    for name in (
        "juce_audio_formats/codecs/flac/Flac Licence.txt",
        "juce_audio_formats/codecs/oggvorbis/Ogg Vorbis Licence.txt",
        "juce_graphics/image_formats/jpglib/README",
        "juce_graphics/image_formats/pnglib/LICENSE",
        "juce_graphics/fonts/harfbuzz/COPYING",
        "juce_graphics/unicode/sheenbidi/LICENSE",
        "juce_audio_processors_headless/format_types/VST3_SDK/LICENSE.txt",
        "juce_core/zip/zlib/README",
    ):
        files["licenses/JUCE/modules/" + name] = (juce / "modules" / name).read_bytes()
    zlib = (juce / "modules/juce_core/zip/zlib/zlib.h").read_bytes()
    files["licenses/JUCE/zlib.txt"] = zlib[:zlib.index(b"*/") + 2]
    return files


def run(program, args):
    result = subprocess.run([program, *args], cwd=program.parent, capture_output=True,
                            timeout=205, creationflags=subprocess.CREATE_NO_WINDOW)
    require(not result.returncode, (args, result.returncode, result.stderr[-800:], result.stdout[-800:]))
    # The processor reports a construction-unwind check before its JSON line.
    return json.loads(result.stdout.splitlines()[-1])


def check(program):
    for mode, args, routes in (
        ("processor", [], {"playback", "input", "spatial", "measurement", "rc", "options"}),
        ("capture", ["--capture"], {"measurement-window"}),
    ):
        profile = run(program, args + ["--ux-lab-profile-check"])
        require(profile["variant"] == "Open" and profile["launchMode"] == mode
                and not profile["hardwareConnected"], profile)
        directory = Path(profile["profileRoot"]) / "Review/Screens/Open" / mode
        directory.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=directory) as name:
            out = Path(name)
            review = run(program, args + ["--ux-lab-review", name, "--public-check"])
            require(review == json.loads((out / "review-profile.json").read_bytes()), "manifest mismatch")
            frames = review["frames"]
            require(review["review"] and not review["hardwareConnected"] and review["captureSucceeded"]
                    and review["launchMode"] == mode and len(frames) == review["requiredFrameCount"]
                    and routes <= {f["route"] for f in frames}, mode)
            for frame in frames:
                path = Path(frame["file"])
                require(frame["success"] and path.parent == out and
                        path.read_bytes().startswith(b"\x89PNG\r\n\x1a\n"), frame["route"])
                print(mode, frame["route"], sha(path.read_bytes()))
            print(mode, "PASS", len(frames), "hardwareConnected=false")


def package(program, juce, revision, output):
    require(re.fullmatch("[0-9a-f]{40}", revision), "Specify the full corresponding source revision")
    require(program.name == exe and output.suffix == ".zip", "Expected SPARC DSP.exe and a .zip")
    files = {name: (root / name).read_bytes() for name in ("NOTICE", "LICENSE", "THIRD_PARTY_NOTICES.md")}
    for name in ("CC-BY-4.0.txt", "Anechoic/NOTICE.md", "Anechoic/PROVENANCE.json",
                 "Bass/PROVENANCE.json", "Bass/UPSTREAM_README.md", "Bass/UPSTREAM_LICENCE.txt"):
        key = "assets/ResponseDefaults/" + name
        files[key] = (root / key).read_bytes()
    files["THIRD_PARTY_NOTICES.md"] = files["THIRD_PARTY_NOTICES.md"].replace(
        b"](desktop/", f"]({url}/blob/{revision}/desktop/".encode())
    files.update(notices(juce))
    files[exe] = program.read_bytes()
    files[sofa] = (desktop / sofa).read_bytes()
    require(files[sofa] == (program.parent / sofa).read_bytes(), "Check SOFA beside executable")
    files["START.ko.txt"] = (desktop / "START.ko.txt").read_bytes()
    files["BUILD.md"] = (desktop / "README.md").read_bytes()
    files["SOURCE.txt"] = (
        f"SPARC DSP (AGPLv3)\n{url}/tree/{revision}\n{url}/archive/{revision}.zip\n"
        f"JUCE 8.0.12\nhttps://github.com/juce-framework/JUCE/archive/{juce_revision}.zip\n"
        "See BUILD.md for compilation instructions and THIRD_PARTY_NOTICES.md for credits.\n"
    ).encode()
    files["SHA256SUMS"] = "".join(f"{sha(data)}  {key}\n" for key, data in sorted(files.items())).encode()
    with tempfile.TemporaryDirectory(dir=output.parent) as temp:
        archive = Path(temp) / output.name
        with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED) as z:
            for key, data in files.items():
                z.writestr(key, data)
        with zipfile.ZipFile(archive) as z:
            require(z.namelist() == list(files), "archive inventory")
            z.extractall(temp)
        require([p.name for p in Path(temp).rglob("*.exe")] == [exe], "expected one executable")
        for key, data in files.items():
            require((Path(temp) / key).read_bytes() == data, key)
        check(Path(temp) / exe)
        archive.replace(output)
    print(revision, sha(files[exe]), exe)
    print(len(files), sha(output.read_bytes()), output.name)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("program", type=Path)
    parser.add_argument("juce", type=Path)
    parser.add_argument("revision")
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    package(args.program.resolve(), args.juce, args.revision, args.output.resolve())
