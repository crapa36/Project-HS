"""Build the spruce, large-leaf plant, waypost lantern and boulder facets.

Run from the repository root with Python. Rerunning reproduces the same meshes.
"""
import json
import math
import random
from pathlib import Path

from environment_tables import ROCK_RADII
from mesh_indexing import index_mesh

MESHES = Path(__file__).resolve().parents[2] / 'ContentSource/Models/Environment/environment_meshes.json'
DETAIL_PAGE, ADDITIONS_PAGE = 0, 1
NEEDLES = (.530, .720, .785, .962)
BARK = (.765, .985, .515, .735)
IRON = (.02, .10, .27, .48)
BROAD_LEAF = (.015, .235, .015, .235)
STEM = (.765, .985, .265, .485)
GLASS = (.765, .985, .015, .235)
WAYPOST_TRIANGLES = {'': 2368, '1': 660, '2': 364}


def add(a, b, s=1.0):
    return tuple(x + y*s for x, y in zip(a, b))


def unit(a):
    length = math.sqrt(sum(x*x for x in a)) or 1.0
    return tuple(x/length for x in a)


def dot(a, b):
    return sum(x*y for x, y in zip(a, b))


def cross(a, b):
    return (a[1]*b[2] - a[2]*b[1], a[2]*b[0] - a[0]*b[2], a[0]*b[1] - a[1]*b[0])


class Mesh:
    def __init__(self):
        self.vertices = []

    def triangle(self, corners, cell, tangent, page=ADDITIONS_PAGE):
        for position, normal, (u, v) in corners:
            t = unit(add(tangent, normal, -dot(tangent, normal)))
            self.vertices.append([*position, *normal, cell[0] + u*(cell[1] - cell[0]),
                                  cell[2] + v*(cell[3] - cell[2]), *t, 1.0, page])

    def tube(self, points, radii, sides, cell=BARK, page=ADDITIONS_PAGE):
        rings = []
        for index, point in enumerate(points):
            axis = unit(add(points[min(index + 1, len(points) - 1)], points[max(index - 1, 0)], -1))
            right = unit(cross(axis, (1, 0, 0) if abs(axis[0]) < .9 else (0, 0, 1)))
            up = cross(right, axis)
            ring = []
            for side in range(sides + 1):
                angle = math.tau * side / sides
                normal = add(tuple(x*math.cos(angle) for x in right), up, math.sin(angle))
                wrap = side / sides
                ring.append((add(point, normal, radii[index]), normal,
                             (1 - abs(2*wrap - 1), abs((index * .5) % 2 - 1)), axis))
            rings.append(ring)
        for lower, upper in zip(rings, rings[1:]):
            for side in range(sides):
                a, b, c, d = lower[side], lower[side + 1], upper[side + 1], upper[side]
                self.triangle([a[:3], c[:3], b[:3]], cell, a[3], page)
                self.triangle([a[:3], d[:3], c[:3]], cell, a[3], page)

    def twig(self, root, direction, length, width, shade, outward):
        """A slim folded spray of needles; shade runs from the dark interior to young tips."""
        side = unit(cross(direction, (0, 1, 0)))
        tip = add(root, direction, length)
        crown = unit(add((0, .70, 0), outward, .7))
        for sign in (-1, 1):
            wing = add(add(root, direction, .42*length), add(tuple(x*sign*width*.5 for x in side), (0, -.25*width, 0)))
            face = [(root, crown, (max(shade - .22, 0), .05)),
                    (wing, unit(add(add((0, .55, 0), outward, .7), side, .6*sign)), (shade, .5)),
                    (tip, crown, (min(shade + .12, 1), .95))]
            self.triangle(face if sign > 0 else face[::-1], NEEDLES, direction)


