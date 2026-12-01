# Run: blender -b ContentSource/Models/Environment/GroundDetail/Wood/wood.blend --python tools/art/props/make_plank_textures.py
# Writes bark-array slice 3 (prop planks) from the packed Poly Haven fine_grained_wood 2K scans (CC0). PNGs are re-saved as 8-bit RGB for the cooker.
import bpy, os, numpy as np
OUT = r'C:\Users\crapa\Documents\GitHub\Project-HS\ContentSource\Textures\Environment\textures'
def px(name):
    im = bpy.data.images[name]; im.colorspace_settings.name = 'Non-Color'
    a = np.array(im.pixels[:], dtype=np.float32).reshape(im.size[1], im.size[0], im.channels)
    return a[::-1]  # top-down rows
def save(name, arr):
    h, w, c = arr.shape
    im = bpy.data.images.new(name, w, h, alpha=True, float_buffer=False)
    im.colorspace_settings.name = 'Non-Color'
    rgba = np.ones((h, w, 4), np.float32); rgba[..., :c] = arr
    im.pixels[:] = rgba[::-1].ravel()
    im.filepath_raw = os.path.join(OUT, name + '.png'); im.file_format = 'PNG'; im.save()
col = px('fine_grained_wood_col_2k.png')[..., :3]
# Match the authored atlas wood: linear gain from GroundDetail/Wood/source.json (sRGB bytes).
lin = np.where(col <= 0.04045, col / 12.92, ((col + 0.055) / 1.055) ** 2.4)
lin = np.clip(lin * np.array([3.438247, 3.604555, 3.345237], np.float32), 0, 1)
srgb = np.where(lin <= 0.0031308, lin * 12.92, 1.055 * lin ** (1 / 2.4) - 0.055)
save('mesh_plank_basecolor', srgb)
nor = px('fine_grained_wood_nor_gl_2k.png')[..., :3].copy(); nor[..., 1] = 1.0 - nor[..., 1]  # runtime V-down
save('mesh_plank_normal', nor)
rough = px('fine_grained_wood_rough_2k.png')[..., 0]; ao = px('fine_grained_wood_ao_2k.png')[..., 0]
save('mesh_plank_surface_ra', np.stack([rough, ao, np.zeros_like(ao)], -1))
flat = np.zeros((2048, 2048, 3), np.float32); flat[..., 0] = .5; flat[..., 1] = .5; flat[..., 2] = 1
save('mesh_plank_detail_normal', flat)
print('WOOD OK')
