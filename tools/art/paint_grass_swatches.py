"""Paint the flat petal and straw swatches that build_grass uses for flowers and seed heads.

Run from the repository root with Pillow. Rerunning reproduces the same file.
"""
from pathlib import Path

from PIL import Image

from environment_tables import PAINTED_SWATCHES

ATLAS = (Path(__file__).resolve().parents[2] /
         'ContentSource/Textures/Environment/textures/foliage_grass_atlas_0_basecolor.png')

atlas = Image.open(ATLAS).convert('RGBA')
for swatch in PAINTED_SWATCHES.values():
    atlas.paste(swatch['color'], swatch['box'])
atlas.save(ATLAS, optimize=True)
