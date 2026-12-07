"""A real CGFX reader: walks the file's own structures instead of peeking at
fixed offsets.

The previous "viewer" read the scene out of one hand-made template at hardcoded
addresses, so it could only ever confirm the layout it was written against - it
reported 0 verts on any other CGFX, and it could not have caught a container
that the HOME menu reads differently from us. Field layouts here are taken from
pycgfx's own writers (cgfx/sobj.py, cgfx/primitives.py, cgfx/txob.py), which is
the authority for the files we generate.

Every pointer in CGFX is a signed 32-bit offset relative to the field that
holds it; a List or a bytes field is a (count/size, pointer) pair.
"""
import struct
from typing import NamedTuple

MESH, SHAPE, SKELETON = 0x1000000, 0x10000001, 0x2000000
INTERLEAVED, STREAM, PARAM = 0x40000002, 0x40000001, 0x80000000
IMAGE_TEXTURE = 0x20000011
# pycgfx's DataType enum omits 0x1403; index buffers use it once a mesh needs
# more than 256 vertices, which ours does.
DTYPE = {0x1400: ('b', 1), 0x1401: ('B', 1), 0x1402: ('<h', 2),
         0x1403: ('<H', 2), 0x1406: ('<f', 4)}
USAGE_POSITION, USAGE_UV0 = 0, 4


class Texture(NamedTuple):
    name: str
    width: int
    height: int
    hw_format: int
    data: bytes


class Shape(NamedTuple):
    name: str
    vertices: list      # list of per-vertex dicts keyed by usage
    triangles: list
    stride: int


class Reader:
    def __init__(self, data: bytes):
        self.d = data
        assert data[:4] == b'CGFX', 'not a CGFX file'

    def u32(self, o): return struct.unpack_from('<I', self.d, o)[0]
    def i32(self, o): return struct.unpack_from('<i', self.d, o)[0]
    def f32(self, o): return struct.unpack_from('<f', self.d, o)[0]

    def ptr(self, o):
        v = self.i32(o)
        return 0 if v == 0 else o + v

    def name(self, o):
        p = self.ptr(o)
        if not p:
            return ''
        return self.d[p:self.d.index(b'\0', p)].decode('latin1', 'replace')

    def blob(self, o):
        """A bytes field: size then self-relative pointer."""
        size = self.u32(o)
        p = self.ptr(o + 4)
        return self.d[p:p + size] if p else b''

    def list(self, o):
        """A List/DictInfo field: count then pointer to an array of pointers."""
        count = self.u32(o)
        p = self.ptr(o + 4)
        return [self.ptr(p + i * 4) for i in range(count)] if p else []

    # -- objects ---------------------------------------------------------
    def blocks(self, kind):
        """Every SOBJ of one type. The signature sits one field into the
        object, so a match at n means the object starts at n - 4."""
        out, at = [], 0
        while True:
            at = self.d.find(b'SOBJ', at + 1)
            if at < 0:
                return out
            start = at - 4
            if start >= 0 and self.u32(start) == kind:
                out.append(start)

    def textures(self):
        out, at = [], 0
        while True:
            at = self.d.find(b'TXOB', at + 1)
            if at < 0:
                return out
            o = at - 4
            if o < 0 or self.u32(o) != IMAGE_TEXTURE:
                continue
            # TXOB: type, sig, revision, name, user_data(2)
            name = self.name(o + 0x0c)
            height, width = self.u32(o + 0x18), self.u32(o + 0x1c)
            hw_format = self.u32(o + 0x34)
            image = self.ptr(o + 0x38)
            # PixelBasedImage: height, width, data(2), ...
            data = self.blob(image + 8)
            out.append(Texture(name, width, height, hw_format, data))

    def shape(self, o):
        assert self.u32(o) == SHAPE
        name = self.name(o + 0x0c)
        prim_sets = self.list(o + 0x2c)
        attributes = self.list(o + 0x38)
        # One interleaved stream is what pycgfx writes; a separate stream per
        # attribute is legal too, so both are handled.
        vertices, stride = self.read_attributes(attributes)
        triangles = []
        for ps in prim_sets:
            for prim in self.list(ps + 0x0c):
                for stream in self.list(prim):
                    fmt, size = DTYPE[self.u32(stream)]
                    faces = self.blob(stream + 8)
                    idx = [faces[i] if size == 1 else
                           struct.unpack_from(fmt, faces, i)[0]
                           for i in range(0, len(faces), size)]
                    triangles += [tuple(idx[i:i + 3])
                                  for i in range(0, len(idx) - 2, 3)]
        return Shape(name, vertices, triangles, stride)

    def read_attributes(self, attributes):
        """Two legal shapes: one interleaved buffer whose sub-streams carry an
        offset and a shared stride, or a separate tightly packed buffer per
        attribute. pycgfx writes the second; the templates use the first."""
        vertices, stride = [], 0

        def store(usage, raw, fmt, size, comps, scale, off, step):
            count = len(raw) // step if step else 0
            while len(vertices) < count:
                vertices.append({})
            for i in range(count):
                base = i * step + off
                vertices[i][usage] = tuple(
                    struct.unpack_from(fmt, raw, base + c * size)[0] * scale
                    for c in range(comps))

        for a in attributes:
            kind = self.u32(a)
            if kind == INTERLEAVED:
                # location_flag, data(2), location_address, memory_area,
                # entry size, then the sub-stream list.
                raw = self.blob(a + 0x14)
                stride = self.u32(a + 0x24)
                for sub in self.list(a + 0x28):
                    fmt, size = DTYPE[self.u32(sub + 0x24)]
                    store(self.u32(sub + 4), raw, fmt, size,
                          self.u32(sub + 0x28), self.f32(sub + 0x2c),
                          self.u32(sub + 0x30), stride)
            elif kind == STREAM:
                fmt, size = DTYPE[self.u32(a + 0x24)]
                comps = self.u32(a + 0x28)
                step = comps * size
                store(self.u32(a + 4), self.blob(a + 0x14), fmt, size, comps,
                      self.f32(a + 0x2c), 0, step)
                stride = stride or step
        return vertices, stride
