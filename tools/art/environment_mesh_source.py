"""Environment mesh sources: one little-endian binary file per mesh holding all of its LODs.

ContentSource/Models/Environment/Meshes/<name>.hsmesh holds char[4] 'HSMS', uint32 version,
uint32 LOD count, then a uint32 vertex count and uint32 index count per LOD, then per LOD in
order its vertex records as 13 float32 each (position, normal, uv, tangent xyz, bitangent sign,
material) followed by its uint32 triangle-list indices.

A mesh is a name and a list of LODs, finest first; a LOD is {'vertices', 'indices'}.
"""
import struct
from pathlib import Path

MESHES = Path(__file__).resolve().parents[2] / 'ContentSource/Models/Environment/Meshes'
HEADER = struct.Struct('<4s2I')
COUNTS = struct.Struct('<2I')
# Mirrors render_data::kEnvironmentGeometryLodCount in Source/RenderData/Public/hs/render_data/material_schema.hpp.
MAGIC, VERSION, LODS = b'HSMS', 2, 3


def index_mesh(mesh):
    """Preserve triangle order and every source float bit, including signed zero."""
    source = mesh['vertices']
    indices = mesh.get('indices', range(len(source)))
    if len(indices) % 3:
        raise ValueError('Mesh index stream must contain complete triangles')
    vertices, output, lookup = [], [], {}
    for index in indices:
        if isinstance(index, bool) or not isinstance(index, int) or not 0 <= index < len(source):
            raise ValueError('Mesh index out of range')
        vertex = source[index]
        if len(vertex) != 13:
            raise ValueError('Expected 13-component authored vertex')
        # Tuple equality alone would incorrectly merge +0.0 with -0.0.
        key = struct.pack('<13d', *vertex)
        slot = lookup.get(key)
        if slot is None:
            slot = len(vertices)
            lookup[key] = slot
            vertices.append(vertex)
        output.append(slot)
    return {**mesh, 'vertices': vertices, 'indices': output}


def group_lods(records):
    """Gather records named like Blender LOD objects (<mesh>, <mesh>_lod1, ...) into {mesh: LODs}."""
    levels = {}
    for record in records:
        name, marker, level = record['name'].rpartition('_lod')
        if not marker:
            name, level = record['name'], '0'
        levels.setdefault(name, {})[int(level)] = record
    if any(sorted(lods) != list(range(len(lods))) for lods in levels.values()):
        raise ValueError('Mesh LOD records must run from LOD0 without gaps')
    return {name: [lods[level] for level in range(len(lods))] for name, lods in levels.items()}


def read_mesh(name):
    data = (MESHES / f'{name}.hsmesh').read_bytes()
    magic, version, lod_count = HEADER.unpack_from(data)
    if (magic, version, lod_count) != (MAGIC, VERSION, LODS):
        raise ValueError(f'Invalid environment mesh source: {name}')
    counts = [COUNTS.unpack_from(data, HEADER.size + COUNTS.size * lod) for lod in range(lod_count)]
    offset = HEADER.size + COUNTS.size * lod_count
    if len(data) != offset + sum(52 * vertex_count + 4 * index_count for vertex_count, index_count in counts):
        raise ValueError(f'Invalid environment mesh source: {name}')
    lods = []
    for vertex_count, index_count in counts:
        values = struct.unpack_from(f'<{13 * vertex_count}f', data, offset)
        offset += 52 * vertex_count
        indices = struct.unpack_from(f'<{index_count}I', data, offset)
        offset += 4 * index_count
        lods.append({'vertices': [list(values[i:i + 13]) for i in range(0, len(values), 13)],
                     'indices': list(indices)})
    return lods


def write_mesh(name, lods):
    """Write every indexed LOD of one mesh. An unchanged mesh leaves its file untouched."""
    if len(lods) != LODS:
        raise ValueError(f'{name}: expected {LODS} LODs, got {len(lods)}')
    data = b''.join((HEADER.pack(MAGIC, VERSION, len(lods)),
                     *(COUNTS.pack(len(lod['vertices']), len(lod['indices'])) for lod in lods),
                     *(struct.pack(f'<{13 * len(lod["vertices"])}f', *(value for vertex in lod['vertices'] for value in vertex)) +
                       struct.pack(f'<{len(lod["indices"])}I', *lod['indices']) for lod in lods)))
    path = MESHES / f'{name}.hsmesh'
    if path.exists() and path.read_bytes() == data:
        return
    MESHES.mkdir(parents=True, exist_ok=True)
    temporary = path.with_suffix('.tmp')
    temporary.write_bytes(data)
    temporary.replace(path)
