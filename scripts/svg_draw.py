"""Draws the port's own SVG art without a browser: Pillow and numpy only, both in every setup.

This is no general SVG program. It knows what scripts/rank_emblem_art.py uses: paths, circles, ellipses, rectangles,
polygons, text (also on an arc), symbols, gradients, patterns, clip paths, opacity, dashes and the filters blur, drop
shadow, noise and displacement. Anything else raises SvgError, so art that grows a new feature fails in the tests
(tests/unit/test_rank_emblems.py) instead of losing a part of the picture without a word.

    image = Drawing(svg_text, font_file).draw(["em-1"], (0, 0, 256, 256))

One SVG unit is one pixel. Shapes are drawn at SS times the size and scaled down; colours are mixed like a browser does
(sRGB, premultiplied). Animations stand still at MOMENT. The noise is the SVG standard's own algorithm, with
its fixed seeds, so every computer draws the same picture.
"""
import math
from pathlib import Path
import re
import xml.etree.ElementTree as ET

import numpy as np
from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont

MOMENT = 1.55        # where the animations stand still, in seconds
NOISE_SHIFT = 0.5   # where in its pixel the noise is read, as Chromium does
SS = 16             # shapes are drawn at this many times the size
NUMBER = re.compile(r"[-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?")
INHERITED = ("fill", "stroke", "stroke-width", "stroke-linecap", "stroke-linejoin", "stroke-dasharray", "stroke-opacity",
             "font-family", "font-size", "letter-spacing", "text-anchor")
SHAPES = ("path", "circle", "ellipse", "rect", "polygon")
SKIPPED = ("defs", "symbol", "linearGradient", "radialGradient", "pattern", "filter", "clipPath", "animate", "animateTransform")


class SvgError(ValueError):
    pass


def numbers(text):
    return [float(n) for n in NUMBER.findall(text or "")]


# ---------------------------------------------------------------- geometry
# A matrix is (a, b, c, d, e, f) as in SVG: x' = a x + c y + e, y' = b x + d y + f.
IDENTITY = (1.0, 0.0, 0.0, 1.0, 0.0, 0.0)


def mul(m, n):
    return (m[0] * n[0] + m[2] * n[1], m[1] * n[0] + m[3] * n[1], m[0] * n[2] + m[2] * n[3], m[1] * n[2] + m[3] * n[3],
            m[0] * n[4] + m[2] * n[5] + m[4], m[1] * n[4] + m[3] * n[5] + m[5])


def invert(m):
    det = m[0] * m[3] - m[1] * m[2]
    a, b, c, d = m[3] / det, -m[1] / det, -m[2] / det, m[0] / det
    return a, b, c, d, -(a * m[4] + c * m[5]), -(b * m[4] + d * m[5])


def apply(m, pts):
    pts = np.asarray(pts, dtype=float).reshape(-1, 2)
    return np.stack([m[0] * pts[:, 0] + m[2] * pts[:, 1] + m[4], m[1] * pts[:, 0] + m[3] * pts[:, 1] + m[5]], axis=1)


def transform(text):
    m = IDENTITY
    for name, args in re.findall(r"(\w+)\s*\(([^)]*)\)", text or ""):
        v = numbers(args)
        if name == "translate":
            step = (1, 0, 0, 1, v[0], v[1] if len(v) > 1 else 0)
        elif name == "scale":
            step = (v[0], 0, 0, v[1] if len(v) > 1 else v[0], 0, 0)
        elif name == "rotate":
            c, s = math.cos(math.radians(v[0])), math.sin(math.radians(v[0]))
            step = (c, s, -s, c, 0, 0)
            if len(v) == 3:
                step = mul(mul((1, 0, 0, 1, v[1], v[2]), step), (1, 0, 0, 1, -v[1], -v[2]))
        else:
            raise SvgError("transform " + name)
        m = mul(m, step)
    return m


