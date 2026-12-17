"""Map sawn wood along its grain at a fixed physical scale in its mesh sources.

Run from the repository root with NumPy. Rerunning reproduces the same files.
"""
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from environment_mesh_source import index_mesh, read_mesh, write_mesh
from environment_tables import ATLAS_GRID, ATLAS_INNER, ATLAS_SIZE, atlas_grid, atlas_origin_uv

CELL_METRES = 4.0
CELL = ATLAS_INNER / ATLAS_SIZE
PLANK_ORIGIN = np.array(atlas_origin_uv('fence_wood'))
HOOP_ORIGIN = np.array(atlas_origin_uv('lichen_bark'))
PLANK, HOOP = atlas_grid('fence_wood'), atlas_grid('lichen_bark')
SOURCES = {'waypost': {PLANK, atlas_grid('stem')}, 'fence_splitrail': {PLANK, atlas_grid('twig_bark')},
           'barrel_intact': {PLANK, HOOP}, 'barrel_broken': {PLANK, HOOP}}
PROPS = ('fence_short', 'crate_intact', 'crate_broken', 'barrel_intact', 'barrel_broken',
         'cart_broken', 'fence_broken', 'fence_splitrail', 'waypost')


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


def map_part(position, normal, rng, ring_origin):
    center = position.reshape(-1, 3).mean(axis=0)
    local = position - center
    _, _, axes = np.linalg.svd(local.reshape(-1, 3), full_matrices=False)
    size = np.ptp(local.reshape(-1, 3) @ axes.T, axis=0)
    radial = np.linalg.norm(local.reshape(-1, 3) @ axes[:2].T, axis=1)
    origin = PLANK_ORIGIN
    if size[1] > .8 * size[0] and radial.min() > .6 * radial.max():
        origin = ring_origin
        ring = axes[2]
        x, y = local @ axes[0], local @ axes[1]
        angle = np.arctan2(y, x)
        angle = angle[:, :1] + (angle - angle[:, :1] + np.pi) % (2 * np.pi) - np.pi
        u = angle * radial.max()
        direction = np.cos(angle)[..., None] * axes[1] - np.sin(angle)[..., None] * axes[0]
        face = normal.mean(axis=1)
        outward = np.abs(face @ ring) < .7
        v = np.where(outward[:, None], local @ ring, np.hypot(x, y))
    else:
        u = local @ axes[0]
        direction = np.broadcast_to(axes[0], position.shape)
        face = normal.mean(axis=1)
        side = np.abs(face @ axes[1]) > np.abs(face @ axes[2])
        v = np.where(side[:, None], local @ axes[2], local @ axes[1])
    uv = np.stack([u, v], axis=-1)
    uv -= uv.reshape(-1, 2).min(axis=0)
    uv /= CELL_METRES
    slack = .98 - uv.reshape(-1, 2).max(axis=0)
    if slack.min() < .01:
        raise ValueError(f'Part spans {uv.reshape(-1, 2).max(axis=0) * CELL_METRES} m, beyond one cell')
    uv = origin + CELL * (uv + .01 + slack * rng.random(2))
    tangent = direction - normal * np.sum(direction * normal, axis=-1, keepdims=True)
    length = np.linalg.norm(tangent, axis=-1, keepdims=True)
    fallback = np.cross(normal, axes[1])
    tangent = np.where(length > .05, tangent, fallback)
    tangent /= np.linalg.norm(tangent, axis=-1, keepdims=True)
    edge_p, edge_uv = position[:, 1:] - position[:, :1], uv[:, 1:] - uv[:, :1]
    det = edge_uv[:, 0, 0] * edge_uv[:, 1, 1] - edge_uv[:, 0, 1] * edge_uv[:, 1, 0]
    bitangent = (edge_p[:, 1] * edge_uv[:, 0, :1] - edge_p[:, 0] * edge_uv[:, 1, :1]) * np.sign(det)[:, None]
    sign = np.where(np.sum(np.cross(normal[:, 0], tangent[:, 0]) * bitangent, axis=-1) < 0, -1.0, 1.0)
    return uv, tangent, np.repeat(sign[:, None], 3, axis=1)


def remap(mesh, prop):
    corners = np.array(mesh['vertices'], dtype=np.float64)[mesh['indices']].reshape(-1, 3, 13)
    cell = np.floor(corners[:, :, 6:8].mean(axis=1) * ATLAS_GRID).astype(int)
    wood = np.array([tuple(value) in SOURCES.get(prop, {PLANK}) for value in cell])
    part = components(corners[:, :, :3])
    for label in np.unique(part[wood]):
        chosen = wood & (part == label)
        anchor = np.round(corners[part == label][:, :, :3].reshape(-1, 3).mean(axis=0) * 8).astype(int)
        rng = np.random.default_rng([int(value) & 0xffff for value in anchor])
        block = corners[chosen]
        uv, tangent, sign = map_part(block[:, :, :3], block[:, :, 3:6], rng,
                                     HOOP_ORIGIN if prop.startswith('barrel') else PLANK_ORIGIN)
        block[:, :, 6:8], block[:, :, 8:11], block[:, :, 11] = uv, tangent, sign
        corners[chosen] = block
    return index_mesh({'vertices': corners.reshape(-1, 13).tolist()})


for prop in PROPS:
    lods = [remap(lod, prop) for lod in read_mesh(prop)]
    write_mesh(prop, lods)
    print(prop, [len(lod['vertices']) for lod in lods])
