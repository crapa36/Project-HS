"""Run with Blender --python, or runpy.run_path through Blender MCP. Authored metre-scale assets; original scene is preserved.

Prefer tools/art/rebuild_props.py environment <family>..., which also runs the mesh post-processes.
"""
import bpy, math, random, json
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
from environment_tables import BLADE_SWATCHES, BLADE_V_HALF, ROCK_RADII, painted_swatch
from environment_mesh_source import group_lods, index_mesh, write_mesh
from mathutils import Vector
ROOT=Path(__file__).resolve().parents[2]
OUT=ROOT/'ContentSource/Models/Environment'
PACK=ROOT/'ContentSource/Textures/Environment'
SPEC=json.loads((PACK/'project_hs_environment_materials_v9_LEAN.json').read_text())
SCENE=bpy.data.scenes.new('HS_Environment_v9')
bpy.context.window.scene=SCENE
SCENE.unit_settings.system='METRIC'
SCENE.unit_settings.scale_length=1
ASSETS=[]

def image(path,noncolor=False):
    im=bpy.data.images.load(str(PACK/path),check_existing=True)
    if noncolor: im.colorspace_settings.name='Non-Color'
    return im

def material(name,paths,rect=None):
    m=bpy.data.materials.new('HSv9_'+name);m.use_nodes=True
    ns=m.node_tree.nodes;lk=m.node_tree.links;bs=ns.get('Principled BSDF')
    bs.inputs['Roughness'].default_value=.8
    uv=ns.new('ShaderNodeTexCoord').outputs['UV']
    if rect:
        scale=ns.new('ShaderNodeVectorMath');scale.operation='MULTIPLY';scale.inputs[1].default_value=(rect[3]/2048,-rect[4]/2048,1);lk.new(uv,scale.inputs[0])
        offset=ns.new('ShaderNodeVectorMath');offset.operation='ADD';offset.inputs[1].default_value=(rect[1]/2048,1-rect[2]/2048,0);lk.new(scale.outputs['Vector'],offset.inputs[0]);uv=offset.outputs['Vector']
    base=ns.new('ShaderNodeTexImage');base.image=image(paths['base_color']);lk.new(uv,base.inputs['Vector']);lk.new(base.outputs['Color'],bs.inputs['Base Color'])
    if rect:
        lk.new(base.outputs['Alpha'],bs.inputs['Alpha'])
        if hasattr(m,'surface_render_method'):m.surface_render_method='DITHERED'
        m.use_backface_culling=False
    # Source normal maps are provisional; retained exactly from the supplied pack.
    tex=ns.new('ShaderNodeTexImage');tex.image=image(paths['normal'],True);lk.new(uv,tex.inputs['Vector'])
    normal=ns.new('ShaderNodeNormalMap');lk.new(tex.outputs['Color'],normal.inputs['Color']);lk.new(normal.outputs['Normal'],bs.inputs['Normal'])
    rough=ns.new('ShaderNodeTexImage');rough.image=image(paths.get('surface_ra',paths.get('roughness')),True);lk.new(uv,rough.inputs['Vector'])
    sep=ns.new('ShaderNodeSeparateColor');lk.new(rough.outputs['Color'],sep.inputs['Color']);lk.new(sep.outputs['Red'],bs.inputs['Roughness'])
    return m
BARK=material('bark',SPEC['opaque_mesh']['materials'][1]['textures'])
ROCK=material('rock',SPEC['opaque_mesh']['materials'][0]['textures'])
LEAVES=[material('leaf_%02d'%i,SPEC['foliage']['leaf']['pages'][r[0]],r) for i,r in enumerate(SPEC['foliage']['leaf']['entries'])]
GRASSES=[material('grass_%02d'%i,SPEC['foliage']['grass']['pages'][r[0]],r) for i,r in enumerate(SPEC['foliage']['grass']['entries'])]