def arc(p0, rx, ry, turn, large, sweep, p1):
    """An SVG arc as points after p0 (the standard's end point to centre conversion)."""
    if rx == 0 or ry == 0 or p0 == p1:
        return [p1]
    phi = math.radians(turn)
    c, s = math.cos(phi), math.sin(phi)
    dx, dy = (p0[0] - p1[0]) / 2, (p0[1] - p1[1]) / 2
    x, y = c * dx + s * dy, -s * dx + c * dy
    rx, ry = abs(rx), abs(ry)
    grow = x * x / (rx * rx) + y * y / (ry * ry)
    if grow > 1:
        rx, ry = rx * math.sqrt(grow), ry * math.sqrt(grow)
    top = rx * rx * ry * ry - rx * rx * y * y - ry * ry * x * x
    k = math.sqrt(max(0.0, top / (rx * rx * y * y + ry * ry * x * x))) * (-1 if large == sweep else 1)
    cx, cy = k * rx * y / ry, -k * ry * x / rx
    start = math.atan2((y - cy) / ry, (x - cx) / rx)
    delta = math.atan2((-y - cy) / ry, (-x - cx) / rx) - start
    if sweep and delta < 0:
        delta += 2 * math.pi
    if not sweep and delta > 0:
        delta -= 2 * math.pi
    mx, my = (p0[0] + p1[0]) / 2, (p0[1] + p1[1]) / 2
    n = max(4, int(abs(delta) * 16))
    out = []
    for i in range(1, n + 1):
        t = start + delta * i / n
        ex, ey = cx + rx * math.cos(t), cy + ry * math.sin(t)
        out.append((c * ex - s * ey + mx, s * ex + c * ey + my))
    return out


def path_lines(d):
    """[(points, closed)] of a path's data, curves as short lines."""
    tokens = re.findall(r"[A-Za-z]|" + NUMBER.pattern, d)
    lines, cur, pos, start, i, cmd = [], [], (0.0, 0.0), (0.0, 0.0), 0, None
    count = {"M": 2, "L": 2, "H": 1, "V": 1, "C": 6, "Q": 4, "A": 7, "Z": 0}

    def finish(closed):
        if len(cur) > 1 or (cur and closed):
            lines.append((list(cur), closed))

    while i < len(tokens):
        if tokens[i].isalpha():
            cmd = tokens[i]
            i += 1
            if cmd.upper() not in count:
                raise SvgError("path command " + cmd)
        elif cmd in ("M", "m"):
            cmd = "L" if cmd == "M" else "l"        # more pairs after a move are lines
        up, rel = cmd.upper(), cmd.islower()
        v = [float(t) for t in tokens[i:i + count[up]]]
        i += count[up]
        ox, oy = pos if rel else (0.0, 0.0)
        if up == "M":
            finish(False)
            pos = start = (v[0] + ox, v[1] + oy)
            cur = [pos]
            continue
        if up == "Z":
            finish(True)
            pos, cur = start, [start]
            continue
        if up == "H":
            pts = [(v[0] + ox, pos[1])]
        elif up == "V":
            pts = [(pos[0], v[0] + oy)]
        elif up == "L":
            pts = [(v[0] + ox, v[1] + oy)]
        elif up == "A":
            pts = arc(pos, v[0], v[1], v[2], bool(v[3]), bool(v[4]), (v[5] + ox, v[6] + oy))
        else:
            c = [pos] + [(v[k] + ox, v[k + 1] + oy) for k in range(0, len(v), 2)]
            pts = []
            for k in range(1, 25):
                t = k / 24
                u = 1 - t
                w = (u * u, 2 * u * t, t * t) if up == "Q" else (u ** 3, 3 * u * u * t, 3 * u * t * t, t ** 3)
                pts.append((sum(a * p[0] for a, p in zip(w, c)), sum(a * p[1] for a, p in zip(w, c))))
        cur += pts
        pos = pts[-1]
    finish(False)
    return lines


