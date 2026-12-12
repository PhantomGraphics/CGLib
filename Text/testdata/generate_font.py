"""Original rectangle-glyph TrueType fixture; no external font data/packages."""
from pathlib import Path
from struct import pack
p = lambda fmt, *v: pack('>' + fmt, *v)
t = {}
head = bytearray(54)
head[:4] = p('I', 0x10000)
head[12:16] = p('I', 0x5f0f3cf5)
head[18:20] = p('H', 1000)
head[50:52] = p('h', 1)
t['head'] = bytes(head)
hhea = bytearray(36)
hhea[:4] = p('I', 0x10000)
hhea[4:10] = p('hhh', 800, -200, 100)
hhea[34:36] = p('H', 2)
t['hhea'] = bytes(hhea)
t['maxp'] = p('IH', 0x5000, 2)
t['hmtx'] = p('HhHh', 600, 0, 600, 0)
g = p('hhhhhHH', 1, 0, 0, 500, 700, 3, 0) + bytes([1]*4) + p('hhhh', 0, 500, 0, -500) + p('hhhh', 0, 0, 700, 0)
t['glyf'] = g*2
t['loca'] = p('III', 0, len(g), len(g)*2)
points = [32, 65, 66, 0x65e5, 0x672c, 0x8a9e, 0xfffd, 0xffff]
n = len(points)
sub = p('HHHHHHH', 4, 16+8*n, 0, 2*n, 0, 0, 0) + p('H'*n, *points) + p('H', 0) + p('H'*n, *points) + p('H'*n, *[(1-c)&65535 for c in points]) + p('H'*n, *([0]*n))
t['cmap'] = p('HHHHI', 0, 1, 3, 1, 12) + sub
offset = 12+16*len(t)
records, data = [], bytearray()
for key in sorted(t):
    value = t[key]
    records.append(key.encode()+p('III', 0, offset, len(value)))
    padded = value+b'\0'*((-len(value))%4)
    data += padded
    offset += len(padded)
Path(__file__).with_name('fixture.ttf').write_bytes(p('IHHHH', 0x10000, len(t), 0, 0, 0)+b''.join(records)+data)
