# SPDX-License-Identifier: AGPL-3.0-only
"""Development-only differential test. The desktop application does not run this script."""
from dataclasses import asdict
from pathlib import Path
import hashlib
import json
import os
import struct
import subprocess
import sys
import tempfile

os.environ["OPENBLAS_NUM_THREADS"] = "2"
import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from lowband_mimo_generator.test_generator import fixture, settings
from lowband_mimo_generator.app_worker import run


def unpack(path):
    raw = path.read_bytes()
    magic, version, size, length = struct.unpack_from("<8sIIQ", raw)
    assert magic == b"SPMIMO01" and version == 1 and size + length + 56 == len(raw)
    assert hashlib.sha256(raw[:24] + raw[56:]).digest() == raw[24:56]
    meta = json.loads(raw[56:56+size])
    return meta, np.frombuffer(raw[56+size:], dtype="<f4" if meta["backend"] == "fir" else "<f8")


def compare(exe, root, domain, backend, variant):
    config = fixture(root, positions=1 if domain == "source" else 4)
    for row in config["positions"]:
        row.update(enabled=True, timing_eligible=True, weight=1)
        if domain == "source":
            row["split"] = "train"
    for row in config["speakers"]:
        row.update(enabled=True, as_input=True)
    for row in config["measurements"]:
        path = root / row["path"]
        digest = hashlib.sha256(path.read_bytes()).hexdigest()
        row.update(path=str(path), sha256=digest, crop_start_sample=0)
        if domain == "source":
            row.update(original_path=str(path), original_channel=row["channel"],
                       original_sha256=digest, common_padding_samples=0)
    options = asdict(settings(backend))
    if variant == "app":
        options = {"backend": backend}
    if variant == "time":
        options.update(early_weight=.5, late_weight=1, seat_protection=True,
                       seat_normalize=True, iterations=1000)
        if backend == "iir":
            options.update(iir_pole_strategy="adaptive", direct_peq_refine=True)
    if variant == "failed":
        options.update(iterations=1, direct_enabled=False)
    config["settings"] = options
    recipe = dict(format="sparc.mimo.authoring.v1", domain=domain,
                  reference_confirmed=True, measurement=config)
    request = root / "request.json"
    request.write_text(json.dumps(recipe), encoding="utf-8")
    if run(request):
        raise RuntimeError((root/"error.log").read_text())
    reference = json.loads((root/"review.json").read_text())
    job = subprocess.run([str(exe), "--native-mimo", str(request)], check=True,
                         stdout=subprocess.PIPE, text=True, timeout=180).stdout.strip().splitlines()[-1]
    native = json.loads((root/"jobs"/job/"review.json").read_text(encoding="utf8"))
    expected, a = unpack(Path(reference["artifact"]))
    actual, b = unpack(Path(native["artifact"]))
    for key in ("backend", "primary_outputs", "input_ids", "output_ids", "path_delays_samples",
                "reference_delay_samples", "offline_qualified", "timing_qualified", "payload_layout"):
        assert expected[key] == actual[key], key
    print(domain, backend, variant, "coefficient max abs", float(np.max(np.abs(a-b))),
          "gates", reference["gates"] == native["gates"], "eligible", native["eligible"], flush=True)
    assert (reference["gates"], reference["eligible"]) == (native["gates"], native["eligible"]), (
        reference["gates"], native["gates"])
    np.testing.assert_allclose(a, b, rtol=2e-5, atol=2e-6)
    for key in ("magnitude_rms_db", "phase_rms_deg", "maximum_row_gain_db"):
        np.testing.assert_allclose(reference[key], native[key], atol=1e-4, err_msg=key)
    assert len(reference["curves"]) == len(native["curves"])
    for key in ("added_delay_ms", "reserved_delay_ms", "processing_latency_samples", "iir_decay_limit_active"):
        assert reference[key] == native[key], key
    for ref, current in zip(reference["curves"], native["curves"]):
        assert (ref["position"], ref["input"]) == (current["position"], current["input"])
        np.testing.assert_allclose(ref["frequency"], current["frequency"], atol=1e-8)
        np.testing.assert_allclose(ref["magnitude"], current["magnitude"], atol=2e-4)
        for key in ("phase", "phase_error"):
            delta = (np.array(ref[key])-np.array(current[key])+180) % 360 - 180
            np.testing.assert_allclose(delta, 0, atol=2e-3)


if __name__ == "__main__":
    program = Path(sys.argv[1]).resolve(strict=True)
    for kind in ("fir", "iir"):
        for mode, option in (("physical", "default"), ("source", "default"),
                             ("physical", "time"), ("source", "failed"),
                             ("physical", "app"), ("source", "app")):
            with tempfile.TemporaryDirectory() as base:
                compare(program, Path(base), mode, kind, option)
