"""Tileable puddle ripple normal map: isotropic capillary ripples from an FFT height field.

The tile spans 1/1.65 m in game (layered_translucency.hlsl). Wavelengths 1.3-15 cm,
gentle slopes (p99 ~0.15) like a still puddle disturbed by light wind.
"""
import sys
import numpy as np
from PIL import Image

size = 2048
out = sys.argv[1]  # ContentSource/Textures/Environment/textures/meadow_water_normal.png
rng = np.random.default_rng(1653)
k = np.fft.fftfreq(size) * size  # cycles per tile
kx, ky = np.meshgrid(k, k)
kk = np.hypot(kx, ky)
# Band: 4..46 cycles per tile (15 cm .. 1.3 cm), soft edges, power-law falloff.
band = np.clip((kk - 3.0) / 2.0, 0, 1) * np.clip((52.0 - kk) / 10.0, 0, 1)
amplitude = np.power(np.maximum(kk, 1.0), -1.9) * band
spectrum = amplitude * np.exp(2j * np.pi * rng.random((size, size)))
# Exact periodic derivatives in frequency space keep the tile seamless.
dx = np.real(np.fft.ifft2(spectrum * 2j * np.pi * kx / size))
dy = np.real(np.fft.ifft2(spectrum * 2j * np.pi * ky / size))
slope = np.hypot(dx, dy)
scale = 0.15 / np.percentile(slope, 99)
dx *= scale; dy *= scale
n = np.stack([-dx, -dy, np.ones_like(dx)], axis=-1)
n /= np.linalg.norm(n, axis=-1, keepdims=True)
rgb = np.clip(np.round((n * 0.5 + 0.5) * 255), 0, 255).astype(np.uint8)
Image.fromarray(rgb, "RGB").save(out)
s = np.hypot(n[..., 0], n[..., 1])
print("mean slope", float(s.mean()), "p99", float(np.percentile(s, 99)))
