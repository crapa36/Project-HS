"""Upgrade 2K wood planks (nail-free rough_wood) and distinct 2K Oak & Zelkova tree barks.

Run with Blender 5.2:
  blender -b --python tools/art/props/upgrade_wood_and_bark.py -- <ph_cache_dir>

Scan ids come from tools/art/scan_sources.json.
"""

import json
import pathlib
import struct
import sys
import zlib
import bpy
import numpy as np

ROOT = pathlib.Path(__file__).resolve().parents[3]
ENV_TEX = ROOT / "ContentSource" / "Textures" / "Environment"
TEX_DIR = ENV_TEX / "textures"
BAKED_DIR = ENV_TEX / "baked"
TARGET_EDGE = 2048
SCANS = json.loads((ROOT / "tools" / "art" / "scan_sources.json").read_text(encoding="utf-8"))["wood_and_bark"]


def parse_cache_dir():
    if "--" in sys.argv:
        idx = sys.argv.index("--")
        if idx + 1 < len(sys.argv):
            return pathlib.Path(sys.argv[idx + 1])
    raise RuntimeError("Pass <ph_cache_dir> after --")


def write_png_rgb8(path: pathlib.Path, rgb_uint8: np.ndarray):
    arr = np.ascontiguousarray(rgb_uint8, dtype=np.uint8)
    h, w, c = arr.shape
    assert c == 3
    padded = np.empty((h, w * 3 + 1), dtype=np.uint8)
    padded[:, 0] = 0
    padded[:, 1:] = arr.reshape(h, w * 3)
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)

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
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def load_image_topdown(path: pathlib.Path, edge: int = TARGET_EDGE) -> np.ndarray:
    img = bpy.data.images.load(str(path), check_existing=False)
    img.colorspace_settings.name = "Non-Color"
    if img.size[0] != edge or img.size[1] != edge:
        img.scale(edge, edge)
    buf = np.empty(edge * edge * 4, dtype=np.float32)
    img.pixels.foreach_get(buf)
    bpy.data.images.remove(img)
    # Blender stores pixels bottom-up; flip to top-down row order
    return buf.reshape(edge, edge, 4)[::-1, :, :3].copy()


def srgb_to_linear(c: np.ndarray) -> np.ndarray:
    c = np.clip(c, 0.0, 1.0)
    return np.where(c <= 0.04045, c / 12.92, np.power((c + 0.055) / 1.055, 2.4))


def linear_to_srgb(c: np.ndarray) -> np.ndarray:
    c = np.clip(c, 0.0, 1.0)
    return np.where(c <= 0.0031308, c * 12.92, 1.055 * np.power(np.maximum(c, 1e-8), 1.0 / 2.4) - 0.055)


def binomial_blur_9(img: np.ndarray) -> np.ndarray:
    k = np.array([1, 8, 28, 56, 70, 56, 28, 8, 1], dtype=np.float32) / 256.0
    pad = 4
    tmp = np.zeros_like(img, dtype=np.float32)
    for i, wgt in enumerate(k):
        tmp += wgt * np.roll(img, shift=i - pad, axis=1)
    out = np.zeros_like(img, dtype=np.float32)
    for i, wgt in enumerate(k):
        out += wgt * np.roll(tmp, shift=i - pad, axis=0)
    return out


def normalize_vecs(v: np.ndarray) -> np.ndarray:
    return v / np.maximum(np.linalg.norm(v, axis=-1, keepdims=True), 1e-6)


def env_rnm(a: np.ndarray, b: np.ndarray) -> np.ndarray:
    t = a.copy()
    t[..., 2] += 1.0
    u = b.copy()
    u[..., 0] = -u[..., 0]
    u[..., 1] = -u[..., 1]
    dot_tu = np.sum(t * u, axis=-1, keepdims=True)
    d = t * (dot_tu / np.maximum(t[..., 2:3], 1e-4)) - u
    return normalize_vecs(d)


def rnm_split_from_opengl(nor_gl: np.ndarray):
    nor_dx = nor_gl.copy()
    nor_dx[..., 1] = 1.0 - nor_dx[..., 1]
    f = normalize_vecs(nor_dx * 2.0 - 1.0)
    b = normalize_vecs(binomial_blur_9(f))
    b_inv = b.copy()
    b_inv[..., 0] = -b_inv[..., 0]
    b_inv[..., 1] = -b_inv[..., 1]
    d = normalize_vecs(env_rnm(b_inv, f))
    return (
        np.clip(np.round((b * 0.5 + 0.5) * 255.0), 0, 255).astype(np.uint8),
        np.clip(np.round((d * 0.5 + 0.5) * 255.0), 0, 255).astype(np.uint8),
    )


