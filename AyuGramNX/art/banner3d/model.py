"""AAhead sculpture sources. Run with Blender --background --python model.py.

Coordinates deliberately use CGFX's Y-up basis. No scene transforms survive
export: evaluated geometry and corner normals are baked into one root mesh.
"""
import bpy
import json
import math
import struct
from pathlib import Path
from mathutils import Matrix, Vector

HERE = Path(__file__).resolve().parent
OUT = HERE / 'output'
OUT.mkdir(exist_ok=True)
MATERIALS = {
    'scarlet': {'rgb': [0.96, 0.105, 0.085], 'roughness': 0.46},
    'fold': {'rgb': [0.69, 0.035, 0.045], 'roughness': 0.62},
    'edge': {'rgb': [1.0, 0.29, 0.20], 'roughness': 0.40},
    'graphite': {'rgb': [0.12, 0.15, 0.19], 'roughness': 0.58},
    'rim': {'rgb': [0.28, 0.33, 0.39], 'roughness': 0.33},
    'ivory': {'rgb': [1.0, 0.87, 0.65], 'roughness': 0.65},
    'blue': {'rgb': [0.08, 0.65, 0.94], 'roughness': 0.42},
    'white': {'rgb': [0.88, 0.94, 1.0], 'roughness': 0.52},
    'paper_red': {'rgb': [0.96, 0.105, 0.085], 'roughness': 0.90, 'specular_strength': 0.20},
    'paper_crease': {'rgb': [0.99, 0.18, 0.12], 'roughness': 0.85, 'specular_strength': 0.25},
    'paper_back': {'rgb': [0.72, 0.04, 0.035], 'roughness': 0.95, 'specular_strength': 0.10},
}


def mesh(name, vertices, faces, material, smooth=False):
    data = bpy.data.meshes.new(name)
    data.from_pydata(vertices, [], faces)
    data.update()
    ob = bpy.data.objects.new(name, data)
    bpy.context.collection.objects.link(ob)
    ob.data.materials.append(bpy.data.materials[material])
    for p in data.polygons:
        p.use_smooth = smooth
    return ob


def lathe(name, profile, material, steps=64, hard_profile=False):
    vertices = [(r * math.sin(a * math.tau / steps), y,
                 r * math.cos(a * math.tau / steps))
                for r, y in profile for a in range(steps)]
    faces = []
    for j in range(len(profile)-1):
        for i in range(steps):
            a, b = j * steps + i, j * steps + (i+1) % steps
            faces.append((a, b, b+steps, a+steps))
    ob=mesh(name, vertices, faces, material, True)
    if hard_profile:
        adjacent={i:[] for i in range(len(vertices))}
        for p in ob.data.polygons:
            for i in p.vertices:adjacent[i].append(p)
        split=[]
        for p in ob.data.polygons:
            for li in p.loop_indices:
                vi=ob.data.loops[li].vertex_index
                n=sum((q.normal*q.area for q in adjacent[vi] if q.normal.dot(p.normal)>.94),Vector())
                if n.length<1e-10:n=p.normal.copy() if p.normal.length>.1 else Vector((0,1,0))
                split.append(tuple(n.normalized()))
        ob.data.normals_split_custom_set(split)
    return ob


def path_tube(name, points, radius, material, sides=8):
    vertices = []
    for i, p in enumerate(points):
        tangent = Vector(points[min(i+1,len(points)-1)]) - Vector(points[max(i-1,0)])
        tangent.normalize()
        v = tangent.cross(Vector((0,1,0)))
        if v.length < .01:
            v = tangent.cross(Vector((0,0,1)))
        v.normalize()
        w = tangent.cross(v).normalized()
        for j in range(sides):
            q = Vector(p) + radius * (math.cos(j*math.tau/sides)*v + math.sin(j*math.tau/sides)*w)
            vertices.append(tuple(q))
    faces = []
    for i in range(len(points)-1):
        for j in range(sides):
            a, b = i*sides+j, i*sides+(j+1)%sides
            faces.append((a,b,b+sides,a+sides))
    faces.extend([tuple(reversed(range(sides))),tuple(range(len(vertices)-sides,len(vertices)))])
    return mesh(name, vertices, faces, material, True)


def sphere(name, at, radius, material):
    bpy.ops.mesh.primitive_uv_sphere_add(segments=16, ring_count=8, radius=radius, location=at)
    ob=bpy.context.object
    ob.name=name
    ob.data.materials.append(bpy.data.materials[material])
    for p in ob.data.polygons:p.use_smooth=True
    return ob


