"""Final gates for this banner, using exported and packaged bytes."""
import hashlib,json,math,struct
from pathlib import Path
import numpy as np
from inspect_cgfx import load

HERE=Path(__file__).resolve().parent;OUT=HERE/'output'
parsed=[load(OUT/name) for name in ['AAhead-banner3d.cgfx','AAhead-banner3d.bnr','from-cia.bnr']]
assert len({x['report']['sha256'] for x in parsed})==1
scene=parsed[0]
assert scene['report']['cgfx_bytes']<=0x80000
rotation=json.loads((OUT/'AAhead-final-report.json').read_text())
package=json.loads((OUT/'package-report.json').read_text())
assert package['sha256']==rotation['sha256']==scene['report']['sha256']
assert package['cia_sha256']==hashlib.sha256((OUT/'AAhead-Banner-Test.cia').read_bytes()).hexdigest()
assert package['title_id']=='0004000007E1E800'
checks=rotation['rotation_checks']
assert len(checks)==72
assert all(c['bbox'][0]>=62 and c['bbox'][1]>=70 and c['bbox'][2]<338 and c['bbox'][3]<210 for c in checks)
assert min(c['pixels'] for c in checks)>4000
positions=np.concatenate([m['positions'] for m in scene['meshes']])
radius=np.linalg.norm(positions[:,[0,2]],axis=1).max()
assert 44.786-radius>26.5
result={'status':'PASS','sampled_angles':72,'minimum_visible_pixels':min(c['pixels'] for c in checks),
        'maximum_visible_pixels':max(c['pixels'] for c in checks),
        'near_plane_clearance':float(44.786-radius-26.5),
        'cgfx_sha256':package['sha256'],'cia_sha256':package['cia_sha256'],
        'hardware':'not tested; no install requested'}
if (HERE/'input/paper-plane.glb').exists():
    raw=(HERE/'input/paper-plane.glb').read_bytes()
    size=struct.unpack_from('<I',raw,12)[0]
    doc=json.loads(raw[20:20+size]);binary=raw[28+size:]
    primitive=doc['meshes'][0]['primitives'][0]
    acc=doc['accessors'][primitive['attributes']['POSITION']]
    view=doc['bufferViews'][acc['bufferView']]
    original=np.frombuffer(binary,dtype='<f4',count=acc['count']*3,
                           offset=view.get('byteOffset',0)+acc.get('byteOffset',0)).reshape(-1,3)
    paper=[m for m in scene['meshes'] if m['material']['name'].startswith('paper_')]
    points=np.unique(np.round(np.concatenate([m['positions'] for m in paper]),6),axis=0)
    assert len(points)==len(original)==63
    assert sum(len(m['triangles']) for m in paper)==122
    def distances(p):return np.sort(np.linalg.norm(p[:,None,:]-p[None,:,:],axis=-1).ravel())
    # All pairwise distances retain the same uniform scale. No wing distortion.
    pose=json.loads((HERE/'input/selected-pose.json').read_text())
    scale=9.57*pose['scale']
    error=float(np.max(np.abs(distances(points)-distances(original.astype(float))*scale)))
    assert error<.00001,error
    result.update(source_glb_sha256=hashlib.sha256(raw).hexdigest(),
                  source_vertices_preserved=63,source_triangles_preserved=122,
                  uniform_scale=scale,maximum_distance_error=error)
    # Compare the packaged plane against the exact transform selected in the editor.
    x,y,z=np.radians(pose['rotation_degrees'])
    cx,sx,cy,sy,cz,sz=np.cos(x),np.sin(x),np.cos(y),np.sin(y),np.cos(z),np.sin(z)
    R=np.array([[cz*cy,cz*sy*sx-sz*cx,cz*sy*cx+sz*sx],
                [sz*cy,sz*sy*sx+cz*cx,sz*sy*cx-cz*sx],[-sy,cy*sx,cy*cx]])
    reference=json.loads((HERE/'input/pose-reference.json').read_text())
    assert reference['source_cgfx_sha256']==pose['source_cgfx_sha256']
    for actual,expected in zip(paper,reference['meshes'],strict=True):
        assert actual['material']['name']==expected['material']['name']
        # Export may renumber shared vertices; compare the triangle corners.
        original_corners=np.array(expected['positions'])[expected['triangles']]
        wanted=(original_corners-pose['pivot'])*pose['scale']@R.T+pose['pivot']+pose['translation']
        assert np.max(np.abs(np.array(actual['positions'])[actual['triangles']]-wanted))<1e-5
        wanted_normals=np.array(expected['normals'])[expected['triangles']]@R.T
        assert np.max(np.abs(np.array(actual['normals'])[actual['triangles']]-wanted_normals))<1e-4
    result['selected_pose_matches_packaged_geometry']=True
(OUT/'validation.json').write_text(json.dumps(result,indent=2)+'\n')
print(json.dumps(result,indent=2))
