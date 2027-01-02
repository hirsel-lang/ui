"""Emit the same shader source for shipped and instrumented host builds."""

import json
from pathlib import Path
import sys

shaders, stage = map(Path, sys.argv[1:])
programs = (
    ("opaque", "vs_opaque", "fs_opaque"),
    ("scene", "vs_scene", "fs_scene"),
    ("frames", "vs_scene", "fs_frames"),
    ("post", "vs_main", "fs_main"),
)
sources = {}
for name, vertex, fragment in programs:
    path = shaders / f"{name}.metal.json"
    product = json.loads(path.read_bytes())
    for kind, entry in (("vertex", vertex), ("fragment", fragment)):
        shader = product[kind]
        if product["product"] != "metal" or shader["entry"] != entry:
            raise SystemExit(f"{path}: expected Metal {kind} {entry}")
        source = shader["source"]
        if sources.setdefault(entry, source) != source:
            raise SystemExit(f"{path}: conflicting definitions of {entry}")

data = "".join(sources.values()).encode()
(stage / "uber.metal").write_bytes(data)
data += b"\0"
print("static const unsigned char UBER_METAL_SRC[] = {")
for i in range(0, len(data), 16):
    print("    " + "".join(f"{byte}," for byte in data[i:i + 16]))
print("};")