def shape_lines(el):
    kind = el.tag
    get = lambda name, default=0.0: float(el.get(name, default))
    if kind == "path":
        return path_lines(el.get("d", ""))
    if kind == "polygon":
        v = numbers(el.get("points"))
        return [(list(zip(v[::2], v[1::2])), True)]
    if kind in ("circle", "ellipse"):
        rx, ry = (get("r"), get("r")) if kind == "circle" else (get("rx"), get("ry"))
        cx, cy = get("cx"), get("cy")
        return [([(cx + rx * math.cos(t * math.pi / 60), cy + ry * math.sin(t * math.pi / 60)) for t in range(120)], True)]
    x, y, w, h = get("x"), get("y"), get("width"), get("height")
    r = min(get("rx"), w / 2, h / 2)
    if r <= 0:
        return [([(x, y), (x + w, y), (x + w, y + h), (x, y + h)], True)]
    pts = []
    for cx, cy, a in ((x + w - r, y + r, -90), (x + w - r, y + h - r, 0), (x + r, y + h - r, 90), (x + r, y + r, 180)):
        for k in range(13):
            t = math.radians(a + k * 7.5)
            pts.append((cx + r * math.cos(t), cy + r * math.sin(t)))
    return [(pts, True)]


def dashed(lines, pattern):
    out = []
    if len(pattern) % 2:
        pattern = pattern * 2
    for pts, closed in lines:
        pts = pts + [pts[0]] if closed else pts
        k, left, on, cur = 0, pattern[0], True, [pts[0]]
        for a, b in zip(pts, pts[1:]):
            length, done = math.dist(a, b), 0.0
            while length - done > left:
                done += left
                p = (a[0] + (b[0] - a[0]) * done / length, a[1] + (b[1] - a[1]) * done / length)
                if on:
                    out.append((cur + [p], False))
                on, cur, k = not on, [p], (k + 1) % len(pattern)
                left = pattern[k]
            left -= length - done
            if on:
                cur.append(b)
        if on and len(cur) > 1:
            out.append((cur, False))
    return out


def stroke_pieces(lines, width, cap, join):
    """The stroke's outline as polygons that overlap; their union is the stroke."""
    h, pieces = width / 2, []

    def disc(p):
        pieces.append([(p[0] + h * math.cos(t * math.pi / 12), p[1] + h * math.sin(t * math.pi / 12)) for t in range(24)])

    for pts, closed in lines:
        clean = [pts[0]]
        for p in pts[1:]:
            if math.dist(p, clean[-1]) > 1e-6:
                clean.append(p)
        if closed and len(clean) > 1 and math.dist(clean[0], clean[-1]) < 1e-6:
            clean.pop()
        if len(clean) < 2:
            if cap == "round":
                disc(clean[0])
            continue
        ends = clean + [clean[0]] if closed else clean
        dirs = []
        for a, b in zip(ends, ends[1:]):
            n = math.dist(a, b)
            ux, uy = (b[0] - a[0]) / n, (b[1] - a[1]) / n
            dirs.append((ux, uy))
            nx, ny = -uy * h, ux * h
            pieces.append([(a[0] + nx, a[1] + ny), (b[0] + nx, b[1] + ny), (b[0] - nx, b[1] - ny), (a[0] - nx, a[1] - ny)])
        corners = [(clean[i], dirs[i - 1], dirs[i]) for i in range(0 if closed else 1, len(dirs))]
        for p, u, v in corners:
            cross, dot = u[0] * v[1] - u[1] * v[0], u[0] * v[0] + u[1] * v[1]
            if abs(cross) < 1e-9 and dot > 0:
                continue
            if join == "round":
                disc(p)
                continue
            side = -1 if cross > 0 else 1       # the outer side of the turn
            a = (p[0] - u[1] * h * side, p[1] + u[0] * h * side)
            b = (p[0] - v[1] * h * side, p[1] + v[0] * h * side)
            tri = [p, a, b]
            half = math.sqrt(max(0.0, (1 + dot) / 2))       # the sine of half the angle between the two lines
            if half > 0.25:                                 # the standard's miter limit of 4
                mx, my = (a[0] + b[0]) / 2 - p[0], (a[1] + b[1]) / 2 - p[1]
                n = math.hypot(mx, my)
                tri = [p, a, (p[0] + mx / n * h / half, p[1] + my / n * h / half), b]
            pieces.append(tri)
        if not closed and cap == "round":
            disc(clean[0])
            disc(clean[-1])
        elif cap not in ("round", "butt"):
            raise SvgError("stroke-linecap " + cap)
    return pieces


