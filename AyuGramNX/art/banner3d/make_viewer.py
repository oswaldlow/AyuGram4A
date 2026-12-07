from pathlib import Path
import json
from inspect_cgfx import load

HERE=Path(__file__).resolve().parent
scene=load(HERE/'output/from-cia.bnr')
html=(HERE/'pose_viewer.html').read_text().replace('__SCENE_DATA__',json.dumps(scene,separators=(',',':')))
(HERE/'output/AAhead-3D-preview.html').write_text(html)
print('Wrote standalone interactive preview from extracted CIA banner')
