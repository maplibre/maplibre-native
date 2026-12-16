#!/usr/bin/env python3
"""Generates the models the gltf render tests draw: unit boxes in a single flat color, a marker and a shaded box.

A box is one mesh unit on every side and stands on the ground (Y from 0 to 1), so `model-scale` is its size in meters.
The marker is a red box with a small blue box on top of its front left corner, at +X and +Z: glTF's front faces +Z
and +X is its left, so a top-down view at heading 0 shows the blue box north-west, and a mirrored model north-east.
The shaded box has a KHR_materials_unlit top and lit walls, each a named material that `model-material-colors` can
recolor and give a shade floor.

Usage: generate_render_test_models.py [output-directory]   (default: ../render-tests/assets, next to this script)
"""

import json
import struct
import sys
from pathlib import Path

# (normal, four corners counter-clockwise seen from outside) for each face of the unit box.
FACES = [
    ((0, 1, 0), [(-0.5, 1, -0.5), (-0.5, 1, 0.5), (0.5, 1, 0.5), (0.5, 1, -0.5)]),
    ((0, -1, 0), [(-0.5, 0, -0.5), (0.5, 0, -0.5), (0.5, 0, 0.5), (-0.5, 0, 0.5)]),
    ((0, 0, 1), [(-0.5, 0, 0.5), (0.5, 0, 0.5), (0.5, 1, 0.5), (-0.5, 1, 0.5)]),
    ((0, 0, -1), [(0.5, 0, -0.5), (-0.5, 0, -0.5), (-0.5, 1, -0.5), (0.5, 1, -0.5)]),
    ((1, 0, 0), [(0.5, 0, 0.5), (0.5, 0, -0.5), (0.5, 1, -0.5), (0.5, 1, 0.5)]),
    ((-1, 0, 0), [(-0.5, 0, -0.5), (-0.5, 0, 0.5), (-0.5, 1, 0.5), (-0.5, 1, -0.5)]),
]

RED = (0.85, 0.12, 0.1, 1.0)
BLUE = (0.1, 0.3, 0.9, 1.0)

TOP = FACES[:1]
WALLS = FACES[1:]

# Each model is a list of parts: (color, size, offset of the bottom center) in mesh units, one primitive per part. An
# optional fourth element names the part's material, makes it unlit, or draws only some of the box's faces.
MODELS = {
    "box-red.glb": [(RED, 1, (0, 0, 0))],
    "box-blue.glb": [(BLUE, 1, (0, 0, 0))],
    "marker.glb": [(RED, 1, (0, 0, 0)), (BLUE, 0.5, (0.25, 1, 0.25))],
    "box-shaded.glb": [
        (BLUE, 1, (0, 0, 0), {"name": "side", "faces": WALLS}),
        (BLUE, 1, (0, 0, 0), {"name": "top", "faces": TOP, "unlit": True}),
    ],
}


def options(part):
    return part[3] if len(part) > 3 else {}


def material(part):
    result = {"pbrMetallicRoughness": {"baseColorFactor": list(part[0]), "metallicFactor": 0, "roughnessFactor": 1}}
    if "name" in options(part):
        result["name"] = options(part)["name"]
    if options(part).get("unlit"):
        result["extensions"] = {"KHR_materials_unlit": {}}
    return result


def model(parts):
    positions, normals, part_indices = [], [], []
    for part in parts:
        _, size, offset = part[:3]
        indices = []
        for normal, corners in options(part).get("faces", FACES):
            base = len(positions)
            positions += [tuple(c * size + o for c, o in zip(corner, offset)) for corner in corners]
            normals += [normal] * 4
            indices += [base, base + 1, base + 2, base, base + 2, base + 3]
        part_indices.append(indices)

    binary = bytearray()
    views, accessors = [], []
    for data, fmt, component_type, kind, target in (
        (positions, "<fff", 5126, "VEC3", 34962),
        (normals, "<fff", 5126, "VEC3", 34962),
        *((indices, "<H", 5123, "SCALAR", 34963) for indices in part_indices),
    ):
        offset = len(binary)
        for item in data:
            binary += struct.pack(fmt, *item) if isinstance(item, tuple) else struct.pack(fmt, item)
        binary += b"\0" * (-len(binary) % 4)
        views.append({"buffer": 0, "byteOffset": offset, "byteLength": len(data) * struct.calcsize(fmt), "target": target})
        accessor = {"bufferView": len(views) - 1, "componentType": component_type, "count": len(data), "type": kind}
        if kind == "VEC3" and data is positions:
            accessor["min"] = [min(p[i] for p in positions) for i in range(3)]
            accessor["max"] = [max(p[i] for p in positions) for i in range(3)]
        accessors.append(accessor)

    document = {
        "asset": {"version": "2.0", "generator": "plugins/gltf-layer/scripts/generate_render_test_models.py"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"mesh": 0}],
        "meshes": [
            {
                "primitives": [
                    {"attributes": {"POSITION": 0, "NORMAL": 1}, "indices": 2 + i, "material": i, "mode": 4}
                    for i in range(len(parts))
                ]
            }
        ],
        "materials": [material(part) for part in parts],
        "accessors": accessors,
        "bufferViews": views,
        "buffers": [{"byteLength": len(binary)}],
    }
    if any(options(part).get("unlit") for part in parts):
        document["extensionsUsed"] = ["KHR_materials_unlit"]
    json_chunk = json.dumps(document, separators=(",", ":")).encode()
    json_chunk += b" " * (-len(json_chunk) % 4)
    total = 12 + 8 + len(json_chunk) + 8 + len(binary)
    return (
        struct.pack("<III", 0x46546C67, 2, total)
        + struct.pack("<II", len(json_chunk), 0x4E4F534A) + json_chunk
        + struct.pack("<II", len(binary), 0x004E4942) + bytes(binary)
    )


def main():
    out = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parent.parent / "render-tests" / "assets"
    out.mkdir(parents=True, exist_ok=True)
    for name, parts in MODELS.items():
        (out / name).write_bytes(model(parts))
        print(out / name)


if __name__ == "__main__":
    main()
