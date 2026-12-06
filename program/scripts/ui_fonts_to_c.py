"""Bakes the overlay's fonts into libs/fonts/ui_fonts.h (standard library only).

The design uses three variable fonts (SIL OFL 1.1): Inter Tight, Space Grotesk and JetBrains Mono.
For each weight the overlay uses, this script works out the outlines at that weight (the font's gvar
deltas, interpolated with IUP for the points they leave out), the advances (the phantom points) and
the kerning (GPOS pair adjustments, with their GDEF variation deltas). It writes the quadratic
outlines in font units, so the program rasterises them at any size (ui_text.c).

usage: python ui_fonts_to_c.py <folder with InterTight.ttf, SpaceGrotesk.ttf, JetBrainsMono.ttf>
Run it again after changing the weights or the characters."""
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
OUT = os.path.join(ROOT, 'libs', 'fonts', 'ui_fonts.h')

# (C name, file, weight)
FACES = [
    ('inter_400', 'InterTight.ttf', 400),
    ('inter_500', 'InterTight.ttf', 500),
    ('inter_600', 'InterTight.ttf', 600),
    ('grotesk_600', 'SpaceGrotesk.ttf', 600),
    ('grotesk_700', 'SpaceGrotesk.ttf', 700),
    ('mono_400', 'JetBrainsMono.ttf', 400),
    ('mono_500', 'JetBrainsMono.ttf', 500),
]
CHARS = (list(range(0x20, 0x7F)) + list(range(0xA0, 0x100)) +
         [0x2013, 0x2014, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2026, 0x20AC, 0x2190, 0x2191, 0x2192, 0x2193])


