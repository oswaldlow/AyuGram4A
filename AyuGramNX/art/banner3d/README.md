# AAhead 3D banner

Red paper plane, graphite pedestal and curved gold lettering. The model is
real geometry exported to CGFX for the 3DS HOME Menu.

`input/paper-plane.glb` is the supplied plane model; `selected-pose.json` records
its placement. `model.py` builds the remaining geometry in Blender and `export.py`
serializes it through the pinned pycgfx source in `vendor/`.

To regenerate the model (Blender and Python 3.12+):

```sh
python3 -m venv art/banner3d/.venv
art/banner3d/.venv/bin/pip install -r art/banner3d/requirements.txt
blender --background --python art/banner3d/model.py
art/banner3d/.venv/bin/python art/banner3d/export.py
```

The selected output is `output/flight.cgfx`; the application uses
`../../resources/banner3d.cgfx`. `build.sh` additionally creates a separate test
CIA and previews; it requires an existing ELF/CIA pair via `--elf` and
`--source-cia`. `inspect_cgfx.py` reads the exported geometry independently.
