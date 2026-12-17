"""Bake 4K PBR textures (basecolor, surface, normal, RNM detail_normal) for rock_0..3.

Run with Blender 5.2:
  blender -b ContentSource/Models/Environment/project_hs_environment_v9_baked.blend \
      --python tools/art/bake_rocks_4k.py -- <ph_cache_dir>

Scan ids come from tools/art/scan_sources.json.
"""

import json
import os
import pathlib
import struct
import sys
import zlib
import bpy
import numpy as np

ROOT = pathlib.Path(__file__).resolve().parents[2]
ENV_TEX = ROOT / "ContentSource" / "Textures" / "Environment"
BAKED_DIR = ENV_TEX / "baked"
TEX_DIR = ENV_TEX / "textures"

SCANS = json.loads((ROOT / "tools" / "art" / "scan_sources.json").read_text(encoding="utf-8"))["rocks"]
ROCK_SCANS = [
    ("rock_0", 1.35, 1.0, (0.42, (0.92, 0.94, 0.98))),
    ("rock_1", 1.35, 1.0, None),
    ("rock_2", 1.45, 1.0, None),
    ("rock_3", 1.45, 1.0, None),
]
EDGE = 4096
TILE_METER = 1.6


def parse_cache_dir():
    if "--" in sys.argv:
        idx = sys.argv.index("--")
        if idx + 1 < len(sys.argv):
            return pathlib.Path(sys.argv[idx + 1])
    raise RuntimeError("Pass <ph_cache_dir> after --")


def write_png_rgb8(path: pathlib.Path, rgb_uint8: np.ndarray):
    arr = np.ascontiguousarray(rgb_uint8, dtype=np.uint8)
    h, w, c = arr.shape
    assert c == 3, f"Expected RGB8, got shape {arr.shape}"

    def chunk(kind: bytes, payload: bytes) -> bytes:
        return (
            struct.pack(">I", len(payload))
            + kind
            + payload
            + struct.pack(">I", zlib.crc32(kind + payload) & 0xFFFFFFFF)
        )

    padded = np.empty((h, w * 3 + 1), dtype=np.uint8)
    padded[:, 0] = 0
    padded[:, 1:] = arr.reshape(h, w * 3)
    raw = padded.tobytes()
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    data = (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", ihdr)
        + chunk(b"IDAT", zlib.compress(raw, 5))
        + chunk(b"IEND", b"")
    )
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def linear_to_srgb(lin: np.ndarray) -> np.ndarray:
    x = np.clip(lin, 0.0, 1.0)
    return np.where(x <= 0.0031308, x * 12.92, 1.055 * np.power(np.maximum(x, 1e-8), 1.0 / 2.4) - 0.055)


def binomial_blur_9(img: np.ndarray) -> np.ndarray:
    k = np.array([1, 8, 28, 56, 70, 56, 28, 8, 1], dtype=np.float32) / 256.0
    pad = 4
    tmp = np.zeros_like(img, dtype=np.float32)
    h, w, c = img.shape
    for i, wgt in enumerate(k):
        shift = i - pad
        tmp += wgt * np.roll(img, shift=shift, axis=1)
    out = np.zeros_like(img, dtype=np.float32)
    for i, wgt in enumerate(k):
        shift = i - pad
        out += wgt * np.roll(tmp, shift=shift, axis=0)
    return out


def env_rnm(a: np.ndarray, b: np.ndarray) -> np.ndarray:
    t = a.copy()
    t[..., 2] += 1.0
    u = b.copy()
    u[..., 0] = -u[..., 0]
    u[..., 1] = -u[..., 1]
    dot_tu = np.sum(t * u, axis=-1, keepdims=True)
    d = t * (dot_tu / np.maximum(t[..., 2:3], 1e-4)) - u
    n = np.linalg.norm(d, axis=-1, keepdims=True)
    return d / np.maximum(n, 1e-6)


def normalize_vecs(v: np.ndarray) -> np.ndarray:
    n = np.linalg.norm(v, axis=-1, keepdims=True)
    out = v / np.maximum(n, 1e-6)
    return out


