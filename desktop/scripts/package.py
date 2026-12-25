# SPDX-License-Identifier: AGPL-3.0-only
"""Build an allowlisted Windows archive and exercise the extracted app without devices."""
import argparse
import hashlib
import json
import os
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
                            timeout=205, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    require(not result.returncode, (args, result.returncode, result.stderr[-800:], result.stdout[-800:]))
    # The processor reports a construction-unwind check before its JSON line.
    return json.loads(result.stdout.splitlines()[-1])


def check(program):
    for mode, args, routes in (
        ("processor", [], {"playback", "input", "spatial", "measurement", "rc", "options"}),
        ("processor", ["--rail-review"], {"xtc", "xtc-report", "source-mimo", "output-mimo"}),
        ("capture", ["--capture"], {"measurement-window"}),
    ):
        profile = run(program, args + ["--ux-lab-profile-check"])
        require(profile["variant"] == "Desktop" and profile["launchMode"] == mode
                and not profile["hardwareConnected"], profile)
        directory = Path(profile["profileRoot"]) / "Review/Screens/Desktop" / mode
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


def signed_driver(folder, signtool):
    """Only the exact verified bytes may enter the application archive."""
    require(signtool and signtool.is_absolute() and signtool.is_file()
            and signtool.name.lower() == "signtool.exe", "Supply the Windows SDK SignTool path")
    payload = {}
    for suffix in ("inf", "sys", "cat"):
        name = "SPARCACX." + suffix
        payload[name] = (folder / name).read_bytes()
        require(payload[name], "Empty driver component: " + name)
    require(payload["SPARCACX.inf"] == (desktop / "driver/src/acx/SPARCACX.inf").read_bytes(),
            "Driver INF differs from the reviewed revision")
    with tempfile.TemporaryDirectory() as temp:
        stage = Path(temp)
        for name, data in payload.items():
            (stage / name).write_bytes(data)
        catalog = stage / "SPARCACX.cat"
        # Both kernel policy and the Microsoft hardware publisher are required.
        # A locally trusted test certificate alone must never qualify.
        for suffix in ("sys", "inf"):
            subprocess.run([signtool, "verify", "/kp", "/c", catalog,
                            stage / ("SPARCACX." + suffix)], check=True, timeout=90)
        verify = r"""
$ErrorActionPreference = 'Stop'
$s = Get-AuthenticodeSignature -LiteralPath $env:SPARC_DRIVER_CATALOG
if ($s.Status -ne 'Valid' -or
    $s.SignerCertificate.GetNameInfo('SimpleName', $false) -ne 'Microsoft Windows Hardware Compatibility Publisher' -or
    $s.SignerCertificate.Subject -notmatch '(^|,\s*)O=Microsoft Corporation(,|$)') { exit 1 }
"""
        shell = Path(os.environ["SystemRoot"]) / "System32/WindowsPowerShell/v1.0/powershell.exe"
        subprocess.run([shell, "-NoProfile", "-NonInteractive", "-Command", verify],
                       env=dict(os.environ, SPARC_DRIVER_CATALOG=str(catalog)), check=True, timeout=90)
    payload["LICENSE.Microsoft"] = (desktop / "driver/src/acx/LICENSE.Microsoft").read_bytes()
    payload["README.md"] = (desktop / "driver/README.md").read_bytes().replace(
        b"](src/acx/LICENSE.Microsoft)", b"](LICENSE.Microsoft)")
    payload["TESTING.ko.md"] = (desktop / "driver/TESTING.ko.md").read_bytes()
    return {"Virtual AVR/" + name: data for name, data in payload.items()}


def trial_driver(signtool, inf2cat):
    # Never accept an externally supplied test payload. Sign the current local
    # build in isolation. Production driver verification remains a separate path.
    require(signtool and signtool.is_absolute() and inf2cat and inf2cat.is_absolute(),
            "Test build needs absolute SDK and WDK tool paths")
    shell = Path(os.environ["SystemRoot"]) / "System32/WindowsPowerShell/v1.0/powershell.exe"
    names = {"SPARCACX.sys", "SPARCACX.cat", "SPARCACX.inf", "SPARCACX-Test.cer",
             "TESTING.ko.md", "LICENSE.Microsoft"}
    with tempfile.TemporaryDirectory() as scratch:
        stage = Path(scratch) / "test"
        subprocess.run([shell, "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "RemoteSigned", "-File",
                        desktop / "driver/build-test-package.ps1", "-SignTool", signtool,
                        "-Inf2Cat", inf2cat, "-Destination", stage], check=True, timeout=180)
        # Inf2Cat lowercases the catalog name on some WDK releases.
        entries = list(stage.iterdir())
        require(len(entries) == len(names) and all(f.is_file() for f in entries)
                and {f.name.casefold() for f in entries} == {n.casefold() for n in names},
                "Unexpected test driver inventory")
        return {"Virtual AVR Test/" + n: (stage / n).read_bytes() for n in sorted(names)}


