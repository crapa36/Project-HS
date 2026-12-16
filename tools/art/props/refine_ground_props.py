"""Strip the moss from the Blender ground-detail props in environment_meshes.json.

- fallen_log (17): removes the moss cushions, paints the moss-cell top strip as
  bark, drops the upright root, shortens the others to uneven lengths, gives stub
  bark the trunk's texel density, and shears the log so its whole underside sits
  SINK metres below the ground.
- log_rotten (25): moves its moss-cell faces onto the bark cell.
- rock_mossy (18): removes the moss cushions and moves the moss-cell top onto
  the stone cell.
- twig_cluster (5): moves the lichen twig onto the bark cell.

Run from the repository root with NumPy. Refined meshes have no moss or lichen
faces, so rerunning leaves the file unchanged.
"""
import json
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from mesh_indexing import index_mesh

MESHES = Path(__file__).resolve().parents[3] / 'ContentSource/Models/Environment/environment_meshes.json'
CELL = 464.0 / 2048.0
BARK_ORIGIN = np.array([1560.0, 1048.0]) / 2048.0
MOSS_ORIGIN = np.array([536.0, 1048.0]) / 2048.0
STONE_ORIGIN = np.array([24.0, 1048.0]) / 2048.0
LICHEN_ORIGIN = np.array([1048.0, 1560.0]) / 2048.0
BARK, MOSS, LICHEN = (3, 2), (1, 2), (2, 3)
SINK = 0.04
ROOT_SCALE = (0.62, 0.85, 0.48, 0.75)
BRANCH_SCALE = 0.75
STUB_AROUND = 0.5


def components(position):
    welded, corner = np.unique(np.round(position.reshape(-1, 3), 4), axis=0, return_inverse=True)
    corner = corner.reshape(-1, 3)
    label = np.arange(len(welded))
    while True:
        low = label[corner].min(axis=1)
        updated = label.copy()
        np.minimum.at(updated, corner.ravel(), np.repeat(low, 3))
        if np.array_equal(updated, label):
            return label[corner[:, 0]]
        label = updated


def cell_faces(corners, cell):
    return np.all(np.floor(corners[:, :, 6:8].mean(axis=1) * 4).astype(int) == cell, axis=1)


def moss_faces(corners):
    return cell_faces(corners, MOSS)


def remap_cell(mesh, cell, source, target):
    corners = np.array(mesh['vertices'], dtype=np.float64)[mesh['indices']].reshape(-1, 3, 13)
    faces = cell_faces(corners, cell)
    if not faces.any():
        return None
    corners[faces, :, 6:8] += target - source
    return index_mesh({'name': mesh['name'], 'vertices': corners.reshape(-1, 13).tolist()})


def refine_rock(mesh):
    corners = np.array(mesh['vertices'], dtype=np.float64)[mesh['indices']].reshape(-1, 3, 13)
    moss = moss_faces(corners)
    if not moss.any():
        return None
    part = components(corners[:, :, :3])
    rock = part == part[corners[:, :, 1].min(axis=1).argmin()]
    corners[rock & moss, :, 6:8] += STONE_ORIGIN - MOSS_ORIGIN
    return index_mesh({'name': mesh['name'], 'vertices': corners[rock].reshape(-1, 13).tolist()})


