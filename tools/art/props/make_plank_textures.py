# Run: blender -b --python tools/art/props/make_plank_textures.py -- <dir with weathered_planks_*_2k.png>
# Writes bark-array slice 3 (prop planks) from Poly Haven "Weathered Planks" 2K (CC0, Dario Barresi /
# Dimitrios Savva). The scan is a wall of vertical boards; board interiors are cut between the dark
# seams and re-joined with short crossfades so props get weathered grain without wall seams/nails
# running through their own boards. Re-save the PNGs as 8-bit RGB afterwards (cooker IHDR check).
import bpy, os, sys, numpy as np
SRC = sys.argv[sys.argv.index('--') + 1]
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', 'ContentSource', 'Textures', 'Environment', 'textures')
def load(role):
    im = bpy.data.images.load(os.path.join(SRC, f'weathered_planks_{role}_2k.png'))
    im.colorspace_settings.name = 'Non-Color'
    a = np.array(im.pixels[:], np.float32).reshape(im.size[1], im.size[0], im.channels)[::-1]
    return a[..., :3]
def save(name, arr):
    h, w, _ = arr.shape
    im = bpy.data.images.new(name, w, h, alpha=True)
    im.colorspace_settings.name = 'Non-Color'
    rgba = np.ones((h, w, 4), np.float32); rgba[..., :3] = np.clip(arr, 0, 1)
    im.pixels[:] = rgba[::-1].ravel()
    im.filepath_raw = os.path.join(OUT, name + '.png'); im.file_format = 'PNG'; im.save()
maps = {r: load(r) for r in ('diff', 'nor_gl', 'rough', 'ao')}
luma = maps['diff'].mean(axis=(0, 2))
smooth = np.convolve(luma, np.ones(9) / 9, mode='same')
seams = [x for x in range(8, len(luma) - 8) if smooth[x] == smooth[x - 8:x + 9].min() and smooth[x] < np.median(smooth) * 0.85]
cuts = [(a + 14, b - 14) for a, b in zip(seams, seams[1:]) if b - a > 120]
assert len(cuts) >= 4, cuts
W, FADE = 2048, 24
cols, x = [], 0
while x < W + FADE:
    for a, b in cuts:
        cols.append((a, b)); x += (b - a) - FADE
        if x >= W + FADE: break
def assemble(img):
    out = np.zeros((img.shape[0], W + FADE * 4, 3), np.float32); pos = 0
    for a, b in cols:
        strip = img[:, a:b].copy(); n = b - a
        if pos:
            w = np.linspace(0, 1, FADE)[None, :, None]
            out[:, pos:pos + FADE] = out[:, pos:pos + FADE] * (1 - w) + strip[:, :FADE] * w
            out[:, pos + FADE:pos + n] = strip[:, FADE:]
        else:
            out[:, :n] = strip
        pos += n - FADE
        if pos >= W + FADE: break
    res = out[:, :W].copy()
    w = np.linspace(0, 1, FADE)[None, :, None]  # wrap the last join into the first columns
    res[:, :FADE] = out[:, W:W + FADE] * (1 - w) + res[:, :FADE] * w
    return res
col = assemble(maps['diff'])
lin = np.where(col <= 0.04045, col / 12.92, ((col + 0.055) / 1.055) ** 2.4)
lin *= 0.22 / max(float(np.median(lin.mean(axis=2))), 1e-4)  # weathered mid-brown, matches meadow exposure
srgb = np.where(lin <= 0.0031308, lin * 12.92, 1.055 * np.clip(lin, 0, 1) ** (1 / 2.4) - 0.055)
save('mesh_plank_basecolor', srgb)
nor = assemble(maps['nor_gl']); nor[..., 1] = 1.0 - nor[..., 1]  # runtime V-down
save('mesh_plank_normal', nor)
ra = np.stack([assemble(maps['rough'])[..., 0], assemble(maps['ao'])[..., 0], np.zeros((2048, W), np.float32)], -1)
save('mesh_plank_surface_ra', ra)
flat = np.zeros((2048, W, 3), np.float32); flat[..., :2] = .5; flat[..., 2] = 1
save('mesh_plank_detail_normal', flat)
print('PLANKS OK', len(seams), 'seams', len(cuts), 'boards')
