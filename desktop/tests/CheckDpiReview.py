# SPDX-License-Identifier: AGPL-3.0-only
"""Check the processor's --ux-lab-review DIR --dpi-review manifest."""
from collections import Counter
from itertools import combinations
import json
from pathlib import Path
import sys


def intersects(a, b):
    return all(max(a[pos], b[pos]) < min(a[pos] + a[size], b[pos] + b[size])
               for pos, size in (("visibleX", "visibleWidth"), ("visibleY", "visibleHeight")))


def check(data):
    sizes = [(840, 400, 1.5), (853, 480, 1.5), (1280, 720, 1.5),
             (860, 620, 1), (1920, 1080, 1)]
    routes = set(data["requiredRoutes"])
    expected = Counter((route, *size) for route in routes for size in sizes)
    frames = data["frames"]
    actual = Counter((f["route"], f["logicalWidth"], f["logicalHeight"], f["rasterScale"])
                     for f in frames)
    if len(routes) != 16 or expected != actual or not data["captureSucceeded"]:
        raise ValueError("Missing or failed DPI captures")
    errors = []
    checked = scrolled = 0
    for frame in frames:
        location = (frame["route"], frame["logicalWidth"])
        if frame["controlAuditTruncated"] or not frame["success"]:
            errors.append((location, "incomplete capture"))
        controls = [c for c in frame["visibleControls"]
                    if c["kind"] in {"button", "comboBox", "textEditor"}]
        if not controls:
            errors.append((location, "no interactive controls"))
        checked += len(controls)
        for c in frame["visibleControls"]:
            if not c["partiallyClipped"]:
                continue
            if c["id"] == "workbench.bodyViewport":
                errors.append((location, "viewport outside workbench"))
            if c in controls:
                if not c["scrollReachable"]:
                    errors.append((location, "clipped", c["id"], c["caption"]))
                else:
                    scrolled += 1
        for a, b in combinations(controls, 2):
            if intersects(a, b):
                errors.append((location, "overlap", a["id"], b["id"]))
    print(f"frames={len(frames)} controls={checked} scrollable={scrolled} errors={len(errors)}")
    if errors:
        raise ValueError(errors)


if __name__ == "__main__":
    check(json.loads(Path(sys.argv[1]).read_text(encoding="utf-8-sig")))
