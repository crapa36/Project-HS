"""Upgrade ground_detail and meadow_additions_v004 2K atlases with photo-derived scans.

Run with Blender 5.2:
  blender -b --python tools/art/upgrade_ground_detail_atlases.py -- <ph_cache_dir>
"""

import math
import pathlib
import struct
import sys
import zlib
import bpy
import numpy as np

ROOT = pathlib.Path(__file__).resolve().parents[2]
ENV_TEX = ROOT / "ContentSource" / "Textures" / "Environment"
TEX_DIR = ENV_TEX / "textures"

SIZE, CELL, GUTTER = 2048, 512, 24
INNER = CELL - 2 * GUTTER

TILES = (
    "leaf_green", "clover", "daisy", "buttercup",
    "violet_upper", "violet_lower", "pollen", "stem",
    "leaf_ochre", "leaf_brown", "leaf_red", "twig_bark",
    "fence_wood", "fence_end", "lichen_bark", "leaf_under",
)


def parse_cache_dir():
    if "--" in sys.argv:
        idx = sys.argv.index("--")
        if idx + 1 < len(sys.argv):
            return pathlib.Path(sys.argv[idx + 1])
    raise RuntimeError("Pass <ph_cache_dir> after --")


def write_png(path: pathlib.Path, arr: np.ndarray, channels: int):
    arr = np.ascontiguousarray(arr, dtype=np.uint8)
    h, w, c = arr.shape
    assert c == channels and channels in (3, 4)
    padded = np.empty((h, w * channels + 1), dtype=np.uint8)
    padded[:, 0] = 0
    padded[:, 1:] = arr.reshape(h, w * channels)
    color_type = 6 if channels == 4 else 2
    ihdr = struct.pack(">IIBBBBB", w, h, 8, color_type, 0, 0, 0)

    def chunk(kind: bytes, payload: bytes) -> bytes:
        return (
            struct.pack(">I", len(payload))
            + kind
            + payload
            + struct.pack(">I", zlib.crc32(kind + payload) & 0xFFFFFFFF)
        )

    data = (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", ihdr)
        + chunk(b"IDAT", zlib.compress(padded.tobytes(), 6))
        + chunk(b"IEND", b"")
    )
    path.write_bytes(data)


def load_rgba_topdown(path: pathlib.Path, resize_to: int | None = None) -> np.ndarray:
    img = bpy.data.images.load(str(path), check_existing=False)
    img.colorspace_settings.name = "Non-Color"
    if resize_to is not None and (img.size[0] != resize_to or img.size[1] != resize_to):
        img.scale(resize_to, resize_to)
    w, h = img.size[0], img.size[1]
    buf = np.empty(w * h * 4, dtype=np.float32)
    img.pixels.foreach_get(buf)
    bpy.data.images.remove(img)
    return buf.reshape(h, w, 4)[::-1].copy()


def load_scan_tiled(scan_dir: pathlib.Path, tile_repeat: float = 1.0, out_n: int = INNER):
    diff = load_rgba_topdown(scan_dir / "Diffuse.png", 1024)[..., :3]
    nor_gl = load_rgba_topdown(scan_dir / "nor_gl.png", 1024)[..., :3]
    rgh = load_rgba_topdown(scan_dir / "Rough.png", 1024)[..., 0]
    ao = load_rgba_topdown(scan_dir / "AO.png", 1024)[..., 0]

    u = (np.linspace(0, tile_repeat, out_n, endpoint=False) % 1.0) * diff.shape[1]
    v = (np.linspace(0, tile_repeat, out_n, endpoint=False) % 1.0) * diff.shape[0]
    x0 = np.floor(u).astype(np.int32) % diff.shape[1]
    y0 = np.floor(v).astype(np.int32) % diff.shape[0]
    x1 = (x0 + 1) % diff.shape[1]
    y1 = (y0 + 1) % diff.shape[0]
    fx = (u - np.floor(u))[None, :, None]
    fy = (v - np.floor(v))[:, None, None]

    def bilerp(a):
        if a.ndim == 2:
            a = a[..., None]
        top = a[y0[:, None], x0[None, :]] * (1 - fx) + a[y0[:, None], x1[None, :]] * fx
        bot = a[y1[:, None], x0[None, :]] * (1 - fx) + a[y1[:, None], x1[None, :]] * fx
        return top * (1 - fy) + bot * fy

    diff_s = bilerp(diff)
    nor_s = bilerp(nor_gl)
    rgh_s = bilerp(rgh)[..., 0]
    ao_s = bilerp(ao)[..., 0]

    nor_s[..., 1] = 1.0 - nor_s[..., 1]
    nvec = nor_s * 2.0 - 1.0
    nvec /= np.maximum(np.linalg.norm(nvec, axis=-1, keepdims=True), 1e-6)
    nor_dx = nvec * 0.5 + 0.5
    return diff_s, nor_dx, rgh_s, ao_s


