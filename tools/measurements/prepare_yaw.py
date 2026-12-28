"""Extract measured BRIRs from a set of in-place head turns. Python 3.8+."""
import argparse
import hashlib
import json
import math
import struct
import sys
from array import array
from contextlib import ExitStack
from dataclasses import dataclass
from decimal import Decimal
from pathlib import Path


EARS = ("leftEar", "rightEar")
FRONT = ("FL", "FR")
SPEAKERS = set("FL FR FC SL SR BL BR FWL FWR TFL TFR TML TMR TBL TBR "
               "HFL HFC HFR HSL HSR TC BC".split())
SUBS = {"LFE", "SUB1", "SUB2", "SUB3", "SUB4"}
RATE = 48000
FLOAT_GUID = bytes.fromhex("0300000000001000800000aa00389b71")


def check(ok, message):
    if not ok:
        raise ValueError(message)


def unique_object(items):
    obj = dict(items)
    check(len(obj) == len(items), "duplicate JSON key")
    return obj


def number(obj, key, low=-math.inf, high=math.inf, integer=False):
    v = obj[key]
    valid = type(v) is int or (not integer and type(v) is float)
    check(valid and math.isfinite(v) and low <= v <= high, "invalid " + key)
    return v


def yaw_difference(a, b):
    # Compare the exported decimal degrees at the inclusive 1° and 2° limits.
    return Decimal(str(a)) - Decimal(str(b))


def geometry(row, room=False):
    keys = (("roomAzimuthDegrees", "roomElevationDegrees", "roomDistanceMetres")
            if room else ("azimuthDegrees", "elevationDegrees", "distanceMetres"))
    return (number(row, keys[0], -180, 180), number(row, keys[1], -90, 90),
            number(row, keys[2], .1, 20))


def same_geometry(a, b):
    return (abs(math.remainder(a[0] - b[0], 360)) <= .001
            and abs(a[1] - b[1]) <= .001 and abs(a[2] - b[2]) <= .001)


def consistent_ray(room, ray, pose):
    """Reconstruct the room direction from the measured head-relative ray."""
    def unit(angles):
        az, el = map(math.radians, angles[:2])
        return math.cos(az)*math.cos(el), math.sin(az)*math.cos(el), math.sin(el)

    def rotate(a, b, degrees):
        angle = math.radians(degrees)
        c, s = math.cos(angle), math.sin(angle)
        return c*a - s*b, s*a + c*b

    # World axes are front, left, up. Position fields use right, up, front.
    origin = (pose["zCm"]*.01, -pose["xCm"]*.01, pose["yCm"]*.01)
    relative = tuple(v*room[2] - t for v, t in zip(unit(room), origin))
    length = math.hypot(*relative)
    if abs(length - ray[2]) > .001:
        return False
    x, y, z = unit(ray)
    y, z = rotate(y, z, pose["rollDegrees"])
    x, z = rotate(x, z, pose["pitchDegrees"])
    x, y = rotate(x, y, pose["yawDegrees"])
    # Chord distance also works at the poles and across the azimuth seam.
    return math.dist((x, y, z), tuple(v/length for v in relative)) <= math.radians(.001)


def channel_table(doc, count, pose):
    rows = doc["channels"]
    check(type(rows) is list and len(rows) == count, "incomplete channel table")
    indices, mics, speakers, rays = {}, {}, {}, {}
    for row in rows:
        role, ear = row["directionId"], row["receiver"]
        check(role in SPEAKERS | SUBS and row["sourceRoleId"] == role, "invalid speaker role")
        check(row["isLfe"] is (role in SUBS), "inconsistent subwoofer role")
        check(ear in EARS and (role, ear) not in indices, "missing or repeated ear")
        channel = number(row, "wavChannel", 1, count, True) - 1
        check(channel not in indices.values(), "repeated WAV channel")
        indices[role, ear] = channel
        mic = number(row, "physicalMicrophoneInput", 1, 256, True)
        check(number(row, "physicalMicChannel", 0, 255, True) == mic - 1
              and mics.setdefault(ear, mic) == mic, "inconsistent microphone input")
        output = number(row, "physicalOutput", 1, 128, True)
        trim = number(row, "measurementTrimDb")
        ray = geometry(row)
        room = ray if role in SUBS else geometry(row, room=True)
        if role not in SUBS:
            check(consistent_ray(room, ray, pose), "head pose and speaker ray disagree for " + role)
        expected = speakers.setdefault(role, (output, trim, room))
        check(expected[:2] == (output, trim) and same_geometry(expected[2], room)
              and same_geometry(rays.setdefault(role, ray), ray), "ear mismatch for " + role)
    check(len(speakers) * 2 == count and len(set(mics.values())) == 2,
          "each speaker needs two distinct ear inputs")
    check(len({s[0] for s in speakers.values()}) == len(speakers), "repeated physical output")
    check(number(doc, "subwooferCount", 0, 32, True) == len(speakers.keys() & SUBS),
          "subwoofer count mismatch")
    return indices, mics, speakers


