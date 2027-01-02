"""Emit the same shader source for shipped and instrumented host builds."""

from hashlib import sha256
import json
from pathlib import Path
import re
import subprocess
import sys

shaders, stage = map(Path, sys.argv[1:3])
target = stage / "uber.metal"
programs = (
    ("opaque", "vs_opaque", "fs_opaque"),
    ("scene", "vs_scene", "fs_scene"),
    ("frames", "vs_scene", "fs_frames"),
    ("post", "vs_main", "fs_main"),
)
stages = {}
for name, vertex, fragment in programs:
    path = shaders / f"{name}.metal.json"
    product = json.loads(path.read_bytes())
    for kind, entry in (("vertex", vertex), ("fragment", fragment)):
        shader = product[kind]
        if product["product"] != "metal" or shader["entry"] != entry:
            raise SystemExit(f"{path}: expected Metal {kind} {entry}")
        first, _ = stages.setdefault(entry, (shader, product["inputs"]))
        if first["source"] != shader["source"]:
            raise SystemExit(f"{path}: conflicting definitions of {entry}")

data = b"".join(shader["source"].encode() for shader, _ in stages.values())
target.write_bytes(data)


def location(inputs, span):
    index, start, end, line, column = span
    name, _, digest = inputs[index]
    root = (shaders.parent / "ui_host_web").resolve()
    path = (root / name).resolve()
    path.relative_to(root)
    src = path.read_bytes()
    if sha256(src).hexdigest() != digest or not 0 <= start < end <= len(src):
        raise ValueError(f"{name} has changed or its source map is stale")
    prefix = src[:start].decode()
    if (line, column) != (prefix.count("\n") + 1, len(prefix.rsplit("\n", 1)[-1]) + 1):
        raise ValueError(f"stale source coordinates in {name}")
    return f"{path}:{line}:{column}"


def explain(line, column):
    # Metal reports a one-based byte column in the combined translation unit.
    lines = data.split(b"\n")
    if not (1 <= line <= len(lines) and 1 <= column <= len(lines[line - 1])):
        return
    offset = sum(len(row) + 1 for row in lines[:line - 1]) + column - 1
    for shader, inputs in stages.values():
        length = len(shader["source"].encode())
        if offset < length:
            break
        offset -= length
    else:
        return
    for start, end, site in shader["origins"]:
        if start <= offset < end:
            frame, *span, generated = shader["sites"][site]
            frames = shader["frames"]
            where = location(inputs, span)
            code = "generated operation for" if generated else "expression in"
            notes = [f"{where}: note: {code} {frames[frame][0]}"]
            while frame is not None:
                _, parent, _, call = frames[frame]
                if parent is not None:
                    if not 0 <= parent < frame:
                        raise ValueError("invalid shader call chain")
                    caller = frames[parent][0].split(" -> ")[-1]
                    notes.append(f"{location(inputs, call)}: note: called from {caller}")
                frame = parent
            print(*notes, sep="\n", file=sys.stderr)
            return


if sys.argv[3:]:
    # Use this exact snapshot for the SDK and its diagnostics, even during an edit.
    result = subprocess.run(sys.argv[3:], stdout=sys.stderr, stderr=subprocess.PIPE)
    sys.stderr.buffer.write(result.stderr)
    if result.returncode:
        pattern = re.compile(r"^(.+):(\d+):(\d+): (?:fatal )?error:")
        for error in result.stderr.decode(errors="replace").splitlines():
            match = pattern.match(error)
            if match and Path(match[1]).resolve() == target.resolve():
                try:
                    explain(int(match[2]), int(match[3]))
                except (IndexError, KeyError, OSError, TypeError, ValueError) as problem:
                    print(f"No Hirsel location for this Metal error. {problem}", file=sys.stderr)
        sys.exit(result.returncode)

data += b"\0"
print("static const unsigned char UBER_METAL_SRC[] = {")
for i in range(0, len(data), 16):
    print("    " + "".join(f"{byte}," for byte in data[i:i + 16]))
print("};")
