# SPDX-License-Identifier: AGPL-3.0-only
"""Strict offline measurement tensor. No device/UI dependencies or normalization."""
from __future__ import annotations

from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
import struct

import numpy as np

SOURCE_VIRTUAL_TIMING = "source_virtual_head_centre_v1"
SOURCE_VIRTUAL_MODEL = "source-virtual-head-centre-integer-v1"


def validate_source_virtual_reference(config):
    """Verify the app's reproducible digital model, never a physical clock."""
    cert = config.get("source_virtual_reference", {})
    canonical = cert.get("canonical_json", "")
    body = {k: v for k, v in cert.items() if k not in ("sha256", "canonical_json")}
    if (cert.get("model") != SOURCE_VIRTUAL_MODEL or cert.get("sample_rate") != 48000
            or type(cert.get("common_guard_samples")) is not int or cert["common_guard_samples"] < 0
            or not canonical or json.loads(canonical) != body
            or hashlib.sha256(canonical.encode("utf-8")).hexdigest() != cert.get("sha256")):
        raise ValueError("Invalid/stale digital source-reference certificate; capture the source again.")
    directions = cert.get("directions", [])
    speakers = {row.get("speaker") for row in directions}
    rows = config.get("measurements", [])
    if len(speakers) != len(directions) or len(rows) != len(speakers) or len(rows) < 2:
        raise ValueError("Incomplete digital source-reference directions.")
    fields = ("position", "speaker", "sha256", "channel", "crop_start_sample", "arrival_sample", "direct_end_sample", "arrival_kind",
              "original_sha256", "original_channel", "original_brir_sha256", "original_brir_left", "original_brir_right",
              "common_padding_samples", "effective_source_preparation_sha256", "source_virtual_reference_sha256")
    for row in rows:
        binding = row.get("source_virtual_reference_binding_json", "")
        if (row.get("speaker") not in speakers or row.get("source_virtual_reference") != cert
                or row.get("source_virtual_reference_sha256") != cert["sha256"] or not binding
                or json.loads(binding) != {key: row.get(key) for key in fields}
                or hashlib.sha256(binding.encode("utf-8")).hexdigest() != row.get("source_virtual_reference_binding_sha256")):
            raise ValueError("Edited/stale digital source-reference cell; capture the aligned source again.")
        speakers.remove(row["speaker"])


def read_wav_bytes(raw: bytes) -> tuple[int, np.ndarray]:
    if len(raw) > 128 * 1024**2 or raw[:4] != b"RIFF" or raw[8:12] != b"WAVE":
        raise ValueError("Expected a bounded RIFF WAVE file (maximum 128 MiB).")
    offset, fmt, data = 12, None, None
    while offset + 8 <= len(raw):
        tag = raw[offset:offset + 4]
        size = struct.unpack_from("<I", raw, offset + 4)[0]
        if offset + 8 + size > len(raw):
            raise ValueError("Truncated WAV chunk.")
        chunk = raw[offset + 8:offset + 8 + size]
        if tag == b"fmt ":
            fmt = chunk
        elif tag == b"data":
            data = chunk
        offset += 8 + size + (size & 1)
    if fmt is None or data is None or len(fmt) < 16:
        raise ValueError("WAV has no format or audio payload.")
    code, channels, rate, _, align, bits = struct.unpack_from("<HHIIHH", fmt)
    if code == 65534:
        if len(fmt) < 40:
            raise ValueError("Truncated WAVEFORMATEXTENSIBLE.")
        code = struct.unpack_from("<H", fmt, 24)[0]
    if not 1 <= channels <= 64 or align != channels * bits // 8 or len(data) % align:
        raise ValueError("Invalid WAV channel/block layout.")
    if code == 3 and bits in (32, 64):
        values = np.frombuffer(data, dtype="<f4" if bits == 32 else "<f8").astype(np.float64)
    elif code == 1 and bits in (16, 32):
        values = np.frombuffer(data, dtype="<i2" if bits == 16 else "<i4").astype(np.float64)
        values /= 2 ** (bits - 1)
    elif code == 1 and bits == 24:
        b = np.frombuffer(data, dtype=np.uint8).reshape(-1, 3).astype(np.int32)
        v = b[:, 0] | (b[:, 1] << 8) | (b[:, 2] << 16)
        values = ((v ^ 0x800000) - 0x800000).astype(np.float64) / 8388608
    else:
        raise ValueError("Use PCM16/24/32 or IEEE float32/64 WAV.")
    values = values.reshape(-1, channels)
    if not len(values) or len(values) > 524288 or not np.isfinite(values).all():
        raise ValueError("IR must be finite, nonempty and at most 524288 frames.")
    return rate, values