def spruce(level):
    rng = random.Random(2606)
    mesh = Mesh()
    height = 6.6
    keep, lengthen, widen = ((1.0, 1.0, 1.0), (.45, 1.15, 1.55), (.18, 1.45, 2.1))[level]
    trunk = [(.05*math.sin(k*.7), height*k/12, .05*math.cos(k*.9) - .05) for k in range(13)]
    mesh.tube(trunk, [.15*(1 - k/12)**.9 + .012 for k in range(13)], (12, 8, 6)[level])
    member = 0
    whorls = 27
    for whorl in range(whorls):
        rise = whorl / (whorls - 1)
        base_height = .62 + (height - .80) * rise**.94
        reach = 1.50 * (1 - rise)**.85 + .14
        boughs = 8 if rise < .75 else 5
        for branch in range(boughs):
            azimuth = whorl*1.93 + branch*math.tau/boughs + rng.uniform(-.28, .28)
            out = (math.cos(azimuth), 0.0, math.sin(azimuth))
            side = (-out[2], 0.0, out[0])
            length = reach * rng.uniform(.62, 1.14)
            sag = length * (.52 - .72*rise)
            level_point = base_height + rng.uniform(-.10, .10)

            def at(t):
                # Boughs droop under their own weight and lift again at the tip.
                return (out[0]*length*t, level_point - sag*t*(1.65 - .95*t), out[2]*length*t)
            if level == 0:
                mesh.tube([at(t) for t in (0, .5, .9)], [.022*(1 - rise) + .008, .012, .003], 4)
            count = max(5, int(length * 25))
            for index in range(count):
                t = (index + .6) / count
                spread = (.38*(1 - .70*t) + .06) * (.60 + .40*length)
                for hand in (-1, 0, 1):
                    member += 1
                    tilt = hand*rng.uniform(.55, 1.15) if hand else rng.uniform(-.3, .3)
                    direction = unit(add(add(out, side, tilt), (0, rng.uniform(-.85, .02) if hand else rng.uniform(-.1, .45), 0)))
                    wild = rng.uniform(.75, 1.25)
                    shade = min(1, max(.22, .20 + .55*t + rng.uniform(-.16, .20)))
                    if ((member * 2654435761) & 0xffff) / 65536 < keep:
                        mesh.twig(at(t), direction, spread*wild*lengthen*(1 if hand else .55), .050*widen, shade, out)
            mesh.twig(at(.88), unit(add(out, (0, .10 + .8*rise, 0))), .24*length**.5, .055*math.sqrt(widen), .85, out)
    for index in range(7):
        angle = index * math.tau / 7
        mesh.twig((trunk[-1][0], height - .22, trunk[-1][2]), unit((.30*math.cos(angle), 1, .30*math.sin(angle))),
                  .30, .045, .7, (math.cos(angle), 0, math.sin(angle)))
    return mesh.vertices


def broadleaf(level):
    rng = random.Random(707)
    mesh = Mesh()
    steps = ((0, .14, .34, .56, .78, 1), (0, .3, .65, 1), (0, .45, 1))[level]
    for stem in range(9):
        azimuth = stem * 2.399963
        out = (math.cos(azimuth), 0.0, math.sin(azimuth))
        lean, height = rng.uniform(.08, .30), rng.uniform(.20, .56)
        mesh.tube([add((0, height*t, 0), out, lean*t*t) for t in (0, .5, 1)], [.011, .009, .006],
                  (6, 4, 3)[level], STEM, DETAIL_PAGE)
        for leaf in range(5):
            t = 1.0 - .17*leaf
            root = add((0, height*t, 0), out, lean*t*t)
            turn = azimuth + leaf*2.399963 + rng.uniform(-.3, .3)
            forward = (math.cos(turn), 0.0, math.sin(turn))
            side = (-forward[2], 0.0, forward[0])
            length = rng.uniform(.34, .52) * (1.0 if leaf else .7)
            width, rise, droop = length*rng.uniform(.56, .72), rng.uniform(.25, .65), rng.uniform(.45, .85)
            rows = []
            for u in steps:
                half = .5*width*(math.sin(math.pi*u**.72)**.8 if 0 < u < 1 else 0)
                spine = add(add(root, forward, length*u), (0, length*(rise*u - droop*u*u), 0))
                ridge = unit(add((0, 1, 0), forward, 2*droop*u - rise))
                row = [(spine, ridge, (.5, u))]
                for hand in (-1, 1):
                    lift = half*(.38 + .12*math.sin(u*17 + leaf + hand))
                    row.append((add(add(spine, side, hand*half), (0, lift, 0)),
                                unit(add(ridge, side, -.42*hand)), (.5 + .48*hand, u)))
                rows.append(row)
            for near, far in zip(rows, rows[1:]):
                for hand in (1, 2):
                    quad = [near[0], far[0], far[hand], near[hand]]
                    if hand == 2:
                        quad.reverse()
                    for face in (quad[:3], [quad[0], quad[2], quad[3]]):
                        if len({corner[0] for corner in face}) == 3:
                            mesh.triangle(face, BROAD_LEAF, side, DETAIL_PAGE)
    return mesh.vertices


