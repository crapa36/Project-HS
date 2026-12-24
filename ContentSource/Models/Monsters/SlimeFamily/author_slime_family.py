"""Builds the slime family: blender -b --factory-startup -P author_slime_family.py [-- --preview <png>]

Writes the meshes, clips, source textures and SlimeFamily.blend. Metres, bottom-centre origin, front is -Y.

Texture layout (Blender UV, v up):
  body    u [0, .5]  v [.25, 1]
  props   u [0, .5]  v [0, .25]   leaf | stem | petal | flower centre
  face    u [.5, 1]  four rows from the top: neutral, blink, attack, dead
          u [.5, .75] is the left and right eye, u [.75, 1] the mouth
The mesh maps the neutral row; SampleFamilyColor (project_scene_surface.hlsli) steps down to the others.
BaseColor alpha below .98 is translucent jelly, 0 is a hole. Normal alpha is roughness.
"""
import math
import sys
from pathlib import Path

import bpy
import numpy as np
from mathutils import Vector

BASE = Path(__file__).resolve().parent
ANIMATIONS = BASE.parents[2] / 'Animations' / 'Monsters' / 'SlimeFamily'
SIZE = 1024
BODY_TOLERANCE, PROP_TOLERANCE = .006, .005  # Largest distance between a simplified outline and its curve.
BODY_RING_GAP = .17  # Squash and lean still need rings where the outline is straight.
BODY_TURNS = ((.20, 32), (.065, 16), (0, 8))  # (smallest radius, vertices around)
JELLY_ALPHA = .80
COOKER_ANCHOR_ALPHA = 173  # The BC7 cooker must keep this byte exact, which a soft edge block cannot satisfy.
LEAF, STEM, PETAL, CENTRE = range(4)

BONES = {
    'root': ((0, 0, 0), None),
    'body_center': ((0, 0, .24), 'root'),
    'body_base': ((0, 0, .06), 'body_center'),
    'body_top': ((0, .01, .56), 'body_center'),
    'body_front': ((0, -.34, .32), 'body_center'),
    'cheek_left': ((-.32, -.32, .27), 'body_front'),
    'cheek_right': ((.32, -.32, .27), 'body_front'),
    'sprout_stem': ((0, .01, .74), 'body_top'),
    'sprout_head': ((0, .01, .86), 'sprout_stem'),
}

SPECIES = {
    'Melee': dict(
        body=(.015, .65, .82), blush=(1.0, .56, .72),
        ink=(.030, .050, .130), iris=(.16, .62, .95),
        profile=((0, 0), (.32, 0), (.455, .035), (.50, .145), (.485, .30), (.425, .46), (.315, .60),
                 (.185, .695), (.095, .745), (.040, .775), (0, .785)),
        eye=(.178, .470, .094, .134), mouth=(.315, .098, .074)),
    'Ranged': dict(
        body=(.24, .68, .12), blush=(1.0, .66, .44),
        ink=(.035, .085, .045), iris=(.42, .80, .16),
        profile=((0, 0), (.33, 0), (.46, .035), (.50, .15), (.495, .29), (.44, .44), (.345, .565),
                 (.215, .655), (.10, .70), (.045, .715), (0, .72)),
        eye=(.188, .455, .098, .122), mouth=(.315, .088, .088)),
    'Suicide': dict(
        body=(.98, .37, .075), blush=(1.0, .38, .46),
        ink=(.110, .035, .040), iris=(.98, .48, .18),
        profile=((0, 0), (.31, 0), (.45, .035), (.50, .16), (.49, .33), (.43, .50), (.32, .64),
                 (.18, .725), (.085, .755), (.040, .765), (0, .77)),
        eye=(.176, .490, .100, .132), mouth=(.335, .096, .074)),
}


# ---------------------------------------------------------------- textures

def smooth(edge0, edge1, x):
    t = np.clip((x - edge0) / (edge1 - edge0), 0, 1)
    return t * t * (3 - 2 * t)


def inside(distance, softness):
    return 1 - smooth(-softness, softness, distance)


def ellipse(x, y, cx, cy, rx, ry):
    q = np.sqrt(((x - cx) / rx) ** 2 + ((y - cy) / ry) ** 2)
    return (q - 1) * min(rx, ry)


def segment(x, y, ax, ay, bx, by, radius):
    dx, dy = bx - ax, by - ay
    t = np.clip(((x - ax) * dx + (y - ay) * dy) / (dx * dx + dy * dy), 0, 1)
    return np.hypot(x - ax - t * dx, y - ay - t * dy) - radius


def polyline(x, y, points, radius):
    return np.min([segment(x, y, *a, *b, radius) for a, b in zip(points, points[1:])], axis=0)


def arc(half_width, depth, height, count=14):
    return [(half_width * s, height - depth * (1 - s * s)) for s in np.linspace(-1, 1, count)]


