"""Synthetic exported measurements, optionally checked through sparc_listen."""
import json
import math
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


TOOL = Path(__file__).resolve().parents[1] / "tools" / "measurements" / "prepare_yaw.py"
ROLES = ("FL", "FR", "FC", "SL", "SR", "SUB1")
SCENE = ",".join(ROLES[:5])
PLAYER = None


def wave(channels, data, extended=False):
    def chunk(tag, value):
        return tag + struct.pack("<I", len(value)) + value + bytes(len(value) % 2)
    fmt = struct.pack("<HHIIHH", 65534 if extended else 3, channels, 48000,
                      48000*channels*4, channels*4, 32)
    if extended:
        fmt += struct.pack("<HHI", 22, 32, 0) + bytes.fromhex("0300000000001000800000aa00389b71")
    body = b"WAVE" + chunk(b"JUNK", b"pad") + chunk(b"fmt ", fmt) + chunk(b"data", data)
    return b"RIFF" + struct.pack("<I", len(body)) + body


def amplitudes(target):
    return [(80+target+i)/64 for i in range(12)]


def fixture(folder, target, frames=256, *, samples_from=None, sub_delta=0, yaw=None):
    # Intentionally permute physical outputs, WAV indices, ears and table rows.
    if yaw is None:
        yaw = target + .25
    rows = []
    order = [7, 3, 9, 4, 11, 1, 6, 2, 8, 5, 0, 10]
    if target == 0:
        order.reverse()
    for wav_channel, slot in enumerate(order, 1):
        role, ear = divmod(slot, 2)
        az = (30, -30, 0, 110, -110, 0)[role]
        row = dict(directionId=ROLES[role], sourceRoleId=ROLES[role], isLfe=role == 5,
                   receiver=("leftEar", "rightEar")[ear], wavChannel=wav_channel,
                   physicalMicrophoneInput=3-ear, physicalMicChannel=2-ear,
                   physicalOutput=2*role+1, measurementTrimDb=-1.5, distanceMetres=1,
                   elevationDegrees=0, azimuthDegrees=az-yaw if role < 5 else 0)
        if role < 5:
            row.update(roomAzimuthDegrees=az, roomElevationDegrees=0, roomDistanceMetres=1)
        rows.append(row)
    pose = dict(targetXCm=0, targetZCm=0, xCm=0, yCm=0, zCm=0, pitchDegrees=0, rollDegrees=0,
                source="OpenTrack", yawDegrees=yaw, targetYawDegrees=target)
    doc = dict(format="SPARC-layout-response-v1", purpose="room-response",
               transport="Direct mapped interface PCM playback", layoutId="test",
               sampleRate=48000, sampleFormat="float32", wavSamples=frames, wavChannels=12,
               wavFile="BRIR_test.wav", measurementPose=pose, channels=rows[::-1], subwooferCount=1,
               timingReferenceDirection="FL", sweepLevelDb=-20, responseSamples=frames,
               sweepDurationSeconds=2, sweepStartHz=20, sweepEndHz=20000,
               lfeSweepStartHz=15, lfeSweepEndHz=180,
               responsePreSamples=32, commonReferenceOriginSample=32)
    folder.mkdir(exist_ok=True)
    (folder/"layout-response.json").write_text(json.dumps(doc), encoding="utf-8-sig")
    values = amplitudes(target if samples_from is None else samples_from)
    values[-1] += sub_delta
    first = struct.pack("<12f", *(values[i] for i in order))
    data = first + bytes(48*(frames-2)) + struct.pack("<12f", *([-0.] * 12))
    (folder/doc["wavFile"]).write_bytes(wave(12, data, extended=target == 0))
    return doc


class YawTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.folders = [self.root/name for name in ("left", "right", "centre")]
        for folder, angle in zip(self.folders, (20, -20, 0)):
            fixture(folder, angle)
        self.out = self.root/"prepared"

    def cli(self, *extra, fail=False):
        result = subprocess.run([sys.executable, "-B", TOOL, "-o", self.out, *self.folders, *extra],
                                capture_output=True)
        if fail:
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(b"Cannot prepare yaw measurements", result.stderr)
        else:
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_exact_order_and_protection(self):
        originals = {f: f.read_bytes() for folder in self.folders for f in folder.iterdir()}
        self.cli("--scene", SCENE)
        index = json.loads((self.out/"yaw-index.json").read_bytes())
        self.assertEqual(index["neutralIndex"], 1)
        self.assertEqual(index["sceneRoles"], list(ROLES[:5]))
        self.assertEqual(index["frontChannels"], ["FLL", "FLR", "FRL", "FRR"])
        self.assertEqual([p["yawDegrees"] for p in index["poses"]], [-19.75, .25, 20.25])
        for p in index["poses"]:
            for key, count in (("frontBrir", 4), ("sceneBrir", 10)):
                blob = (self.out/p[key]).read_bytes()
                data = struct.pack("<%df" % count, *amplitudes(p["targetYawDegrees"])[:count])
                self.assertEqual(blob[80:], data + bytes(254*4*count) + struct.pack("<f", -0.)*count)
        prepared = {f: f.read_bytes() for f in self.out.iterdir()}
        self.cli(fail=True)
        for path, data in {**originals, **prepared}.items():
            self.assertEqual(path.read_bytes(), data)

    def test_calibration_names_stay_local(self):
        for folder in self.folders:
            path = folder/"layout-response.json"
            doc = json.loads(path.read_bytes())
            doc["microphoneFR"] = "private-mic (responseToSubtract)"
            path.write_text(json.dumps(doc), encoding="utf-8")
        doc["microphoneFR"] = "private-mic (correctionToAdd)"
        path.write_text(json.dumps(doc), encoding="utf-8")
        self.cli(fail=True)
        doc["microphoneFR"] = "private-mic (responseToSubtract)"
        path.write_text(json.dumps(doc), encoding="utf-8")
        self.cli()
        self.assertNotIn("private-mic", (self.out/"yaw-index.json").read_text(encoding="utf-8"))

    def test_reject_incompatible_exports(self):
        folder = self.folders[0]
        for key, value in (("yawDegrees", 0), ("xCm", 3.1), ("targetZCm", 1), ("source", "webcam"),
                           ("sourceRoleId", "FR"), ("physicalOutput", 9), ("measurementTrimDb", 1),
                           ("roomAzimuthDegrees", 31), ("physicalMicrophoneInput", 9),
                           ("wavChannel", True), ("isLfe", True), ("wavFile", "../test.wav"),
                           ("sweepLevelDb", -10), ("sweepEndHz", 14000), ("sweepDurationSeconds", 4),
                           ("commonReferenceOriginSample", 20), ("microphoneFR", "mic (responseToSubtract)"),
                           ("microphoneFR", None), ("microphoneFR", "  "),
                           ("timingReferenceDirection", "FR"), ("virtualAudition", True)):
            with self.subTest(key=key):
                doc = fixture(folder, 20)
                if key in doc["measurementPose"]:
                    doc["measurementPose"][key] = value
                elif any(key in row for row in doc["channels"]):
                    for row in doc["channels"]:
                        if row["directionId"] == "FL":
                            row[key] = value
                else:
                    doc[key] = value
                (folder/"layout-response.json").write_text(json.dumps(doc), encoding="utf-8")
                self.cli(fail=True)
                self.assertFalse(self.out.exists())
        for target in (0, -20):
            fixture(folder, target)
            self.cli(fail=True)
        fixture(folder, 20)
        self.cli("--scene", "FL,FL", fail=True)
        self.cli("--scene", "SUB1", fail=True)
        self.cli("--scene", "TFL", fail=True)
        fixture(self.folders[2], 10)
        self.cli(fail=True)

    def test_decimal_yaw_limits(self):
        fixture(self.folders[2], 0, yaw=.4)
        for target, yaw, fail in ((1, 1.4, False), (1, 1.39999, True),
                                  (2.4, 4.4, False), (2.4, 4.40001, True)):
            with self.subTest(target=target, yaw=yaw):
                self.out = self.root / str(yaw)
                fixture(self.folders[0], target, yaw=yaw)
                self.cli(fail=fail)
                self.assertEqual(self.out.exists(), not fail)

    def test_relabelled_yaw(self):
        folder = self.folders[0]
        doc = fixture(folder, 20)
        doc["measurementPose"].update(yawDegrees=-40, targetYawDegrees=-40)
        (folder/"layout-response.json").write_text(json.dumps(doc), encoding="utf-8")
        self.cli(fail=True)
        self.assertFalse(self.out.exists())

    def test_translated_and_tilted_head(self):
        folder = self.folders[0]
        doc = fixture(folder, 20)
        pose = doc["measurementPose"]
        pose.update(xCm=1, yCm=3, zCm=-2, pitchDegrees=-4, rollDegrees=2)
        # Project the world vector onto the measured listener's basis.
        yaw, pitch, roll = map(math.radians, (pose["yawDegrees"], -4, 2))
        cy, cp, cr = map(math.cos, (yaw, pitch, roll))
        sy, sp, sr = map(math.sin, (yaw, pitch, roll))
        axes = ((cy*cp, sy*cp, sp),
                (-sy*cr - cy*sp*sr, cy*cr - sy*sp*sr, cp*sr),
                (sy*sr - cy*sp*cr, -cy*sr - sy*sp*cr, cp*cr))
        for row in doc["channels"]:
            if row["isLfe"]:
                continue
            az = math.radians(row["roomAzimuthDegrees"])
            relative = (math.cos(az)+.02, math.sin(az)+.01, -.03)
            x, y, z = (sum(a*b for a, b in zip(axis, relative)) for axis in axes)
            row.update(azimuthDegrees=math.degrees(math.atan2(y, x)),
                       elevationDegrees=math.degrees(math.atan2(z, math.hypot(x, y))),
                       distanceMetres=math.hypot(x, y, z))
        (folder/"layout-response.json").write_text(json.dumps(doc), encoding="utf-8")
        self.cli("--scene", SCENE)

    def test_repeated_selected_samples(self):
        # The neutral fixture uses a different order. The right fixture uses
        # the same order, but this duplicate changes just a discarded SUB tap.
        for original, delta in ((0, 0), (-20, .125)):
            with self.subTest(original=original):
                fixture(self.folders[0], 20, samples_from=original, sub_delta=delta)
                self.cli("--scene", SCENE, fail=True)
                self.assertFalse(self.out.exists())

    def test_bad_last_wave_rolls_back(self):
        wav = self.folders[0]/"BRIR_test.wav"
        original = wav.read_bytes()
        for bad in (original[:-1], original[:-4] + struct.pack("<f", float("nan")),
                    original[:-4] + struct.pack("<f", float("-inf")),
                    (self.folders[1]/wav.name).read_bytes()):
            wav.write_bytes(bad)
            self.cli(fail=True)
            self.assertFalse(self.out.exists())
            self.assertEqual(wav.read_bytes(), bad)

    def test_explicit_length(self):
        for folder, angle in zip(self.folders, (20, -20, 0)):
            fixture(folder, angle, 65537)
        self.cli(fail=True)
        self.cli("--frames", "32", fail=True)
        self.cli("--frames", "65536")
        index = json.loads((self.out/"yaw-index.json").read_bytes())
        self.assertEqual((index["originalSamples"], index["wavSamples"]), (65537, 65536))
        self.assertEqual((self.out/index["poses"][0]["frontBrir"]).stat().st_size, 80+65536*16)

    def test_player(self):
        if not PLAYER:
            self.skipTest("pass the path to sparc_listen to exercise WAV playback paths")
        self.cli("--scene", SCENE)
        (self.out/"identity.wav").write_bytes(wave(4, struct.pack("<4f", 1, 0, 0, 1)))
        for channels, selected, args in ((2, 1, ["original", "--headphones", "pose-01-front.wav"]),
                                        (5, 3, ["binaural-xtc", "--scene", "pose-01-scene.wav",
                                                "--xtc", "identity.wav"])):
            source = [float(i == selected) for i in range(channels)]
            (self.out/"click.wav").write_bytes(wave(channels, struct.pack("<%df" % channels, *source)))
            name = f"output-{channels}.wav"
            subprocess.run([PLAYER, "click.wav", name, *args], cwd=self.out, check=True)
            pair = struct.unpack_from("<ff", (self.out/name).read_bytes(), 80)
            for ear in (0, 1):
                self.assertAlmostEqual(pair[ear], amplitudes(0)[selected*2+ear], places=6)


if __name__ == "__main__":
    if len(sys.argv) == 2 and not sys.argv[1].startswith("-"):
        PLAYER = Path(sys.argv.pop()).resolve(strict=True)
    unittest.main()