def rotate_cw_if_vertical_planks(rgb, srf, nor_gl):
    row_std = np.std(rgb.mean(axis=(1, 2)))
    col_std = np.std(rgb.mean(axis=(0, 2)))
    if col_std > row_std * 1.15:
        print(f"[upgrade_wood_and_bark] Rotating plank scan 90 deg CCW (col_std={col_std:.4f} > row_std={row_std:.4f})")
        rgb = np.rot90(rgb, k=1)
        srf = np.rot90(srf, k=1)
        n = nor_gl * 2.0 - 1.0
        n_rot = np.rot90(n, k=1).copy()
        nx_old = n_rot[..., 0].copy()
        ny_old = n_rot[..., 1].copy()
        n_rot[..., 0] = -ny_old
        n_rot[..., 1] = nx_old
        nor_gl = np.clip(n_rot * 0.5 + 0.5, 0.0, 1.0)
    return rgb, srf, nor_gl


def process_material(scan_dir: pathlib.Path, out_base, out_srf, out_norm, out_detail,
                     target_median_lin: float | None = None, align_horizontal_planks: bool = False,
                     compress_highlights: float | None = None):
    diff_srgb = load_image_topdown(scan_dir / "Diffuse.png")
    nor_gl = load_image_topdown(scan_dir / "nor_gl.png")
    rgh = load_image_topdown(scan_dir / "Rough.png")[..., 0]
    ao = load_image_topdown(scan_dir / "AO.png")[..., 0]

    srf = np.zeros((TARGET_EDGE, TARGET_EDGE, 3), dtype=np.float32)
    srf[..., 0] = np.clip(rgh, 0.0, 1.0)
    srf[..., 1] = np.clip(ao, 0.0, 1.0)

    if align_horizontal_planks:
        diff_srgb, srf, nor_gl = rotate_cw_if_vertical_planks(diff_srgb, srf, nor_gl)

    if target_median_lin is not None:
        lin = srgb_to_linear(diff_srgb)
        lum = 0.2126 * lin[..., 0] + 0.7152 * lin[..., 1] + 0.0722 * lin[..., 2]
        med = float(np.median(lum))
        gain = np.clip(target_median_lin / max(med, 1e-4), 0.5, 2.2)
        lin = np.clip(lin * gain, 0.0, 1.0)
        if compress_highlights is not None:
            lin = lin / (1.0 + np.maximum(lin - compress_highlights, 0.0) * 2.5)
        diff_srgb = linear_to_srgb(lin)
        print(f"[upgrade_wood_and_bark] Adjusted median linear {med:.3f} -> {target_median_lin:.3f} (gain={gain:.3f})")

    b_u8, d_u8 = rnm_split_from_opengl(nor_gl)
    write_png_rgb8(out_base, np.clip(np.round(diff_srgb * 255.0), 0, 255).astype(np.uint8))
    write_png_rgb8(out_srf, np.clip(np.round(srf * 255.0), 0, 255).astype(np.uint8))
    write_png_rgb8(out_norm, b_u8)
    write_png_rgb8(out_detail, d_u8)


def main():
    cache = parse_cache_dir()

    process_material(
        cache / SCANS["planks"],
        TEX_DIR / "mesh_plank_basecolor.png",
        TEX_DIR / "mesh_plank_surface_ra.png",
        TEX_DIR / "mesh_plank_normal.png",
        TEX_DIR / "mesh_plank_detail_normal.png",
        target_median_lin=0.215,
        align_horizontal_planks=True,
    )

    process_material(
        cache / SCANS["oak_bark"],
        TEX_DIR / "mesh_bark_oak_basecolor.png",
        TEX_DIR / "mesh_bark_oak_surface_ra.png",
        BAKED_DIR / "bark_oak_normal.png",
        BAKED_DIR / "bark_oak_detail.png",
        target_median_lin=0.13,
        compress_highlights=0.18,
    )

    process_material(
        cache / SCANS["zelkova_bark"],
        TEX_DIR / "mesh_bark_zelkova_basecolor.png",
        TEX_DIR / "mesh_bark_zelkova_surface_ra.png",
        BAKED_DIR / "bark_zelkova_normal.png",
        BAKED_DIR / "bark_zelkova_detail.png",
        target_median_lin=0.155,
    )
    print("[upgrade_wood_and_bark] Completed planks, oak bark, and zelkova bark.")


if __name__ == "__main__":
    main()