def plane(scale=1.0, yaw=40, pitch=50, roll=90, at=(0,1.7,0)):
    """User-supplied GLB, retaining vertex positions and original topology.

    The original points down -Z. A rigid 180-degree Y rotation makes +Z its
    nose; the paper's upper surface becomes local Y=0. All other changes are
    uniform scaling and rigid placement. Normals split at actual fold angles.
    """
    R = (Matrix.Rotation(math.radians(35),4,'Y') @
         Matrix.Rotation(math.radians(roll),4,'Z') @
         Matrix.Rotation(math.radians(yaw),4,'Y') @
         Matrix.Rotation(math.radians(pitch),4,'X'))
    path=HERE/'input'/'paper-plane.glb'
    raw=path.read_bytes()
    length=struct.unpack_from('<I',raw,12)[0]
    doc=json.loads(raw[20:20+length]);binary=raw[28+length:]
    def accessor(index):
        a=doc['accessors'][index];v=doc['bufferViews'][a['bufferView']]
        types={5126:'f',5125:'I',5123:'H'};count={'VEC3':3,'SCALAR':1}[a['type']]
        fmt='<'+types[a['componentType']]*count;step=struct.calcsize(fmt)
        start=v.get('byteOffset',0)+a.get('byteOffset',0)
        return [struct.unpack_from(fmt,binary,start+i*v.get('byteStride',step)) for i in range(a['count'])]
    # This checked-in source has identity nodes and exactly one primitive.
    assert all(not any(k in node for k in ['matrix','translation','rotation','scale']) for node in doc['nodes'])
    primitive=doc['meshes'][0]['primitives'][0]
    assert len(doc['meshes'])==1 and primitive.get('mode',4)==4
    original=accessor(primitive['attributes']['POSITION'])
    vertices=[(-p[0]*8.7,(p[1]-.177734375)*8.7,-p[2]*8.7) for p in original]
    indices=[i[0] for i in accessor(primitive['indices'])]
    faces=[tuple(indices[i:i+3]) for i in range(0,len(indices),3)]
    ob=mesh('User paper plane',vertices,faces,'paper_red')
    for name in ['paper_crease','paper_back']:ob.data.materials.append(bpy.data.materials[name])
    adjacent={i:[] for i in range(len(vertices))}
    for p in ob.data.polygons:
        for i in p.vertices:adjacent[i].append(p)
        p.material_index=1 if .25<p.normal.y<.85 else (2 if p.normal.y<-.1 else 0)
        p.use_smooth=True
    split=[]
    for p in ob.data.polygons:
        for li in p.loop_indices:
            vi=ob.data.loops[li].vertex_index
            normal=sum((q.normal*q.area for q in adjacent[vi] if q.normal.dot(p.normal)>math.cos(math.radians(20))),Vector())
            split.append(tuple(normal.normalized()))
    ob.data.normals_split_custom_set(split)
    ob.matrix_world=Matrix.Translation(Vector(at)) @ R @ Matrix.Scale(scale,4)


def text(name, body, size, y, z, material='ivory', back=False, yaw=None, wrap=False):
    font=bpy.data.curves.new(name,'FONT');font.body=body; font.size=size
    font.align_x='CENTER';font.align_y='CENTER'
    font.extrude=.045; font.bevel_depth=0
    font.resolution_u=3
    path=HERE.parents[1]/'assets'/'NotoSans-Bold.ttf'
    font.font=bpy.data.fonts.load(str(path))
    ob=bpy.data.objects.new(name,font);bpy.context.collection.objects.link(ob)
    ob.data.materials.append(bpy.data.materials[material])
    ob.location=(0,y,z)
    if back:ob.rotation_euler.y=math.pi
    if yaw is not None:ob.rotation_euler.y=math.radians(yaw)
    if wrap:
        ob['wrap_radius']=abs(z)
        ob.location.z=0
    return ob


