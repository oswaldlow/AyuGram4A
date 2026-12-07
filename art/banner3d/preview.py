"""CPU proof renderer: actual CGFX vertices, normals, diffuse and light.

Uses the HOME Menu camera, perspective-correct interpolation and back-face
culling. PICA specular LUT is approximated with its source Phong curve; this
is a structural/design preview, not an emulator or hardware acceptance.
"""
import argparse,json,math
from pathlib import Path
import numpy as np
from PIL import Image,ImageDraw,ImageFont
from inspect_cgfx import load

CAM=np.array([0,1,44.786]);FOV=math.radians(30)
CROP=(62,70,338,210)


def render(scene,yaw=0,bg=(232,235,239),scale=1):
    W,H=400*scale,240*scale
    R=np.array([[math.cos(yaw),0,math.sin(yaw)],[0,1,0],[-math.sin(yaw),0,math.cos(yaw)]])
    img=np.empty((H,W,3),float);img[:]=bg
    depth=np.full((H,W),1e6)
    light=scene['lights'][0]
    L=-np.array(light['direction']);L=L/np.linalg.norm(L)
    for mesh in scene['meshes']:
        pos=np.array(mesh['positions'])@R.T
        nrm=np.array(mesh['normals'])@R.T
        view=pos-CAM;d=-view[:,2];th=math.tan(FOV/2)
        proj=np.stack([(0.5+0.5*view[:,0]/d/th/(5/3))*W,
                       (0.5-0.5*view[:,1]/d/th)*H,d],1)
        mat=mesh['material'];rough=(1-mat['specular_weight'][0])/.9
        exponent=800/(1+rough*100)
        texcolors=np.array(mesh['colors'])
        for tri in mesh['triangles']:
            ix=list(tri);p=proj[ix]
            if (p[:,2]<=26.5).any():continue
            ax,ay=p[0,:2];bx,by=p[1,:2];cx,cy=p[2,:2]
            den=(by-cy)*(ax-cx)+(cx-bx)*(ay-cy)
            if den>=-1e-8:continue
            x0=max(0,int(p[:,0].min()));x1=min(W,int(p[:,0].max())+1)
            y0=max(0,int(p[:,1].min()));y1=min(H,int(p[:,1].max())+1)
            if x1<=x0 or y1<=y0:continue
            yy,xx=np.mgrid[y0:y1,x0:x1];xx=xx+.5;yy=yy+.5
            a=((by-cy)*(xx-cx)+(cx-bx)*(yy-cy))/den
            b=((cy-ay)*(xx-cx)+(ax-cx)*(yy-cy))/den;c=1-a-b
            mask=(a>=0)&(b>=0)&(c>=0)
            if not mask.any():continue
            weights=np.stack([a/p[0,2],b/p[1,2],c/p[2,2]],-1)
            z=1/weights.sum(-1);mask&=z<depth[y0:y1,x0:x1]
            if not mask.any():continue
            weights*=z[...,None]
            normals=weights@nrm[ix];normals/=np.maximum(1e-8,np.linalg.norm(normals,axis=-1,keepdims=True))
            diffuse=np.maximum(0,normals@L)[...,None]
            V=CAM-(weights@pos[ix]);V/=np.linalg.norm(V,axis=-1,keepdims=True)
            halfway=V+L;halfway/=np.linalg.norm(halfway,axis=-1,keepdims=True)
            spec=np.maximum(0,(normals*halfway).sum(-1))**exponent
            tint=(weights@texcolors[ix])*(np.array(mat['ambient'])*light['ambient']+np.array(mat['diffuse'])*light['diffuse']*diffuse)
            tint+=spec[...,None]*np.array(mat['specular'])*mat['specular_weight']*np.array(light['specular'])
            img[y0:y1,x0:x1][mask]=tint[mask]*255
            depth[y0:y1,x0:x1][mask]=z[mask]
    return Image.fromarray(img.clip(0,255).astype(np.uint8)),depth


def main():
    ap=argparse.ArgumentParser();ap.add_argument('source');ap.add_argument('--frames',type=int,default=12)
    ap.add_argument('--gif',action='store_true');ap.add_argument('--out');args=ap.parse_args()
    scene=load(args.source);out=Path(args.out or str(Path(args.source).with_suffix('')))
    out.parent.mkdir(parents=True,exist_ok=True)
    font=ImageFont.truetype('/System/Library/Fonts/Helvetica.ttc',18)
    tiles=[];checks=[];gifs=[]
    for i in range(args.frames):
        degrees=i*360/args.frames
        frame,z=render(scene,math.radians(degrees))
        ys,xs=np.where(z<1e5)
        checks.append({'angle':degrees,'pixels':len(xs),'bbox':[int(xs.min()),int(ys.min()),int(xs.max()),int(ys.max())]})
        crop=frame.crop(CROP)
        if args.gif:gifs.append(crop.resize((828,420),Image.Resampling.NEAREST))
        if args.frames<=12 or (i*12)%args.frames==0:
            tile=Image.new('RGB',(552,312),(246,247,249))
            tile.paste(crop.resize((552,280),Image.Resampling.NEAREST),(0,28))
            ImageDraw.Draw(tile).text((12,5),f'{degrees:03.0f}°',font=font,fill=(66,71,80))
            tiles.append(tile)
        if i==0:
            crop.resize((1104,560),Image.Resampling.NEAREST).save(str(out)+'-front.png')
            frame.save(str(out)+'-400x240.png')
        print(f'{Path(args.source).stem} {degrees:.0f}',flush=True)
    cols=4;sheet=Image.new('RGB',(cols*552,math.ceil(len(tiles)/cols)*312),(246,247,249))
    for i,t in enumerate(tiles):sheet.paste(t,((i%cols)*552,(i//cols)*312))
    sheet.save(str(out)+'-angles.png')
    if args.gif:gifs[0].save(str(out)+'-spin.gif',save_all=True,append_images=gifs[1:],loop=0,duration=100,disposal=2)
    scene['report']['rotation_checks']=checks
    Path(str(out)+'-report.json').write_text(json.dumps(scene['report'],indent=2)+'\n')


if __name__=='__main__':main()