def build_box_emit_material(name: str, img_a, img_b=None, scale: float = 1.0, is_surface: bool = False):
    mat = bpy.data.materials.new(name=name)
    mat.use_nodes = True
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    em = nt.nodes.new("ShaderNodeEmission")
    nt.links.new(em.outputs["Emission"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")
    mp = nt.nodes.new("ShaderNodeMapping")
    mp.inputs["Scale"].default_value = (scale, scale, scale)
    nt.links.new(tc.outputs["Object"], mp.inputs["Vector"])

    tex_a = nt.nodes.new("ShaderNodeTexImage")
    tex_a.image = img_a
    tex_a.projection = "BOX"
    tex_a.projection_blend = 0.25
    nt.links.new(mp.outputs["Vector"], tex_a.inputs["Vector"])

    if not is_surface:
        nt.links.new(tex_a.outputs["Color"], em.inputs["Color"])
    else:
        tex_b = nt.nodes.new("ShaderNodeTexImage")
        tex_b.image = img_b
        tex_b.projection = "BOX"
        tex_b.projection_blend = 0.25
        nt.links.new(mp.outputs["Vector"], tex_b.inputs["Vector"])

        comb = nt.nodes.new("ShaderNodeCombineColor")
        nt.links.new(tex_a.outputs["Color"], comb.inputs["Red"])
        nt.links.new(tex_b.outputs["Color"], comb.inputs["Green"])
        comb.inputs["Blue"].default_value = 0.0
        nt.links.new(comb.outputs["Color"], em.inputs["Color"])
    return mat


def add_vec_math(nt, op, a=None, b=None):
    n = nt.nodes.new("ShaderNodeVectorMath")
    n.operation = op
    if a is not None:
        nt.links.new(a, n.inputs[0])
    if b is not None:
        nt.links.new(b, n.inputs[1])
    return n


def build_triplanar_normal_material(name: str, nor_img, scale: float = 1.0, strength: float = 1.0):
    mat = bpy.data.materials.new(name=name)
    mat.use_nodes = True
    nt = mat.node_tree
    nt.nodes.clear()

    out = nt.nodes.new("ShaderNodeOutputMaterial")
    bsdf = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])

    tc = nt.nodes.new("ShaderNodeTexCoord")
    geom = nt.nodes.new("ShaderNodeNewGeometry")

    n_to_obj = nt.nodes.new("ShaderNodeVectorTransform")
    n_to_obj.vector_type = "NORMAL"
    n_to_obj.convert_from = "WORLD"
    n_to_obj.convert_to = "OBJECT"
    nt.links.new(geom.outputs["Normal"], n_to_obj.inputs["Vector"])

    sep_p = nt.nodes.new("ShaderNodeSeparateXYZ")
    p_scaled = add_vec_math(nt, "SCALE", tc.outputs["Object"])
    p_scaled.inputs["Scale"].default_value = scale
    nt.links.new(p_scaled.outputs["Vector"], sep_p.inputs["Vector"])

    sep_n = nt.nodes.new("ShaderNodeSeparateXYZ")
    nt.links.new(n_to_obj.outputs["Vector"], sep_n.inputs["Vector"])

    abs_n = add_vec_math(nt, "ABSOLUTE", n_to_obj.outputs["Vector"])
    sep_abs = nt.nodes.new("ShaderNodeSeparateXYZ")
    nt.links.new(abs_n.outputs["Vector"], sep_abs.inputs["Vector"])

    def make_pow4(sock):
        m1 = nt.nodes.new("ShaderNodeMath")
        m1.operation = "POWER"
        m1.inputs[1].default_value = 4.0
        nt.links.new(sock, m1.inputs[0])
        return m1.outputs["Value"]

    wx = make_pow4(sep_abs.outputs["X"])
    wy = make_pow4(sep_abs.outputs["Y"])
    wz = make_pow4(sep_abs.outputs["Z"])

    add_xy = nt.nodes.new("ShaderNodeMath")
    add_xy.operation = "ADD"
    nt.links.new(wx, add_xy.inputs[0])
    nt.links.new(wy, add_xy.inputs[1])
    add_xyz = nt.nodes.new("ShaderNodeMath")
    add_xyz.operation = "ADD"
    nt.links.new(add_xy.outputs["Value"], add_xyz.inputs[0])
    nt.links.new(wz, add_xyz.inputs[1])
    w_sum = nt.nodes.new("ShaderNodeMath")
    w_sum.operation = "MAXIMUM"
    w_sum.inputs[1].default_value = 1e-5
    nt.links.new(add_xyz.outputs["Value"], w_sum.inputs[0])

    def norm_w(wsock):
        d = nt.nodes.new("ShaderNodeMath")
        d.operation = "DIVIDE"
        nt.links.new(wsock, d.inputs[0])
        nt.links.new(w_sum.outputs["Value"], d.inputs[1])
        return d.outputs["Value"]

    nwx, nwy, nwz = norm_w(wx), norm_w(wy), norm_w(wz)

    def sample_plane(u_sock, v_sock):
        comb_uv = nt.nodes.new("ShaderNodeCombineXYZ")
        nt.links.new(u_sock, comb_uv.inputs["X"])
        nt.links.new(v_sock, comb_uv.inputs["Y"])
        tex = nt.nodes.new("ShaderNodeTexImage")
        tex.image = nor_img
        nt.links.new(comb_uv.outputs["Vector"], tex.inputs["Vector"])
        mul = add_vec_math(nt, "MULTIPLY", tex.outputs["Color"])
        mul.inputs[1].default_value = (2.0, 2.0, 2.0)
        sub = add_vec_math(nt, "SUBTRACT", mul.outputs["Vector"])
        sub.inputs[1].default_value = (1.0, 1.0, 1.0)
        sep_t = nt.nodes.new("ShaderNodeSeparateXYZ")
        nt.links.new(sub.outputs["Vector"], sep_t.inputs["Vector"])
        if strength != 1.0:
            sx = nt.nodes.new("ShaderNodeMath"); sx.operation = "MULTIPLY"; sx.inputs[1].default_value = strength
            sy = nt.nodes.new("ShaderNodeMath"); sy.operation = "MULTIPLY"; sy.inputs[1].default_value = strength
            nt.links.new(sep_t.outputs["X"], sx.inputs[0])
            nt.links.new(sep_t.outputs["Y"], sy.inputs[0])
            return sx.outputs["Value"], sy.outputs["Value"], sep_t.outputs["Z"]
        return sep_t.outputs["X"], sep_t.outputs["Y"], sep_t.outputs["Z"]

    def math_add(a, b):
        n = nt.nodes.new("ShaderNodeMath"); n.operation = "ADD"
        nt.links.new(a, n.inputs[0]); nt.links.new(b, n.inputs[1])
        return n.outputs["Value"]

    def math_mul(a, b):
        n = nt.nodes.new("ShaderNodeMath"); n.operation = "MULTIPLY"
        nt.links.new(a, n.inputs[0]); nt.links.new(b, n.inputs[1])
        return n.outputs["Value"]

    tx, ty, tz = sample_plane(sep_p.outputs["Y"], sep_p.outputs["Z"])
    vec_x = nt.nodes.new("ShaderNodeCombineXYZ")
    nt.links.new(math_mul(tz, sep_n.outputs["X"]), vec_x.inputs["X"])
    nt.links.new(math_add(tx, sep_n.outputs["Y"]), vec_x.inputs["Y"])
    nt.links.new(math_add(ty, sep_n.outputs["Z"]), vec_x.inputs["Z"])

    tx, ty, tz = sample_plane(sep_p.outputs["X"], sep_p.outputs["Z"])
    vec_y = nt.nodes.new("ShaderNodeCombineXYZ")
    nt.links.new(math_add(tx, sep_n.outputs["X"]), vec_y.inputs["X"])
    nt.links.new(math_mul(tz, sep_n.outputs["Y"]), vec_y.inputs["Y"])
    nt.links.new(math_add(ty, sep_n.outputs["Z"]), vec_y.inputs["Z"])

    tx, ty, tz = sample_plane(sep_p.outputs["X"], sep_p.outputs["Y"])
    vec_z = nt.nodes.new("ShaderNodeCombineXYZ")
    nt.links.new(math_add(tx, sep_n.outputs["X"]), vec_z.inputs["X"])
    nt.links.new(math_add(ty, sep_n.outputs["Y"]), vec_z.inputs["Y"])
    nt.links.new(math_mul(tz, sep_n.outputs["Z"]), vec_z.inputs["Z"])

    sx_v = add_vec_math(nt, "SCALE", vec_x.outputs["Vector"])
    nt.links.new(nwx, sx_v.inputs["Scale"])
    sy_v = add_vec_math(nt, "SCALE", vec_y.outputs["Vector"])
    nt.links.new(nwy, sy_v.inputs["Scale"])
    sz_v = add_vec_math(nt, "SCALE", vec_z.outputs["Vector"])
    nt.links.new(nwz, sz_v.inputs["Scale"])

    sum_xy = add_vec_math(nt, "ADD", sx_v.outputs["Vector"], sy_v.outputs["Vector"])
    sum_xyz = add_vec_math(nt, "ADD", sum_xy.outputs["Vector"], sz_v.outputs["Vector"])
    n_norm = add_vec_math(nt, "NORMALIZE", sum_xyz.outputs["Vector"])

    n_to_world = nt.nodes.new("ShaderNodeVectorTransform")
    n_to_world.vector_type = "NORMAL"
    n_to_world.convert_from = "OBJECT"
    n_to_world.convert_to = "WORLD"
    nt.links.new(n_norm.outputs["Vector"], n_to_world.inputs["Vector"])
    nt.links.new(n_to_world.outputs["Vector"], bsdf.inputs["Normal"])
    return mat


