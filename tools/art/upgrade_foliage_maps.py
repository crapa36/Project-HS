"""Rework foliage grass & leaf atlas normals (photo vein/blade relief) and roughness.

Run with Blender 5.2:
  blender -b --python tools/art/upgrade_foliage_maps.py -- <ph_cache_dir>

Scan ids come from tools/art/scan_sources.json.
"""

import json
import pathlib
import struct
import sys
import zlib
import bpy
import numpy as np

ROOT = pathlib.Path(__file__).resolve().parents[2]
ENV_TEX = ROOT / "ContentSource" / "Textures" / "Environment"
TEX_DIR = ENV_TEX / "textures"
BAKED_DIR = ENV_TEX / "baked"
MANIFEST = ENV_TEX / "project_hs_environment_materials_v9_LEAN.json"
EDGE = 2048
LEAF_SCAN = json.loads((ROOT / "tools" / "art" / "scan_sources.json").read_text(encoding="utf-8"))["foliage"]["leaf_micro"]


def parse_cache_dir():
    if "--" in sys.argv:
        idx = sys.argv.index("--")
        if idx + 1 < len(sys.argv):
            return pathlib.Path(sys.argv[idx + 1])
    raise RuntimeError("Pass <ph_cache_dir> after --")


def write_png(path: pathlib.Path, arr: np.ndarray, channels: int):
    arr = np.ascontiguousarray(arr, dtype=np.uint8)
    if channels == 1 and arr.ndim == 3:
        arr = arr[..., 0]
    h, w = arr.shape[:2]
    padded = np.empty((h, w * channels + 1), dtype=np.uint8)
    padded[:, 0] = 0
    padded[:, 1:] = arr.reshape(h, w * channels)
    color_type = {1: 0, 3: 2, 4: 6}[channels]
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


def read_png_rgba_exact(path: pathlib.Path) -> np.ndarray:
    img = bpy.data.images.load(str(path), check_existing=False)
    img.colorspace_settings.name = "Non-Color"
    w, h = img.size[0], img.size[1]
    buf = np.empty(w * h * 4, dtype=np.float32)
    img.pixels.foreach_get(buf)
    bpy.data.images.remove(img)
    arr = buf.reshape(h, w, 4)[::-1]
    return np.clip(np.round(arr * 255.0), 0, 255).astype(np.uint8)


def load_leaf_scan_micro(cache: pathlib.Path):
    img = bpy.data.images.load(str(cache / LEAF_SCAN / "nor_gl.png"), check_existing=False)
    img.colorspace_settings.name = "Non-Color"
    w, h = img.size[0], img.size[1]
    buf = np.empty(w * h * 4, dtype=np.float32)
    img.pixels.foreach_get(buf)
    bpy.data.images.remove(img)
    nor_gl = buf.reshape(h, w, 4)[::-1, :, :3]
    tile_x = np.arange(EDGE) % w
    tile_y = np.arange(EDGE) % h
    tiled = nor_gl[tile_y[:, None], tile_x[None, :]].copy()
    tiled[..., 1] = 1.0 - tiled[..., 1]
    vec = tiled * 2.0 - 1.0
    vec /= np.maximum(np.linalg.norm(vec, axis=-1, keepdims=True), 1e-6)
    return vec


def srgb_to_linear(u8: np.ndarray) -> np.ndarray:
    c = u8.astype(np.float32) / 255.0
    return np.where(c <= 0.04045, c / 12.92, np.power((c + 0.055) / 1.055, 2.4))


def linear_to_srgb_u8(lin: np.ndarray) -> np.ndarray:
    c = np.clip(lin, 0.0, 1.0)
    s = np.where(c <= 0.0031308, c * 12.92, 1.055 * np.power(np.maximum(c, 1e-8), 1.0 / 2.4) - 0.055)
    return np.clip(np.round(s * 255.0), 0, 255).astype(np.uint8)