def srgb_to_linear(c):
    c = np.clip(c, 0.0, 1.0)
    return np.where(c <= 0.04045, c / 12.92, np.power((c + 0.055) / 1.055, 2.4))


def linear_to_srgb(c):
    c = np.clip(c, 0.0, 1.0)
    return np.where(c <= 0.0031308, c * 12.92, 1.055 * np.power(np.maximum(c, 1e-8), 1.0 / 2.4) - 0.055)


def stamp_cell(atlases, tile_name: str, rgb: np.ndarray, nor_dx: np.ndarray, rgh: np.ndarray, ao: np.ndarray):
    i = TILES.index(tile_name)
    by, bx = (i // 4) * CELL, (i % 4) * CELL
    bc4 = np.dstack((np.clip(rgb, 0, 1), np.ones((INNER, INNER), dtype=np.float32)))
    sr4 = np.dstack((np.clip(rgh, 0, 1), np.clip(ao, 0, 1), np.zeros((INNER, INNER), dtype=np.float32), np.ones((INNER, INNER), dtype=np.float32)))
    nr3 = np.clip(nor_dx, 0, 1)

    atlases["basecolor"][by:by + CELL, bx:bx + CELL] = np.pad(
        np.clip(np.round(bc4 * 255.0), 0, 255).astype(np.uint8),
        ((GUTTER, GUTTER), (GUTTER, GUTTER), (0, 0)),
        mode="edge",
    )
    atlases["surface"][by:by + CELL, bx:bx + CELL] = np.pad(
        np.clip(np.round(sr4 * 255.0), 0, 255).astype(np.uint8),
        ((GUTTER, GUTTER), (GUTTER, GUTTER), (0, 0)),
        mode="edge",
    )
    atlases["normal"][by:by + CELL, bx:bx + CELL] = np.pad(
        np.clip(np.round(nr3 * 255.0), 0, 255).astype(np.uint8),
        ((GUTTER, GUTTER), (GUTTER, GUTTER), (0, 0)),
        mode="edge",
    )


def copy_cell(atlases, source: str, target: str):
    si, ti = TILES.index(source), TILES.index(target)
    sy, sx = (si // 4) * CELL, (si % 4) * CELL
    ty, tx = (ti // 4) * CELL, (ti % 4) * CELL
    for atlas in atlases.values():
        atlas[ty:ty + CELL, tx:tx + CELL] = atlas[sy:sy + CELL, sx:sx + CELL]


def make_natural_end_grain(wood_rgb, wood_rgh, wood_ao):
    rng = np.random.default_rng(7711)
    y, x = np.mgrid[0:INNER, 0:INNER].astype(np.float32) / (INNER - 1)
    cx, cy = x - 0.51, y - 0.48
    r = np.hypot(cx, cy)
    ang = np.arctan2(cy, cx)

    warp = (
        0.028 * np.sin(ang * 3.0 + 0.5)
        + 0.018 * np.sin(ang * 7.0 - 1.1)
        + 0.012 * np.cos(ang * 13.0 + r * 14.0)
        + 0.010 * np.sin(x * 23.0 + y * 19.0)
    )
    rw = np.maximum(r + warp, 0.0)

    ring_phase = rw * 30.0 + 1.1 * np.sin(rw * 13.0 + ang * 2.0) + 0.35 * np.sin(ang * 5.0)
    rings = 0.5 + 0.5 * np.sin(ring_phase * math.tau)
    rings = np.power(rings, 1.55)

    ang1 = ang - 0.45 - 0.14 * np.sin(r * 7.0)
    ang2 = ang + 2.15 + 0.12 * np.sin(r * 8.0)
    ang3 = ang - 2.30 + 0.10 * np.cos(r * 6.0)
    crack = (
        np.exp(-(ang1 / 0.022) ** 2) * np.clip((r - 0.05) / 0.18, 0, 1) * (1.0 - np.clip((r - 0.42) / 0.10, 0, 1))
        + 0.80 * np.exp(-(ang2 / 0.020) ** 2) * np.clip((r - 0.07) / 0.22, 0, 1)
        + 0.55 * np.exp(-(ang3 / 0.018) ** 2) * np.clip((r - 0.16) / 0.22, 0, 1)
    )
    crack = np.clip(crack, 0.0, 1.0)

    heartwood = np.exp(-(rw / 0.23) ** 2)
    outer_rim = np.clip((rw - 0.42) / 0.08, 0.0, 1.0)
    wood_lum = (0.2126 * wood_rgb[..., 0] + 0.7152 * wood_rgb[..., 1] + 0.0722 * wood_rgb[..., 2]) - 0.48
    fine_grain = rng.normal(0.0, 0.012, (INNER, INNER)).astype(np.float32) + wood_lum * 0.06

    base_lin = srgb_to_linear(wood_rgb).mean(axis=(0, 1))
    sap_col = np.clip(base_lin * np.array([1.36, 1.24, 1.02], dtype=np.float32), 0.12, 0.38)
    heart_col = sap_col * np.array([0.70, 0.63, 0.55], dtype=np.float32)
    late_ring = sap_col * np.array([0.66, 0.62, 0.55], dtype=np.float32)

    col_lin = sap_col * (1.0 - 0.50 * heartwood[..., None]) + heart_col * (0.50 * heartwood[..., None])
    col_lin = col_lin * (1.0 - 0.40 * rings[..., None]) + late_ring * (0.40 * rings[..., None])
    col_lin *= (1.0 - 0.35 * outer_rim[..., None])
    col_lin *= (1.0 - 0.55 * crack[..., None])
    col_lin = np.clip(col_lin + fine_grain[..., None] * 0.14, 0.015, 0.55)
    rgb = linear_to_srgb(col_lin)

    height = (1.0 - rings) * 0.022 - crack * 0.060 + fine_grain * 0.35
    dy, dx = np.gradient(height)
    nor = np.stack((-dx * 16.0, -dy * 16.0, np.ones_like(x)), axis=-1)
    nor /= np.maximum(np.linalg.norm(nor, axis=-1, keepdims=True), 1e-6)
    nor_dx = nor * 0.5 + 0.5

    rgh = np.clip(0.84 + crack * 0.12 + fine_grain * 0.4, 0.72, 0.98)
    ao = np.clip(0.95 - crack * 0.45 - 0.08 * rings, 0.35, 0.99)
    return rgb, nor_dx, rgh, ao


def read_atlas_set(prefix: str):
    return {
        "basecolor": np.clip(np.round(load_rgba_topdown(TEX_DIR / f"{prefix}_basecolor.png") * 255.0), 0, 255).astype(np.uint8),
        "surface": np.clip(np.round(load_rgba_topdown(TEX_DIR / f"{prefix}_surface_ra.png") * 255.0), 0, 255).astype(np.uint8),
        "normal": np.clip(np.round(load_rgba_topdown(TEX_DIR / f"{prefix}_normal.png")[..., :3] * 255.0), 0, 255).astype(np.uint8),
    }


def write_atlas_set(prefix: str, atlases):
    write_png(TEX_DIR / f"{prefix}_basecolor.png", atlases["basecolor"], 4)
    write_png(TEX_DIR / f"{prefix}_surface_ra.png", atlases["surface"], 4)
    write_png(TEX_DIR / f"{prefix}_normal.png", atlases["normal"], 3)


def main():
    cache = parse_cache_dir()

    plank_idx = np.linspace(0, 2047, INNER).astype(np.int32)
    wood_rgb = load_rgba_topdown(TEX_DIR / "mesh_plank_basecolor.png")[plank_idx[:, None], plank_idx[None, :], :3]
    wood_nor = load_rgba_topdown(TEX_DIR / "mesh_plank_normal.png")[plank_idx[:, None], plank_idx[None, :], :3]
    plank_srf = load_rgba_topdown(TEX_DIR / "mesh_plank_surface_ra.png")[plank_idx[:, None], plank_idx[None, :]]
    wood_rgh = plank_srf[..., 0]
    wood_ao = plank_srf[..., 1]

    end_rgb, end_nor, end_rgh, end_ao = make_natural_end_grain(wood_rgb, wood_rgh, wood_ao)

    jute_rgb, jute_nor, jute_rgh, jute_ao = load_scan_tiled(cache / "hessian_230", tile_repeat=0.75)
    jute_lin = srgb_to_linear(jute_rgb) * np.array([1.05, 0.94, 0.78], dtype=np.float32)
    jute_lum = 0.2126 * jute_lin[..., 0] + 0.7152 * jute_lin[..., 1] + 0.0722 * jute_lin[..., 2]
    jute_med = float(np.median(jute_lum))
    jute_lin = np.clip(jute_med + (jute_lin - jute_med) * 1.45, 0.02, 0.65)
    yy, xx = np.mgrid[0:INNER, 0:INNER].astype(np.float32) / (INNER - 1)
    damp_base = np.exp(-((xx - 0.30) / 0.35) ** 2 - ((yy - 0.82) / 0.25) ** 2) * 0.14
    jute_rgb = linear_to_srgb(np.clip(jute_lin * (1.0 - damp_base[..., None]), 0.0, 1.0))
    jute_nvec = (jute_nor * 2.0 - 1.0) * np.array([1.35, 1.35, 1.0], dtype=np.float32)
    jute_nvec /= np.maximum(np.linalg.norm(jute_nvec, axis=-1, keepdims=True), 1e-6)
    jute_nor = jute_nvec * 0.5 + 0.5

    reed_raw_d = load_rgba_topdown(cache / "reed_roof_03" / "Diffuse.png", 1024)[280:620, :, :3]
    reed_raw_n = load_rgba_topdown(cache / "reed_roof_03" / "nor_gl.png", 1024)[280:620, :, :3]
    reed_raw_r = load_rgba_topdown(cache / "reed_roof_03" / "Rough.png", 1024)[280:620, :, 0]
    reed_raw_a = load_rgba_topdown(cache / "reed_roof_03" / "AO.png", 1024)[280:620, :, 0]
    reed_n_flip = reed_raw_n[::-1].copy()
    reed_n_flip[..., 1] = 1.0 - reed_n_flip[..., 1]
    tile_d = np.concatenate([reed_raw_d, reed_raw_d[::-1]], axis=0)
    tile_n = np.concatenate([reed_raw_n, reed_n_flip], axis=0)
    tile_r = np.concatenate([reed_raw_r, reed_raw_r[::-1]], axis=0)
    tile_a = np.concatenate([reed_raw_a, reed_raw_a[::-1]], axis=0)
    ru = (np.linspace(0, 1.5, INNER, endpoint=False) % 1.0 * tile_d.shape[1]).astype(np.int32)
    rv = (np.linspace(0, 2.0, INNER, endpoint=False) % 1.0 * tile_d.shape[0]).astype(np.int32)
    reed_rgb = tile_d[rv[:, None], ru[None, :]]
    reed_nor = tile_n[rv[:, None], ru[None, :]].copy()
    reed_nor[..., 1] = 1.0 - reed_nor[..., 1]
    reed_rgh = tile_r[rv[:, None], ru[None, :]]
    reed_ao = tile_a[rv[:, None], ru[None, :]]
    reed_lin = srgb_to_linear(reed_rgb) * np.array([0.82, 0.70, 0.52], dtype=np.float32)
    reed_rgb = linear_to_srgb(np.clip(reed_lin, 0.0, 1.0))

    rock_rgb, rock_nor, rock_rgh, rock_ao = load_scan_tiled(cache / "rock_08", tile_repeat=1.2)
    rock_lin = srgb_to_linear(rock_rgb) * np.array([0.74, 0.76, 0.74], dtype=np.float32)
    rock_rgb = linear_to_srgb(np.clip(rock_lin, 0.0, 1.0))

    leaves_rgb, leaves_nor, leaves_rgh, leaves_ao = load_scan_tiled(cache / "forest_leaves_02", tile_repeat=1.4)
    litter_lin = srgb_to_linear(leaves_rgb)
    litter_lin = 0.4 * litter_lin + 0.6 * (litter_lin @ np.array([0.2126, 0.7152, 0.0722], dtype=np.float32))[..., None]
    ochre_lin = litter_lin * np.array([0.66, 0.54, 0.37], dtype=np.float32)
    brown_rgb = linear_to_srgb(np.clip(litter_lin * np.array([0.50, 0.40, 0.30], dtype=np.float32), 0.0, 1.0))
    red_lin = litter_lin * np.array([0.60, 0.42, 0.31], dtype=np.float32)
    under_lin = litter_lin * np.array([0.62, 0.56, 0.40], dtype=np.float32)

    ma = read_atlas_set("meadow_additions_v004")
    stamp_cell(ma, "daisy", jute_rgb, jute_nor, jute_rgh, jute_ao)
    stamp_cell(ma, "stem", reed_rgb, reed_nor, reed_rgh, reed_ao)
    stamp_cell(ma, "leaf_ochre", rock_rgb, rock_nor, rock_rgh, rock_ao)
    stamp_cell(ma, "leaf_brown", brown_rgb, leaves_nor, leaves_rgh, leaves_ao)
    stamp_cell(ma, "fence_wood", wood_rgb, wood_nor, wood_rgh, wood_ao)
    stamp_cell(ma, "fence_end", end_rgb, end_nor, end_rgh, end_ao)
    dead_lin = srgb_to_linear(leaves_rgb) * np.array([0.92, 0.78, 0.64], dtype=np.float32)
    stamp_cell(ma, "leaf_red", linear_to_srgb(np.clip(dead_lin, 0.0, 1.0)), leaves_nor, leaves_rgh, leaves_ao)
    write_atlas_set("meadow_additions_v004", ma)

    gd = read_atlas_set("ground_detail")
    stamp_cell(gd, "fence_wood", wood_rgb, wood_nor, wood_rgh, wood_ao)
    stamp_cell(gd, "fence_end", end_rgb, end_nor, end_rgh, end_ao)
    copy_cell(gd, "twig_bark", "lichen_bark")
    stamp_cell(gd, "leaf_ochre", linear_to_srgb(np.clip(ochre_lin, 0.0, 1.0)), leaves_nor, leaves_rgh, leaves_ao)
    stamp_cell(gd, "leaf_brown", brown_rgb, leaves_nor, leaves_rgh, leaves_ao)
    stamp_cell(gd, "leaf_red", linear_to_srgb(np.clip(red_lin, 0.0, 1.0)), leaves_nor, leaves_rgh, leaves_ao)
    stamp_cell(gd, "leaf_under", linear_to_srgb(np.clip(under_lin, 0.0, 1.0)), leaves_nor, leaves_rgh, leaves_ao)
    write_atlas_set("ground_detail", gd)

    print("[upgrade_ground_detail_atlases] Upgraded meadow_additions_v004 & ground_detail 2K atlases.")


if __name__ == "__main__":
    main()
