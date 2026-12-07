"""Independent readback of exported banner structure and material parameters.

Follows model/shape/material DICTs and relative pointers. It never imports
Blender sources or the CGFX writer. The renderer uses these decoded arrays.
"""
import hashlib,json,math,struct,sys
from pathlib import Path
import numpy as np
from cgfx_read import Reader, SHAPE, USAGE_POSITION, USAGE_UV0
from cgfx_untile import untile_rgba4
from lz11 import decompress


def dictionary(r, offset):
    count=r.u32(offset);p=r.ptr(offset+4)
    if not count:return []
    assert r.d[p:p+4]==b'DICT'
    assert r.u32(p+8)==count
    return [(r.name(p+28+i*16+8),r.ptr(p+28+i*16+12)) for i in range(count)]


def load(path):
    source=Path(path).read_bytes();data=source
    if data[:4]==b'CBMD':
        offset=struct.unpack_from('<I',data,8)[0]
        end=struct.unpack_from('<I',data,0x84)[0]
        data=decompress(data[offset:end])
    r=Reader(data)
    assert r.u32(12)==len(data)
    models=dictionary(r,0x1c)
    textures=r.textures()
    assert len(textures)==1
    tex=textures[0]
    atlas=untile_rgba4(tex.data,tex.width,tex.height)
    lights=[]
    floats=lambda off,n:list(struct.unpack_from('<'+'f'*n,data,off))
    for name,o in dictionary(r,0x4c):
        lights.append({'name':name,'direction':floats(o+0x10c,3),
                       'ambient':floats(o+0xbc,4)[:3],
                       'diffuse':floats(o+0xcc,4)[:3],
                       'specular':floats(o+0xdc,4)[:3]})
    meshes=[];bounds=[]
    for model_name,o in models:
        assert model_name=='COMMON'
        # Geometry is baked and root transforms must remain identity.
        assert np.allclose(floats(o+0x30,3),[1,1,1])
        assert np.allclose(floats(o+0x3c,6),[0]*6)
        materials=[]
        for name,mt in dictionary(r,o+0xbc):
            assert data[mt+4:mt+8]==b'MTOB'
            materials.append({'name':name,'ambient':floats(mt+0x34,4)[:3],
                'diffuse':floats(mt+0x44,4)[:3],'specular':floats(mt+0x54,4)[:3],
                'specular_weight':floats(mt+0x74,4)[:3]})
        shapes=r.list(o+0xc4)
        for sm in r.list(o+0xb4):
            shape=r.shape(shapes[r.u32(sm+0x18)])
            mat=materials[r.u32(sm+0x1c)]
            pos=[];nrm=[];col=[]
            for v in shape.vertices:
                assert {0,1,4}<=v.keys(), 'Lit mesh missing position/normal/UV'
                pos.append(v[0]);nrm.append(v[1])
                u,w=v[4]
                # Atlas is decoded to top-down rows, UV0 is in GL convention.
                x=min(tex.width-1,max(0,int(u*tex.width)))
                y=min(tex.height-1,max(0,int((1-w)*tex.height)))
                col.append((atlas[y,x,:3]/255).tolist())
            assert np.isfinite(pos).all() and np.isfinite(nrm).all()
            assert np.allclose(np.linalg.norm(nrm,axis=1),1,atol=.002)
            assert all(0<=i<len(pos) for t in shape.triangles for i in t)
            meshes.append({'material':mat,'positions':pos,'normals':nrm,
                           'colors':col,'triangles':shape.triangles})
            bounds.extend(pos)
    p=np.array(bounds)
    report={'source':str(path),'sha256':hashlib.sha256(data).hexdigest(),
        'cgfx_bytes':len(data),'vertices':len(p),
        'triangles':sum(len(m['triangles']) for m in meshes),
        'bounds':[p.min(0).tolist(),p.max(0).tolist()],
        'max_rotation_radius':float(np.linalg.norm(p[:,[0,2]],axis=1).max()),
        'lights':lights,'materials':[m['material'] for m in meshes]}
    return {'meshes':meshes,'lights':lights,'report':report}


if __name__=='__main__':
    result=load(sys.argv[1]);print(json.dumps(result['report'],indent=2))
    if len(sys.argv)>2:Path(sys.argv[2]).write_text(json.dumps(result,separators=(',',':')))