class Canvas:
    """One atlas cell. Layers composite in order; x spans [-1, 1] and y is in the same unit."""

    def __init__(self, columns, rows, aspect, background):
        x = (np.arange(columns) + .5) / columns * 2 - 1
        y = ((np.arange(rows) + .5) / rows * 2 - 1) * aspect
        self.x, self.y = np.meshgrid(x, y)
        self.soft = 1.6 / columns
        self.rgb = np.broadcast_to(np.array(background, float), (rows, columns, 3)).copy()
        self.alpha = np.zeros((rows, columns))

    def paint(self, distance, color, clip=None, softness=None):
        mask = inside(distance, softness or self.soft)
        if clip is not None:
            mask = mask * inside(clip, self.soft)
        self.rgb += (np.array(color) - self.rgb) * mask[..., None]
        self.alpha = np.maximum(self.alpha, mask)
        return self

    def shade(self, weight, color):
        self.rgb += (np.array(color) - self.rgb) * (weight * self.alpha)[..., None]
        return self


def draw_eye(species, row, side, aspect):
    ink, iris = np.array(species['ink']), np.array(species['iris'])
    c = Canvas(128, 256, aspect, ink)
    x, y = c.x, c.y
    ball = ellipse(x, y, 0, 0, .90, .90 * aspect)
    if row == 1:
        return c.paint(polyline(x, y, arc(.74, .34, -.02), .105), ink)
    if row == 3:
        for sign in (-1, 1):
            c.paint(segment(x, y, -.58, -.58 * sign, .58, .58 * sign, .135), ink)
        return c
    if row == 2 and species is SPECIES['Suicide']:
        tip = -side * .52
        return c.paint(polyline(x, y, [(-tip, .56), (tip, .02), (-tip, -.52)], .135), ink)
    lid = None
    if row == 2:
        slope = .62 * side
        lid = (y - (.30 + slope * x)) / math.hypot(1, slope)
    c.paint(ball, ink, lid)
    glow = smooth(.15, -.85, y / aspect) * smooth(0, -.34, ball)
    c.shade(glow * .92, iris)
    c.shade(.75 * smooth(-.30, -.95, y / aspect) * smooth(0, -.30, ball), np.minimum(iris * 1.25 + .30, 1))
    c.shade(inside(ellipse(x, y, 0, .10, .40, .46 * aspect), .16) * .85, ink)
    c.paint(ellipse(x, y, -.30, .40 * aspect, .31, .24 * aspect), (1, 1, 1), lid if lid is not None else ball)
    c.paint(ellipse(x, y, .36, -.30 * aspect, .15, .10 * aspect), (.93, .98, 1), ball)
    if row == 2:
        c.paint(segment(x, y, -.92, .30 - .92 * slope, .92, .30 + .92 * slope, .12), ink)
    return c


def draw_mouth(name, species, row, aspect):
    ink = np.array(species['ink'])
    c = Canvas(256, 256, aspect, ink)
    x, y = c.x, c.y
    inner, tongue, tooth = (.42, .06, .12), (1.0, .46, .50), (1.0, .98, .93)
    if row == 3:
        wave = [(s, .11 * math.sin(s * 9.5)) for s in np.linspace(-.62, .62, 30)]
        c.paint(ellipse(x, y, .30, -.26, .19, .25), tongue)
        return c.paint(polyline(x, y, wave, .065), ink)
    if row == 2:
        if name == 'Suicide':
            box = np.maximum(np.abs(x) - .70, np.abs(y) - .30) - .10
            c.paint(box - .05, ink).paint(box + .03, tooth)
            c.paint(polyline(x, y, [(s, .06 * math.sin(s * 14)) for s in np.linspace(-.8, .8, 30)], .035), ink, box)
            for s in (-.42, 0, .42):
                c.paint(segment(x, y, s, -.4, s, .4, .03), ink, box)
            return c
        rx, ry = (.56, .72) if name == 'Ranged' else (.80, .60)
        hole = ellipse(x, y, 0, 0, rx, ry)
        if name == 'Melee':
            hole = np.maximum(hole, y - .30)
        c.paint(hole - .07, ink).paint(hole + .02, inner)
        c.paint(ellipse(x, y, 0, -.50, rx * .72, .34), tongue, hole + .02)
        if name == 'Melee':
            for s in (-.46, .46):
                fang = np.maximum(np.abs(x - s) * 1.5 + (.34 - y) * .72 - .27, y - .34)
                c.paint(fang, tooth, hole + .02)
        return c
    if name == 'Ranged':
        c.paint(ellipse(x, y, 0, 0, .34, .30), ink)
        return c.paint(ellipse(x, y, 0, -.05, .19, .15), tongue)
    if name == 'Suicide':
        hole = np.maximum(ellipse(x, y, 0, .22, .58, .66), y - .22)
        c.paint(hole - .07, ink).paint(hole + .02, inner)
        return c.paint(ellipse(x, y, 0, -.40, .36, .26), tongue, hole + .02)
    fang = np.maximum(np.abs(x - .37) * 1.3 + (-.16 - y) * .62 - .20, y + .16)
    c.paint(fang - .055, ink).paint(fang, tooth)
    smile = [(s * .74, .10 - .30 * (1 - abs(2 * abs(s) - 1) ** 2)) for s in np.linspace(-1, 1, 41)]
    return c.paint(polyline(x, y, smile, .075), ink)