def configure_cycles():
    scene = bpy.context.scene
    scene.render.engine = "CYCLES"
    scene.cycles.device = "CPU"
    try:
        prefs = bpy.context.preferences.addons["cycles"].preferences
        for compute in ("OPTIX", "CUDA"):
            prefs.compute_device_type = compute
            prefs.get_devices()
            gpus = [d for d in prefs.devices if d.type != "CPU"]
            if gpus:
                for d in prefs.devices:
                    d.use = (d.type != "CPU")
                scene.cycles.device = "GPU"
                print(f"[bake_rocks_4k] Using Cycles GPU ({compute}): {[d.name for d in gpus]}")
                break
    except Exception as exc:
        print(f"[bake_rocks_4k] GPU init skipped ({exc}); using CPU")
    scene.cycles.samples = 2
    scene.cycles.use_adaptive_sampling = False
    scene.cycles.use_denoising = False
    scene.render.bake.margin = 1024


def read_image_rgba(img) -> np.ndarray:
    buf = np.empty(img.size[0] * img.size[1] * 4, dtype=np.float32)
    img.pixels.foreach_get(buf)
    return buf.reshape(img.size[1], img.size[0], 4)


def ensure_high_source(obj, name):
    hp_name = f"HP_{name}"
    if hp_name in bpy.data.objects:
        return bpy.data.objects[hp_name], False
    hp = obj.copy()
    hp.data = obj.data.copy()
    hp.name = hp_name
    bpy.context.scene.collection.objects.link(hp)
    sub = hp.modifiers.new("Subsurf", "SUBSURF")
    sub.levels = 2
    sub.render_levels = 2
    tex = bpy.data.textures.new(f"{hp_name}_cloud", type="CLOUDS")
    tex.noise_scale = 0.35
    disp = hp.modifiers.new("Displace", "DISPLACE")
    disp.texture = tex
    disp.strength = 0.025
    return hp, True