class Builder:
    def __init__(self):self.v=[];self.f=[];self.uv=[];self.mat=[]
    def face(self,pts,uvs,mat=0):
        start=len(self.v);self.v.extend(tuple(p) for p in pts);self.f.append(tuple(range(start,start+len(pts))));self.uv.append(uvs);self.mat.append(mat)
    def tube(self,points,radii,sides=12,cell=None):
        rings=[];lengths=[0];x=None
        for a,b in zip(points,points[1:]):lengths.append(lengths[-1]+(b-a).length)
        for k,p in enumerate(points):
            tangent=(points[min(k+1,len(points)-1)]-points[max(0,k-1)]).normalized()
            if x is None:x=tangent.cross(Vector((0,1,0)) if abs(tangent.y)<.9 else Vector((1,0,0)))
            # Carry the frame along the axis so a wandering branch never twists its rings.
            x=(x-tangent*x.dot(tangent)).normalized();y=tangent.cross(x).normalized()
            ring=[]
            for j in range(sides+1):
                a=2*math.pi*j/sides
                radius=radii[k]*(1+.055*math.cos(a*5+k*.18))
                ring.append(p+(x*math.cos(a)+y*math.sin(a))*radius)
            rings.append(ring)
        tiles=max(1,round(2*math.pi*max(radii)))
        def uv(j,k):
            if cell is None:return (j/sides*tiles,lengths[k])
            # An atlas cell cannot repeat, so it is mirrored around the stem and along it, folding on a ring.
            half=(sides+1)//2
            return (cell[0]+(cell[1]-cell[0])*(j/half if j<=half else (sides-j)/(sides-half)),cell[2]+(cell[3]-cell[2])*abs(k*cell[4]%2-1))
        page=int(cell is not None)
        for k in range(len(points)-1):
            for j in range(sides):
                self.face([rings[k][j],rings[k][j+1],rings[k+1][j+1],rings[k+1][j]],[uv(j,k),uv(j+1,k),uv(j+1,k+1),uv(j,k+1)],page)
        # Cap terminal branches; hidden embedded branch bases need no overlapping caps.
        end=points[-1]
        for j in range(sides):self.face([rings[-1][j],rings[-1][j+1],end],[uv(j,-1),uv(j+1,-1),uv(j+.5,-2)],page)
    def card(self,center,right,up,width,height,entry,flip_u=False):
        corners=((0,0),(1,0),(1,1),(0,1))
        self.face([center+right*((u-.5)*width)+up*(v*height) for u,v in corners],[((1-u if flip_u else u),1-v) for u,v in corners],entry)
    def object(self,name,mats,smooth=True,closed=True):
        order=sorted(range(len(self.f)),key=self.mat.__getitem__)
        self.f,self.uv,self.mat=([column[i] for i in order] for column in (self.f,self.uv,self.mat))
        mesh=bpy.data.meshes.new('HSv9_'+name);mesh.from_pydata(self.v,[],self.f);mesh.update()
        obj=bpy.data.objects.new(name,mesh);SCENE.collection.objects.link(obj)
        for mat in mats:mesh.materials.append(mat)
        layer=mesh.uv_layers.new(name='UVMap')
        for poly,uv,mi in zip(mesh.polygons,self.uv,self.mat):
            poly.material_index=mi;poly.use_smooth=smooth
            for li,p in zip(poly.loop_indices,uv):layer.data[li].uv=p
        # Weld matching positions while retaining UV seams in loop data.
        import bmesh
        bm=bmesh.new();bm.from_mesh(mesh)
        bmesh.ops.remove_doubles(bm,verts=list(bm.verts),dist=.00001)
        if closed:bmesh.ops.recalc_face_normals(bm,faces=list(bm.faces))
        bm.to_mesh(mesh);bm.free();mesh.update()
        ASSETS.append(obj);return obj

# Crown envelopes in metres: height of the first fork and of the straight leader, girth, and foliage masses (centre, radius, squash).
TREES=(
    dict(group='oak_lobed',fork=1.20,leader=1.9,girth=.205,seed=911,crown=(0,0,3.45),extent=(1.75,1.75,1.70),masses=19,mass=(.50,.82),squash=.74),
    dict(group='maple_lobed',fork=1.25,leader=3.3,girth=.165,seed=1423,crown=(0,0,3.60),extent=(1.50,1.50,2.00),masses=19,mass=(.46,.76),squash=.84),
    dict(group='serrated_oval',fork=1.30,leader=5.0,girth=.130,seed=2281,crown=(0,0,4.00),extent=(1.58,1.40,2.50),masses=21,mass=(.28,.54),squash=.74))