@dataclass
class Capture:
    wav: Path
    yaw: float
    target: float
    samples: int
    origin: int
    reference: str
    setup: tuple
    speakers: dict
    indices: dict


def read_capture(folder):
    folder = folder.resolve(strict=True)
    manifest = folder / "layout-response.json"
    check(manifest.is_file() and not manifest.is_symlink() and manifest.stat().st_size <= 1048576,
          "expected a local layout-response.json up to 1 MiB")
    doc = json.loads(manifest.read_text(encoding="utf-8-sig"), object_pairs_hook=unique_object)
    check(doc["format"] == "SPARC-layout-response-v1" and doc["purpose"] == "room-response"
          and doc["transport"] == "Direct mapped interface PCM playback"
          and "virtualAudition" not in doc, "expected a direct speaker measurement")
    name = doc["wavFile"]
    check(isinstance(name, str) and name.lower().endswith(".wav")
          and not any(c in name for c in "/\\:"), "expected a local WAV filename")
    wav = folder / name
    check(wav.is_file() and not wav.is_symlink(), "missing local WAV")
    check(doc["sampleFormat"] == "float32" and doc["sampleRate"] == RATE,
          "expected 48 kHz float32")
    count = number(doc, "wavChannels", 4, 64, True)
    samples = number(doc, "wavSamples", 256, 192000, True)
    origin = number(doc, "commonReferenceOriginSample", 0, samples-1, True)
    check(number(doc, "responseSamples", integer=True) == samples
          and number(doc, "responsePreSamples", integer=True) == origin, "inconsistent timing")
    pose = doc["measurementPose"]
    for key, limit in (("targetXCm", 0), ("targetZCm", 0), ("xCm", 3), ("zCm", 3),
                       ("yCm", 4), ("pitchDegrees", 5), ("rollDegrees", 5)):
        number(pose, key, -limit, limit)
    yaw = number(pose, "yawDegrees", -180, 180)
    target = number(pose, "targetYawDegrees", -180, 180)
    check(abs(yaw_difference(yaw, target)) <= 2, "yaw outside target tolerance or crossed +/-180")
    check(pose["source"] in ("OpenTrack", "webcam") and isinstance(doc["layoutId"], str)
          and doc["layoutId"], "missing tracker or layout")
    indices, mics, speakers = channel_table(doc, count, pose)
    reference = doc["timingReferenceDirection"]
    check(reference in speakers.keys() & SPEAKERS, "invalid timing reference")
    sweep = tuple(number(doc, key) for key in ("sweepLevelDb", "sweepDurationSeconds",
                  "sweepStartHz", "sweepEndHz", "lfeSweepStartHz", "lfeSweepEndHz"))
    # Compare the export labels locally. They may include private profile names.
    calibration = doc.get("microphoneFR", "")
    if "microphoneFR" in doc:
        check(isinstance(calibration, str) and calibration.strip(), "invalid microphone calibration label")
    setup = (doc["layoutId"], pose["source"], mics, samples, origin, reference, sweep, calibration)
    return Capture(wav, yaw, target, samples, origin, reference, setup, speakers, indices)


def read_samples(capture):
    """Accept tagged IEEE float and WAVEFORMATEXTENSIBLE with metadata chunks."""
    channels = len(capture.indices)
    size = capture.samples * channels * 4
    check(capture.wav.stat().st_size <= size + 1048576, "excess WAV metadata")
    blob = memoryview(capture.wav.read_bytes())
    check(len(blob) >= 12 and struct.unpack_from("<4sI4s", blob) == (b"RIFF", len(blob)-8, b"WAVE"),
          "invalid RIFF length or type")
    chunks = {}
    pos = 12
    while pos < len(blob):
        tag, length = struct.unpack_from("<4sI", blob, pos)
        pos += 8
        end = pos + length
        check(end + length % 2 <= len(blob), "truncated WAV chunk")
        if tag in (b"fmt ", b"data"):
            check(tag not in chunks, "duplicate WAV chunk")
            chunks[tag] = blob[pos:end]
        pos = end + length % 2
    fmt, data = chunks[b"fmt "], chunks[b"data"]
    code, count, rate, byte_rate, stride, bits = struct.unpack_from("<HHIIHH", fmt)
    check((count, rate, byte_rate, stride, bits, len(data)) ==
          (channels, RATE, RATE*channels*4, channels*4, 32, size), "WAV/manifest mismatch")
    if code == 0xfffe:
        extension, valid, mask, guid = struct.unpack("<HHI16s", fmt[16:])
        check(extension == 22 and valid == 32 and guid == FLOAT_GUID
              and (not mask or bin(mask).count("1") == channels), "invalid extensible WAV")
    else:
        check(code == 3 and (len(fmt) == 16 or fmt[16:] == b"\0\0"), "expected IEEE float WAV")
    samples = data.cast("f") if sys.byteorder == "little" else (x for x, in struct.iter_unpack("<f", data))
    check(all(map(math.isfinite, samples)), "nonfinite WAV sample")
    return data