# ---------------------------------------------------------------- noise (the SVG standard's feTurbulence)
class Noise:
    def __init__(self, seed):
        def rand(s):
            r = 16807 * (s % 127773) - 2836 * (s // 127773)
            return r if r > 0 else r + 2147483647
        size = 256
        seed = seed if seed > 0 else -(seed % 2147483646) + 1
        lattice, grad = list(range(size)), np.zeros((4, size, 2))
        for k in range(4):
            for i in range(size):
                for j in range(2):
                    seed = rand(seed)
                    grad[k, i, j] = ((seed % (2 * size)) - size) / size
                grad[k, i] /= math.hypot(*grad[k, i])
        for i in range(size - 1, 0, -1):
            seed = rand(seed)
            j = seed % size
            lattice[i], lattice[j] = lattice[j], lattice[i]
        self.lattice = np.array(lattice * 2 + lattice[:2])
        self.grad = np.concatenate([grad, grad, grad[:, :2]], axis=1)

    def at(self, channel, x, y):
        x, y = x + 4096.0, y + 4096.0
        ix, iy = np.floor(x).astype(int), np.floor(y).astype(int)
        rx, ry = x - ix, y - iy
        bx, by = ix & 255, iy & 255
        lat, g = self.lattice, self.grad[channel]
        i, j = lat[bx], lat[(bx + 1) & 255]
        dot = lambda index, u, v: g[index, 0] * u + g[index, 1] * v
        sx, sy = rx * rx * (3 - 2 * rx), ry * ry * (3 - 2 * ry)
        by1 = (by + 1) & 255
        a = dot(lat[i + by], rx, ry) * (1 - sx) + dot(lat[j + by], rx - 1, ry) * sx
        b = dot(lat[i + by1], rx, ry - 1) * (1 - sx) + dot(lat[j + by1], rx - 1, ry - 1) * sx
        return a * (1 - sy) + b * sy

    def fractal(self, channel, x, y, frequency, octaves):
        total = 0
        for k in range(octaves):
            total = total + self.at(channel, x * frequency * 2 ** k, y * frequency * 2 ** k) / 2 ** k
        return np.clip((total + 1) / 2, 0, 1)


def blur(layer, sigma):
    r = int(math.ceil(sigma * 3))
    kernel = np.exp(-0.5 * (np.arange(-r, r + 1) / sigma) ** 2)
    kernel /= kernel.sum()
    for axis in (0, 1):
        pad = [(r, r) if a == axis else (0, 0) for a in range(3)]
        wide = np.pad(layer, pad)
        n = layer.shape[axis]
        layer = sum(w * np.take(wide, range(i, i + n), axis=axis) for i, w in enumerate(kernel))
    return layer


# ---------------------------------------------------------------- drawing
def colour(text):
    if not re.fullmatch(r"#[0-9A-Fa-f]{3}(?:[0-9A-Fa-f]{3})?", text or ""):
        raise SvgError("colour %s" % text)
    h = text[1:]
    if len(h) == 3:
        h = "".join(c * 2 for c in h)
    return np.array([int(h[i:i + 2], 16) / 255 for i in (0, 2, 4)])


def moment(el):
    """An animation's values at MOMENT seconds."""
    steps = [numbers(v) for v in el.get("values").split(";")]
    at = (MOMENT / float(el.get("dur").rstrip("s"))) % 1 * (len(steps) - 1)
    k = int(at)
    return [a + (b - a) * (at - k) for a, b in zip(steps[k], steps[k + 1])]


def over(under, top):
    return top + under * (1 - top[..., 3:4])


class Drawing:
    def __init__(self, svg, font_file=None):
        self.root = ET.fromstring("<all>%s</all>" % svg.replace(' xmlns="http://www.w3.org/2000/svg"', ""))
        self.ids = {el.get("id"): el for el in self.root.iter() if el.get("id")}
        self.font_file, self.fonts, self.noises = font_file, {}, {}

    def ref(self, text):
        m = re.fullmatch(r"(?:url\()?#([^)]+)\)?", text or "")
        if not m or m.group(1) not in self.ids:
            raise SvgError("reference %s" % text)
        return self.ids[m.group(1)]

    def draw(self, symbols, box, pad=48):
        """The symbols on top of each other, cut to box = (x, y, width, height), as a clear RGBA picture."""
        x, y, w, h = box
        self.w, self.h = w + 2 * pad, h + 2 * pad
        self.px, self.py = np.meshgrid(np.arange(self.w) + 0.5, np.arange(self.h) + 0.5)
        canvas, m = np.zeros((self.h, self.w, 4)), (1, 0, 0, 1, pad - x, pad - y)
        for name in symbols:
            for el in self.ref("#" + name):
                canvas, _ = self.element(el, m, {}, canvas)
        canvas = canvas[pad:pad + h, pad:pad + w]
        alpha = canvas[..., 3:4]
        rgb = np.where(alpha > 0, canvas[..., :3] / np.maximum(alpha, 1e-9), 0)
        return Image.fromarray(np.uint8(np.clip(np.concatenate([rgb, alpha], axis=2), 0, 1) * 255 + 0.5), "RGBA")

    # an element onto the canvas; returns the canvas and the shape's box in pixels (without strokes)
    def element(self, el, m, style, canvas):
        if el.tag in SKIPPED:
            return canvas, None
        style = dict(style, **{k: el.get(k) for k in INHERITED if el.get(k) is not None})
        m = mul(m, transform(el.get("transform")))
        opacity = float(el.get("opacity", 1))
        for a in el:
            if a.tag == "animate" and a.get("attributeName") == "opacity":
                opacity = moment(a)[0]
            elif a.tag == "animateTransform" and a.get("type") == "scale":
                m = mul(m, (moment(a)[0], 0, 0, moment(a)[1], 0, 0))
            elif a.tag.startswith("animate"):
                raise SvgError("animated " + str(a.get("attributeName")))
        own = opacity < 1 or el.get("filter") or el.get("clip-path")
        layer = np.zeros_like(canvas) if own else canvas
        if el.tag == "g":
            box = None
            for child in el:
                layer, b = self.element(child, m, style, layer)
                if b is not None:
                    box = b if box is None else (min(box[0], b[0]), min(box[1], b[1]), max(box[2], b[2]), max(box[3], b[3]))
        elif el.tag in SHAPES:
            layer, box = self.shape(shape_lines(el), m, style, layer)
        elif el.tag == "text":
            layer, box = self.text(el, m, style, layer), None
        else:
            raise SvgError("element " + el.tag)
        if not own:
            return layer, box
        if el.get("filter"):
            layer = self.filter(self.ref(el.get("filter")), layer, box, m)
        if el.get("clip-path"):
            mask = np.zeros(canvas.shape[:2])
            for child in self.ref(el.get("clip-path")):
                mask = np.maximum(mask, self.coverage([p for p, _ in shape_lines(child)], m))
            layer = layer * mask[..., None]
        return over(canvas, layer * opacity), box

    def coverage(self, polygons, m):
        """How much of each pixel the polygons' union covers, 0..1."""
        out = np.zeros((self.h, self.w))
        sets = [apply(m, p) for p in polygons]
        if not sets:
            return out
        every = np.concatenate(sets)
        x0, y0 = np.maximum(np.floor(every.min(axis=0)).astype(int) - 1, 0)
        x1, y1 = np.minimum(np.ceil(every.max(axis=0)).astype(int) + 1, (self.w, self.h))
        if x1 <= x0 or y1 <= y0:
            return out
        img = Image.new("L", ((x1 - x0) * SS, (y1 - y0) * SS))
        d = ImageDraw.Draw(img)
        for pts in sets:
            if len(pts) > 2:
                d.polygon([((x - x0) * SS, (y - y0) * SS) for x, y in pts], fill=255)
        out[y0:y1, x0:x1] = np.asarray(img.reduce(SS), dtype=float) / 255
        return out

    def shape(self, lines, m, style, canvas):
        every = np.array([p for pts, _ in lines for p in pts])
        user = (*every.min(axis=0), *every.max(axis=0))
        at = apply(m, every)
        fill = style.get("fill", "#000")
        if fill != "none":
            canvas = over(canvas, self.paint(fill, user, m) * self.coverage([p for p, _ in lines], m)[..., None])
        if style.get("stroke", "none") != "none":
            width = float(style.get("stroke-width", 1))
            if style.get("stroke-dasharray"):
                lines = dashed(lines, numbers(style["stroke-dasharray"]))
            pieces = stroke_pieces(lines, width, style.get("stroke-linecap", "butt"), style.get("stroke-linejoin", "miter"))
            ink = self.paint(style["stroke"], user, m) * float(style.get("stroke-opacity", 1))
            canvas = over(canvas, ink * self.coverage(pieces, m)[..., None])
        return canvas, (*at.min(axis=0), *at.max(axis=0))

    def paint(self, text, box, m):
        """The colour of every pixel, premultiplied: one colour, a gradient over the shape's box, or a pattern."""
        if not text.startswith("url("):
            return np.append(colour(text), 1.0) * np.ones((self.h, self.w, 4))
        el = self.ref(text)
        inv = invert(m)
        x = inv[0] * self.px + inv[2] * self.py + inv[4]
        y = inv[1] * self.px + inv[3] * self.py + inv[5]
        if el.tag == "pattern":
            tile = self.tile(el)
            return tile[np.floor(y).astype(int) % tile.shape[0], np.floor(x).astype(int) % tile.shape[1]]
        get = lambda name, default: float(el.get(name, default))
        u = (x - box[0]) / max(box[2] - box[0], 1e-9)
        v = (y - box[1]) / max(box[3] - box[1], 1e-9)
        if el.tag == "linearGradient":
            x1, y1 = get("x1", 0), get("y1", 0)
            dx, dy = get("x2", 1) - x1, get("y2", 0) - y1
            t = ((u - x1) * dx + (v - y1) * dy) / (dx * dx + dy * dy)
        elif el.tag == "radialGradient":
            t = np.hypot(u - get("cx", 0.5), v - get("cy", 0.5)) / get("r", 0.5)
        else:
            raise SvgError("paint " + el.tag)
        stops = [(float(s.get("offset")), np.append(colour(s.get("stop-color")), float(s.get("stop-opacity", 1)))) for s in el]
        at = [s[0] for s in stops]
        rgba = np.stack([np.interp(t, at, [s[1][k] for s in stops]) for k in range(4)], axis=2)
        rgba[..., :3] *= rgba[..., 3:4]
        return rgba

    def tile(self, el):
        w, h = int(el.get("width")), int(el.get("height"))
        sub = Drawing.__new__(Drawing)
        sub.root, sub.ids, sub.font_file, sub.fonts, sub.noises = self.root, self.ids, None, {}, {}
        sub.w, sub.h = w, h
        sub.px, sub.py = np.meshgrid(np.arange(w) + 0.5, np.arange(h) + 0.5)
        canvas = np.zeros((h, w, 4))
        for child in el:
            canvas, _ = sub.element(child, IDENTITY, {}, canvas)
        return canvas

    # ---- text
    def font(self, size):
        if size not in self.fonts:
            self.fonts[size] = (ImageFont.truetype(str(self.font_file), size, layout_engine=ImageFont.Layout.BASIC)
                                if self.font_file else ImageFont.load_default(size))
        return self.fonts[size]

    def metrics(self):
        """The letters' box above and below the line for 1000 units, as a browser takes it on Windows (OS/2 usWin*)."""
        if self.font_file:
            data = Path(self.font_file).read_bytes()
            tables = {data[i:i + 4]: int.from_bytes(data[i + 8:i + 12], "big")
                      for i in range(12, 12 + 16 * int.from_bytes(data[4:6], "big"), 16)}
            if b"OS/2" in tables and b"head" in tables:
                word = lambda at: int.from_bytes(data[at:at + 2], "big")
                unit = 1000 / word(tables[b"head"] + 18)
                return word(tables[b"OS/2"] + 74) * unit, word(tables[b"OS/2"] + 76) * unit
        return self.font(1000).getmetrics()

    def glyphs(self, text, size, spacing):
        """[(letter, where it starts)] and the whole width, in SVG units."""
        font, x, out = self.font(1000), 0.0, []
        for i, c in enumerate(text):
            out.append((c, x))
            pair = text[i:i + 2]
            step = font.getlength(pair) - font.getlength(pair[1]) if len(pair) == 2 else font.getlength(c)
            x += step * size / 1000 + spacing
        return out, x

    def text(self, el, m, style, canvas):
        size, spacing = float(style.get("font-size", 16)), float(style.get("letter-spacing", 0))
        anchor, x, y, on = style.get("text-anchor", "start"), float(el.get("x", 0)), float(el.get("y", 0)), None
        words = el.text or ""
        inner = [c for c in el if c.tag not in SKIPPED]
        if inner:
            on = inner[0]
            if on.tag != "textPath" or len(inner) > 1:
                raise SvgError("text with " + on.tag)
            words, anchor = on.text, on.get("text-anchor", anchor)
        letters, width = self.glyphs(words, size, spacing)
        back = {"start": 0, "middle": width / 2, "end": width}[anchor]
        places = []
        if on is None:
            places = [(c, mul(m, (1, 0, 0, 1, x - back + at, y))) for c, at in letters]
        else:
            pts = path_lines(self.ref(on.get("href")).get("d"))[0][0]
            far = [0.0]
            for a, b in zip(pts, pts[1:]):
                far.append(far[-1] + math.dist(a, b))
            offset = on.get("startOffset", "0")
            begin = (float(offset[:-1]) / 100 * far[-1] if offset.endswith("%") else float(offset)) - back
            for c, at in letters:
                half = self.font(1000).getlength(c) * size / 2000
                s = begin + at + half
                k = min(max(int(np.searchsorted(far, s)), 1), len(pts) - 1)
                a, b = pts[k - 1], pts[k]
                t = (s - far[k - 1]) / (far[k] - far[k - 1])
                n = math.dist(a, b)
                ux, uy = (b[0] - a[0]) / n, (b[1] - a[1]) / n
                px, py = a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t
                places.append((c, mul(m, mul((ux, uy, -uy, ux, px, py), (1, 0, 0, 1, -half, 0)))))
        ascent, descent = self.metrics()
        box = (x - back, y - ascent * size / 1000, x - back + width, y + descent * size / 1000)
        for what, wide in (("fill", 0.0), ("stroke", float(style.get("stroke-width", 1)))):
            ink = style.get(what, "#000" if what == "fill" else "none")
            if ink == "none":
                continue
            mask = np.zeros((self.h, self.w))
            for c, at in places:
                mask = np.maximum(mask, self.glyph(c, size, wide, at))
            canvas = over(canvas, self.paint(ink, box, m) * mask[..., None])
        return canvas

    def glyph(self, letter, size, wide, m):
        """One letter's coverage: drawn large, then put in place with its turn. `wide`: its outline's stroke instead."""
        big = max(4, min(16, int(480 / size)))
        font, room = self.font(int(round(size * big))), int(size * big)
        img = Image.new("L", (room * 3, room * 3))
        d, at = ImageDraw.Draw(img), (room, room * 2)
        half = int(round(wide / 2 * big))
        d.text(at, letter, fill=255, font=font, anchor="ls", stroke_width=half)
        if half:        # the stroke lies on the letter's edge: half outside, half inside
            inner = Image.new("L", img.size)
            ImageDraw.Draw(inner).text(at, letter, fill=255, font=font, anchor="ls")
            for _ in range(half):
                inner = inner.filter(ImageFilter.MinFilter(3))
            img = ImageChops.subtract(img, inner)
        inv = invert(mul(m, (1 / big, 0, 0, 1 / big, -at[0] / big, -at[1] / big)))
        k = 1 / SS
        data = (inv[0] * k, inv[2] * k, inv[4], inv[1] * k, inv[3] * k, inv[5])
        placed = img.transform((self.w * SS, self.h * SS), Image.Transform.AFFINE, data, Image.Resampling.BILINEAR)
        return np.asarray(placed.reduce(SS), dtype=float) / 255

    # ---- filters
    def filter(self, el, layer, box, m):
        if box is None:
            raise SvgError("a filter on text")
        share = lambda name, default: float(el.get(name, default).rstrip("%")) / 100
        w, h = box[2] - box[0], box[3] - box[1]
        x0, y0 = box[0] + share("x", "-10%") * w, box[1] + share("y", "-10%") * h
        x1, y1 = x0 + share("width", "120%") * w, y0 + share("height", "120%") * h
        inside = ((self.px > x0) & (self.px < x1) & (self.py > y0) & (self.py < y1))[..., None]
        source, result = layer * inside, layer * inside
        user = invert(m)
        ux, uy = user[0] * self.px + user[2] * self.py + user[4], user[1] * self.px + user[3] * self.py + user[5]
        for step in el:
            get = lambda name, default=0.0: float(step.get(name, default))
            if step.tag == "feGaussianBlur":
                result = blur(result, get("stdDeviation"))
            elif step.tag == "feDropShadow":
                shade = blur(result[..., 3:4], get("stdDeviation"))
                shade = np.roll(shade, (int(get("dy")), int(get("dx"))), axis=(0, 1)) * get("flood-opacity", 1)
                rgb = colour(step.get("flood-color")) * np.ones(result.shape[:2] + (3,))
                result = over(np.concatenate([rgb * shade, shade], axis=2), result)
            elif step.tag == "feTurbulence":
                if step.get("type") != "fractalNoise":
                    raise SvgError("turbulence " + str(step.get("type")))
                noise = self.noises.setdefault(int(get("seed")), Noise(int(get("seed"))))
                # only the noise's alpha is used (the displacement's default channel, the colour matrix's last row)
                alpha = noise.fractal(3, ux + NOISE_SHIFT, uy + NOISE_SHIFT, get("baseFrequency"), int(get("numOctaves")))
                result = np.concatenate([np.zeros(alpha.shape + (3,)), alpha[..., None]], axis=2)
            elif step.tag == "feColorMatrix":
                v = numbers(step.get("values"))
                if any(v[:15]) or any(v[15:18]):
                    raise SvgError("a colour matrix that is not black")
                alpha = np.clip(result[..., 3:4] * v[18] + v[19], 0, 1)
                result = np.concatenate([np.zeros(alpha.shape[:2] + (3,)), alpha], axis=2)
            elif step.tag == "feComposite" and step.get("operator") == "in" and step.get("in2") == "SourceGraphic":
                result = result * source[..., 3:4]
            elif step.tag == "feDisplacementMap" and step.get("in") == "SourceGraphic" and not step.get("xChannelSelector"):
                move = get("scale") * (result[..., 3] - 0.5)
                sx, sy = np.floor(self.px + move).astype(int), np.floor(self.py + move).astype(int)
                ok = (sx >= 0) & (sx < self.w) & (sy >= 0) & (sy < self.h)
                result = source[np.clip(sy, 0, self.h - 1), np.clip(sx, 0, self.w - 1)] * ok[..., None]
            else:
                raise SvgError("filter step " + step.tag)
            result = result * inside
        return result