# Birches carry the slender crown, so their stems follow the same branches.
BIRCH_BARK,TWIG_BARK=(.765,.985,.765,.945),(.765,.985,.515,.735)

def foliage_masses(tree,rng):
    """Cover a dome with overlapping masses, a closed top included, so the crown reads from above."""
    centre,extent,count=Vector(tree['crown']),tree['extent'],tree['masses'];masses=[]
    for index in range(count):
        rise=1-1.62*(index+.5)/count;around=index*2.399963+rng.uniform(-.35,.35);flat=math.sqrt(1-rise*rise)
        depth=rng.uniform(.70,1.16)
        position=centre+Vector((math.cos(around)*flat*extent[0],math.sin(around)*flat*extent[1],rise*extent[2]))*depth
        masses.append((position,rng.uniform(*tree['mass'])*(1-.18*max(0,rise)),tree['squash']))
    masses.append((centre+Vector((0,0,.45*extent[2])),.62*extent[0],tree['squash']))
    return masses

def grow_tree(tree,rng):
    """Space colonization (Runions et al. 2007): branches grow toward free points inside the foliage masses."""
    from mathutils.kdtree import KDTree
    masses=foliage_masses(tree,rng);free=[]
    for position,radius,squash in masses:
        for _ in range(int(135*radius*radius)):
            way=Vector([rng.gauss(0,1) for _ in range(3)]).normalized()*radius*rng.uniform(.25,1)**.5
            free.append(position+Vector((way.x,way.y,way.z*squash)))
    step=.17;nodes=[Vector((0,0,0))];parents=[-1]
    drift=rng.uniform(0,6.28)
    while nodes[-1].z<tree['leader']:
        sway=Vector((math.sin(nodes[-1].z*1.7+drift),math.cos(nodes[-1].z*1.3+drift),0))*.10
        parents.append(len(nodes)-1);nodes.append(nodes[-1]+(Vector((0,0,1))+sway).normalized()*step)
    reach=10.0
    for _ in range(90):
        grown_so_far=KDTree(len(nodes))
        for i,node in enumerate(nodes):grown_so_far.insert(node,i)
        grown_so_far.balance();pull={}
        for point in free:
            _,i,distance=grown_so_far.find(point)
            if distance<reach:pull[i]=pull.get(i,Vector())+(point-nodes[i])/max(distance,1e-4)
        grown=[]
        for i,way in pull.items():
            onward=(nodes[i]-nodes[parents[i]]).normalized() if parents[i]>=0 else Vector((0,0,1))
            way=way.normalized()+onward*.45+Vector([rng.uniform(-.16,.16) for _ in range(3)])
            tip=nodes[i]+way.normalized()*step
            if grown_so_far.find(tip)[2]>.45*step:grown.append((i,tip))
        if not grown:break
        for i,tip in grown:parents.append(i);nodes.append(tip)
        free=[p for p in free if all((p-tip).length_squared>.0784 for _,tip in grown)]
        if not free:break
        if len(nodes)>60:reach=1.3
    children=[[] for _ in nodes]
    for i,parent in enumerate(parents):
        if parent>=0:children[parent].append(i)
    tips=[0]*len(nodes)
    for i in reversed(range(len(nodes))):tips[i]=max(1,sum(tips[c] for c in children[i]))
    # Straighten the growth jitter; tips stay on the crown.
    for _ in range(3):
        nodes=[(node*2+nodes[parents[i]]+sum((nodes[c] for c in children[i]),Vector())/len(children[i]))/4
               if parents[i]>=0 and children[i] else node for i,node in enumerate(nodes)]
    return nodes,parents,children,tips,masses