def distribution_files(juce, revision):
    files = {name: (root / name).read_bytes() for name in ("NOTICE", "LICENSE", "THIRD_PARTY_NOTICES.md")}
    for name in ("CC-BY-4.0.txt", "Anechoic/NOTICE.md", "Anechoic/PROVENANCE.json",
                 "Anechoic/SOURCE_METADATA.json",
                 "Bass/PROVENANCE.json", "Bass/UPSTREAM_README.md", "Bass/UPSTREAM_LICENCE.txt"):
        key = "assets/ResponseDefaults/" + name
        files[key] = (root / key).read_bytes()
    files["THIRD_PARTY_NOTICES.md"] = files["THIRD_PARTY_NOTICES.md"].replace(
        b"](desktop/", f"]({url}/blob/{revision}/desktop/".encode())
    files.update(notices(juce))
    for license_name in ("COPYING.MPL2", "NOTICES.txt"):
        files["licenses/Eigen/" + license_name] = (desktop / "third_party/Eigen" / license_name).read_bytes()
    files["SOURCE.txt"] = (
        f"SPARC DSP (AGPLv3)\n{url}/tree/{revision}\n{url}/archive/{revision}.zip\n"
        f"JUCE 8.0.12\nhttps://github.com/juce-framework/JUCE/archive/{juce_revision}.zip\n"
        "Eigen 3.4.0\nhttps://gitlab.com/libeigen/eigen/-/archive/3.4.0/eigen-3.4.0.tar.gz\n"
        "See desktop/README.md in the source tree and the included THIRD_PARTY_NOTICES.md.\n"
    ).encode()
    return files


def build_guide(revision):
    """Links beside desktop/README.md do not exist in the archive. Point them to the same revision."""
    text = (desktop / "README.md").read_text(encoding="utf-8")
    return re.sub(r"\]\((?!https?:|#)([^)]+)\)",
                  lambda m: f"]({url}/blob/{revision}/" + os.path.normpath("desktop/" + m[1]).replace(os.sep, "/") + ")",
                  text).encode()


def mimo_assets():
    source = desktop / "tools/lowband_mimo_generator"
    return {"app_schema.json": source / "app_schema.json"}


def package(program, juce, revision, output, driver=None, signtool=None,
            test_avr=False, inf2cat=None, release_tag=None):
    require(re.fullmatch("[0-9a-f]{40}", revision), "Specify the full corresponding source revision")
    require(program.name == exe and output.suffix == ".zip", "Expected SPARC DSP.exe and a .zip")
    files = distribution_files(juce, revision)
    require(not (test_avr and driver), "Do not mix test and Microsoft-signed drivers")
    require(test_avr or not inf2cat, "--inf2cat requires --test-avr")
    if test_avr:
        require(output.name.endswith("-AVR-Test.zip"), "Use an explicit -AVR-Test.zip name")
        files.update(trial_driver(signtool, inf2cat))
    elif driver is not None:
        files.update(signed_driver(driver, signtool))
    else:
        require(signtool is None, "--signtool requires --signed-avr or --test-avr")
    if release_tag:
        require(re.fullmatch("[A-Za-z0-9_-][A-Za-z0-9._-]{0,119}", release_tag), "Invalid release tag")
        files["RELEASE-TAG.txt"] = release_tag.encode("ascii")
    for name, path in mimo_assets().items():
        files["mimo/" + name] = path.read_bytes()
        require(files["mimo/" + name] == (program.parent / "mimo" / name).read_bytes(), name)
    files[exe] = program.read_bytes()
    files[sofa] = (desktop / sofa).read_bytes()
    require(files[sofa] == (program.parent / sofa).read_bytes(), "Check SOFA beside executable")
    files["START.ko.txt"] = (desktop / "START.ko.txt").read_bytes()
    files["BUILD.md"] = build_guide(revision)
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
    parser.add_argument("--signed-avr", type=Path, help="Microsoft-signed SPARCACX directory")
    parser.add_argument("--signtool", type=Path, help="Absolute Windows SDK signtool.exe path")
    parser.add_argument("--installer-trial", type=Path, help="Separate optional driver resource for Setup only")
    parser.add_argument("--test-avr", action="store_true", help="Isolated Windows test PC only")
    parser.add_argument("--inf2cat", type=Path, help="Absolute WDK Inf2Cat.exe path")
    parser.add_argument("--release-tag", help="GitHub release tag for a published build")
    args = parser.parse_args()
    if args.installer_trial:
        require(not args.test_avr and not args.signed_avr and args.installer_trial.name == "Virtual-AVR-Test.zip",
                "Expected a standalone installer resource")
        package(args.program.resolve(), args.juce, args.revision, args.output.resolve(), release_tag=args.release_tag)
        files = trial_driver(args.signtool, args.inf2cat)
        files["SHA256SUMS"] = "".join(f"{sha(data)}  {key}\n" for key, data in sorted(files.items())).encode()
        with zipfile.ZipFile(args.installer_trial, "x", compression=zipfile.ZIP_DEFLATED) as z:
            for key, data in files.items():
                z.writestr(key, data)
        print(files["SHA256SUMS"].decode())
    else:
        package(args.program.resolve(), args.juce, args.revision, args.output.resolve(),
                args.signed_avr, args.signtool, args.test_avr, args.inf2cat, args.release_tag)