def paint_props(rgb, roughness, species):
    rows = SIZE // 4
    s = (np.arange(rows) + .5) / rows
    t = (np.arange(128) + .5) / 128 * 2 - 1
    t, s = np.meshgrid(t, s)
    rib = np.exp(-(t / .07) ** 2)
    veins = np.exp(-(((s * 7 - np.abs(t) * 1.3) % 1 - .5) / .11) ** 2) * smooth(1, .5, np.abs(t))
    def mix(a, b, w):
        return np.array(a) + (np.array(b) - np.array(a)) * w[..., None]
    leaf = mix(mix((.16, .50, .12), (.56, .84, .22), s), (.80, .96, .45), np.clip(rib * .8 + veins * .35, 0, 1))
    stem = mix((.20, .52, .14), (.46, .76, .22), s)
    petal = mix(mix((1, .80, .30), (1, .97, .90), smooth(.05, .45, s)), (1, .68, .74), smooth(.72, 1, s) * .8)
    petal = petal * (1 - .10 * np.exp(-((np.abs(t) - .35) / .08) ** 2) * smooth(.9, .3, s))[..., None]
    dots = .5 + .5 * np.sin(s * 70) * np.sin(t * 26)
    centre = mix((1, .72, .10), (.93, .42, .04), smooth(.55, .95, dots))
    for index, (strip, rough) in enumerate(((leaf, .46), (stem, .5), (petal, .55), (centre, .65))):
        rgb[:rows, index * 128:(index + 1) * 128] = strip
        roughness[:rows, index * 128:(index + 1) * 128] = rough


def paint_body(rgb, roughness, species, surface):
    columns, first = SIZE // 2, SIZE // 4
    v = (np.arange(SIZE - first) + .5) / (SIZE - first)
    theta = ((np.arange(columns) + .5) / columns - .5) * 2 * math.pi
    theta, v = np.meshgrid(theta, v)
    radius = np.interp(v, surface.v, surface.r)
    z = np.interp(v, surface.v, surface.z)
    h = z / surface.height
    arch = np.sin(h * math.pi)
    sheen = .12 * arch + .045 * np.cos(theta - .6) * arch
    glow = .12 * np.exp(-(theta / 1.63) ** 2 - ((h - .37) / .24) ** 2)
    color = np.array(species['body']) * (.84 + .15 * h)[..., None]
    color = color + sheen[..., None] * np.array((.65, .82, .85)) + glow[..., None] * np.array((.35, .80, .56))
    x = radius * np.sin(theta)
    front = np.cos(theta) > 0
    for sign in (-1, 1):
        cheek = inside(ellipse(x, z, sign * .335, .315, .080, .050), .035) * front
        color = color + (np.array(species['blush']) - color) * (cheek * .45)[..., None]
    rgb[first:, :columns] = color
    roughness[first:, :columns] = .24 + .045 * (1 - h)