def refine_fallen_log(mesh):
    corners = np.array(mesh['vertices'], dtype=np.float64)[mesh['indices']].reshape(-1, 3, 13)
    moss = moss_faces(corners)
    if not moss.any():
        return None
    part = components(corners[:, :, :3])
    labels, counts = np.unique(part, return_counts=True)
    trunk = labels[counts.argmax()]
    keep = (part == trunk) | ~moss
    trunk_points = corners[part == trunk][:, :, :3].reshape(-1, 3)
    axis_origin = trunk_points.mean(axis=0)
    axis = np.linalg.svd(trunk_points - axis_origin, full_matrices=False)[2][0]
    trunk_length = np.ptp((trunk_points - axis_origin) @ axis)

    corners[(part == trunk) & moss, :, 6:8] += BARK_ORIGIN - MOSS_ORIGIN
    stubs = [label for label in labels if label != trunk and keep[part == label].all()]
    centers = {label: corners[part == label][:, :, :3].reshape(-1, 3).mean(axis=0) for label in stubs}
    roots = sorted((label for label in stubs if centers[label][0] < axis_origin[0] - 0.9), key=lambda l: centers[l][1])
    keep &= part != roots.pop()
    scales = dict(zip(roots, ROOT_SCALE))
    for label in stubs:
        chosen = (part == label) & keep
        if not chosen.any():
            continue
        block = corners[chosen]
        points = block[:, :, :3].reshape(-1, 3)
        offset = points - axis_origin
        distance = np.linalg.norm(offset - np.outer(offset @ axis, axis), axis=1)
        attach = points[distance <= np.quantile(distance, 0.15)].mean(axis=0)
        block[:, :, :3] = attach + (block[:, :, :3] - attach) * scales.get(label, BRANCH_SCALE)
        points = block[:, :, :3].reshape(-1, 3)
        stub_axis = np.linalg.svd(points - points.mean(axis=0), full_matrices=False)[2][0]
        stub_length = np.ptp((points - points.mean(axis=0)) @ stub_axis)
        bark = np.all(np.floor(block[:, :, 6:8].mean(axis=1) * 4).astype(int) == BARK, axis=1)
        local = (block[bark, :, 6:8] - BARK_ORIGIN) / CELL
        local *= np.array([STUB_AROUND, stub_length / trunk_length])
        block[bark, :, 6:8] = BARK_ORIGIN + CELL * local
        corners[chosen] = block

    corners = corners[keep]
    x = corners[:, :, 0].ravel()
    y = corners[:, :, 1].ravel()
    trunk_mask = np.repeat((part == trunk)[keep], 3)
    bins = np.linspace(x[trunk_mask].min(), x[trunk_mask].max(), 17)
    which = np.digitize(x[trunk_mask], bins[1:-1])
    filled = [i for i in range(16) if (which == i).any()]
    middle = np.array([x[trunk_mask][which == i].mean() for i in filled])
    bottom = np.array([y[trunk_mask][which == i].min() for i in filled])
    slope, intercept = np.polyfit(middle, bottom, 1)
    corners[:, :, 1] -= intercept + slope * corners[:, :, 0] + SINK
    normal = corners[:, :, 3:6]
    normal[:, :, 0] += slope * normal[:, :, 1]
    normal /= np.linalg.norm(normal, axis=-1, keepdims=True)
    tangent = corners[:, :, 8:11]
    tangent[:, :, 1] -= slope * tangent[:, :, 0]
    tangent -= normal * np.sum(tangent * normal, axis=-1, keepdims=True)
    tangent /= np.linalg.norm(tangent, axis=-1, keepdims=True)
    return index_mesh({'name': mesh['name'], 'vertices': corners.reshape(-1, 13).tolist()})


document = json.loads(MESHES.read_text(encoding='utf-8'))
changed = False
for index, mesh in enumerate(document['meshes']):
    base = mesh['name'].split('_lod')[0]
    if base == 'fallen_log':
        refined = refine_fallen_log(mesh)
    elif base == 'log_rotten':
        refined = remap_cell(mesh, MOSS, MOSS_ORIGIN, BARK_ORIGIN)
    elif base == 'rock_mossy':
        refined = refine_rock(mesh)
    elif base == 'twig_cluster':
        refined = remap_cell(mesh, LICHEN, LICHEN_ORIGIN, BARK_ORIGIN)
    else:
        continue
    if refined is not None:
        document['meshes'][index] = refined
        changed = True
        print(mesh['name'], len(mesh['indices']) // 3, '->', len(refined['indices']) // 3)
if changed:
    MESHES.write_text(json.dumps(document, separators=(',', ':')), encoding='utf-8')
