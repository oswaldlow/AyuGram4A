import struct
def decompress(d):
    assert d[0] == 0x11, "not LZ11"
    size = int.from_bytes(d[1:4], 'little'); p = 4
    if size == 0:
        size = int.from_bytes(d[4:8], 'little'); p = 8
    out = bytearray()
    while len(out) < size:
        flags = d[p]; p += 1
        for i in range(8):
            if len(out) >= size: break
            if not (flags & (0x80 >> i)):
                out.append(d[p]); p += 1
                continue
            b = d[p]; ind = b >> 4
            if ind == 0:
                n = ((b & 0xF) << 4 | d[p+1] >> 4) + 0x11
                disp = ((d[p+1] & 0xF) << 8 | d[p+2]) + 1; p += 3
            elif ind == 1:
                n = ((b & 0xF) << 12 | d[p+1] << 4 | d[p+2] >> 4) + 0x111
                disp = ((d[p+2] & 0xF) << 8 | d[p+3]) + 1; p += 4
            else:
                n = ind + 1
                disp = ((b & 0xF) << 8 | d[p+1]) + 1; p += 2
            for _ in range(n):
                out.append(out[-disp])
    return bytes(out[:size])