def build_tree(variant,level=0):
    tree=TREES[variant];rng=random.Random(tree['seed']);leaf_rng=random.Random(5300+variant);wood=Builder();leaf=Builder();birch=Builder()
    keep,enlarge=((1.0,1.0),(.5,1.36),(.2,2.05))[level];spray=0
    nodes,parents,children,tips,masses=grow_tree(tree,rng)
    # Pipe model: a branch carries the cross-section of the twigs it feeds.
    radius=[max(.0055,tree['girth']*(count/tips[0])**.47) for count in tips]
    for i,node in enumerate(nodes):
        if node.z<tree['fork']:radius[i]*=1+.10*(1-node.z/tree['fork'])+.30*(1-node.z/tree['fork'])**8
    thinnest=(0,.017,.036)[level]
    chains=[[0]]
    while chains:
        chain=chains.pop();trunk=len(chain)==1
        while children[chain[-1]]:
            onward,*sides=sorted(children[chain[-1]],key=tips.__getitem__,reverse=True)
            chains.extend([chain[-1],side] for side in sides);chain.append(onward)
        girths=[radius[i] for i in chain]
        if not trunk:girths[0]=girths[1]*1.15
        girths[-1]*=.45
        if girths[0]<thinnest:continue
        stride=1 if girths[0]>.05 and level==0 else 2
        kept=[k for k,i in enumerate(chain) if k%stride==0 or k==len(chain)-1 or level==0 and len(children[i])>1]
        around=16 if girths[0]>.15 else 9 if girths[0]>.06 else 5 if girths[0]>.02 else 3
        wood.tube([nodes[chain[k]] for k in kept],[girths[k] for k in kept],max(3,around*2//3) if level else around)
        if variant==2:
            birch.tube([nodes[chain[k]] for k in kept],[.62*girths[k]+.002 for k in kept],max(3,around*2//3) if level else around,
                       (*(BIRCH_BARK if girths[0]>.02 else TWIG_BARK),.25*stride))
    for root in range(6):
        angle=root*math.tau/6+rng.uniform(-.38,.38);length=rng.uniform(.62,1.04);turn=rng.uniform(-.4,.4);girth=tree['girth']*rng.uniform(.5,.72)
        way=lambda t:Vector((math.cos(angle+turn*t*t),math.sin(angle+turn*t*t),0))*length*t
        wood.tube([way(t)+Vector((0,0,.40*(1-t)**2.2-.02*t)) for t in (.06,.22,.4,.6,.8,1)],[girth*(1-t)**.8+.008 for t in (.06,.22,.4,.6,.8,1)],(9,6,4)[level])
    entries=[i for i,r in enumerate(SPEC['foliage']['leaf']['entries']) if r[5]==tree['group']]
    bearing=[i for i in range(len(nodes)) if tips[i]<=4 and nodes[i].z>tree['fork']+.2]
    heart=Vector(tree['crown'])-Vector((0,0,.5*tree['extent'][2]))
    sprays=round(5200/len(bearing))
    for i in bearing:
        mass=min(masses,key=lambda mass:(nodes[i]-mass[0]).length_squared/mass[1]**2)[0]
        for _ in range(sprays):
            entry=leaf_rng.choice(entries);r=SPEC['foliage']['leaf']['entries'][entry]
            at=nodes[i]+Vector([leaf_rng.gauss(0,1) for _ in range(3)]).normalized()*(.21*leaf_rng.random()**.6)
            # Leaves turn their faces to the open sky, away from the mass that shades them.
            facing=((at-mass).normalized()*.75+(at-heart).normalized()*.35+Vector((0,0,.28))+
                    Vector([leaf_rng.gauss(0,1) for _ in range(3)])*.44).normalized()
            hang=Vector((leaf_rng.uniform(-1,1),leaf_rng.uniform(-1,1),leaf_rng.uniform(-.2,1.2)))
            right=hang.cross(facing).normalized();up=facing.cross(right).normalized()
            h=leaf_rng.uniform(.14,.22)*enlarge
            spray+=1
            if ((spray*2654435761)&0xffff)/65536<keep:
                flip_u=bool(((spray*2654435761)>>16)&1)
                roll=((((spray*2246822519)&0xffff)/65535.0)-.5)*.55
                cr,sr=math.cos(roll),math.sin(roll)
                r_rot=right*cr+up*sr;u_rot=up*cr-right*sr
                leaf.card(at-u_rot*.5*h,r_rot,u_rot,h*r[3]/r[4],h,entry,flip_u=flip_u)
    suffix=f'_lod{level}' if level else ''
    a=wood.object(f'trunk_{variant}{suffix}',[BARK]);b=leaf.object(f'leaf_{variant}{suffix}',LEAVES,closed=False)
    if variant==2:birch.object(f'birch_field{suffix}',[BARK,BARK]).location=(18,0,0)
    a.location=b.location=(variant*6,0,0)
    for obj in (a,b):obj.hide_render=bool(level);obj.hide_set(bool(level))
    a['species']=b['species']=tree['group']
    return a,b

def round_grass_normals(mesh):
    # The blade's two edges shade as a curved sheet without widening its silhouette.
    mesh.calc_tangents(uvmap='UVMap')
    uv = mesh.uv_layers.active.data
    normals = [None] * len(mesh.loops)
    for face in mesh.polygons:
        us = [uv[i].uv.x for i in face.loop_indices]
        center = .5 * (min(us) + max(us))
        for i in face.loop_indices:
            delta = uv[i].uv.x - center
            side = 0 if abs(delta) < 1e-6 else math.copysign(1, delta)
            loop = mesh.loops[i]
            normals[i] = (loop.normal + loop.tangent * (.55 * side)).normalized()
    mesh.normals_split_custom_set(normals)


def build_grass(variant, level=0):
    rng = random.Random(1200 + variant)
    grass = Builder()
    swatches = BLADE_SWATCHES
    yellow, straw, violet = map(painted_swatch, ('yellow', 'straw', 'violet'))
    keep, widen = ((1.0, 1.0), (.42, 1.7), (.17, 3.0))[level]
    member = 0

    def kept():
        nonlocal member
        member += 1
        return ((member * 2654435761) & 0xffff) / 65536 < keep

    def ribbon(base, spine, across, half_width, steps, swatch, light=1.0, shadow=0.0):
        entry, u, v_center = swatch
        previous = previous_uv = None
        for t in steps:
            point = base + spine(t)
            v = v_center + BLADE_V_HALF - 2*BLADE_V_HALF*(shadow + (light - shadow)*t)
            if t == 1:
                grass.face([previous[0], previous[1], point],
                           [previous_uv[0], previous_uv[1], (u, v)], entry)
            else:
                half = half_width(t)
                pair = (point - across*half, point + across*half)
                uv = ((u - .010, v), (u + .010, v))
                if previous is not None:
                    grass.face([previous[0], previous[1], pair[1], pair[0]],
                               [previous_uv[0], previous_uv[1], uv[1], uv[0]], entry)
                previous, previous_uv = pair, uv

    def scattered(count, extent, phase=0.0):
        for root in range(count):
            angle = root * 2.399963 + phase + rng.uniform(-.3, .3)
            radius = extent * math.sqrt((root + rng.random()) / count)
            yield Vector((radius * math.cos(angle), radius * math.sin(angle), 0))

    def blade(base, angle, height, reach, width, steps, light=1.0, nod=0.0):
        swatch = rng.choice(swatches)
        bend = rng.uniform(-.35, .35) * reach
        lean = Vector((math.cos(angle), math.sin(angle), 0))
        side = Vector((-math.sin(angle), math.cos(angle), 0))
        twist = angle + rng.uniform(-.5, .5)
        across = Vector((-math.sin(twist), math.cos(twist), 0))
        if kept():
            ribbon(base, lambda t: lean * (reach * t ** 1.8) + side * (bend * t * t) +
                   Vector((0, 0, height * (1.55*t - .55*t*t - nod * t ** 4))),
                   across, lambda t: .5 * width * widen * (1 - .75*t*t), steps, swatch, light)

    def understorey(count, tallest):
        for center in scattered(count, .88):
            angle = rng.uniform(0, math.tau)
            for index in range(2):
                height = tallest * rng.uniform(.45, 1.0)
                blade(center, angle + index * 2.4 + rng.uniform(-.5, .5), height, height * rng.uniform(.3, 1.1),
                      rng.uniform(.018, .028), (0, .55, 1), rng.uniform(.25, .60))

    def arching(tufts, blades, height_range, width, heading=None, spread=math.pi, extent=.80):
        for center in scattered(tufts, extent, 1.9):
            turn = rng.uniform(0, math.tau) if heading is None else heading
            vigour = rng.uniform(.65, 1.0)
            for index in range(blades):
                height = vigour * rng.uniform(*height_range)
                offset = Vector((rng.uniform(-.035, .035), rng.uniform(-.035, .035), 0))
                blade(center + offset, turn + rng.uniform(-spread, spread), height, height * rng.uniform(.35, 1.05),
                      width * rng.uniform(.75, 1.2), (0, .3, .58, .82, 1), rng.uniform(.65, 1.0), rng.uniform(.05, .45))

    def leaf(base, angle, length, width, rise, droop, swatch, steps, light):
        lean = Vector((math.cos(angle), math.sin(angle), 0))
        if kept():
            ribbon(base, lambda t: lean * (length * t) + Vector((0, 0, rise*t - droop*t*t)),
                   Vector((-math.sin(angle), math.cos(angle), 0)),
                   lambda t: .5 * width * math.sqrt(widen) * (.16 if t == 0 else 1 if t < .6 else .74),
                   steps, swatch, light, .65*light)

    def herbs(count, stem_range, leaf_range, extent=.80):
        for center in scattered(count, extent, 1.1):
            stem = rng.uniform(*stem_range)
            tilt = Vector((rng.uniform(-.55, .55), rng.uniform(-.55, .55), 0)) * stem
            leaves = rng.randint(6, 10)
            swatch = rng.choice(swatches)
            for index in range(leaves):
                t = (index + .6) / leaves
                length = rng.uniform(*leaf_range) * (1.2 - .5 * t)
                leaf(center + tilt * t * t + Vector((0, 0, stem * t)), index * 2.399963 + rng.uniform(-.6, .6),
                     length, length * rng.uniform(.38, .60), length * rng.uniform(0, .6),
                     length * rng.uniform(.1, .45), swatch, (0, .3, .65, 1), min(1, .25 + .85 * t * rng.uniform(.7, 1.2)))

    def rosettes(count, size_range):
        for center in scattered(count, .60, .6):
            size = rng.uniform(*size_range)
            phase = rng.uniform(0, math.tau)
            swatch = rng.choice(swatches)
            leaves = rng.randint(5, 8)
            for index in range(leaves):
                length = size * rng.uniform(.55, 1.1)
                leaf(center + Vector((0, 0, .03)), phase + index * 2.399963 + rng.uniform(-.5, .5), length,
                     length * rng.uniform(.24, .36), length * rng.uniform(.5, 1.4),
                     length * rng.uniform(.4, .9), swatch, (0, .22, .5, .8, 1), rng.uniform(.45, .8))

    def flowers(count, petal, height_range):
        petals = (5, 3, 2)[level]
        for _ in range(count):
            angle = rng.uniform(0, math.tau)
            radius = .8 * math.sqrt(rng.random())
            lean = Vector((rng.uniform(-.12, .12), rng.uniform(-.12, .12), 0))
            height = rng.uniform(*height_range)
            base = Vector((radius * math.cos(angle), radius * math.sin(angle), 0))
            facing = rng.uniform(0, math.tau)
            reach = rng.uniform(.022, .032)
            if level == 0:
                ribbon(base, lambda t: lean * (t*t) + Vector((0, 0, height*t)),
                       Vector((-math.sin(facing), math.cos(facing), 0)), lambda t: .004, (0, .6, 1), swatches[0])
            for index in range(petals):
                turn = facing + index * math.tau / petals
                out = Vector((math.cos(turn), math.sin(turn), .35))
                ribbon(base + lean + Vector((0, 0, height)) + out * (reach * 0.22), lambda t: out * (reach*t),
                       Vector((-math.sin(turn), math.cos(turn), 0)),
                       lambda t: reach * (.12 if t == 0 else .50), (0, .65, 1), petal)

    def seed_heads(count):
        for center in scattered(count, .78, 2.0):
            angle = rng.uniform(0, math.tau)
            lean = Vector((math.cos(angle), math.sin(angle), 0))
            across = Vector((-math.sin(angle), math.cos(angle), 0))
            height, bow = rng.uniform(.78, 1.12), rng.uniform(.10, .34)
            if not kept():
                continue
            spine = lambda t: lean * (bow*t*t) + Vector((0, 0, height*t - .35*bow*t*t))
            if level == 0:
                ribbon(center, lambda t: spine(.8*t), across, lambda t: .004, (0, .6, 1), straw)
            for side in (across, (lean + Vector((0, 0, -.5))).normalized()):
                ribbon(center, lambda t: spine(.76 + .24*t), side,
                       lambda t: .0042 * widen * (.35 if t == 0 else 1 if t < .5 else .7), (0, .25, .65, 1), straw)

    def vetch(count):
        for center in scattered(count, .62, 2.2):
            height, facing = rng.uniform(.48, .82), rng.uniform(0, math.tau)
            lean = Vector((math.cos(facing), math.sin(facing), 0))
            florets = (7, 4, 2)[level]
            turns = [rng.uniform(-1.3, 1.3) for _ in range(7)]
            for index in range(florets):
                t = index / florets
                turn = facing + turns[index]
                out = Vector((math.cos(turn), math.sin(turn), -.25))
                size = .034 * (1.1 - .5*t) * math.sqrt(7 / florets)
                ribbon(center + lean * (.10*t) + Vector((0, 0, height + .15*t)), lambda q: out * (size*q),
                       Vector((-math.sin(turn), math.cos(turn), 0)),
                       lambda q: .32 * size * (.6 if q == 0 else 1), (0, .6, 1), violet)

    if variant == 0:
        understorey(62, .30)
        arching(20, 5, (.26, .58), .017)
        herbs(4, (.10, .22), (.06, .10))
    elif variant == 1:
        understorey(40, .30)
        arching(5, 26, (.58, 1.0), .019, extent=.60)
        arching(8, 4, (.40, .75), .016)
    elif variant == 2:
        understorey(40, .34)
        rosettes(3, (.26, .46))
        herbs(24, (.20, .72), (.11, .18))
        arching(7, 4, (.45, .95), .018)
    elif variant == 3:
        understorey(36, .40)
        arching(22, 6, (.55, 1.0), .015)
        seed_heads(9)
        flowers(1, yellow, (.62, .80))
    elif variant == 4:
        understorey(40, .36)
        arching(26, 7, (.50, .92), .012, heading=rng.uniform(0, math.tau), spread=.85)
    elif variant == 5:
        understorey(36, .36)
        arching(13, 9, (.55, 1.0), .027)
    elif variant == 6:
        understorey(24, .34)
        herbs(36, (.28, .95), (.10, .17))
        arching(5, 4, (.60, 1.0), .018)
    else:
        understorey(34, .36)
        herbs(28, (.25, .70), (.08, .12))
        arching(10, 5, (.50, .95), .015)
        vetch(14)
    name = f'grass_{variant}' + (f'_lod{level}' if level else '')
    obj = grass.object(name, GRASSES)
    round_grass_normals(obj.data)
    obj.location = (variant*2, -5, 0)
    obj.hide_render = bool(level)
    obj.hide_set(bool(level))
    return obj

def build_rock(variant):
    rng=random.Random(370+variant)
    bpy.ops.mesh.primitive_ico_sphere_add(subdivisions=4,radius=1)
    obj=bpy.context.object;obj.name='rock_'+str(variant)
    from mathutils import noise
    width,height,depth=ROCK_RADII[variant]
    for v in obj.data.vertices:
        q=v.co.copy();n=noise.noise_vector(q*2.2+Vector((variant*3,0,0)))
        v.co.x=q.x*(1+.12*n.x)*width
        v.co.y=q.y*(1+.12*n.y)*depth
        v.co.z=max(-.62,q.z*(height+.15*n.z))+.62
    obj.data.materials.append(ROCK)
    # Rounded fracture edges preserve a deliberate weathered silhouette.
    for poly in obj.data.polygons:poly.use_smooth=True
    bpy.context.view_layer.objects.active=obj
    obj.select_set(True);bpy.ops.object.mode_set(mode='EDIT');bpy.ops.mesh.select_all(action='SELECT');bpy.ops.uv.smart_project(island_margin=.015);bpy.ops.object.mode_set(mode='OBJECT')
    ASSETS.append(obj);obj.location=(variant*3,-9,0);obj.select_set(False)
    for level,ratio in [(1,.50),(2,.20)]:
        lod=obj.copy();lod.data=obj.data.copy();lod.name=f'{obj.name}_lod{level}';bpy.context.scene.collection.objects.link(lod)
        mod=lod.modifiers.new('LODDecimation','DECIMATE');mod.ratio=ratio;mod.use_collapse_triangulate=True
        bpy.context.view_layer.objects.active=lod;lod.select_set(True);bpy.ops.object.modifier_apply(modifier=mod.name);lod.select_set(False)
        lod.hide_set(True);ASSETS.append(lod)

def export(replace_only=False):
    stats=[];records=[]
    for obj in ASSETS:
        mesh=obj.data;mesh.calc_loop_triangles();mesh.calc_tangents(uvmap='UVMap')
        vertices=[]
        for tri in mesh.loop_triangles:
            for li in tri.loops:
                loop=mesh.loops[li];p=mesh.vertices[loop.vertex_index].co;n=loop.normal;t=loop.tangent;uv=mesh.uv_layers.active.data[li].uv
                # Blender Z-up to engine Y-up: proper rotation, no UV flip.
                vertices.append([p.x,p.z,-p.y,n.x,n.z,-n.y,uv.x,uv.y,t.x,t.z,-t.y,loop.bitangent_sign,tri.material_index])
        records.append(index_mesh({'name':obj.name,'vertices':vertices}))
        stats.append({'name':obj.name,'triangles':len(vertices)//3,'bounds_blender_m':[list(min(v.co[i] for v in mesh.vertices) for i in range(3)),list(max(v.co[i] for v in mesh.vertices) for i in range(3))],'species':obj.get('species','')})
    for name,lods in group_lods(records).items():
        write_mesh(name,lods)
    OUT.mkdir(parents=True,exist_ok=True)
    print(json.dumps(stats))
    manifest_path=OUT/'asset_manifest.json'
    if replace_only:
        def merge(entries,fresh):
            fresh={entry['name']:entry for entry in fresh}
            return [fresh.pop(entry['name'],entry) for entry in entries]+list(fresh.values())
        manifest=json.loads(manifest_path.read_text(encoding='utf-8'));manifest['assets']=merge(manifest['assets'],stats)
    else:
        manifest={'units':'metres','coordinate_export':'Y-up, right-handed rotation from Blender','assets':stats}
    manifest_path.write_text(json.dumps(manifest,indent=2),encoding='utf-8')
    if not replace_only: bpy.ops.wm.save_as_mainfile(filepath=str(OUT/'project_hs_environment_v9.blend'))

FAMILIES=('tree','grass','rock')

if __name__ == '__main__':
    families = sys.argv[sys.argv.index('--') + 1:] if '--' in sys.argv else []
    if not families or not set(families) <= set(FAMILIES):
        raise SystemExit('Name the families to rebuild after --: '+' '.join(FAMILIES)+'. rock also invalidates the 4K rock bakes (bake_rocks_4k.py).')
    if 'tree' in families:
        for variant in range(3):
            for level in range(3): build_tree(variant, level)
    if 'grass' in families:
        for variant in range(8):
            for level in range(3): build_grass(variant, level)
    if 'rock' in families:
        for variant in range(4): build_rock(variant)
    export(set(families) != set(FAMILIES))
