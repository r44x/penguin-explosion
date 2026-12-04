"""Makes the program's icons from program/resources/penguin.png (standard library only):
   - program/resources/penguin.ico  (the Windows executable's icon: 256, 64, 48, 32, 16 pixels)
   - program/src/platform/icon_data.h (64x64 RGBA for the window icon)
Pixel art, so every size is a nearest-neighbour scale. Run it again after changing the PNG."""
import os
import struct
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
PROGRAM = os.path.dirname(HERE)
SRC = os.path.join(PROGRAM, 'resources', 'penguin.png')


def read_png(path):
    d = open(path, 'rb').read()
    assert d[:8] == b'\x89PNG\r\n\x1a\n', 'not a PNG'
    pos, idat, w = 8, b'', 0
    while pos < len(d):
        n, kind = struct.unpack('>I4s', d[pos:pos + 8])
        body = d[pos + 8:pos + 8 + n]
        if kind == b'IHDR':
            w, h, depth, ctype, _, _, interlace = struct.unpack('>IIBBBBB', body)
            assert depth == 8 and ctype in (2, 6) and interlace == 0, 'needs 8-bit RGB/RGBA, not interlaced'
            bpp = 4 if ctype == 6 else 3
        elif kind == b'IDAT':
            idat += body
        pos += 12 + n
    raw = zlib.decompress(idat)
    stride = w * bpp
    rows, prev = [], bytearray(stride)
    for y in range(h):
        f = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for x in range(stride):
            a = line[x - bpp] if x >= bpp else 0
            b = prev[x]
            c = prev[x - bpp] if x >= bpp else 0
            if f == 1: line[x] = (line[x] + a) & 255
            elif f == 2: line[x] = (line[x] + b) & 255
            elif f == 3: line[x] = (line[x] + (a + b) // 2) & 255
            elif f == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[x] = (line[x] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(line)
        prev = line
    rgba = bytearray()
    for line in rows:
        for x in range(w):
            px = line[x * bpp:x * bpp + bpp]
            rgba += px if bpp == 4 else px + b'\xff'
    return w, h, bytes(rgba)


def scale(w, h, rgba, size):
    out = bytearray()
    for y in range(size):
        sy = y * h // size
        for x in range(size):
            sx = x * w // size
            out += rgba[(sy * w + sx) * 4:(sy * w + sx) * 4 + 4]
    return bytes(out)


def png(size, rgba):
    def chunk(kind, body):
        return struct.pack('>I', len(body)) + kind + body + struct.pack('>I', zlib.crc32(kind + body) & 0xFFFFFFFF)
    raw = b''.join(b'\0' + rgba[y * size * 4:(y + 1) * size * 4] for y in range(size))
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', size, size, 8, 6, 0, 0, 0)) +
            chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b''))


def main():
    w, h, rgba = read_png(SRC)
    sizes = [256, 64, 48, 32, 16]
    images = [png(s, scale(w, h, rgba, s)) for s in sizes]
    ico = struct.pack('<HHH', 0, 1, len(sizes))
    offset = 6 + 16 * len(sizes)
    for s, img in zip(sizes, images):   # PNG-compressed entries (Windows Vista and later)
        ico += struct.pack('<BBBBHHII', s % 256, s % 256, 0, 0, 1, 32, len(img), offset)
        offset += len(img)
    open(os.path.join(PROGRAM, 'resources', 'penguin.ico'), 'wb').write(ico + b''.join(images))
    small = scale(w, h, rgba, 64)
    with open(os.path.join(PROGRAM, 'src', 'platform', 'icon_data.h'), 'w', newline='\n') as f:
        f.write('/* The window icon: 64x64 RGBA, generated from resources/penguin.png by scripts/make_icon.py. */\n')
        f.write('#ifndef PEN_PLATFORM_ICON_DATA_H\n#define PEN_PLATFORM_ICON_DATA_H\n\n')
        f.write('#define PEN_ICON_SIZE 64\n\nstatic const unsigned char pen_icon_rgba[64 * 64 * 4] = {\n')
        for i in range(0, len(small), 16):
            f.write('    ' + ', '.join('0x%02X' % b for b in small[i:i + 16]) + ',\n')
        f.write('};\n\n#endif\n')
    print('icons written from', SRC, '(%dx%d)' % (w, h))


if __name__ == '__main__':
    main()
