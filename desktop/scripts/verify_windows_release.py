# SPDX-License-Identifier: AGPL-3.0-only
"""Validate Windows release files without installing or running their contents."""
import argparse
import hashlib
import re
from pathlib import Path
from zipfile import ZipFile

SETUP = "SPARC-DSP-Setup-x64.exe"
PORTABLE = "SPARC-DSP-Windows-x64.zip"


def check(condition, message):
    if not condition:
        raise ValueError(message)


def hashes(data):
    result = {}
    for line in data.decode("utf-8").splitlines():
        match = re.fullmatch(r"([a-f0-9]{64})  (.+)", line)
        check(match and match[2] not in result, "Invalid or duplicate checksum line")
        result[match[2]] = match[1]
    return result


def verify_trial(setup, resource):
    check(resource.read_bytes() in setup.read_bytes(), "Missing embedded test archive")
    trial = "Virtual AVR Test/"
    names = {trial + n for n in ("SPARCACX.sys", "SPARCACX.inf", "SPARCACX.cat",
                                  "SPARCACX-Test.cer", "TESTING.ko.md", "LICENSE.Microsoft")}
    with ZipFile(resource) as archive:
        entries = archive.namelist()
        check(len(entries) == 7 and set(entries) == names | {"SHA256SUMS"}, "Trial inventory")
        inner = hashes(archive.read("SHA256SUMS"))
        check(set(inner) == names, "Incomplete test inventory")
        for name, digest in inner.items():
            data = archive.read(name)
            check(data and hashlib.sha256(data).hexdigest() == digest, name)
        print("Verified six optional driver files inside Setup")


def verify(directory, revision, tag):
    check(re.fullmatch("[a-f0-9]{40}", revision), "Expected full commit SHA")
    check(re.fullmatch(r"[A-Za-z0-9_-][A-Za-z0-9._-]{0,119}", tag), "Invalid release tag")
    expected = hashes((directory / "SHA256SUMS").read_bytes())
    check(set(expected) == {SETUP, PORTABLE}, "Expected checksums for installer and ZIP")
    for name, digest in expected.items():
        check(hashlib.sha256((directory / name).read_bytes()).hexdigest() == digest, name)
    payload = (directory / PORTABLE).read_bytes()
    check(payload in (directory / SETUP).read_bytes(), "Installer does not embed this ZIP")
    with ZipFile(directory / PORTABLE) as archive:
        entries = archive.namelist()
        check(len(set(n.casefold() for n in entries)) == len(entries), "Duplicate files")
        required = {"SPARC DSP.exe", "START.ko.txt", "LICENSE", "SOURCE.txt", "RELEASE-TAG.txt",
                    "AizuEleWOF@48000.sofa", "mimo/app_schema.json", "SHA256SUMS"}
        check(required.issubset(entries), "Missing app files")
        check(all(archive.getinfo(name).file_size for name in required), "Empty app files")
        check(not any(name.casefold().startswith("virtual avr test/") for name in entries),
              "Unexpected test driver in portable ZIP")
        check(archive.read("RELEASE-TAG.txt") == tag.encode("ascii"), "Wrong release tag")
        link = "https://github.com/Neu5Gc/SPARC-DSP/tree/" + revision
        check(link in archive.read("SOURCE.txt").decode().splitlines(), "Wrong source")
        inner = hashes(archive.read("SHA256SUMS"))
        check(set(inner) == set(entries) - {"SHA256SUMS"}, "Incomplete ZIP checksums")
        for name, digest in inner.items():
            check(hashlib.sha256(archive.read(name)).hexdigest() == digest, name)
        print(tag, revision, len(entries), "files, app SHA256", inner["SPARC DSP.exe"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("revision")
    parser.add_argument("tag")
    parser.add_argument("--trial-resource", type=Path)
    args = parser.parse_args()
    if args.trial_resource:
        verify_trial(args.directory / SETUP, args.trial_resource)
    else:
        verify(args.directory, args.revision, args.tag)
