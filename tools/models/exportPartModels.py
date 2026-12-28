"""Write example 160's part models as glTF files, without Blender.

Meters, Z up, X forward. Each model is a few named nodes, each node one part
(app3d/PartModel): a part keeps its node's place, so a wheel's node sits at its
axle and its mesh round the node's origin. Usage:

    python3 tools/models/exportPartModels.py <folder>

writes into <folder>:
  cart.glb, cart_lod1.glb  a four-wheeled cart: its body, a glass cabin (an
                           alpha blended material) under a roof, a lamp that
                           glows, a number plate at its back (material Plate,
                           mapped 0..1, for each cart's own picture) and its
                           wheels wheelFrontLeft, wheelFrontRight, wheelRearLeft
                           and wheelRearRight (a tire and its spokes, two nodes
                           of each name); the far level has coarser wheels
                           and no spokes
  mill.glb                 a windmill: its tower, a rotor at the top (four
                           sails, turning about X) and a beacon on its roof
  ground.glb               an 80 m grass plate, its top at 0
"""
import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'levels'))
from exportTestLevel import box, writeLevelGlb  # noqa: E402

MATERIALS = [
    ('Paint', [0.85, 0.35, 0.1]),
    ('Glass', [0.2, 0.35, 0.4], {'alpha': 0.35, 'alphaMode': 'BLEND'}),
    ('Trim', [0.12, 0.13, 0.15]),
    ('Lamp', [1.0, 0.85, 0.45]),
    ('Plate', [1.0, 1.0, 1.0]),
    ('Tire', [0.06, 0.06, 0.07]),
    ('Hub', [0.75, 0.76, 0.8]),
    ('Stone', [0.62, 0.6, 0.56]),
    ('Sail', [0.92, 0.9, 0.85]),
    ('Beacon', [1.0, 0.15, 0.1]),
    ('Grass', [0.3, 0.55, 0.25]),
]


def index(name):
    return [entry[0] for entry in MATERIALS].index(name)


def joined(*parts):
    """Several (positions, normals, indices) as one."""
    positions, normals, indices = [], [], []
    for partPositions, partNormals, partIndices in parts:
        base = len(positions) // 3
        positions += partPositions
        normals += partNormals
        indices += [base + i for i in partIndices]
    return positions, normals, indices


def wheel(radius, width, segments):
    """A tire round the Y axis, centered on the origin: its tread and both sides."""
    positions, normals, indices = [], [], []
    for side in (-1, 1):
        y = side * width / 2
        center = len(positions) // 3
        positions += [0, y, 0]
        normals += [0, side, 0]
        for step in range(segments):
            angle = 2 * math.pi * step / segments
            positions += [math.cos(angle) * radius, y, math.sin(angle) * radius]
            normals += [0, side, 0]
        for step in range(segments):
            a, b = center + 1 + step, center + 1 + (step + 1) % segments
            indices += [center, b, a] if side > 0 else [center, a, b]
    for step in range(segments):
        angle = 2 * math.pi * step / segments
        nextAngle = 2 * math.pi * (step + 1) / segments
        base = len(positions) // 3
        for a in (angle, nextAngle):
            for side in (-1, 1):
                positions += [math.cos(a) * radius, side * width / 2, math.sin(a) * radius]
                normals += [math.cos(a), 0, math.sin(a)]
        indices += [base, base + 2, base + 3, base, base + 3, base + 1]
    return positions, normals, indices


def plate(x, halfY, low, high):
    """A quad facing -X at `x`, mapped 0..1 (u along -Y, v up)."""
    positions = [x, halfY, low, x, -halfY, low, x, -halfY, high, x, halfY, high]
    normals = [-1, 0, 0] * 4
    uvs = [0, 1, 1, 1, 1, 0, 0, 0]
    return positions, normals, [0, 1, 2, 0, 2, 3], uvs


WHEELS = [('wheelFrontLeft', 0.8, 0.72), ('wheelFrontRight', 0.8, -0.72),
          ('wheelRearLeft', -0.8, 0.72), ('wheelRearRight', -0.8, -0.72)]


def exportCart(destination, level):
    segments = 24 if level == 0 else 8
    meshes = [
        (*box((1.2, 0.6, 0.32), (0, 0, 0.67)), index('Paint')),
        (*box((0.5, 0.55, 0.28), (-0.2, 0, 1.27)), index('Glass')),
        (*box((0.56, 0.6, 0.04), (-0.2, 0, 1.59)), index('Trim')),
        (*box((0.03, 0.45, 0.06), (1.21, 0, 0.8)), index('Lamp')),
        (*plate(-1.205, 0.3, 0.45, 0.85)[:3], index('Plate'), plate(-1.205, 0.3, 0.45, 0.85)[3]),
        (*wheel(0.35, 0.24, segments), index('Tire')),
    ]
    nodes = [{'name': 'body', 'mesh': 0}, {'name': 'cabin', 'mesh': 1}, {'name': 'roof', 'mesh': 2},
             {'name': 'lamp', 'mesh': 3}, {'name': 'plate', 'mesh': 4}]
    if level == 0:
        meshes.append((*joined(box((0.3, 0.13, 0.04), (0, 0, 0)), box((0.04, 0.13, 0.3), (0, 0, 0))), index('Hub')))
    for name, x, y in WHEELS:
        nodes.append({'name': name, 'mesh': 5, 'translation': [x, y, 0.35]})
        if level == 0:
            nodes.append({'name': name, 'mesh': 6, 'translation': [x, y, 0.35]})
    writeLevelGlb(destination, meshes=meshes, materials=MATERIALS, nodes=nodes,
                  rootNodes=list(range(len(nodes))), generator='exportPartModels.py (Z-up meters)')


def exportMill(destination):
    meshes = [
        (*box((0.7, 0.7, 2.5), (0, 0, 2.5)), index('Stone')),
        (*joined(box((0.05, 0.22, 2.0), (0, 0, 0)), box((0.05, 2.0, 0.22), (0, 0, 0)),
                 box((0.2, 0.25, 0.25), (-0.1, 0, 0))), index('Sail')),
        (*box((0.16, 0.16, 0.16), (0, 0, 0)), index('Beacon')),
    ]
    nodes = [{'name': 'tower', 'mesh': 0}, {'name': 'rotor', 'mesh': 1, 'translation': [0.85, 0, 4.4]},
             {'name': 'beacon', 'mesh': 2, 'translation': [0, 0, 5.16]}]
    writeLevelGlb(destination, meshes=meshes, materials=MATERIALS, nodes=nodes,
                  rootNodes=list(range(len(nodes))), generator='exportPartModels.py (Z-up meters)')


def exportGround(destination):
    writeLevelGlb(destination, meshes=[(*box((40, 40, 0.05), (0, 0, -0.05)), index('Grass'))],
                  materials=MATERIALS, nodes=[{'name': 'ground', 'mesh': 0}], rootNodes=[0],
                  generator='exportPartModels.py (Z-up meters)')


if __name__ == '__main__':
    folder = Path(sys.argv[1])
    exportCart(folder / 'cart.glb', 0)
    exportCart(folder / 'cart_lod1.glb', 1)
    exportMill(folder / 'mill.glb')
    exportGround(folder / 'ground.glb')