def base(radius=6.1):
    lathe('Graphite body',[(0,-5.65),(radius-.12,-5.65),(radius,-5.53),
                         (radius,-3.77),(radius-.12,-3.65),(0,-3.65)],'graphite',hard_profile=True)
    lathe('Upper chamfer',[(radius-.145,-3.646),(radius-.115,-3.651),
                         (radius+.004,-3.77)],'rim',hard_profile=True)
    lathe('Signal rim',[(radius-.02,-5.34),(radius+.02,-5.27),
                       (radius+.02,-5.08),(radius-.02,-5.01)],'scarlet')
    # Two readable faces, no mirrored lettering through a transparent quad.
    text('AAhead front','AAhead',1.80,-4.36,radius+.08,wrap=True)
    text('AAhead back','AAhead',1.80,-4.36,-radius-.08,back=True,wrap=True)
    for yaw in (90,270):
        text('Telegram side','TELEGRAM',1.02,-4.4,radius+.06,'white',yaw=yaw,wrap=True)


def make_scene(kind):
    bpy.ops.object.select_all(action='SELECT');bpy.ops.object.delete(use_global=False)
    for name, spec in MATERIALS.items():
        mat=bpy.data.materials.get(name) or bpy.data.materials.new(name)
        mat.diffuse_color=(*spec['rgb'],1)
    if kind=='flight':
        plane()
        base()
        for i in range(1):
            points=[]
            for k in range(36):
                t=k/35
                a=math.radians(-130+160*t)
                points.append((5.8*math.sin(a),-2.8+.6*t,5.8*math.cos(a)))
            path_tube('Flight trail',points,.10,'ivory')
    elif kind=='orbit':
        plane(scale=1.0,at=(0,-.15,0))
        R=Matrix.Rotation(math.radians(55),4,'Z') @ Matrix.Rotation(math.radians(24),4,'X')
        points=[tuple(R @ Vector((6.5*math.cos(t),0,6.5*math.sin(t)))+Vector((0,-.5,0)))
                for t in [k*math.tau/64 for k in range(65)]]
        path_tube('Orbit',points,.32,'graphite',12)
        for i in [3,29,49]:sphere('Signal node',points[i],.48,'ivory' if i==3 else 'blue')
        for yaw in (0,180):
            text('Wordmark','AAhead',1.75,-5.25,1 if yaw==0 else -1,back=yaw!=0)
    export(kind)


def export(kind):
    groups={k:{'pos':[],'nrm':[],'tri':[]} for k in MATERIALS}
    pose_path=HERE/'input/selected-pose.json'
    pose=json.loads(pose_path.read_text()) if kind=='flight' and pose_path.exists() else None
    if pose:
        assert pose['rotation_order']=='Rz Ry Rx'
        rx,ry,rz=map(math.radians,pose['rotation_degrees'])
        pose_rotation=Matrix.Rotation(rz,3,'Z') @ Matrix.Rotation(ry,3,'Y') @ Matrix.Rotation(rx,3,'X')
        pivot,offset=Vector(pose['pivot']),Vector(pose['translation'])
    dg=bpy.context.evaluated_depsgraph_get()
    for ob in list(bpy.context.scene.objects):
        ev=ob.evaluated_get(dg)
        if ob.type not in ['MESH','FONT','CURVE']:continue
        me=ev.to_mesh();me.calc_loop_triangles()
        nm=ob.matrix_world.to_3x3().inverted().transposed()
        for tri in me.loop_triangles:
            mat=ob.data.materials[tri.material_index].name
            group=groups[mat];base=len(group['pos'])
            for li in tri.loops:
                point=me.vertices[me.loops[li].vertex_index].co
                normal=me.corner_normals[li].vector
                if 'wrap_radius' in ob:
                    r=ob['wrap_radius'];a=point.x/r
                    point=Vector(((r+point.z)*math.sin(a),point.y,(r+point.z)*math.cos(a)))
                    normal=Matrix.Rotation(a,3,'Y') @ normal
                point=ob.matrix_world @ point
                # Fill the banner aperture while keeping a full-turn margin.
                point=Vector((point.x*1.10,(point.y+1)*1.10-1,point.z*1.10))
                normal=(nm @ normal).normalized()
                if pose and mat.startswith('paper_'):
                    point=pose_rotation @ ((point-pivot)*pose['scale'])+pivot+offset
                    normal=pose_rotation @ normal
                group['pos'].append(tuple(point))
                group['nrm'].append(tuple(normal.normalized()))
            group['tri'].append((base,base+1,base+2))
        ev.to_mesh_clear()
    payload={'materials':MATERIALS,'meshes':{k:v for k,v in groups.items() if v['tri']}}
    (OUT/(kind+'.mesh.json')).write_text(json.dumps(payload,separators=(',',':')))
    print(kind, sum(len(v['tri']) for v in groups.values()),'triangles')


for kind in ['flight','orbit']:make_scene(kind)
