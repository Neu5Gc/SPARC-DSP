# SPDX-License-Identifier: AGPL-3.0-only
"""Negative packaging checks, no device or installation needed."""
import runpy
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

desktop = Path(__file__).resolve().parents[1]
validate = runpy.run_path(str(desktop / "scripts/package.py"))["signed_driver"]
tool = Path(sys.argv[1]).resolve()
if not tool.is_file():
    raise SystemExit("Windows SDK signtool.exe required")

with tempfile.TemporaryDirectory() as work:
    folder = Path(work)
    for ext in ("sys", "inf", "cat"):
        name = "SPARCACX." + ext
        shutil.copyfile(desktop / "build/virtual-avr/unsigned" / name, folder / name)
    try:
        validate(folder, tool)
    except subprocess.CalledProcessError as error:
        if error.returncode != 1 or Path(error.cmd[0]) != tool:
            raise
        print("PASS unsigned catalog rejected")
    else:
        raise SystemExit("Unsigned driver admitted")
    with (folder / "SPARCACX.inf").open("ab") as f:
        f.write(b"\n; changed")
    try:
        validate(folder, tool)
    except RuntimeError as error:
        if "INF differs" not in str(error):
            raise
        print("PASS unrelated INF rejected")
    else:
        raise SystemExit("Unrelated INF admitted")
    (folder / "SPARCACX.cat").unlink()
    try:
        validate(folder, tool)
    except FileNotFoundError:
        print("PASS incomplete package rejected")
    else:
        raise SystemExit("Missing catalog accepted")