def write_textures(name, species, surface, folder, stem):
    rgb = np.empty((SIZE, SIZE, 3))
    alpha = np.full((SIZE, SIZE), JELLY_ALPHA)
    roughness = np.full((SIZE, SIZE), .22)
    paint_body(rgb, roughness, species, surface)
    paint_props(rgb, roughness, species)
    alpha[:SIZE // 4, :SIZE // 2] = 1
    eye_aspect = species['eye'][3] / species['eye'][2]
    mouth_aspect = species['mouth'][2] / species['mouth'][1]
    for row in range(4):
        rows = slice(SIZE - (row + 1) * 256, SIZE - row * 256)
        cells = ((512, draw_eye(species, row, -1, eye_aspect)), (640, draw_eye(species, row, 1, eye_aspect)),
                 (768, draw_mouth(name, species, row, mouth_aspect)))
        for column, cell in cells:
            columns = slice(column, column + cell.rgb.shape[1])
            rgb[rows, columns], alpha[rows, columns] = cell.rgb, cell.alpha
            roughness[rows, columns] = .30
    alpha = np.where(np.round(alpha * 255) == COOKER_ANCHOR_ALPHA, (COOKER_ANCHOR_ALPHA + 1) / 255, alpha)
    normal = np.dstack([np.full((SIZE, SIZE), .5), np.full((SIZE, SIZE), .5), np.ones((SIZE, SIZE)), roughness])
    folder.mkdir(parents=True, exist_ok=True)
    images = []
    for suffix, pixels in (('BaseColor', np.dstack([np.clip(rgb, 0, 1), alpha])), ('Normal', normal)):
        image = bpy.data.images.new(f'{stem}_{suffix}', SIZE, SIZE, alpha=True)
        image.alpha_mode = 'CHANNEL_PACKED'
        if suffix == 'Normal':
            image.colorspace_settings.name = 'Non-Color'
        image.pixels.foreach_set(pixels.astype(np.float32).ravel())
        image.filepath_raw = str(folder / f'{stem}_{suffix}.png')
        image.file_format = 'PNG'
        image.save()
        images.append(image)
    return images


# ---------------------------------------------------------------- geometry

def curve_knots(points, tolerance):
    """Indices worth a vertex: straight runs collapse and bends stay (Douglas-Peucker)."""
    points = np.asarray(points, float)
    def split(first, last):
        chord = points[last] - points[first]
        offset = points[first:last + 1] - points[first]
        along = np.clip(offset @ chord / max(chord @ chord, 1e-12), 0, 1)
        distance = np.linalg.norm(offset - along[:, None] * chord, axis=1)
        worst = int(distance.argmax())
        if distance[worst] <= tolerance:
            return [last]
        return split(first, first + worst) + split(first + worst, last)
    return [0] + split(0, len(points) - 1)


class BodySurface:
    """Surface of revolution through the species profile, parameterised by angle and normalised arc length."""

    def __init__(self, profile):
        points = np.array([profile[0], *profile, profile[-1]], float)
        samples = []
        for i in range(1, len(points) - 2):
            p0, p1, p2, p3 = points[i - 1:i + 3]
            for t in np.linspace(0, 1, 40, endpoint=False):
                samples.append(.5 * (2 * p1 + (p2 - p0) * t + (2 * p0 - 5 * p1 + 4 * p2 - p3) * t * t +
                                     (3 * p1 - p0 - 3 * p2 + p3) * t ** 3))
        samples.append(points[-1])
        samples = np.array(samples)
        length = np.concatenate([[0], np.cumsum(np.hypot(*np.diff(samples, axis=0).T))])
        self.length = length[-1]
        self.v, self.r, self.z = length / self.length, np.maximum(samples[:, 0], 0), np.maximum(samples[:, 1], 0)
        self.height = self.z.max()

    def point(self, theta, v):
        r, z = np.interp(v, self.v, self.r), np.interp(v, self.v, self.z)
        r *= 1 + .022 * math.cos(theta * 5 + .6) * math.exp(-z / .09)
        return Vector((r * math.sin(theta), -r * math.cos(theta), z))

    def normal(self, theta, v):
        e = 2e-3
        around = self.point(theta + e, v) - self.point(theta - e, v)
        up = self.point(theta, min(v + e, 1)) - self.point(theta, max(v - e, 0))
        return around.cross(up).normalized()

    def ring_positions(self):
        knots = self.v[curve_knots(np.column_stack([self.r, self.z]), BODY_TOLERANCE)]
        rings = []
        for low, high in zip(knots[:-1], knots[1:]):
            above_ground = np.interp(high, self.v, self.z) > .01
            parts = math.ceil((high - low) * self.length / BODY_RING_GAP) if above_ground else 1
            rings += [low + (high - low) * (k + 1) / parts for k in range(parts)]
        return rings[:-1]

    def v_at_height(self, z):
        side = self.v > .25
        return float(np.interp(z, self.z[side], self.v[side]))


def body_weights(p):
    def near(bone, sigma):
        return math.exp(-(p - Vector(BONES[bone][0])).length_squared / (sigma * sigma))
    influence = {
        'body_center': .55,
        'body_base': max(0, 1 - p.z / .16) * .8,
        'body_top': max(0, (p.z - .34) / .40) * .95,
        'body_front': max(0, -p.y / .5) ** 1.5 * .55,
        'cheek_left': near('cheek_left', .13) * .9,
        'cheek_right': near('cheek_right', .13) * .9,
    }
    chosen = sorted(influence.items(), key=lambda item: -item[1])[:4]
    total = sum(w for _, w in chosen)
    return {bone: w / total for bone, w in chosen if w > 0}


class MeshBuilder:
    def __init__(self):
        self.vertices, self.weights, self.faces, self.uvs = [], [], [], []
        self.normals = {}

    def add(self, point, weights):
        self.vertices.append(tuple(point))
        self.weights.append(weights)
        return len(self.vertices) - 1

    def face(self, indices, uvs):
        self.faces.append(indices)
        self.uvs.append(uvs)

    def tube(self, rings, first, last, weights, uv):
        """Skins (position, points) rings up to the pole `last`; each ring has as many points as the one below or half.

        Without `first` the bottom stays open. uv(position, turn fraction) -> texture coordinate.
        """
        grid = [(s, [self.add(p, weights(p)) for p in points]) for s, points in rings]
        def corner(ring, i):
            s, indices = ring
            return indices[i % len(indices)], uv(s, i / len(indices))
        def emit(*corners):
            self.face(tuple(index for index, _ in corners), tuple(coordinate for _, coordinate in corners))
        if first is not None:
            pole = self.add(first, weights(first))
            turns = len(grid[0][1])
            for i in range(turns):
                emit((pole, uv(0, (i + .5) / turns)), corner(grid[0], i + 1), corner(grid[0], i))
        for low, high in zip(grid[:-1], grid[1:]):
            turns = len(high[1])
            for i in range(turns):
                if len(low[1]) == turns:
                    emit(corner(low, i), corner(low, i + 1), corner(high, i + 1), corner(high, i))
                else:
                    middle = corner(low, 2 * i + 1)
                    emit(corner(low, 2 * i), middle, corner(high, i))
                    emit(middle, corner(high, i + 1), corner(high, i))
                    emit(middle, corner(low, 2 * i + 2), corner(high, i + 1))
        pole, turns = self.add(last, weights(last)), len(grid[-1][1])
        for i in range(turns):
            emit(corner(grid[-1], i), corner(grid[-1], i + 1), (pole, uv(1, (i + .5) / turns)))

    def body(self, surface):
        rings = []
        for v in surface.ring_positions():
            radius = np.interp(v, surface.v, surface.r)
            turns = next(count for smallest, count in BODY_TURNS if radius >= smallest)
            if v < .5:
                turns = BODY_TURNS[0][1]
            angles = [(i / turns - .5) * 2 * math.pi for i in range(turns)]
            for i, angle in enumerate(angles, len(self.vertices) + sum(len(points) for _, points in rings)):
                self.normals[i] = surface.normal(angle, v)
            rings.append((v, [surface.point(angle, v) for angle in angles]))
        self.tube(rings, Vector((0, 0, 0)), Vector((0, 0, surface.height)), body_weights,
                  lambda s, t: (.004 + t * .492, .254 + s * .742))

    def face_card(self, surface, x, z, half_width, half_height, u0, u1, bulge, columns, rows):
        """Shell glued to the body: it copies the weights of the surface under it."""
        centre_v = surface.v_at_height(z)
        radius = np.interp(centre_v, surface.v, surface.r)
        theta = math.asin(x / radius)
        grid = []
        for j in range(rows + 1):
            t = j / rows * 2 - 1
            line = []
            for i in range(columns + 1):
                s = i / columns * 2 - 1
                angle, v = theta + s * half_width / radius, centre_v + t * half_height / surface.length
                p = surface.point(angle, v)
                lift = .006 + bulge * max(0, 1 - s * s) * max(0, 1 - t * t)
                line.append(self.add(p + surface.normal(angle, v) * lift, body_weights(p)))
            grid.append(line)
        for j in range(rows):
            for i in range(columns):
                corners = ((i, j), (i + 1, j), (i + 1, j + 1), (i, j + 1))
                self.face(tuple(grid[b][a] for a, b in corners),
                          tuple((u0 + (u1 - u0) * a / columns, .75 + .25 * b / rows) for a, b in corners))

    def leaf(self, origin, heading, length, width, rise, droop, bone, strip, thickness=.012, cup=.35,
             power=.75):
        """Closed blade along a drooping arc with a midrib; heading and rise/droop are in radians."""
        out = Vector((math.sin(heading), -math.cos(heading), 0))
        side = Vector((math.cos(heading), math.sin(heading), 0))
        steps, centre, sections = 60, Vector(origin), []
        for j in range(steps + 1):
            s = j / steps
            pitch = rise + (droop - rise) * s
            direction = out * math.cos(pitch) + Vector((0, 0, math.sin(pitch)))
            if j:
                centre = centre + direction * (length / steps)
            up = side.cross(direction)
            sections.append((s, centre.copy(), up if up.z >= 0 else -up, width * max(math.sin(math.pi * s ** power), 0)))
        knots = curve_knots([(*point, half) for _, point, _, half in sections], PROP_TOLERANCE)
        for face in (1, -1):  # The two sides meet at the edge but keep their own normals.
            rows = []
            for s, point, up, half in (sections[k] for k in knots[1:-1]):
                edge, rib = up * (cup * half), up * (thickness * math.sin(math.pi * s) ** .5)
                row = []
                for x in (face, 0, -face):
                    index = self.add(point + side * (half * x) + (edge if x else rib * face), {bone: 1})
                    self.normals[index] = ((up - side * (2 * cup * x)) * face).normalized()
                    row.append((index, ((strip + .5 + .46 * x) * .125, .008 + s * .234)))
                rows.append(row)
            ends = []
            for s, point, up, _ in (sections[0], sections[-1]):
                index = self.add(point, {bone: 1})
                self.normals[index] = up * face
                ends.append((index, ((strip + .5) * .125, .008 + s * .234)))
            loops = [(ends[0], rows[0][k + 1], rows[0][k]) for k in range(2)]
            loops += [(low[k], low[k + 1], high[k + 1], high[k]) for low, high in zip(rows, rows[1:]) for k in range(2)]
            loops += [(rows[-1][k], rows[-1][k + 1], ends[1]) for k in range(2)]
            for corners in loops:
                self.face(tuple(index for index, _ in corners), tuple(uv for _, uv in corners))

    def dome(self, centre, scale, bone, strip, tilt, turns=8):
        """Upper part of an ellipsoid; the petals hide the open underside."""
        def place(a, t):
            p = Vector((scale[0] * math.sin(a) * math.cos(t), scale[1] * math.sin(a) * math.sin(t),
                        scale[2] * math.cos(a)))
            y, z = p.y * math.cos(tilt) - p.z * math.sin(tilt), p.y * math.sin(tilt) + p.z * math.cos(tilt)
            return Vector(centre) + Vector((p.x, y, z))
        rings = [(1 - a / 180, [place(math.radians(a), 2 * math.pi * i / turns) for i in range(turns)])
                 for a in (110, 72, 36)]
        self.tube(rings, None, place(0, 0), lambda _: {bone: 1},
                  lambda s, t: ((strip + .04 + .92 * t) * .125, .008 + s * .234))

    def stem(self, base, top, radius, turns=5):
        """Straight, so two rings; the base is open inside the body."""
        rings = [(s, [Vector(end) + Vector((math.cos(a), math.sin(a), 0)) * radius * flare
                      for a in (2 * math.pi * i / turns for i in range(turns))])
                 for s, end, flare in ((0, base, 1.5), (.95, top, .9))]
        self.tube(rings, None, Vector(top) + Vector((0, 0, .008)), lambda _: {'sprout_stem': 1},
                  lambda s, t: ((STEM + .04 + .92 * t) * .125, .008 + s * .234))

    def object(self, name, material, collection):
        mesh = bpy.data.meshes.new(name)
        mesh.from_pydata(self.vertices, [], self.faces)
        layer = mesh.uv_layers.new(name='UVMap')
        for polygon, uvs in zip(mesh.polygons, self.uvs):
            polygon.use_smooth = True
            for loop, uv in zip(polygon.loop_indices, uvs):
                layer.data[loop].uv = uv
        mesh.normals_split_custom_set_from_vertices(
            [self.normals.get(i, (0, 0, 0)) for i in range(len(self.vertices))])  # Zero keeps the averaged normal.
        mesh.materials.append(material)
        result = bpy.data.objects.new(name, mesh)
        collection.objects.link(result)
        return result


def build_mesh(name, species, surface):
    m = MeshBuilder()
    m.body(surface)
    x, z, half_width, half_height = species['eye']
    m.face_card(surface, -x, z, half_width, half_height, .5, .625, .024, 4, 4)
    m.face_card(surface, x, z, half_width, half_height, .625, .75, .024, 4, 4)
    z, half_width, half_height = species['mouth']
    m.face_card(surface, 0, z, half_width, half_height, .75, 1, .004, 4, 2)
    crown = surface.height
    if name == 'Ranged':
        m.stem((0, .01, crown - .03), (0, .01, crown + .14), .017)
        m.leaf((0, .01, crown + .125), math.radians(68), .36, .112, 1.05, -.35, 'sprout_head', LEAF)
        m.leaf((0, .01, crown + .125), math.radians(-78), .30, .096, 1.20, -.15, 'sprout_head', LEAF)
    elif name == 'Suicide':
        m.stem((0, .01, crown - .03), (0, -.005, crown + .10), .016)
        head = Vector((0, -.010, crown + .105))
        for i in range(6):
            heading = 2 * math.pi * (i + .5) / 6
            tip = .34 + .30 * -math.cos(heading)
            m.leaf(head, heading, .205, .080, tip, tip - .45, 'sprout_head', PETAL, .010, .18, 1.35)
        m.dome(head + Vector((0, -.006, .022)), (.068, .068, .042), 'sprout_head', CENTRE, tilt=.3)
        m.leaf((0, .01, crown + .02), math.radians(140), .20, .062, .75, -.25, 'sprout_stem', LEAF)
    return m


def make_material(stem, images):
    material = bpy.data.materials.new(stem + '_Jelly')
    material.use_nodes = True
    nodes, links = material.node_tree.nodes, material.node_tree.links
    shader = nodes['Principled BSDF']
    shader.inputs['IOR'].default_value = 1.36
    shader.inputs['Subsurface Weight'].default_value = .35
    color, normal = nodes.new('ShaderNodeTexImage'), nodes.new('ShaderNodeTexImage')
    color.image, normal.image = images
    direction = nodes.new('ShaderNodeNormalMap')
    links.new(color.outputs['Color'], shader.inputs['Base Color'])
    links.new(color.outputs['Alpha'], shader.inputs['Alpha'])
    links.new(normal.outputs['Color'], direction.inputs['Color'])
    links.new(direction.outputs['Normal'], shader.inputs['Normal'])
    links.new(normal.outputs['Alpha'], shader.inputs['Roughness'])
    return material


def make_rig(name, mesh_object, weights, bones, collection):
    data = bpy.data.armatures.new(name + '_Skeleton')
    rig = bpy.data.objects.new(name + '_Rig', data)
    collection.objects.link(rig)
    bpy.context.view_layer.objects.active = rig
    bpy.ops.object.mode_set(mode='EDIT')
    for bone_name, (head, parent) in bones.items():
        bone = data.edit_bones.new(bone_name)
        bone.head, bone.tail = head, (head[0], head[1], head[2] + .06)
        if parent:
            bone.parent = data.edit_bones[parent]
    bpy.ops.object.mode_set(mode='OBJECT')
    groups = {bone: mesh_object.vertex_groups.new(name=bone) for bone in bones}
    for index, influence in enumerate(weights):
        for bone, weight in influence.items():
            groups[bone].add([index], weight, 'REPLACE')
    modifier = mesh_object.modifiers.new('Skin', 'ARMATURE')
    modifier.object = rig
    mesh_object.parent = rig
    return rig


# ---------------------------------------------------------------- animation

def pose(rig, frame, height=1, width=None, hop=0, travel=0, lean=0, sway=0, top=0, base=1, puff=0, sprout=0):
    """Volume-preserving squash and stretch. lean > 0 tips forward, sprout > 0 bends forward, all in radians or metres."""
    width = width or height ** -.5
    bones = rig.pose.bones
    for bone in bones:
        bone.rotation_mode = 'XYZ'
        bone.location, bone.rotation_euler, bone.scale = (0, 0, 0), (0, 0, 0), (1, 1, 1)
    bones['root'].location = (0, hop, 0)  # The cooker strips horizontal root motion.
    centre = bones['body_center']
    centre.scale = (width, height, width)
    centre.location = (0, .24 * (height - 1), travel)
    centre.rotation_euler = (lean, 0, sway)
    bones['body_base'].scale = (base, 1, base)
    bones['body_top'].location = (0, 0, top)
    bones['body_top'].rotation_euler = (lean * .6, 0, sway * .8)
    for sign, side in ((-1, 'left'), (1, 'right')):
        bones['cheek_' + side].location = (sign * puff, puff * .2, puff * .5)
    bones['sprout_stem'].rotation_euler = (sprout * .6, 0, sway * 1.5)
    bones['sprout_head'].rotation_euler = (sprout, 0, sway * 1.5)
    for bone in bones:
        for channel in ('location', 'rotation_euler', 'scale'):
            bone.keyframe_insert(channel, frame=frame, group=bone.name)


def clips(name):
    """Key poses at 60 frames per second. The runtime maps Idle to 120 ticks, Run to 45 and Recoil to 18."""
    landed = dict(height=.70, base=1.12, sprout=.55)
    lift = {'Melee': .22, 'Ranged': .17, 'Suicide': .20}[name]
    result = {
        'Idle': [(1, {}), (16, dict(height=.95, base=1.03, sway=.035, sprout=.10)),
                 (31, dict(height=1.035, sway=.05, sprout=-.06)), (46, dict(height=.96, base=1.03, sprout=.08)),
                 (61, {}), (76, dict(height=.95, base=1.03, sway=-.035, sprout=.10)),
                 (91, dict(height=1.035, sway=-.05, sprout=-.06)),
                 (106, dict(height=.96, base=1.03, sprout=.08)), (121, {})],
        'Run': [(1, landed), (6, dict(height=.84, base=1.04, lean=.10, sprout=.35)),
                (11, dict(height=1.24, hop=.05, lean=.16, base=.86, sprout=-.60)),
                (20, dict(height=1.04, hop=lift, lean=.04, base=.92, sprout=-.10)),
                (27, dict(height=1.02, hop=lift * .92, lean=-.05, base=.95, sprout=.05)),
                (35, dict(height=1.17, hop=.055, lean=-.10, base=.92, sprout=-.35)),
                (39, dict(height=.88, base=1.06, sprout=.20)), (43, dict(landed, height=.67)), (46, landed)],
        'Death': [(1, dict(height=1.18, hop=.03, sprout=-.5)),
                  (8, dict(height=.62, base=1.10, sprout=.7)),
                  (15, dict(height=.86, sway=.10, sprout=-.3)),
                  (27, dict(height=.36, width=1.32, base=1.06, sway=.04, sprout=.9)),
                  (40, dict(height=.08, width=1.48, base=1.06, sprout=1.2)),
                  (49, dict(height=.07, width=1.50, base=1.06, sprout=1.2))],
    }
    if name == 'Melee':
        strike = dict(height=1.02, width=1.06, hop=.10, travel=.24, lean=.34, top=.05, sprout=-.8)
        result['Draw'] = [(1, {}), (8, dict(height=.74, base=1.08, travel=-.05, lean=-.14, sprout=.35)),
                          (14, dict(height=.60, base=1.14, travel=-.11, lean=-.24, sprout=.65)),
                          (18, dict(height=1.26, hop=.15, travel=.08, lean=.10, base=.86, sprout=-.7)), (22, strike)]
        result['Recoil'] = [(1, strike), (5, dict(height=.68, base=1.14, travel=.19, lean=.08, sprout=.8)),
                            (10, dict(height=1.12, travel=.08, sprout=-.35)),
                            (15, dict(height=.96, travel=.02, sprout=.12)), (19, {})]
    elif name == 'Ranged':
        full = dict(height=.90, width=1.10, puff=.075, lean=-.20, sprout=.50)
        result['Draw'] = [(1, {}), (10, dict(height=.93, puff=.02, lean=-.05, sprout=.12)),
                          (23, dict(height=.90, width=1.08, puff=.055, lean=-.15, sprout=.35)), (31, full)]
        result['Recoil'] = [(1, dict(height=1.08, top=.07, puff=-.02, lean=.22, sprout=-.5)),
                            (5, dict(height=.82, base=1.08, puff=-.015, lean=.12, sprout=.4)),
                            (11, dict(height=1.06, lean=-.04, sprout=-.15)), (19, {})]
    else:
        shake = [(1, {}), (10, dict(height=.90, base=1.05, sprout=.2))]
        for step, frame in enumerate(range(16, 50, 3)):
            swell = (frame - 10) / 39
            side = 1 if step % 2 else -1
            shake.append((frame, dict(height=.98 + .10 * swell + .02 * side, width=1.02 + .13 * swell,
                                      sway=.075 * swell * side, puff=.05 * swell, sprout=.30 * swell * side)))
        result['Draw'] = shake
        result['Recoil'] = [(1, dict(height=.86, sprout=.3)), (7, dict(height=1.07, sprout=-.2)), (19, {})]
    return result


# ---------------------------------------------------------------- export

def export_fbx(path, rig, mesh_object, animated):
    for item in bpy.context.scene.objects:
        item.select_set(item in (rig, mesh_object))
    bpy.context.view_layer.objects.active = rig
    bpy.ops.export_scene.fbx(
        filepath=str(path), use_selection=True, object_types={'ARMATURE', 'MESH'}, axis_forward='-Z', axis_up='Y',
        global_scale=1, apply_unit_scale=True, apply_scale_options='FBX_SCALE_UNITS', add_leaf_bones=False,
        use_armature_deform_only=False, bake_anim=animated, bake_anim_use_all_actions=False,
        bake_anim_use_nla_strips=False, bake_anim_force_startend_keying=True, bake_anim_step=1,
        bake_anim_simplify_factor=0, path_mode='AUTO', mesh_smooth_type='FACE')


def new_scene(name):
    scene = bpy.data.scenes.new('Slime' + name)
    bpy.context.window.scene = scene
    scene.unit_settings.system = 'METRIC'
    scene.render.fps = 60
    return scene


def build_species(name, species):
    scene, stem, folder = new_scene(name), 'Slime' + name, BASE / name
    surface = BodySurface(species['profile'])
    material = make_material(stem, write_textures(name, species, surface, folder / (stem + '.fbm'), stem))
    builder = build_mesh(name, species, surface)
    mesh_object = builder.object(stem, material, scene.collection)
    rig = make_rig(stem, mesh_object, builder.weights, BONES, scene.collection)
    export_fbx(folder / (stem + '.fbx'), rig, mesh_object, False)
    (ANIMATIONS / name).mkdir(parents=True, exist_ok=True)
    for clip, keys in clips(name).items():
        rig.animation_data_clear()
        rig.animation_data_create().action = bpy.data.actions.new(f'{stem}_{clip}')
        rig.animation_data.action.use_fake_user = True
        pose(rig, 0)  # The cooker reads the exported frame as the bind pose.
        for frame, values in keys:
            pose(rig, frame, **values)
        scene.frame_start, scene.frame_end = 1, keys[-1][0]
        scene.frame_set(0)
        export_fbx(ANIMATIONS / name / (clip + '.fbx'), rig, mesh_object, True)
    rig.animation_data_clear()
    pose(rig, 1)
    rig.animation_data_clear()
    print('slime', name, 'triangles', sum(len(f) - 2 for f in builder.faces))
    return mesh_object


def build_projectile():
    """The gel shot is shaded procedurally, so its textures only satisfy the character package layout."""
    scene, stem, folder = new_scene('Projectile'), 'SlimeGelProjectile', BASE / 'Projectile'
    images = []
    (folder / (stem + '.fbm')).mkdir(parents=True, exist_ok=True)
    for suffix, pixel in (('BaseColor', (*SPECIES['Ranged']['body'], .72)), ('Normal', (.5, .5, 1, .22))):
        image = bpy.data.images.new(f'{stem}_{suffix}', SIZE, SIZE, alpha=True)
        image.alpha_mode = 'CHANNEL_PACKED'
        image.pixels.foreach_set(np.tile(np.array(pixel, np.float32), SIZE * SIZE))
        image.filepath_raw = str(folder / (stem + '.fbm') / f'{stem}_{suffix}.png')
        image.file_format = 'PNG'
        image.save()
        images.append(image)
    bpy.ops.mesh.primitive_uv_sphere_add(segments=16, ring_count=8, radius=.5)
    ball = bpy.context.object
    ball.name = stem
    for vertex in ball.data.vertices:
        vertex.co.y *= .30
    for polygon in ball.data.polygons:
        polygon.use_smooth = True
    ball.data.materials.append(make_material(stem, images))
    rig = make_rig(stem, ball, [{'root': 1}] * len(ball.data.vertices), {'root': BONES['root']}, scene.collection)
    export_fbx(folder / (stem + '.fbx'), rig, ball, False)


def render_preview(objects, path):
    scene = new_scene('Preview')
    for index, source in enumerate(objects):
        for row, turn in enumerate((0, 2.4)):
            copy = bpy.data.objects.new('Preview', source.data)
            copy.location, copy.rotation_euler.z = (1.25 * (index - 1), 1.7 * row, 0), .35 * (index - 1) + turn
            scene.collection.objects.link(copy)
    world = bpy.data.worlds.new('Preview')
    world.use_nodes = True
    world.node_tree.nodes['Background'].inputs[0].default_value = (.45, .55, .65, 1)
    scene.world = world
    sun = bpy.data.objects.new('Sun', bpy.data.lights.new('Sun', 'SUN'))
    sun.data.energy, sun.rotation_euler = 3, (.8, .3, .4)
    camera = bpy.data.objects.new('Camera', bpy.data.cameras.new('Camera'))
    camera.location = (0, -4.0, 4.1)
    camera.rotation_euler = (Vector((0, .75, .3)) - camera.location).to_track_quat('-Z', 'Y').to_euler()
    for item in (sun, camera):
        scene.collection.objects.link(item)
    scene.camera = camera
    scene.render.engine = 'BLENDER_EEVEE'
    scene.view_settings.view_transform = 'Standard'
    scene.render.resolution_x, scene.render.resolution_y = 1400, 1000
    scene.render.filepath = path
    bpy.ops.render.render(write_still=True, scene=scene.name)
    bpy.data.scenes.remove(scene)


def main():
    bpy.context.preferences.filepaths.save_version = 0
    startup = bpy.context.scene
    objects = [build_species(name, species) for name, species in SPECIES.items()]
    build_projectile()
    bpy.data.scenes.remove(startup)
    if '--preview' in sys.argv:
        render_preview(objects, sys.argv[sys.argv.index('--preview') + 1])
    bpy.context.window.scene = bpy.data.scenes['SlimeMelee']
    bpy.ops.wm.save_as_mainfile(filepath=str(BASE / 'SlimeFamily.blend'))


main()