def rnm_blend_dx(base_vec: np.ndarray, micro_vec: np.ndarray, strength: float) -> np.ndarray:
    b = micro_vec.copy()
    b[..., 0] *= strength
    b[..., 1] *= strength
    b /= np.maximum(np.linalg.norm(b, axis=-1, keepdims=True), 1e-6)
    t = base_vec.copy()
    t[..., 2] += 1.0
    u = b.copy()
    u[..., 0] = -u[..., 0]
    u[..., 1] = -u[..., 1]
    d = t * (np.sum(t * u, axis=-1, keepdims=True) / np.maximum(t[..., 2:3], 1e-4)) - u
    return d / np.maximum(np.linalg.norm(d, axis=-1, keepdims=True), 1e-6)


def distance_to_edge(mask: np.ndarray, max_dist: int = 22) -> np.ndarray:
    dist = np.where(mask, float(max_dist), 0.0).astype(np.float32)
    for _ in range(max_dist):
        nbr_min = np.minimum.reduce([
            np.pad(dist[:-1, :], ((1, 0), (0, 0)), constant_values=0),
            np.pad(dist[1:, :], ((0, 1), (0, 0)), constant_values=0),
            np.pad(dist[:, :-1], ((0, 0), (1, 0)), constant_values=0),
            np.pad(dist[:, 1:], ((0, 0), (0, 1)), constant_values=0),
        ]) + 1.0
        nbr_diag = np.minimum.reduce([
            np.pad(dist[:-1, :-1], ((1, 0), (1, 0)), constant_values=0),
            np.pad(dist[:-1, 1:], ((1, 0), (0, 1)), constant_values=0),
            np.pad(dist[1:, :-1], ((0, 1), (1, 0)), constant_values=0),
            np.pad(dist[1:, 1:], ((0, 1), (0, 1)), constant_values=0),
        ]) + 1.414
        dist = np.where(mask, np.minimum(dist, np.minimum(nbr_min, nbr_diag)), 0.0)
    return dist


def upgrade_grass_page(page: int, entries, micro_vec: np.ndarray):
    bc_path = TEX_DIR / f"foliage_grass_atlas_{page}_basecolor.png"
    rgba = read_png_rgba_exact(bc_path)
    alpha = rgba[..., 3]
    mask = alpha >= 16

    lin = srgb_to_linear(rgba[..., :3])
    lum = 0.2126 * lin[..., 0] + 0.7152 * lin[..., 1] + 0.0722 * lin[..., 2]
    dist = distance_to_edge(mask, max_dist=14)
    dist_norm = np.clip(dist / 6.0, 0.0, 1.0)
    y_grid, x_grid = np.mgrid[0:EDGE, 0:EDGE].astype(np.float32)
    rib_wave = 0.015 * np.sin(x_grid * 0.55 + y_grid * 0.14)
    blade_h = (1.0 - np.power(1.0 - dist_norm, 2.0)) * 0.48 + lum * 0.42 + rib_wave * dist_norm

    dy, dx = np.gradient(blade_h)
    interior = distance_to_edge(mask, max_dist=3) >= 1.4
    dx = np.where(interior, dx, dx * 0.35)
    dy = np.where(interior, dy, dy * 0.35)
    base_n = np.stack((-dx * 3.0, -dy * 3.0, np.ones_like(dx)), axis=-1)
    base_n /= np.maximum(np.linalg.norm(base_n, axis=-1, keepdims=True), 1e-6)

    n_dx = rnm_blend_dx(base_n, micro_vec, strength=0.14)
    n_dx = np.where(mask[..., None], n_dx, np.array([0.0, 0.0, 1.0], dtype=np.float32))
    n_u8 = np.clip(np.round((n_dx * 0.5 + 0.5) * 255.0), 0, 255).astype(np.uint8)

    rgh = np.clip(0.73 - 0.11 * dist_norm - 0.08 * np.clip(lum * 2.5, 0.0, 1.0), 0.54, 0.78)
    rgh_u8 = np.clip(np.round(rgh * 255.0), 0, 255).astype(np.uint8)[..., None]

    write_png(BAKED_DIR / f"foliage_grass_atlas_{page}_normal.png", n_u8, 3)
    write_png(TEX_DIR / f"foliage_grass_atlas_{page}_roughness.png", rgh_u8, 1)
    print(f"[upgrade_foliage_maps] Upgraded grass page {page} (basecolor/alpha untouched).")


