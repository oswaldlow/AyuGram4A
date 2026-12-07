"""Mesh JSON -> GLB -> pycgfx objects -> serialized CGFX. No binary patching."""
import base64,io,json,struct,sys
from pathlib import Path
import numpy as np
from PIL import Image

HERE=Path(__file__).resolve().parent
sys.path.insert(0,str(HERE/'vendor'/'pycgfx'))
import main as pycgfx
import gltflib
from cgfx.shared import ColorFloat,Vector3


def export(kind):
    data=json.loads((HERE/'output'/f'{kind}.mesh.json').read_text())
    blob=bytearray();views=[];accessors=[];primitives=[];materials=[]
    img=Image.new('RGBA',(32,32),(255,255,255,255));png=io.BytesIO();img.save(png,format='PNG')
    def acc(values,kind,dtype,ctype):
        ar=np.array(values,dtype=dtype)
        while len(blob)%4:blob.append(0)
        views.append({'buffer':0,'byteOffset':len(blob),'byteLength':ar.nbytes})
        blob.extend(ar.tobytes())
        a={'bufferView':len(views)-1,'componentType':ctype,'count':len(ar),'type':kind}
        if kind=='VEC3':a.update(min=ar.min(0).tolist(),max=ar.max(0).tolist())
        accessors.append(a);return len(accessors)-1
    for name,m in data['meshes'].items():
        # Weld identical complete attributes, retaining sharp edges.
        lookup={};pos=[];nrm=[];indices=[]
        for tri in m['tri']:
            for i in tri:
                key=tuple(round(x,6) for x in m['pos'][i]+m['nrm'][i])
                if key not in lookup:
                    lookup[key]=len(pos);pos.append(m['pos'][i]);nrm.append(m['nrm'][i])
                indices.append(lookup[key])
        assert len(pos)<65536
        mat=data['materials'][name]
        materials.append({'name':name,'doubleSided':False,'pbrMetallicRoughness':{
            'baseColorTexture':{'index':0},'baseColorFactor':mat['rgb']+[1],
            'roughnessFactor':mat['roughness'],'metallicFactor':0}})
        primitives.append({'attributes':{'POSITION':acc(pos,'VEC3','<f4',5126),
            'NORMAL':acc(nrm,'VEC3','<f4',5126),
            'TEXCOORD_0':acc([[.5,.5]]*len(pos),'VEC2','<f4',5126)},
            'indices':acc(indices,'SCALAR','<u2',5123),'material':len(materials)-1,'mode':4})
    gltf={'asset':{'version':'2.0','generator':'AAhead banner sculpture'},'scene':0,
        'scenes':[{'nodes':[0]}],'nodes':[{'mesh':0,'name':'COMMON'}],
        'meshes':[{'name':'AAhead','primitives':primitives}], 'materials':materials,
        'samplers':[{'magFilter':9728,'minFilter':9728,'wrapS':33071,'wrapT':33071}],
        'textures':[{'sampler':0,'source':0}],
        'images':[{'name':'COMMON1','uri':'data:image/png;base64,'+base64.b64encode(png.getvalue()).decode()}],
        'accessors':accessors,'bufferViews':views,'buffers':[{'byteLength':len(blob)}]}
    js=json.dumps(gltf,separators=(',',':')).encode();js+=b' '*((-len(js))%4)
    blob+=b'\0'*((-len(blob))%4)
    glb=struct.pack('<III',0x46546c67,2,28+len(js)+len(blob))+struct.pack('<II',len(js),0x4e4f534a)+js+struct.pack('<II',len(blob),0x004e4942)+blob
    output=HERE/'output'/kind
    output.with_suffix('.glb').write_bytes(glb)
    cgfx=pycgfx.convert_gltf(gltflib.GLTF.load(str(output.with_suffix('.glb'))))
    light=cgfx.data.lights['TheLight']
    light.position_or_direction=Vector3(.32,-.58,-.75)
    light.ambient=ColorFloat(.7,.7,.7,1)
    light.diffuse=ColorFloat(.90,.90,.90,1)
    light.specular=[ColorFloat(.8,.8,.8,1),ColorFloat(0,0,0,1)]
    for mn in cgfx.data.models['COMMON'].materials:
        material=cgfx.data.models['COMMON'].materials[mn]
        rgb=data['materials'][mn]['rgb']
        material.material_color.ambient=ColorFloat(*(v*.58 for v in rgb),1)
        strength=data['materials'][mn].get('specular_strength',1.0)
        material.material_color.specular[0]=ColorFloat(strength,strength,strength,1)
    result=pycgfx.write(cgfx)
    assert len(result)<=0x80000, f'HOME Menu limit exceeded: {len(result)}'
    output.with_suffix('.cgfx').write_bytes(result)
    print(kind,len(result),'bytes')


for kind in sys.argv[1:] or ['flight','orbit']:export(kind)