def lantern():
    mesh = Mesh()
    x = -.36

    def box(center, half, cell=IRON, page=ADDITIONS_PAGE, top=1.0):
        for axis in range(3):
            for sign in (-1, 1):
                u, v = (axis + 1) % 3, (axis + 2) % 3
                corners = []
                for a, b in ((-1, -1), (1, -1), (1, 1), (-1, 1)):
                    point, normal = [0.0]*3, [0.0]*3
                    point[axis], point[u], point[v] = sign*half[axis], a*half[u], b*half[v]
                    if point[1] > 0:
                        point[0] *= top
                        point[2] *= top
                    normal[axis] = float(sign)
                    corners.append((add(center, point), tuple(normal), (.5 + .5*a, .5 + .5*b)))
                if sign < 0:
                    corners.reverse()
                tangent = tuple(float(k == u) for k in range(3))
                mesh.triangle(corners[:3], cell, tangent, page)
                mesh.triangle([corners[0], corners[2], corners[3]], cell, tangent, page)
    box((-.20, 2.36, 0), (.20, .012, .012))
    mesh.tube([(-.06, 2.14, 0), (-.16, 2.20, 0), (-.28, 2.35, 0)], [.009]*3, 5, IRON)
    mesh.tube([(x, 2.36, 0), (x, 2.23, 0)], [.005]*2, 5, IRON)
    box((x, 2.195, 0), (.095, .035, .095), top=.28)
    box((x, 1.90, 0), (.088, .014, .088))
    box((x, 2.035, 0), (.052, .10, .052), GLASS, DETAIL_PAGE)
    for a in (-1, 1):
        for b in (-1, 1):
            box((x + .072*a, 2.035, .072*b), (.008, .125, .008))
    return mesh.vertices


def faceted(mesh, variant):
    rng = random.Random(4100 + variant)
    radii = ROCK_RADII[variant]
    center = (0, .62, 0)
    planes = []
    for index in range(15):
        y = 1 - 1.25*(index + .5)/15
        angle = index*2.399963 + rng.uniform(-.35, .35)
        ring = math.sqrt(1 - y*y)
        normal = unit((ring*math.cos(angle), y + rng.uniform(-.1, .1), ring*math.sin(angle)))
        support = math.sqrt(sum((n*r)**2 for n, r in zip(normal, radii)))
        planes.append((normal, support*rng.uniform(.80, .93)))

    def cut(vertex):
        point = tuple(vertex[:3])
        for _ in range(40):
            for normal, offset in planes:
                over = dot(normal, add(point, center, -1)) - offset
                if over > 1e-5:
                    point = add(point, normal, -over)
        return point
    positions = [cut(vertex) for vertex in mesh['vertices']]
    key = [tuple(round(x, 4) for x in point) for point in positions]
    faces = [mesh['indices'][k:k + 3] for k in range(0, len(mesh['indices']), 3)]
    areas = [cross(add(positions[b], positions[a], -1), add(positions[c], positions[a], -1)) for a, b, c in faces]
    winding = math.copysign(1, sum(dot(area, add(positions[face[0]], center, -1)) for face, area in zip(faces, areas)))
    areas = [tuple(winding*x for x in area) for area in areas]
    around = {}
    for face, area in zip(faces, areas):
        for i in face:
            around.setdefault(key[i], []).append((area, unit(area)))
    vertices = []
    for face, area in zip(faces, areas):
        facing = unit(area)
        for i in face:
            source = mesh['vertices'][i]
            normal = facing
            for other, direction in around[key[i]]:
                if dot(direction, facing) > .86:
                    normal = add(normal, other, 1e4)
            normal = unit(normal)
            tangent = unit(add(source[8:11], normal, -dot(source[8:11], normal)))
            vertices.append([*positions[i], *normal, *source[6:8], *tangent, *source[11:]])
    return index_mesh({'name': mesh['name'], 'vertices': vertices})


if __name__ == '__main__':
    document = json.loads(MESHES.read_text(encoding='utf-8'))
    for position, mesh in enumerate(document['meshes']):
        name, _, level = mesh['name'].partition('_lod')
        if name == 'pine_field':
            document['meshes'][position] = index_mesh({'name': mesh['name'], 'vertices': spruce(int(level or 0))})
        elif name == 'shrub_low':
            document['meshes'][position] = index_mesh({'name': mesh['name'], 'vertices': broadleaf(int(level or 0))})
        elif name == 'waypost':
            post = [mesh['vertices'][i] for i in mesh['indices'][:3*WAYPOST_TRIANGLES[level]]]
            document['meshes'][position] = index_mesh({'name': mesh['name'], 'vertices': post + lantern()})
        elif name in ('rock_0', 'rock_1', 'rock_2', 'rock_3'):
            document['meshes'][position] = faceted(mesh, int(name[-1]))
        else:
            continue
        print(mesh['name'], len(document['meshes'][position]['indices'])//3)
    MESHES.write_text(json.dumps(document, separators=(',', ':')), encoding='utf-8')