def finite_number(value, name, low=None, high=None):
    if isinstance(value, bool) or not isinstance(value, (float, int)) or not np.isfinite(value):
        raise ValueError(f"{name} must be finite numeric data.")
    if (low is not None and value < low) or (high is not None and value > high):
        raise ValueError(f"{name} is outside its permitted range.")
    return float(value)


def integer(value, name, low=0, high=524288):
    finite_number(value, name, low, high)
    if int(value) != value:
        raise ValueError(f"{name} must be an integer.")
    return int(value)


@dataclass
class Dataset:
    sample_rate: int
    positions: list[dict]
    speakers: list[dict]
    inputs: list[dict]
    impulses: np.ndarray  # [position, speaker, sample], common clock
    arrivals: np.ndarray
    direct_ends: np.ndarray
    lengths: np.ndarray  # retained length per cell, before tensor padding
    sources: list[dict]
    timing_qualified: bool
    warnings: list[str]

    @property
    def train(self):
        return np.array([i for i, p in enumerate(self.positions) if p["split"] == "train"])

    @property
    def primary(self):
        ids = [s["id"] for s in self.speakers]
        return [ids.index(i["primary_speaker"]) for i in self.inputs]


def load_dataset(config: dict, base: Path, *, diagnostic=False) -> Dataset:
    if config.get("schema_version") != 1 or config.get("sample_rate") != 48000:
        raise ValueError("Measurement schema_version=1 and sample_rate=48000 are required.")
    groups = [config.get(k) for k in ("positions", "speakers", "inputs")]
    for name, group, maximum in zip(("positions", "speakers", "inputs"), groups, (32, 24, 24)):
        if not isinstance(group, list) or not 1 <= len(group) <= maximum:
            raise ValueError(f"{name}: invalid count (maximum {maximum}).")
        ids = [v.get("id") for v in group]
        if any(not isinstance(i, str) or not i or len(i) > 80 for i in ids) or len(set(ids)) != len(ids):
            raise ValueError(f"{name}: unique nonempty IDs are required.")
    positions, speakers, inputs = groups
    for p in positions:
        if p.get("split") not in ("train", "validation", "holdout"):
            raise ValueError("Every position needs an explicit train/validation/holdout split.")
        finite_number(p.get("weight", 1), "position weight", 0.001, 100)
    if not any(p["split"] == "train" for p in positions):
        raise ValueError("At least one training position is required.")
    speaker_ids = [s["id"] for s in speakers]
    aliases = {s['id']: s['shared_response_of'] for s in speakers if 'shared_response_of' in s}
    if aliases and config.get('settings', {}).get('design_domain') != 'source':
        raise ValueError('Shared response aliases are source-only, never independent physical actuators.')
    for name, owner in aliases.items():
        if not isinstance(owner, str) or owner not in speaker_ids or owner == name or owner in aliases:
            raise ValueError('Shared response alias must reference one non-aliased source direction.')
    for s in speakers:
        low = finite_number(s.get("low_hz"), "speaker low_hz", 0, 20000)
        finite_number(s.get("high_hz"), "speaker high_hz", low + 1, 24000)
    for i in inputs:
        if i.get("primary_speaker") not in speaker_ids:
            raise ValueError("Every input needs an existing primary speaker.")
    if len({i["primary_speaker"] for i in inputs}) != len(inputs):
        raise ValueError("Distinct input primary speakers are required; aliases must be resolved explicitly.")
    digital_reference = config.get("timing_reference") == SOURCE_VIRTUAL_TIMING
    if not digital_reference and ("source_virtual_reference" in config
            or any("source_virtual_reference" in row for row in config.get("measurements", []))):
        raise ValueError("The source-only digital model cannot be relabeled as a shared physical capture clock.")
    virtual_reference = config.get("timing_reference") == "paired_virtual_alignment" or digital_reference
    if virtual_reference and config.get("settings", {}).get("design_domain") != "source":
        raise ValueError("Paired virtual alignment is source-only, never a physical capture clock.")
    if digital_reference:
        validate_source_virtual_reference(config)
    qualified = config.get("timing_reference") == "shared_clock" or virtual_reference
    if not qualified and not diagnostic:
        raise ValueError("Unqualified timing: use diagnostic mode only, or supply shared-clock measurements.")
    warnings = [] if qualified else ["Unqualified timing: results cannot be accepted for physical installation."]
    if virtual_reference:
        warnings.append("Digital BRIR head-centre reference: common BRIR guard and exact per-direction ORIR padding. Physical capture clock/propagation/SPL are not qualified."
                        if digital_reference else "Paired virtual alignment: BRIR L/R and ORIR use the same per-direction shift. Original physical propagation times are not qualified.")
    if len(positions) == 1:
        warnings.append("Single receiver position; multipoint robustness is untested.")
    if not any(p["split"] == "holdout" for p in positions):
        warnings.append("No measured holdout positions; spatial generalization is untested.")
    pids = [p["id"] for p in positions]
    cells, sources, cached, crops, capture_owners = {}, [], {}, {}, {}
    for m in config.get("measurements", []):
        if m.get("position") not in pids or m.get("speaker") not in speaker_ids:
            raise ValueError("Measurement references an unknown position/speaker.")
        key = (pids.index(m["position"]), speaker_ids.index(m["speaker"]))
        if key in cells:
            raise ValueError("Duplicate measurement cell; repeat captures require explicit selection.")
        path = (base / m["path"]).resolve()
        if path not in cached:
            if path.stat().st_size > 128 * 1024**2:
                raise ValueError("Measurement file exceeds 128 MiB.")
            raw = path.read_bytes()
            sr, wav = read_wav_bytes(raw)
            if sr != 48000:
                raise ValueError("Measurement rate differs from 48 kHz; no implicit resampling.")
            cached[path] = (wav, hashlib.sha256(raw).hexdigest())
        wav, sha = cached[path]
        if m.get("sha256") is not None and m["sha256"].lower() != sha:
            raise ValueError("Measurement SHA256 mismatch.")
        ch = integer(m.get("channel", 0), "zero-based WAV channel", 0, wav.shape[1] - 1)
        crop = integer(m.get("crop_start_sample", 0), "crop_start_sample", 0, len(wav) - 1)
        signal = wav[crop:, ch].copy()
        if digital_reference:
            cert = config["source_virtual_reference"]
            direction = next(row for row in cert["directions"] if row["speaker"] == m["speaker"])
            padding = integer(m.get("common_padding_samples"), "digital snapshot padding", 0, len(signal)-1)
            shift = integer(cert["common_guard_samples"] + direction["orir_relative_shift_samples"], "digital ORIR shift", 0, len(signal)-1)
            prefix = padding + shift
            if (crop != 0 or ch != 0 or wav.shape[1] != 1 or prefix >= len(signal)
                    or np.any(signal[:prefix])
                    or hashlib.sha256(np.asarray(signal[prefix:], dtype='<f4').tobytes()).hexdigest() != direction["orir_sha256"]
                    or m.get("arrival_sample") != direction["head_centre_sample"] + cert["common_guard_samples"] + padding):
                raise ValueError("Digital source snapshot does not replay its exact ORIR samples/transform.")
        capture = (sha, ch, crop)
        if capture in capture_owners and capture_owners[capture] != key[0]:
            raise ValueError("Reused capture across position IDs; this is not independent multipoint data.")
        capture_owners[capture] = key[0]
        arrival = finite_number(m.get("arrival_sample"), "arrival_sample", 32, len(signal) - 2)
        end = integer(m.get("direct_end_sample"), "direct_end_sample", int(np.ceil(arrival)) + 1, len(signal))
        if not np.any(signal):
            raise ValueError("Silent measurement cell.")
        if qualified and m.get("arrival_kind") != "verified_direct":
            raise ValueError("Qualified data requires arrival_kind=verified_direct for every cell.")
        crops.setdefault(key[0], set()).add(crop)
        cells[key] = (signal, arrival, end)
        sources.append({"position": m["position"], "speaker": m["speaker"], "path": str(path),
                        "sha256": sha, "channel": ch, "crop_start_sample": crop,
                        "arrival_sample": arrival, "direct_end_sample": end, "retained_frames": len(signal),
                        "arrival_kind": m.get("arrival_kind", "unqualified"), "reference_kind": config.get("timing_reference", "unqualified")})
    if qualified and any(len(v) != 1 for v in crops.values()):
        raise ValueError("Independent speaker crops destroy a shared clock; retain one origin per position.")
    P, N = len(positions), len(speakers)
    if len(cells) != P * N:
        raise ValueError("Incomplete position x speaker tensor; missing cells cannot be treated as zeros.")
    length = max(len(v[0]) for v in cells.values())
    if P * N * length > 40_000_000:
        raise ValueError("Measurement tensor exceeds the offline 40M-sample budget.")
    h = np.zeros((P, N, length), dtype=np.float64)
    arrivals = np.zeros((P, N)); ends = np.zeros((P, N), dtype=int)
    lengths = np.zeros((P, N), dtype=int)
    for (p, i), (v, a, e) in cells.items():
        h[p, i, :len(v)] = v; arrivals[p, i] = a; ends[p, i] = e; lengths[p, i] = len(v)
    # Physical plants must remain independent. Source-only virtual BRIR bases
    # can share an explicitly declared, exactly verified omni response. They
    # remain distinct binaural directions, not new measured speaker authority.
    seen = {}
    for i, name in enumerate(speaker_ids):
        digest = hashlib.sha256(h[:, i].tobytes()).hexdigest()
        if name in aliases:
            owner = speaker_ids.index(aliases[name])
            if not (np.array_equal(h[:, i], h[:, owner])
                    and np.array_equal(arrivals[:, i], arrivals[:, owner])
                    and np.array_equal(ends[:, i], ends[:, owner])
                    and np.array_equal(lengths[:, i], lengths[:, owner])):
                raise ValueError('Shared response alias differs in samples, support or direct-arrival window.')
            warnings.append(f'{name} shares the ORIR of {aliases[name]}; distinct virtual BRIR, not an independent measured actuator.')
            continue
        if digest in seen:
            raise ValueError(f"Duplicate speaker responses: {seen[digest]} and {name}; resolve aliases first.")
        seen[digest] = name
    position_hashes = [hashlib.sha256(h[p].tobytes()).hexdigest() for p in range(P)]
    if len(set(position_hashes)) != len(position_hashes):
        raise ValueError("Duplicate position tensors cannot qualify as independent measured locations.")
    return Dataset(48000, positions, speakers, inputs, h, arrivals, ends, lengths, sources, qualified, warnings)


def load_config(path: Path):
    if path.stat().st_size > 2 * 1024**2:
        raise ValueError("Configuration exceeds 2 MiB.")
    config = json.loads(path.read_text(encoding="utf-8-sig"))
    if not isinstance(config, dict):
        raise ValueError("Expected a JSON configuration object.")
    return config
