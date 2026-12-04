"""Bakes libs/lato/Lato-Bold.ttf into libs/lato/lato_bold.h: anti-aliased 8-bit glyph bitmaps of the
printable ASCII characters at a few pixel sizes, with advances and kerning (standard library only).

The TrueType outlines are flattened to line segments and filled with the non-zero rule, sampled
4x4 per pixel. Run it again after changing the sizes or the font."""
import os
import struct

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
FONT = os.path.join(ROOT, 'libs', 'lato', 'Lato-Bold.ttf')
OUT = os.path.join(ROOT, 'libs', 'lato', 'lato_bold.h')
SIZES = [12, 14, 16, 18, 24, 32]      # pixels per em
FIRST, LAST = 32, 126
SS = 4                        # samples per pixel on each axis


class Font:
    def __init__(self, path):
        d = self.d = open(path, 'rb').read()
        n = struct.unpack_from('>H', d, 4)[0]
        self.t = {}
        for i in range(n):
            tag, _, off, ln = struct.unpack_from('>4sIII', d, 12 + i * 16)
            self.t[tag] = (off, ln)
        head = self.t[b'head'][0]
        self.upem = struct.unpack_from('>H', d, head + 18)[0]
        self.loca_long = struct.unpack_from('>h', d, head + 50)[0] == 1
        hhea = self.t[b'hhea'][0]
        self.ascent, self.descent, self.gap = struct.unpack_from('>hhh', d, hhea + 4)
        self.nhm = struct.unpack_from('>H', d, hhea + 34)[0]
        self.cmap = self.read_cmap()
        self.kern = self.read_kern()

    def read_cmap(self):
        d, base = self.d, self.t[b'cmap'][0]
        n = struct.unpack_from('>H', d, base + 2)[0]
        for i in range(n):
            pid, eid, off = struct.unpack_from('>HHI', d, base + 4 + i * 8)
            if pid == 3 and eid == 1 and struct.unpack_from('>H', d, base + off)[0] == 4:
                s = base + off
                segx2 = struct.unpack_from('>H', d, s + 6)[0]
                ends = struct.unpack_from('>%dH' % (segx2 // 2), d, s + 14)
                starts = struct.unpack_from('>%dH' % (segx2 // 2), d, s + 16 + segx2)
                deltas = struct.unpack_from('>%dh' % (segx2 // 2), d, s + 16 + segx2 * 2)
                ro_pos = s + 16 + segx2 * 3
                ros = struct.unpack_from('>%dH' % (segx2 // 2), d, ro_pos)
                m = {}
                for k in range(segx2 // 2):
                    for c in range(starts[k], min(ends[k], 0x2FF) + 1):
                        if ros[k] == 0:
                            g = (c + deltas[k]) & 0xFFFF
                        else:
                            a = ro_pos + k * 2 + ros[k] + (c - starts[k]) * 2
                            g = struct.unpack_from('>H', d, a)[0]
                            if g:
                                g = (g + deltas[k]) & 0xFFFF
                        m[c] = g
                return m
        raise SystemExit('no Unicode cmap')

    def read_kern(self):
        if b'kern' not in self.t:
            return {}
        d, base = self.d, self.t[b'kern'][0]
        n = struct.unpack_from('>H', d, base + 2)[0]
        p, pairs = base + 4, {}
        for _ in range(n):
            _, ln, cov = struct.unpack_from('>HHH', d, p)
            if cov >> 8 == 0:
                np_ = struct.unpack_from('>H', d, p + 6)[0]
                for i in range(np_):
                    l, r, v = struct.unpack_from('>HHh', d, p + 14 + i * 6)
                    pairs[(l, r)] = v
            p += ln
        return pairs

    def advance(self, g):
        hm = self.t[b'hmtx'][0]
        return struct.unpack_from('>H', self.d, hm + 4 * min(g, self.nhm - 1))[0]

    def glyph_range(self, g):
        loca = self.t[b'loca'][0]
        if self.loca_long:
            a, b = struct.unpack_from('>II', self.d, loca + g * 4)
        else:
            a, b = (x * 2 for x in struct.unpack_from('>HH', self.d, loca + g * 2))
        return self.t[b'glyf'][0] + a, b - a

    def contours(self, g, depth=0):
        """List of contours, each a list of (x, y, on_curve) in font units."""
        off, ln = self.glyph_range(g)
        if ln == 0:
            return []
        d = self.d
        nc = struct.unpack_from('>h', d, off)[0]
        if nc < 0:   # composite: offsets only (no scaled parts in this font's ASCII)
            out, p = [], off + 10
            while True:
                flags, gi = struct.unpack_from('>HH', d, p); p += 4
                if flags & 1:
                    dx, dy = struct.unpack_from('>hh', d, p); p += 4
                else:
                    dx, dy = struct.unpack_from('>bb', d, p); p += 2
                if flags & 8: p += 2
                elif flags & 0x40: p += 4
                elif flags & 0x80: p += 8
                for c in self.contours(gi, depth + 1):
                    out.append([(x + dx, y + dy, on) for x, y, on in c])
                if not flags & 0x20:
                    return out
        ends = struct.unpack_from('>%dH' % nc, d, off + 10)
        npts = ends[-1] + 1
        p = off + 10 + nc * 2
        p += 2 + struct.unpack_from('>H', d, p)[0]
        flags = []
        while len(flags) < npts:
            f = d[p]; p += 1
            flags.append(f)
            if f & 8:
                flags += [f] * d[p]; p += 1
        xs, ys = [], []
        for arr, short, same in ((xs, 2, 16), (ys, 4, 32)):
            v = 0
            for f in flags:
                if f & short:
                    dv = d[p]; p += 1
                    v += dv if f & same else -dv
                elif not f & same:
                    v += struct.unpack_from('>h', d, p)[0]; p += 2
                arr.append(v)
        out, s = [], 0
        for e in ends:
            out.append([(xs[i], ys[i], flags[i] & 1) for i in range(s, e + 1)])
            s = e + 1
        return out


def flatten(contour):
    """Line segments of one contour (quadratic curves split into 8 steps)."""
    pts = contour
    n = len(pts)
    if n < 2:
        return []
    # start on an on-curve point (or the midpoint of two off-curve ones)
    k = next((i for i in range(n) if pts[i][2]), None)
    if k is None:
        x0, y0 = (pts[0][0] + pts[1][0]) / 2, (pts[0][1] + pts[1][1]) / 2
        seq = pts[1:] + pts[:1]
    else:
        x0, y0 = pts[k][0], pts[k][1]
        seq = pts[k + 1:] + pts[:k + 1]
    poly = [(x0, y0)]
    cx = cy = None
    for x, y, on in seq:
        if on:
            if cx is None:
                poly.append((x, y))
            else:
                px, py = poly[-1]
                for t in range(1, 9):
                    t /= 8
                    poly.append(((1 - t) ** 2 * px + 2 * (1 - t) * t * cx + t * t * x,
                                 (1 - t) ** 2 * py + 2 * (1 - t) * t * cy + t * t * y))
                cx = None
        else:
            if cx is not None:   # two off-curve points: an implied on-curve point between them
                mx, my = (cx + x) / 2, (cy + y) / 2
                px, py = poly[-1]
                for t in range(1, 9):
                    t /= 8
                    poly.append(((1 - t) ** 2 * px + 2 * (1 - t) * t * cx + t * t * mx,
                                 (1 - t) ** 2 * py + 2 * (1 - t) * t * cy + t * t * my))
            cx, cy = x, y
    if cx is not None:
        px, py = poly[-1]
        for t in range(1, 9):
            t /= 8
            poly.append(((1 - t) ** 2 * px + 2 * (1 - t) * t * cx + t * t * x0,
                         (1 - t) ** 2 * py + 2 * (1 - t) * t * cy + t * t * y0))
    return [(poly[i], poly[(i + 1) % len(poly)]) for i in range(len(poly))]


def raster(font, g, px):
    """(x0, y0, w, h, alpha bytes): the glyph's box relative to the pen (y0 down from the baseline)."""
    sc = px / font.upem
    segs = []
    for c in font.contours(g):
        for (ax, ay), (bx, by) in flatten(c):
            segs.append((ax * sc, -ay * sc, bx * sc, -by * sc))   # y down
    if not segs:
        return 0, 0, 0, 0, b''
    minx = min(min(s[0], s[2]) for s in segs); maxx = max(max(s[0], s[2]) for s in segs)
    miny = min(min(s[1], s[3]) for s in segs); maxy = max(max(s[1], s[3]) for s in segs)
    x0, y0 = int(minx // 1), int(miny // 1)
    w, h = int(-(-maxx // 1)) - x0, int(-(-maxy // 1)) - y0
    cov = [0] * (w * h)
    for sy in range(h * SS):
        yc = y0 + (sy + 0.5) / SS
        xs = []
        for ax, ay, bx, by in segs:
            if (ay <= yc < by) or (by <= yc < ay):
                x = ax + (yc - ay) * (bx - ax) / (by - ay)
                xs.append((x, 1 if by > ay else -1))
        xs.sort()
        wind, row = 0, sy // SS
        for i in range(len(xs) - 1):
            wind += xs[i][1]
            if wind == 0:
                continue
            a, b = xs[i][0] - x0, xs[i + 1][0] - x0
            # count the horizontal sample centres inside [a, b)
            s0 = max(0, int(-(-(a * SS - 0.5) // 1)))
            s1 = min(w * SS, int(-(-(b * SS - 0.5) // 1)))
            for sx in range(s0, s1):
                cov[row * w + sx // SS] += 1
    alpha = bytes(min(255, c * 255 // (SS * SS)) for c in cov)
    return x0, y0, w, h, alpha


def main():
    f = Font(FONT)
    lines = ['/* Lato Bold (SIL Open Font License 1.1, libs/lato/OFL.txt), baked by program/scripts/font_to_c.py:',
             '   anti-aliased 8-bit glyphs for ASCII 32-126 at a few pixel sizes. Generated; don\'t edit. */',
             '#ifndef PEN_LATO_BOLD_H', '#define PEN_LATO_BOLD_H', '', '#include <stdint.h>', '',
             'typedef struct { int16_t x0, y0, w, h, advance; uint32_t offset; } lato_glyph;',
             'typedef struct { uint8_t left, right; int8_t adjust; } lato_kern;',
             'typedef struct { int px, ascent, descent, line; const lato_glyph *glyphs; const lato_kern *kern; int nkern; const uint8_t *alpha; } lato_size;',
             '']
    sizes = []
    gids = {c: f.cmap.get(c, 0) for c in range(FIRST, LAST + 1)}
    for px in SIZES:
        sc = px / f.upem
        glyphs, alpha = [], bytearray()
        for c in range(FIRST, LAST + 1):
            x0, y0, w, h, a = raster(f, gids[c], px)
            glyphs.append((x0, y0, w, h, round(f.advance(gids[c]) * sc), len(alpha)))
            alpha += a
        kern = []
        for l in range(FIRST, LAST + 1):
            for r in range(FIRST, LAST + 1):
                v = f.kern.get((gids[l], gids[r]))
                if v:
                    adj = round(v * sc)
                    if adj:
                        kern.append((l, r, max(-128, min(127, adj))))
        asc, desc = round(f.ascent * sc), round(-f.descent * sc)
        line = round((f.ascent - f.descent + f.gap) * sc)
        lines.append('static const lato_glyph lato_bold_%d_glyphs[%d] = {' % (px, len(glyphs)))
        for g in glyphs:
            lines.append('    {%d, %d, %d, %d, %d, %d},' % g)
        lines.append('};')
        lines.append('static const lato_kern lato_bold_%d_kern[%d] = {' % (px, max(1, len(kern))))
        for k in kern or [(0, 0, 0)]:
            lines.append('    {%d, %d, %d},' % k)
        lines.append('};')
        lines.append('static const uint8_t lato_bold_%d_alpha[%d] = {' % (px, max(1, len(alpha))))
        for i in range(0, len(alpha), 24):
            lines.append('    ' + ','.join(str(b) for b in alpha[i:i + 24]) + ',')
        lines.append('};')
        sizes.append('    {%d, %d, %d, %d, lato_bold_%d_glyphs, lato_bold_%d_kern, %d, lato_bold_%d_alpha},'
                     % (px, asc, desc, line, px, px, len(kern), px))
        print('size %d: %d bytes of glyphs, %d kerning pairs' % (px, len(alpha), len(kern)))
    lines.append('')
    lines.append('#define LATO_BOLD_SIZES %d' % len(SIZES))
    lines.append('static const lato_size lato_bold_sizes[LATO_BOLD_SIZES] = {')
    lines += sizes
    lines.append('};')
    lines.append('')
    lines.append('#endif')
    with open(OUT, 'w', newline='\n') as fh:
        fh.write('\n'.join(lines) + '\n')
    print('wrote', OUT)


if __name__ == '__main__':
    main()