def upgrade_leaf_page(page: int, entries, micro_vec: np.ndarray):
    bc_path = TEX_DIR / f"foliage_leaf_atlas_{page}_basecolor.png"
    rgba = read_png_rgba_exact(bc_path)
    orig_alpha = rgba[..., 3].copy()
    mask = orig_alpha >= 16

    lin = srgb_to_linear(rgba[..., :3])
    lum = 0.2126 * lin[..., 0] + 0.7152 * lin[..., 1] + 0.0722 * lin[..., 2]

    lifted_lin = np.where(
        mask[..., None],
        np.clip(lin * 1.14 + 0.008 * np.array([0.85, 1.05, 0.70], dtype=np.float32), 0.0, 0.85),
        lin,
    )
    new_rgb_u8 = linear_to_srgb_u8(lifted_lin)
    new_rgba = np.dstack((new_rgb_u8, orig_alpha))
    assert np.array_equal(new_rgba[..., 3], orig_alpha), "Leaf alpha invariant violated!"

    dist = distance_to_edge(mask, max_dist=18)
    dist_norm = np.clip(dist / 12.0, 0.0, 1.0)
    interior = dist >= 1.5

    y_g, x_g = np.mgrid[0:EDGE, 0:EDGE].astype(np.float32)
    vein_field = np.zeros((EDGE, EDGE), dtype=np.float32)
    for e_page, rx, ry, rw, rh, species in entries:
        if e_page != page:
            continue
        cx = rx + rw * 0.5
        ly = (y_g[ry:ry + rh, rx:rx + rw] - ry) / max(rh, 1.0)
        lx = (x_g[ry:ry + rh, rx:rx + rw] - cx) / max(rw * 0.5, 1.0)
        herringbone = 0.06 * np.sin((np.abs(lx) * 5.0 + ly * 6.0) * 6.28318)
        midrib = 0.12 * np.exp(-((lx * rw * 0.5) / 6.0) ** 2)
        vein_field[ry:ry + rh, rx:rx + rw] = (herringbone + midrib) * dist_norm[ry:ry + rh, rx:rx + rw]

    leaf_h = lum * 0.42 + dist_norm * 0.25 + vein_field
    dy, dx = np.gradient(leaf_h)
    dx = np.where(interior, dx, dx * 0.25)
    dy = np.where(interior, dy, dy * 0.25)
    base_n = np.stack((-dx * 5.8, -dy * 5.8, np.ones_like(dx)), axis=-1)
    base_n /= np.maximum(np.linalg.norm(base_n, axis=-1, keepdims=True), 1e-6)

    n_dx = rnm_blend_dx(base_n, micro_vec, strength=0.36)
    n_dx = np.where(mask[..., None], n_dx, np.array([0.0, 0.0, 1.0], dtype=np.float32))
    n_u8 = np.clip(np.round((n_dx * 0.5 + 0.5) * 255.0), 0, 255).astype(np.uint8)

    rgh = np.clip(0.58 - 0.12 * np.clip(lum * 3.0, 0.0, 1.0) - 0.06 * dist_norm, 0.38, 0.68)
    rgh_u8 = np.clip(np.round(rgh * 255.0), 0, 255).astype(np.uint8)[..., None]

    write_png(bc_path, new_rgba, 4)
    write_png(BAKED_DIR / f"foliage_leaf_atlas_{page}_normal.png", n_u8, 3)
    write_png(TEX_DIR / f"foliage_leaf_atlas_{page}_roughness.png", rgh_u8, 1)
    print(f"[upgrade_foliage_maps] Upgraded leaf page {page} (alpha byte-for-byte preserved).")


def main():
    cache = parse_cache_dir()
    with open(MANIFEST, "r", encoding="utf-8") as f:
        manifest = json.load(f)

    grass_entries = manifest["foliage"]["grass"]["entries"]
    leaf_entries = manifest["foliage"]["leaf"]["entries"]

    micro_vec = load_leaf_scan_micro(cache)

    for page in range(2):
        upgrade_grass_page(page, grass_entries, micro_vec)
    for page in range(3):
        upgrade_leaf_page(page, leaf_entries, micro_vec)
    print("[upgrade_foliage_maps] Completed all foliage grass & leaf maps.")


if __name__ == "__main__":
    main()