def extract(data, indices, roles, frames):
    # Move bytes without re-quantising, even for signed zero or over-range float.
    source = data.cast("I")
    stride = len(indices)
    order = [indices[role, ear] for role in roles for ear in EARS]
    n = len(order)
    samples = array("I", [0]) * (frames * n)
    dest = memoryview(samples)
    for i, channel in enumerate(order):
        dest[i::n] = source[channel:frames*stride:stride]
    fmt = struct.pack("<HHIIHHHHI16s", 0xfffe, n, RATE, RATE*n*4, n*4, 32, 22, 32, 0, FLOAT_GUID)
    size = frames*n*4
    return (struct.pack("<4sI4s4sI", b"RIFF", 72+size, b"WAVE", b"fmt ", len(fmt)) + fmt
            + struct.pack("<4sII4sI", b"fact", 4, frames, b"data", size) + samples.tobytes())


def prepare(folders, output, scene, frames):
    check(2 <= len(folders) <= 13, "supply 2 to 13 measurements")
    check(1 <= len(scene) <= 16 and len(set(scene)) == len(scene) and set(scene) <= SPEAKERS,
          "choose 1 to 16 distinct speaker roles")
    poses = sorted(map(read_capture, folders), key=lambda p: p.yaw)
    check(any(p.target == 0 for p in poses), "a target of zero degrees is required")
    for a, b in zip(poses, poses[1:] + poses[:1]):
        wrap = 360 if b is poses[0] else 0
        check(yaw_difference(b.yaw, a.yaw) + wrap >= 1 and yaw_difference(b.target, a.target) + wrap >= 1,
              "duplicate, too close or out-of-order yaw angles")
    front = next(p for p in poses if p.target == 0)
    check(set(FRONT).union(scene) <= front.speakers.keys(), "requested speaker not measured")
    if frames is None:
        frames = front.samples
    check(front.origin < frames <= min(front.samples, 65536),
          "choose --frames after the reference origin, up to 65536 and within the recording")
    for pose in poses:
        check(pose.setup == front.setup and pose.speakers.keys() == front.speakers.keys(),
              "layout, timing, sweep settings, tracker or microphones changed")
        for role, values in front.speakers.items():
            other = pose.speakers[role]
            check(other[:2] == values[:2] and same_geometry(other[2], values[2]),
                  "output, trim or room position changed for " + role)
    index = dict(format="SPARC-measured-yaw-v1", sampleRate=RATE,
                 originalSamples=front.samples, wavSamples=frames,
                 commonReferenceOriginSample=front.origin, timingReferenceDirection=front.reference,
                 frontChannels=["FLL", "FLR", "FRL", "FRR"], sceneRoles=scene, receiverOrder=EARS,
                 neutralIndex=poses.index(front), poses=[])
    seen, extracted = set(), set()
    with ExitStack() as rollback:
        output.mkdir()
        rollback.callback(output.rmdir)

        def write(name, content):
            path = output / name
            with path.open("xb") as stream:
                rollback.callback(path.unlink)
                stream.write(content)

        for i, pose in enumerate(poses):
            data = read_samples(pose)
            digest = hashlib.sha256(data).digest()
            check(digest not in seen, "duplicate WAV samples")
            seen.add(digest)
            pair, field = f"pose-{i:02}-front.wav", f"pose-{i:02}-scene.wav"
            front_wav = extract(data, pose.indices, FRONT, frames)
            field_wav = extract(data, pose.indices, scene, frames)
            # Input order and unused channels can differ even for identical exports.
            key = (hashlib.sha256(front_wav).digest(), hashlib.sha256(field_wav).digest())
            check(key not in extracted, "duplicate selected BRIR samples")
            extracted.add(key)
            write(pair, front_wav)
            write(field, field_wav)
            index["poses"].append(dict(yawDegrees=pose.yaw, targetYawDegrees=pose.target,
                                       frontBrir=pair, sceneBrir=field))
        write("yaw-index.json", (json.dumps(index, indent=2) + "\n").encode("utf-8"))
        rollback.pop_all()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folders", nargs="+", type=Path, help="individual SPARC response folders")
    parser.add_argument("-o", "--output", required=True, type=Path, help="new output directory")
    parser.add_argument("--scene", default="FL,FR", help="comma-separated speaker IDs in input order")
    parser.add_argument("--frames", type=int, help="explicitly keep only the first N samples")
    args = parser.parse_args()
    try:
        prepare(args.folders, args.output, args.scene.split(","), args.frames)
    except (OSError, ValueError, TypeError, OverflowError, KeyError, struct.error, RecursionError) as err:
        sys.exit(f"Cannot prepare yaw measurements: {err}")
    print(args.output / "yaw-index.json")