def f2dot14(v):
    return v / 16384.0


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
        self.nglyphs = struct.unpack_from('>H', d, self.t[b'maxp'][0] + 4)[0]
        self.cmap = self.read_cmap()
        self.axes = self.read_fvar()
        self.avar = self.read_avar()
        self.coords = {}
        self.shared_tuples = []
        if b'gvar' in self.t:
            g = self.t[b'gvar'][0]
            self.gvar_axis_count, shared_count, shared_off = struct.unpack_from('>HHI', d, g + 4)
            self.gvar_glyph_count, self.gvar_flags, self.gvar_data = struct.unpack_from('>HHI', d, g + 12)
            for i in range(shared_count):
                self.shared_tuples.append([f2dot14(v) for v in struct.unpack_from(
                    '>%dh' % self.gvar_axis_count, d, g + shared_off + i * 2 * self.gvar_axis_count)])

    # ---- tables ----
    def read_cmap(self):
        d, base = self.d, self.t[b'cmap'][0]
        n = struct.unpack_from('>H', d, base + 2)[0]
        best = None
        for i in range(n):
            pid, eid, off = struct.unpack_from('>HHI', d, base + 4 + i * 8)
            fmt = struct.unpack_from('>H', d, base + off)[0]
            if pid == 3 and eid == 10 and fmt == 12:
                best = (12, base + off)
            elif pid == 3 and eid == 1 and fmt == 4 and best is None:
                best = (4, base + off)
        if best is None:
            raise SystemExit('no Unicode cmap')
        m, (fmt, s) = {}, best
        if fmt == 12:
            ngroups = struct.unpack_from('>I', d, s + 12)[0]
            for k in range(ngroups):
                a, b, g = struct.unpack_from('>III', d, s + 16 + k * 12)
                for c in range(a, min(b, 0x2FFF) + 1):
                    m[c] = g + c - a
            return m
        segx2 = struct.unpack_from('>H', d, s + 6)[0]
        ends = struct.unpack_from('>%dH' % (segx2 // 2), d, s + 14)
        starts = struct.unpack_from('>%dH' % (segx2 // 2), d, s + 16 + segx2)
        deltas = struct.unpack_from('>%dh' % (segx2 // 2), d, s + 16 + segx2 * 2)
        ro_pos = s + 16 + segx2 * 3
        ros = struct.unpack_from('>%dH' % (segx2 // 2), d, ro_pos)
        for k in range(segx2 // 2):
            for c in range(starts[k], min(ends[k], 0x2FFF) + 1):
                if ros[k] == 0:
                    g = (c + deltas[k]) & 0xFFFF
                else:
                    a = ro_pos + k * 2 + ros[k] + (c - starts[k]) * 2
                    g = struct.unpack_from('>H', d, a)[0]
                    if g:
                        g = (g + deltas[k]) & 0xFFFF
                m[c] = g
        return m

    def read_fvar(self):
        if b'fvar' not in self.t:
            return []
        d, f = self.d, self.t[b'fvar'][0]
        axes_off, _, count, size = struct.unpack_from('>HHHH', d, f + 4)
        axes = []
        for i in range(count):
            tag, mn, df, mx = struct.unpack_from('>4siii', d, f + axes_off + i * size)
            axes.append((tag, mn / 65536.0, df / 65536.0, mx / 65536.0))
        return axes

    def read_avar(self):
        if b'avar' not in self.t:
            return None
        d, a = self.d, self.t[b'avar'][0]
        count = struct.unpack_from('>H', d, a + 6)[0]
        p, maps = a + 8, []
        for _ in range(count):
            n = struct.unpack_from('>H', d, p)[0]
            pairs = [tuple(f2dot14(v) for v in struct.unpack_from('>hh', d, p + 2 + k * 4)) for k in range(n)]
            maps.append(pairs)
            p += 2 + n * 4
        return maps

    def set_weight(self, weight):
        """The normalised coordinate of every axis for this weight (others at their default)."""
        coords = []
        for i, (tag, mn, df, mx) in enumerate(self.axes):
            v = weight if tag == b'wght' else df
            v = max(mn, min(mx, v))
            n = (v - df) / (df - mn) if v < df else (v - df) / (mx - df) if v > df else 0.0
            if self.avar:
                m = self.avar[i]
                for k in range(1, len(m)):
                    if n <= m[k][0]:
                        (a0, b0), (a1, b1) = m[k - 1], m[k]
                        n = b0 + (b1 - b0) * (n - a0) / (a1 - a0) if a1 != a0 else b0
                        break
            coords.append(n)
        self.coord = coords

    def region_scalar(self, peak, start=None, end=None):
        s = 1.0
        for i, p in enumerate(peak):
            c = self.coord[i] if i < len(self.coord) else 0.0
            if p == 0:
                continue
            if start is None:   # implicit intermediate region
                st, en = (min(p, 0.0), max(p, 0.0))
            else:
                st, en = start[i], end[i]
            if st > p or p > en or (st < 0 < en):
                continue
            if c < st or c > en:
                return 0.0
            if c == p:
                continue
            if c < p:
                s *= (c - st) / (p - st)
            else:
                s *= (en - c) / (en - p)
        return s

    # ---- glyphs ----
    def glyph_range(self, g):
        d, loca = self.d, self.t[b'loca'][0]
        if self.loca_long:
            a, b = struct.unpack_from('>II', d, loca + g * 4)
        else:
            a, b = (v * 2 for v in struct.unpack_from('>HH', d, loca + g * 2))
        glyf = self.t[b'glyf'][0]
        return glyf + a, b - a

    def hmetrics(self, g):
        hm = self.t[b'hmtx'][0]
        if g < self.nhm:
            return struct.unpack_from('>Hh', self.d, hm + g * 4)
        adv = struct.unpack_from('>H', self.d, hm + (self.nhm - 1) * 4)[0]
        lsb = struct.unpack_from('>h', self.d, hm + self.nhm * 4 + (g - self.nhm) * 2)[0]
        return adv, lsb

    def raw_glyph(self, g):
        """(kind, data): ('simple', (points, flags, ends)) or ('composite', components)."""
        d = self.d
        off, ln = self.glyph_range(g)
        if ln == 0:
            return 'simple', ([], [], [], (0, 0))
        nc, xmin = struct.unpack_from('>hh', d, off)
        if nc >= 0:
            ends = list(struct.unpack_from('>%dH' % nc, d, off + 10))
            npts = ends[-1] + 1 if nc else 0
            p = off + 10 + nc * 2
            ilen = struct.unpack_from('>H', d, p)[0]
            p += 2 + ilen
            flags = []
            while len(flags) < npts:
                f = d[p]; p += 1
                flags.append(f)
                if f & 8:
                    r = d[p]; p += 1
                    flags.extend([f] * r)
            xs, ys, v = [], [], 0
            for f in flags:
                if f & 2:
                    dv = d[p]; p += 1
                    v += dv if f & 16 else -dv
                elif not f & 16:
                    v += struct.unpack_from('>h', d, p)[0]; p += 2
                xs.append(v)
            v = 0
            for f in flags:
                if f & 4:
                    dv = d[p]; p += 1
                    v += dv if f & 32 else -dv
                elif not f & 32:
                    v += struct.unpack_from('>h', d, p)[0]; p += 2
                ys.append(v)
            return 'simple', ([[float(x), float(y)] for x, y in zip(xs, ys)], [f & 1 for f in flags], ends, (xmin, 0))
        comps, p = [], off + 10
        while True:
            fl, gi = struct.unpack_from('>HH', d, p); p += 4
            if fl & 1:
                a1, a2 = struct.unpack_from('>hh', d, p); p += 4
            else:
                a1, a2 = struct.unpack_from('>bb', d, p); p += 2
            m = [1.0, 0.0, 0.0, 1.0]
            if fl & 8:
                m[0] = m[3] = f2dot14(struct.unpack_from('>h', d, p)[0]); p += 2
            elif fl & 0x40:
                m[0], m[3] = (f2dot14(v) for v in struct.unpack_from('>hh', d, p)); p += 4
            elif fl & 0x80:
                m = [f2dot14(v) for v in struct.unpack_from('>hhhh', d, p)]; p += 8
            if not fl & 2:
                raise SystemExit('point-matched components are not supported')
            comps.append([gi, float(a1), float(a2), m, fl])
            if not fl & 0x20:
                break
        return 'composite', comps

    def gvar_deltas(self, g, npoints):
        """Summed (dx, dy) per point (phantom points included) at the current weight, or None."""
        if b'gvar' not in self.t:
            return None
        d, base = self.d, self.t[b'gvar'][0]
        if self.gvar_flags & 1:
            a, b = struct.unpack_from('>II', d, base + 20 + g * 4)
        else:
            a, b = (v * 2 for v in struct.unpack_from('>HH', d, base + 20 + g * 2))
        if a == b:
            return None
        gd = base + self.gvar_data + a
        tcount, data_off = struct.unpack_from('>HH', d, gd)
        count = tcount & 0x0FFF
        p = gd + 4
        serial = gd + data_off
        shared_points = None
        if tcount & 0x8000:
            shared_points, serial = read_points(d, serial)
        out = [[0.0, 0.0] for _ in range(npoints)]
        ac = self.gvar_axis_count
        for _ in range(count):
            size, idx = struct.unpack_from('>HH', d, p); p += 4
            if idx & 0x8000:
                peak = [f2dot14(v) for v in struct.unpack_from('>%dh' % ac, d, p)]; p += 2 * ac
            else:
                peak = self.shared_tuples[idx & 0x0FFF]
            start = end = None
            if idx & 0x4000:
                start = [f2dot14(v) for v in struct.unpack_from('>%dh' % ac, d, p)]; p += 2 * ac
                end = [f2dot14(v) for v in struct.unpack_from('>%dh' % ac, d, p)]; p += 2 * ac
            q, data_end = serial, serial + size
            serial = data_end
            scalar = self.region_scalar(peak, start, end)
            if scalar == 0:
                continue
            if idx & 0x2000:
                pts, q = read_points(d, q)
            else:
                pts = shared_points
            n = npoints if pts is None else len(pts)
            dx, q = read_deltas(d, q, n)
            dy, q = read_deltas(d, q, n)
            if pts is None:
                for i in range(npoints):
                    out[i][0] += dx[i] * scalar
                    out[i][1] += dy[i] * scalar
            else:
                # points left out get interpolated (IUP) by the caller, per tuple
                out_t = {pi: (dx[k], dy[k]) for k, pi in enumerate(pts) if pi < npoints}
                yield_t = out_t
                self._pending.append((yield_t, scalar))
        return out

    def glyph(self, g, depth=0):
        """Contours [(points [[x,y]], on [0/1])] and the advance at the current weight."""
        kind, data = self.raw_glyph(g)
        adv, lsb = self.hmetrics(g)
        if kind == 'simple':
            pts, on, ends, (xmin, _) = data
            n = len(pts)
            # phantom points: origin and advance
            pts = pts + [[xmin - lsb, 0.0], [xmin - lsb + adv, 0.0], [0.0, 0.0], [0.0, 0.0]]
            self._pending = []
            full = self.gvar_deltas(g, n + 4)
            if full is not None:
                for i in range(n + 4):
                    pts[i][0] += full[i][0]
                    pts[i][1] += full[i][1]
                for partial, scalar in self._pending:
                    deltas = iup(pts[:n], ends, partial, n)
                    for i in range(n):
                        pts[i][0] += deltas[i][0] * scalar
                        pts[i][1] += deltas[i][1] * scalar
                    for i in range(n, n + 4):   # phantom points: only explicit deltas
                        if i in partial:
                            pts[i][0] += partial[i][0] * scalar
                            pts[i][1] += partial[i][1] * scalar
            advance = pts[n + 1][0] - pts[n][0]
            contours, s = [], 0
            for e in ends:
                contours.append(([p[:] for p in pts[s:e + 1]], on[s:e + 1]))
                s = e + 1
            return contours, advance
        comps = data
        n = len(comps)
        pts = [[c[1], c[2]] for c in comps] + [[0.0, 0.0], [float(adv), 0.0], [0.0, 0.0], [0.0, 0.0]]
        self._pending = []
        full = self.gvar_deltas(g, n + 4)
        if full is not None:
            for i in range(n + 4):
                pts[i][0] += full[i][0]
                pts[i][1] += full[i][1]
            for partial, scalar in self._pending:
                for i, (dx, dy) in partial.items():
                    pts[i][0] += dx * scalar
                    pts[i][1] += dy * scalar
        contours = []
        for k, (gi, _, _, m, fl) in enumerate(comps):
            sub, _ = self.glyph(gi, depth + 1)
            ox, oy = pts[k]
            for cpts, con in sub:
                contours.append(([[m[0] * x + m[2] * y + ox, m[1] * x + m[3] * y + oy] for x, y in cpts], con))
        return contours, pts[n + 1][0] - pts[n][0]

    # ---- kerning (GPOS 'kern' pair adjustments) ----
    def var_store(self):
        if b'GDEF' not in self.t:
            return None
        d, g = self.d, self.t[b'GDEF'][0]
        major, minor = struct.unpack_from('>HH', d, g)
        if (major, minor) < (1, 3):
            return None
        off = struct.unpack_from('>I', d, g + 14)[0]
        return g + off if off else None

    def var_delta(self, store, outer, inner):
        d = self.d
        fmt, regions_off, count = struct.unpack_from('>HIH', d, store)
        axis_count, region_count = struct.unpack_from('>HH', d, store + regions_off)
        if outer >= count:
            return 0.0
        data = store + struct.unpack_from('>I', d, store + 8 + outer * 4)[0]
        item_count, word_count, ri_count = struct.unpack_from('>HHH', d, data)
        long_words = word_count & 0x8000
        word_count &= 0x7FFF
        ris = struct.unpack_from('>%dH' % ri_count, d, data + 6)
        row_size = word_count * (4 if long_words else 2) + (ri_count - word_count) * (2 if long_words else 1)
        p = data + 6 + ri_count * 2 + inner * row_size
        total = 0.0
        for k, ri in enumerate(ris):
            if k < word_count:
                v = struct.unpack_from('>i' if long_words else '>h', d, p)[0]; p += 4 if long_words else 2
            else:
                v = struct.unpack_from('>h' if long_words else '>b', d, p)[0]; p += 2 if long_words else 1
            r = store + regions_off + 4 + ri * axis_count * 6
            start, peak, end = [], [], []
            for a in range(axis_count):
                s, pk, e = (f2dot14(x) for x in struct.unpack_from('>hhh', d, r + a * 6))
                start.append(s); peak.append(pk); end.append(e)
            total += v * self.region_scalar(peak, start, end)
        return total

    def kerning(self, glyphs):
        """{(left gid, right gid): x advance adjustment} for pairs of the given glyphs."""
        if b'GPOS' not in self.t:
            return {}
        d, gpos = self.d, self.t[b'GPOS'][0]
        store = self.var_store()
        _, _, _, feat_off, look_off = struct.unpack_from('>HHHHH', d, gpos)
        fl = gpos + feat_off
        lookups = set()
        for i in range(struct.unpack_from('>H', d, fl)[0]):
            tag, off = struct.unpack_from('>4sH', d, fl + 2 + i * 6)
            if tag == b'kern':
                f = fl + off
                n = struct.unpack_from('>H', d, f + 2)[0]
                lookups.update(struct.unpack_from('>%dH' % n, d, f + 4))
        ll = gpos + look_off
        gset = set(glyphs)
        kern = {}
        for li in sorted(lookups):
            lk = ll + struct.unpack_from('>H', d, ll + 2 + li * 2)[0]
            ltype, _, nsub = struct.unpack_from('>HHH', d, lk)
            for s in range(nsub):
                st = lk + struct.unpack_from('>H', d, lk + 6 + s * 2)[0]
                t = ltype
                if t == 9:
                    _, t, ext = struct.unpack_from('>HHI', d, st)
                    st += ext
                if t != 2:
                    continue
                self.pair_pos(st, gset, kern, store)
        return kern

    def value(self, p, fmt, base, store):
        """Reads a ValueRecord at p: (x advance with its variation delta, size)."""
        d, adv, size, q = self.d, 0.0, 0, p
        for bit in range(8):
            if fmt & (1 << bit):
                v = struct.unpack_from('>h', d, q)[0]
                if bit == 2:
                    adv += v
                if bit == 6 and v and store is not None:   # XAdvDevice: a VariationIndex table
                    dv = base + v
                    outer, inner, delta_fmt = struct.unpack_from('>HHH', d, dv)
                    if delta_fmt == 0x8000:
                        adv += self.var_delta(store, outer, inner)
                q += 2
                size += 2
        return adv, size

    def coverage(self, off):
        d = self.d
        fmt, n = struct.unpack_from('>HH', d, off)
        if fmt == 1:
            return {g: i for i, g in enumerate(struct.unpack_from('>%dH' % n, d, off + 4))}
        cov = {}
        for k in range(n):
            a, b, idx = struct.unpack_from('>HHH', d, off + 4 + k * 6)
            for g in range(a, b + 1):
                cov[g] = idx + g - a
        return cov

    def class_def(self, off):
        d = self.d
        fmt = struct.unpack_from('>H', d, off)[0]
        cls = {}
        if fmt == 1:
            start, n = struct.unpack_from('>HH', d, off + 2)
            for k, c in enumerate(struct.unpack_from('>%dH' % n, d, off + 6)):
                cls[start + k] = c
        else:
            n = struct.unpack_from('>H', d, off + 2)[0]
            for k in range(n):
                a, b, c = struct.unpack_from('>HHH', d, off + 4 + k * 6)
                for g in range(a, b + 1):
                    cls[g] = c
        return cls

    def pair_pos(self, st, gset, kern, store):
        d = self.d
        fmt, cov_off, vf1, vf2 = struct.unpack_from('>HHHH', d, st)
        cov = self.coverage(st + cov_off)
        s1 = sum(2 for b in range(8) if vf1 & (1 << b))
        s2 = sum(2 for b in range(8) if vf2 & (1 << b))
        if fmt == 1:
            nsets = struct.unpack_from('>H', d, st + 8)[0]
            for g, ci in cov.items():
                if g not in gset or ci >= nsets:
                    continue
                ps = st + struct.unpack_from('>H', d, st + 10 + ci * 2)[0]
                n = struct.unpack_from('>H', d, ps)[0]
                for k in range(n):
                    rec = ps + 2 + k * (2 + s1 + s2)
                    g2 = struct.unpack_from('>H', d, rec)[0]
                    if g2 in gset and (g, g2) not in kern:
                        adv, _ = self.value(rec + 2, vf1, st, store)
                        kern[(g, g2)] = adv
        elif fmt == 2:
            cd1_off, cd2_off, n1, n2 = struct.unpack_from('>HHHH', d, st + 8)
            cd1, cd2 = self.class_def(st + cd1_off), self.class_def(st + cd2_off)
            rec_size = s1 + s2
            for g in gset:
                if g not in cov:
                    continue
                c1 = cd1.get(g, 0)
                for g2 in gset:
                    if (g, g2) in kern:
                        continue
                    c2 = cd2.get(g2, 0)
                    rec = st + 16 + (c1 * n2 + c2) * rec_size
                    adv, _ = self.value(rec, vf1, st, store)
                    if adv:
                        kern[(g, g2)] = adv


def read_points(d, p):
    """Packed point numbers: (list or None for all points, new position)."""
    n = d[p]; p += 1
    if n == 0:
        return None, p
    if n & 0x80:
        n = ((n & 0x7F) << 8) | d[p]; p += 1
    pts, v = [], 0
    while len(pts) < n:
        ctl = d[p]; p += 1
        run = (ctl & 0x7F) + 1
        for _ in range(run):
            if ctl & 0x80:
                v += struct.unpack_from('>H', d, p)[0]; p += 2
            else:
                v += d[p]; p += 1
            pts.append(v)
    return pts, p


def read_deltas(d, p, n):
    out = []
    while len(out) < n:
        ctl = d[p]; p += 1
        run = (ctl & 0x3F) + 1
        if ctl & 0x80:
            out.extend([0] * run)
        elif ctl & 0x40:
            out.extend(struct.unpack_from('>%dh' % run, d, p)); p += 2 * run
        else:
            out.extend(struct.unpack_from('>%db' % run, d, p)); p += run
    return out[:n], p


def iup(pts, ends, given, n):
    """Interpolates the deltas of the points a tuple leaves out (OpenType IUP)."""
    out = [[0.0, 0.0] for _ in range(n)]
    s = 0
    for e in ends:
        idx = [i for i in range(s, e + 1) if i in given]
        if not idx:
            s = e + 1
            continue
        for i in idx:
            out[i] = list(given[i])
        if len(idx) == 1:
            for i in range(s, e + 1):
                if i not in given:
                    out[i] = list(given[idx[0]])
            s = e + 1
            continue
        for k in range(len(idx)):
            a, b = idx[k], idx[(k + 1) % len(idx)]   # touched neighbours, around the contour
            i = a + 1 if a < e else s
            while i != b:
                for axis in (0, 1):
                    pa, pb, pi = pts[a][axis], pts[b][axis], pts[i][axis]
                    da, db = given[a][axis], given[b][axis]
                    if pa == pb:
                        out[i][axis] = da if da == db else 0.0
                        continue
                    lo, hi, dlo, dhi = (pa, pb, da, db) if pa < pb else (pb, pa, db, da)
                    if pi <= lo:
                        out[i][axis] = dlo
                    elif pi >= hi:
                        out[i][axis] = dhi
                    else:
                        out[i][axis] = dlo + (dhi - dlo) * (pi - lo) / (hi - lo)
                i = i + 1 if i < e else s
        s = e + 1
    return out


def main():
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    src = sys.argv[1]
    fonts = {}
    lines = ['/* Generated by program/scripts/ui_fonts_to_c.py from Inter Tight, Space Grotesk and JetBrains Mono',
             '   (SIL Open Font License 1.1, OFL-*.txt beside this file): quadratic outlines in font units at',
             '   the overlay\'s weights, with advances and kerning. Do not edit. */',
             '#ifndef PEN_UI_FONTS_H', '#define PEN_UI_FONTS_H', '', '#include <stdint.h>', '',
             '/* A glyph: its points (x, y pairs) in pts[first..first+npts), flags in flags[] (bit 0: on the',
             '   curve, bit 1: the last point of a contour). Glyphs are sorted by code point. */',
             'typedef struct { uint32_t cp; int16_t advance, xmin, ymin, xmax, ymax; uint32_t first; uint16_t npts; } uif_glyph;',
             'typedef struct { uint16_t left, right; int16_t adjust; } uif_kern;   /* glyph indices, sorted */',
             'typedef struct { const char *name; int upem, ascent, descent; int nglyphs; const uif_glyph *glyphs;',
             '                 const int16_t *pts; const uint8_t *flags; int nkern; const uif_kern *kern; } uif_face;', '']
    table = []
    for cname, file, weight in FACES:
        if file not in fonts:
            fonts[file] = Font(os.path.join(src, file))
        f = fonts[file]
        f.set_weight(weight)
        glyphs, pts, flags, gid_index = [], [], [], {}
        for cp in CHARS:
            g = f.cmap.get(cp)
            if g is None or (cp != 0x20 and cp != 0xA0 and g == 0):
                continue
            contours, adv = f.glyph(g)
            first = len(pts) // 2
            xs, ys = [], []
            for cpts, con in contours:
                for k, ((x, y), o) in enumerate(zip(cpts, con)):
                    xi, yi = int(round(x)), int(round(y))
                    pts += [xi, yi]
                    xs.append(xi); ys.append(yi)
                    flags.append((1 if o else 0) | (2 if k == len(cpts) - 1 else 0))
            box = (min(xs), min(ys), max(xs), max(ys)) if xs else (0, 0, 0, 0)
            gid_index[g] = len(glyphs)
            glyphs.append((cp, int(round(adv)), box, first, len(pts) // 2 - first))
        kern = []
        for (a, b), v in f.kerning(list(gid_index)).items():
            v = int(round(v))
            if v and a in gid_index and b in gid_index:
                kern.append((gid_index[a], gid_index[b], v))
        kern.sort()   # by glyph index, for a binary search
        lines.append('static const uif_glyph uif_%s_glyphs[%d] = {' % (cname, len(glyphs)))
        for cp, adv, (x0, y0, x1, y1), first, n in glyphs:
            lines.append('    {0x%04X, %d, %d, %d, %d, %d, %d, %d},' % (cp, adv, x0, y0, x1, y1, first, n))
        lines.append('};')
        lines.append('static const int16_t uif_%s_pts[%d] = {' % (cname, max(1, len(pts))))
        for k in range(0, len(pts), 24):
            lines.append('    ' + ','.join(str(v) for v in pts[k:k + 24]) + ',')
        lines.append('};')
        lines.append('static const uint8_t uif_%s_flags[%d] = {' % (cname, max(1, len(flags))))
        for k in range(0, len(flags), 48):
            lines.append('    ' + ','.join(str(v) for v in flags[k:k + 48]) + ',')
        lines.append('};')
        lines.append('static const uif_kern uif_%s_kern[%d] = {' % (cname, max(1, len(kern))))
        for k in range(0, len(kern), 8):
            lines.append('    ' + ' '.join('{%d,%d,%d},' % x for x in kern[k:k + 8]))
        if not kern:
            lines.append('    {0, 0, 0},')
        lines.append('};')
        table.append('    {"%s", %d, %d, %d, %d, uif_%s_glyphs, uif_%s_pts, uif_%s_flags, %d, uif_%s_kern},'
                     % (cname, f.upem, f.ascent, f.descent, len(glyphs), cname, cname, cname, len(kern), cname))
        print('%s: %d glyphs, %d points, %d kerning pairs' % (cname, len(glyphs), len(pts) // 2, len(kern)))
    lines.append('')
    lines.append('enum { ' + ', '.join('UIF_%s' % c.upper() for c, _, _ in FACES) + ', UIF_FACES };')
    lines.append('static const uif_face uif_faces[UIF_FACES] = {')
    lines += table
    lines += ['};', '', '#endif', '']
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    with open(OUT, 'w', newline='\n') as fh:
        fh.write('\n'.join(lines))
    print('wrote', OUT)


if __name__ == '__main__':
    main()