def main():
    cache = parse_cache_dir()
    configure_cycles()
    scene = bpy.context.scene

    bake_img = bpy.data.images.new("BakeTarget4K", width=EDGE, height=EDGE, alpha=False, float_buffer=True)
    bake_img.colorspace_settings.name = "Non-Color"

    mesh_rock_preview_saved = False

    for obj_name, freq_scale, nor_str, granite_tint in ROCK_SCANS:
        obj = bpy.data.objects.get(obj_name)
        if obj is None:
            raise RuntimeError(f"Missing rock object {obj_name} in blend")
        scan_dir = cache / SCANS[obj_name]
        for m in ("Diffuse.png", "nor_gl.png", "Rough.png", "AO.png"):
            if not (scan_dir / m).exists():
                raise RuntimeError(f"Missing scan map: {scan_dir / m}")

        obj.hide_set(False)
        obj.hide_viewport = False
        obj.hide_render = False

        dims = obj.dimensions
        max_dim = max(dims.x, dims.y, dims.z, 0.5)
        tex_scale = (max_dim / TILE_METER) * freq_scale * 0.5

        img_diff = bpy.data.images.load(str(scan_dir / "Diffuse.png"), check_existing=True)
        img_diff.colorspace_settings.name = "sRGB"
        img_nor = bpy.data.images.load(str(scan_dir / "nor_gl.png"), check_existing=True)
        img_nor.colorspace_settings.name = "Non-Color"
        img_rgh = bpy.data.images.load(str(scan_dir / "Rough.png"), check_existing=True)
        img_rgh.colorspace_settings.name = "Non-Color"
        img_ao = bpy.data.images.load(str(scan_dir / "AO.png"), check_existing=True)
        img_ao.colorspace_settings.name = "Non-Color"

        hp_obj, created_hp = ensure_high_source(obj, obj_name)
        hp_obj.hide_set(False)
        hp_obj.hide_viewport = False
        hp_obj.hide_render = False

        tgt_mat = bpy.data.materials.new(name=f"Target_{obj_name}")
        tgt_mat.use_nodes = True
        tgt_nt = tgt_mat.node_tree
        tgt_node = tgt_nt.nodes.new("ShaderNodeTexImage")
        tgt_node.image = bake_img
        tgt_nt.nodes.active = tgt_node
        obj.data.materials.clear()
        obj.data.materials.append(tgt_mat)

        mat_col = build_box_emit_material(f"SrcCol_{obj_name}", img_diff, scale=tex_scale, is_surface=False)
        mat_srf = build_box_emit_material(f"SrcSrf_{obj_name}", img_rgh, img_ao, scale=tex_scale, is_surface=True)
        mat_nor = build_triplanar_normal_material(f"SrcNor_{obj_name}", img_nor, scale=tex_scale, strength=nor_str)

        bpy.ops.object.select_all(action="DESELECT")
        hp_obj.select_set(True)
        obj.select_set(True)
        bpy.context.view_layer.objects.active = obj

        scene.render.bake.use_selected_to_active = True
        scene.render.bake.cage_extrusion = 0.06
        scene.render.bake.max_ray_distance = 0.12

        def run_bake(src_mat, bake_type):
            hp_obj.data.materials.clear()
            hp_obj.data.materials.append(src_mat)
            if bake_type == "NORMAL":
                scene.render.bake.normal_space = "TANGENT"
                scene.render.bake.normal_r = "POS_X"
                scene.render.bake.normal_g = "POS_Y"
                scene.render.bake.normal_b = "POS_Z"
            bpy.ops.object.bake(type=bake_type)
            return read_image_rgba(bake_img)[::-1, :, :3].copy()

        print(f"[bake_rocks_4k] Baking {obj_name} ({scan_id}) at {EDGE}x{EDGE} (scale={tex_scale:.3f})...")
        lin_col = run_bake(mat_col, "EMIT")
        if granite_tint is not None:
            sat_keep, mul = granite_tint
            lum = (0.2126 * lin_col[..., 0] + 0.7152 * lin_col[..., 1] + 0.0722 * lin_col[..., 2])[..., None]
            lin_col = np.clip((lum * (1.0 - sat_keep) + lin_col * sat_keep) * np.array(mul, dtype=np.float32), 0.0, 1.0)
        sRGB_col = np.clip(np.round(linear_to_srgb(lin_col) * 255.0), 0, 255).astype(np.uint8)
        write_png_rgb8(BAKED_DIR / f"{obj_name}_basecolor.png", sRGB_col)

        lin_srf = run_bake(mat_srf, "EMIT")
        srf_u8 = np.clip(np.round(np.clip(lin_srf, 0.0, 1.0) * 255.0), 0, 255).astype(np.uint8)
        srf_u8[..., 2] = 0
        write_png_rgb8(BAKED_DIR / f"{obj_name}_surface.png", srf_u8)

        nor_gl = np.clip(run_bake(mat_nor, "NORMAL"), 0.0, 1.0)
        nor_dx = nor_gl.copy()
        nor_dx[..., 1] = 1.0 - nor_dx[..., 1]

        f_vec = normalize_vecs(nor_dx * 2.0 - 1.0)
        b_vec = normalize_vecs(binomial_blur_9(f_vec))
        b_inv = b_vec.copy()
        b_inv[..., 0] = -b_inv[..., 0]
        b_inv[..., 1] = -b_inv[..., 1]
        d_vec = normalize_vecs(env_rnm(b_inv, f_vec))

        b_u8 = np.clip(np.round((b_vec * 0.5 + 0.5) * 255.0), 0, 255).astype(np.uint8)
        d_u8 = np.clip(np.round((d_vec * 0.5 + 0.5) * 255.0), 0, 255).astype(np.uint8)
        write_png_rgb8(BAKED_DIR / f"{obj_name}_normal.png", b_u8)
        write_png_rgb8(BAKED_DIR / f"{obj_name}_detail.png", d_u8)

        if not mesh_rock_preview_saved:
            stride = EDGE // 2048
            write_png_rgb8(TEX_DIR / "mesh_rock_basecolor.png", sRGB_col[::stride, ::stride])
            write_png_rgb8(TEX_DIR / "mesh_rock_surface_ra.png", srf_u8[::stride, ::stride])
            nor_gl_u8 = np.clip(np.round(nor_gl[::stride, ::stride] * 255.0), 0, 255).astype(np.uint8)
            write_png_rgb8(TEX_DIR / "mesh_rock_normal.png", nor_gl_u8)
            mesh_rock_preview_saved = True

        if created_hp:
            bpy.data.objects.remove(hp_obj, do_unlink=True)
        for m in (tgt_mat, mat_col, mat_srf, mat_nor):
            bpy.data.materials.remove(m)

        print(f"[bake_rocks_4k] Wrote {obj_name} 4K maps + RNM detail")


if __name__ == "__main__":
    main()
