# SPDX-License-Identifier: AGPL-3.0-only
"""Run with Python 3.12 from the built app directory to enable offline MIMO generation."""
from pathlib import Path
import subprocess
import sys
import venv

if __name__ == "__main__":
    if sys.version_info[:2] != (3, 12) or sys.platform != "win32":
        raise SystemExit("Use Python 3.12 on Windows.")
    here = Path(__file__).resolve().parent
    worker = here / "tools/lowband_mimo_generator/app_worker.py"
    if not worker.is_file():
        raise SystemExit("Run setup.py from the built app's mimo directory.")
    runtime = here / "runtime"
    if runtime.exists() and not (runtime / "pyvenv.cfg").is_file():
        raise SystemExit("An existing standalone runtime is present. Leave it intact.")
    venv.create(runtime, with_pip=True)
    python = runtime / "Scripts/python.exe"
    subprocess.run([python, "-I", "-m", "pip", "install", "--only-binary=:all:", "numpy==2.5.3"], check=True)
    subprocess.run([python, "-I", "-B", "-c", "import numpy; print(numpy.__version__)"], check=True)
