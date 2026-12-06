#!/usr/bin/env python3
"""mkmesh.py - The logo's geometry (src/splash.c, ports/config/scene.c) from the branding's SVG master.

    mkmesh.py LOCKUP.svg OUT.h [--check PNG]

From the repository's root, after a change of the artwork:

    python3 driver/tools/mkmesh.py assets/branding/pinedra-horizontal-dark.svg \
        driver/src/splash_mesh.h --check assets/branding/png/pinedra-horizontal-dark.png

Reads the horizontal lockup (assets/branding/pinedra-horizontal-dark.svg: the mark, yellow lines
without fills, and the outlined lettering) and writes a C header with every shape as triangles, in
the lockup's units with y up and the origin at the lockup's centre. The mark's lines are stroked
as the SVG says (their width, miter joins within the miter limit, butt caps) and joined into one
outline, so that no pixel is covered twice (a fade or a glow over them shows no seams); the header
also has the lines' centres, from which the animation builds the mark in 3D. For each letter its
box. Only what the SVG uses is read: path commands M L H V Q Z (absolute), translate and scale.
Fills are even-odd (the glyphs' outlines do not overlap, so their nonzero fill is the same).

--check PNG rasterises the triangles at the lockup's size and compares their coverage with the
export's alpha (assets/branding/png/pinedra-horizontal-dark.png): a triangulation or a transform
gone wrong shows as thousands of pixels, the edges' antialiasing as a few hundred.
"""

import math
import re
import sys
import xml.etree.ElementTree as ET

NS = "{http://www.w3.org/2000/svg}"


def parse_transform(s):
    """translate/scale only: returns (a, d, e, f) of x' = a x + e, y' = d y + f."""
    a, d, e, f = 1.0, 1.0, 0.0, 0.0
    for name, args in re.findall(r"(\w+)\(([^)]*)\)", s or ""):
        v = [float(x) for x in re.split(r"[ ,]+", args.strip())]
        if name == "translate":
            tx, ty = v[0], (v[1] if len(v) > 1 else 0.0)
            e, f = e + a * tx, f + d * ty
        elif name == "scale":
            sx, sy = v[0], (v[1] if len(v) > 1 else v[0])
            a, d = a * sx, d * sy
        else:
            raise ValueError("transform " + name)
    return a, d, e, f


def compose(outer, inner):
    a1, d1, e1, f1 = outer
    a2, d2, e2, f2 = inner
    return a1 * a2, d1 * d2, a1 * e2 + e1, d1 * f2 + f1


def path_contours(d, tol=0.35, scale=1.0, closed=None):
    """Contours of a path, quadratic curves flattened to about tol units after scaling; closed,
    if given, gets for each contour whether a Z ended it."""
    toks = re.findall(r"[MLHVQZ]|-?\d*\.?\d+(?:[eE][-+]?\d+)?", d)
    i, cur, start, cmd = 0, (0.0, 0.0), (0.0, 0.0), None
    contours, pts = [], []

    def num():
        nonlocal i
        v = float(toks[i])
        i += 1
        return v

    while i < len(toks):
        if re.fullmatch(r"[A-Za-z]", toks[i]):
            cmd = toks[i]
            i += 1
            if cmd == "Z":
                if pts:
                    contours.append(pts)
                    if closed is not None:
                        closed.append(True)
                pts, cur = [], start
                continue
        if cmd == "M":
            if pts:
                contours.append(pts)
                if closed is not None:
                    closed.append(False)
            cur = start = (num(), num())
            pts = [cur]
            cmd = "L"
        elif cmd == "L":
            cur = (num(), num())
            pts.append(cur)
        elif cmd == "H":
            cur = (num(), cur[1])
            pts.append(cur)
        elif cmd == "V":
            cur = (cur[0], num())
            pts.append(cur)
        elif cmd == "Q":
            c, p = (num(), num()), (num(), num())
            length = (math.dist(cur, c) + math.dist(c, p)) * abs(scale)
            n = max(2, min(24, int(math.ceil(math.sqrt(length / tol) / 1.5))))
            for k in range(1, n + 1):
                t = k / n
                u = 1 - t
                pts.append((u * u * cur[0] + 2 * u * t * c[0] + t * t * p[0],
                            u * u * cur[1] + 2 * u * t * c[1] + t * t * p[1]))
            cur = p
        else:
            raise ValueError("path command " + str(cmd))
    if pts:
        contours.append(pts)
        if closed is not None:
            closed.append(False)
    return contours


def area2(p):
    return sum(p[i][0] * p[(i + 1) % len(p)][1] - p[(i + 1) % len(p)][0] * p[i][1] for i in range(len(p)))


def clean(p):
    """Drops repeated points and points on a straight line between their neighbours."""
    q = []
    for v in p:
        if not q or math.dist(q[-1], v) > 1e-6:
            q.append(v)
    if len(q) > 1 and math.dist(q[0], q[-1]) < 1e-6:
        q.pop()
    changed = True
    while changed and len(q) > 3:
        changed = False
        for k in range(len(q)):
            a, b, c = q[k - 1], q[k], q[(k + 1) % len(q)]
            if abs((b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])) < 1e-9:
                del q[k]
                changed = True
                break
    return q


def inside(pt, poly):
    x, y = pt
    c = False
    for k in range(len(poly)):
        (x1, y1), (x2, y2) = poly[k - 1], poly[k]
        if (y1 > y) != (y2 > y) and x < x1 + (y - y1) * (x2 - x1) / (y2 - y1):
            c = not c
    return c


def cross(o, a, b):
    return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0])


def in_tri(p, a, b, c):
    return cross(a, b, p) >= -1e-12 and cross(b, c, p) >= -1e-12 and cross(c, a, p) >= -1e-12


def crosses(a, b, c, d):
    """Whether the segments a-b and c-d cross or touch, other than at a shared end."""
    if a in (c, d) or b in (c, d):
        return False
    d1, d2 = cross(c, d, a), cross(c, d, b)
    d3, d4 = cross(a, b, c), cross(a, b, d)
    if ((d1 > 1e-12 and d2 < -1e-12) or (d1 < -1e-12 and d2 > 1e-12)) and \
            ((d3 > 1e-12 and d4 < -1e-12) or (d3 < -1e-12 and d4 > 1e-12)):
        return True

    def on(p, q, r):
        return abs(cross(p, q, r)) <= 1e-12 and min(p[0], q[0]) - 1e-12 <= r[0] <= max(p[0], q[0]) + 1e-12 \
            and min(p[1], q[1]) - 1e-12 <= r[1] <= max(p[1], q[1]) + 1e-12
    return on(c, d, a) or on(c, d, b) or on(a, b, c) or on(a, b, d)


def bridge(poly, hole, rest, filled):
    """Splices a hole (clockwise) into a counter-clockwise polygon: from the hole's rightmost
    vertex to the nearest vertex of the polygon that sees it, a bridge that crosses no edge (the
    polygon's, the hole's, the holes still to come: rest) and runs through the filled area."""
    m = max(range(len(hole)), key=lambda k: (hole[k][0], -hole[k][1]))
    M = hole[m]
    edges = [(c[i], c[(i + 1) % len(c)]) for c in [poly, hole] + rest for i in range(len(c))]
    for k in sorted(range(len(poly)), key=lambda k: math.dist(poly[k], M)):
        V = poly[k]
        if V == M or any(crosses(M, V, e0, e1) for e0, e1 in edges):
            continue
        if not filled(((M[0] + V[0]) / 2, (M[1] + V[1]) / 2)):
            continue
        ring = hole[m:] + hole[:m]
        return poly[:k + 1] + ring + [M, V] + poly[k + 1:]
    raise ValueError("no bridge")


def earclip(poly):
    idx = list(range(len(poly)))
    tris = []
    guard = 0
    while len(idx) > 3 and guard < 100000:
        guard += 1
        n = len(idx)
        found = False
        for k in range(n):
            ia, ib, ic = idx[k - 1], idx[k], idx[(k + 1) % n]
            a, b, c = poly[ia], poly[ib], poly[ic]
            if cross(a, b, c) <= 1e-12:
                continue
            ok = True
            for j in idx:
                if j in (ia, ib, ic):
                    continue
                p = poly[j]
                if p == a or p == b or p == c:
                    continue
                if in_tri(p, a, b, c):
                    ok = False
                    break
            if ok:
                tris.append((a, b, c))
                del idx[k]
                found = True
                break
        if not found:   # degenerate rest: drop the flattest corner
            k = min(range(n), key=lambda k: abs(cross(poly[idx[k - 1]], poly[idx[k]], poly[idx[(k + 1) % n]])))
            del idx[k]
    if len(idx) == 3 and cross(poly[idx[0]], poly[idx[1]], poly[idx[2]]) > 0:
        tris.append(tuple(poly[j] for j in idx))
    return tris


def triangulate(contours):
    """Even-odd fill of the contours (y up): triangles counter-clockwise, and the contours
    themselves oriented (outer counter-clockwise, holes clockwise) for the extrusion."""
    cs = [clean(c) for c in contours]
    cs = [c for c in cs if len(c) >= 3]
    depth = [sum(1 for j, o in enumerate(cs) if j != i and inside(c[0], o)) for i, c in enumerate(cs)]
    oriented = []
    for c, dp in zip(cs, depth):
        ccw = area2(c) > 0
        if (dp % 2 == 0) != ccw:
            c = c[::-1]
        oriented.append(c)
    tris = []
    for i, c in enumerate(oriented):
        if depth[i] % 2:
            continue
        holes = [oriented[j] for j in range(len(cs))
                 if depth[j] == depth[i] + 1 and inside(cs[j][0], cs[i])]
        holes.sort(key=lambda h: -max(p[0] for p in h))

        def filled(q, c=c, holes=holes):
            return inside(q, c) and not any(inside(q, h) for h in holes)
        poly = list(c)
        for k, h in enumerate(holes):
            poly = bridge(poly, h, holes[k + 1:], filled)
        tris += earclip(poly)
    return tris, oriented


# ---- strokes ---------------------------------------------------------------------------------

def offset_closed(p, h, limit):
    """A closed contour moved h to its left (y up: outward for a clockwise one), miter joins
    within the miter limit (the miter's length over the line's width), bevels beyond."""
    out = []
    n = len(p)
    for i in range(n):
        a, b, c = p[i - 1], p[i], p[(i + 1) % n]
        d1 = (b[0] - a[0], b[1] - a[1])
        d2 = (c[0] - b[0], c[1] - b[1])
        l1, l2 = math.hypot(*d1), math.hypot(*d2)
        n1 = (-d1[1] / l1, d1[0] / l1)
        n2 = (-d2[1] / l2, d2[0] / l2)
        k = 1 + n1[0] * n2[0] + n1[1] * n2[1]
        if k > 1e-9 and math.sqrt(2 / k) <= limit:
            out.append((b[0] + h * (n1[0] + n2[0]) / k, b[1] + h * (n1[1] + n2[1]) / k))
        else:
            out.append((b[0] + h * n1[0], b[1] + h * n1[1]))
            out.append((b[0] + h * n2[0], b[1] + h * n2[1]))
    return out


def stroke_regions(contours, closed, h, limit):
    """Each stroked contour as a region (contours filled even-odd): a closed one the band between
    its two offsets, an open one (a line) a band per segment with butt caps."""
    regions = []
    for c, cl in zip(contours, closed):
        c = clean(c) if cl else c
        if cl:
            regions.append([offset_closed(c, h, limit), offset_closed(c, -h, limit)])
        else:
            for a, b in zip(c, c[1:]):
                L = math.dist(a, b)
                nx, ny = -(b[1] - a[1]) / L * h, (b[0] - a[0]) / L * h
                regions.append([[(a[0] - nx, a[1] - ny), (b[0] - nx, b[1] - ny),
                                 (b[0] + nx, b[1] + ny), (a[0] + nx, a[1] + ny)]])
    return regions


def union_outline(regions):
    """The union's outline: every region's edges split where they cross or overlap, the pieces
    kept that have the union on one side only, joined into contours with the union on the left
    (y up: outer ones counter-clockwise)."""
    pts = []

    def pt(q):
        for p in pts:
            if abs(p[0] - q[0]) < 1e-6 and abs(p[1] - q[1]) < 1e-6:
                return p
        pts.append(q)
        return q

    edges = [(pt(c[i]), pt(c[(i + 1) % len(c)])) for r in regions for c in r for i in range(len(c))]
    cuts = [[0.0, 1.0] for _ in edges]
    for i, (p, p2) in enumerate(edges):
        r = (p2[0] - p[0], p2[1] - p[1])
        rr = r[0] * r[0] + r[1] * r[1]
        for j, (q, q2) in enumerate(edges):
            if j == i:
                continue
            sv = (q2[0] - q[0], q2[1] - q[1])
            d = r[0] * sv[1] - r[1] * sv[0]
            qp = (q[0] - p[0], q[1] - p[1])
            if abs(d) < 1e-9 * math.sqrt(rr * (sv[0] ** 2 + sv[1] ** 2)):
                if abs(qp[0] * r[1] - qp[1] * r[0]) < 1e-6 * math.sqrt(rr):     # collinear
                    for e in (q, q2):
                        t = ((e[0] - p[0]) * r[0] + (e[1] - p[1]) * r[1]) / rr
                        if 1e-9 < t < 1 - 1e-9:
                            cuts[i].append(t)
                continue
            t = (qp[0] * sv[1] - qp[1] * sv[0]) / d
            u = (qp[0] * r[1] - qp[1] * r[0]) / d
            if -1e-9 <= t <= 1 + 1e-9 and -1e-9 <= u <= 1 + 1e-9 and 1e-9 < t < 1 - 1e-9:
                cuts[i].append(t)

    def in_union(q):
        return any(sum(inside(q, c) for c in r) % 2 for r in regions)

    pieces = set()
    kept = []
    for (p, p2), ts in zip(edges, cuts):
        ts = sorted(ts)
        for t0, t1 in zip(ts, ts[1:]):
            if t1 - t0 < 1e-9:
                continue
            a = pt((p[0] + (p2[0] - p[0]) * t0, p[1] + (p2[1] - p[1]) * t0))
            b = pt((p[0] + (p2[0] - p[0]) * t1, p[1] + (p2[1] - p[1]) * t1))
            if a is b or (a, b) in pieces or (b, a) in pieces:
                continue
            pieces.add((a, b))
            m = ((a[0] + b[0]) / 2, (a[1] + b[1]) / 2)
            L = math.dist(a, b)
            nl = (-(b[1] - a[1]) / L * 1e-3, (b[0] - a[0]) / L * 1e-3)
            left = in_union((m[0] + nl[0], m[1] + nl[1]))
            right = in_union((m[0] - nl[0], m[1] - nl[1]))
            if left != right:
                kept.append((a, b) if left else (b, a))

    out = {}
    for a, b in kept:
        out.setdefault(a, []).append(b)
    loops = []
    while out:
        start = next(iter(out))
        loop, cur, prev = [start], start, None
        while True:
            nxt = out[cur]
            if len(nxt) > 1 and prev is not None:
                # a pinch: the sharpest right turn keeps the union on the left
                ang = math.atan2(cur[1] - prev[1], cur[0] - prev[0])
                nxt.sort(key=lambda q: (math.atan2(q[1] - cur[1], q[0] - cur[0]) - ang + math.pi) % (2 * math.pi))
            n = nxt.pop(0)
            if not nxt:
                del out[cur]
            if n is start:
                break
            loop.append(n)
            prev, cur = cur, n
        loops.append(loop)
    return loops


# ---- the SVG ---------------------------------------------------------------------------------

def shapes(svg_path):
    """Every path: its fill, its stroke (colour, width, miter limit, all in lockup units), its
    contours in lockup units (y up, origin at the centre) and whether each is closed."""
    root = ET.parse(svg_path).getroot()
    vb = [float(v) for v in root.get("viewBox").split()]
    out = []

    def walk(el, tf, fill):
        tf = compose(tf, parse_transform(el.get("transform")))
        fill = el.get("fill", fill)
        if el.tag == NS + "path":
            a, d, e, f = tf
            closed = []
            cs = path_contours(el.get("d"), scale=a, closed=closed)
            cs = [[(a * x + e - vb[2] / 2, -(d * y + f) + vb[3] / 2) for x, y in c] for c in cs]
            stroke = el.get("stroke")
            if stroke and stroke != "none":
                if abs(abs(a) - abs(d)) > 1e-9 or el.get("stroke-linejoin", "miter") != "miter" \
                        or el.get("stroke-linecap", "butt") != "butt":
                    raise ValueError("strokes: uniform scale, miter joins and butt caps only")
                stroke = (stroke, float(el.get("stroke-width", "1")) * abs(a),
                          float(el.get("stroke-miterlimit", "4")))
            else:
                stroke = None
            out.append((fill if fill != "none" else None, stroke, cs, closed))
        for ch in el:
            walk(ch, tf, fill)

    walk(root, (1.0, 1.0, 0.0, 0.0), None)
    return vb, out


def check(png, vb, tris):
    from PIL import Image, ImageDraw
    ref = Image.open(png).getchannel("A").point(lambda v: 255 if v >= 128 else 0)
    # the coverage at four times the size, averaged down: the export's antialiasing, without
    # the half pixel a polygon's fill adds around it
    S = 4
    img = Image.new("L", (int(vb[2]) * S, int(vb[3]) * S), 0)
    dr = ImageDraw.Draw(img)
    for t in tris:
        dr.polygon([((x + vb[2] / 2) * S, (vb[3] / 2 - y) * S) for x, y in t], fill=255)
    img = img.resize((int(vb[2]), int(vb[3])), Image.BOX).point(lambda v: 255 if v >= 128 else 0)
    diff = sum(1 for a, b in zip(img.get_flattened_data(), ref.get_flattened_data()) if a != b)
    cov = sum(1 for b in ref.get_flattened_data() if b)
    print(f"check: {diff} of {cov} covered pixels differ from {png}")
    return diff


def fmt(v):
    return f"{v:.3f}f"


def main():
    svg, out_h = sys.argv[1], sys.argv[2]
    png = sys.argv[sys.argv.index("--check") + 1] if "--check" in sys.argv else None
    vb, sh = shapes(svg)
    # the SVG's order: the mark's lines (its outline and opening, then its inner edges), the seven
    # letters of "Pinedra", the three of "GPU"
    strokes = [x for x in sh if x[1]]
    fills = [x for x in sh if not x[1]]
    if len(strokes) != 2 or len(fills) != 10 or sh[:2] != strokes:
        raise SystemExit(f"expected the mark's two stroked paths and ten letters, got {len(sh)} paths")
    colour, width, limit = strokes[0][1]
    if any(x[1] != strokes[0][1] for x in strokes):
        raise SystemExit("the mark's lines differ in colour, width or miter limit")
    regions = []
    lines = []
    for _, _, cs, closed in strokes:
        regions += stroke_regions(cs, closed, width / 2, limit)
        for c, cl in zip(cs, closed):
            c = clean(c) if cl else c
            n = len(c) if cl else len(c) - 1
            lines += [(c[i], c[(i + 1) % len(c)]) for i in range(n)]
    mark = (colour, union_outline(regions))
    shapes_out = [mark] + [(fill, cs) for fill, _, cs, _ in fills]
    names = ["the mark"] + list("Pinedra") + list("GPU")
    L = []
    all_tris = []
    L.append(f"/* Generated by driver/tools/mkmesh.py from {svg.split('/')[-1]}: do not edit. */")
    L.append("/* Lockup units (the SVG's), y up, origin at the lockup's centre. */")
    L.append(f"#define MESH_LOCKUP_W {vb[2]:.1f}f")
    L.append(f"#define MESH_LOCKUP_H {vb[3]:.1f}f")
    L.append(f"#define MESH_LINE_W {fmt(width)}   /* the mark's lines' width */")
    L.append("typedef struct { const float *tri; int ntri; const float *edge; int nedge;"
             " unsigned rgb; float box[4]; } mesh_shape;")
    entries = []
    for k, (fill, cs) in enumerate(shapes_out):
        tris, oriented = triangulate(cs)
        all_tris += tris
        tv = ",".join(f"{fmt(x)},{fmt(y)}" for t in tris for x, y in t)
        edges = [(c[i], c[(i + 1) % len(c)]) for c in oriented for i in range(len(c))]
        ev = ",".join(f"{fmt(a[0])},{fmt(a[1])},{fmt(b[0])},{fmt(b[1])}" for a, b in edges)
        L.append(f"/* {names[k]}{': its lines stroked and joined, and its outline' if k == 0 else ''} */")
        L.append(f"static const float mesh_tri{k}[] = {{{tv}}};")
        L.append(f"static const float mesh_edge{k}[] = {{{ev}}};")
        xs = [x for c in oriented for x, _ in c]
        ys = [y for c in oriented for _, y in c]
        entries.append(f"    {{mesh_tri{k}, {len(tris)}, mesh_edge{k}, {len(edges)}, 0x{fill[1:].upper()}u,"
                       f" {{{fmt(min(xs))}, {fmt(min(ys))}, {fmt(max(xs))}, {fmt(max(ys))}}}}},")
    L.append(f"static const mesh_shape mesh_shapes[{len(shapes_out)}] = {{")
    L += entries
    L.append("};")
    L.append("/* the mark's lines, centre to centre: x0, y0, x1, y1 */")
    L.append(f"#define MESH_NLINE {len(lines)}")
    L.append("static const float mesh_line[] = {" +
             ",".join(f"{fmt(a[0])},{fmt(a[1])},{fmt(b[0])},{fmt(b[1])}" for a, b in lines) + "};")
    with open(out_h, "w") as f:
        f.write("\n".join(L) + "\n")
    print(f"{out_h}: {len(shapes_out)} shapes, {len(all_tris)} triangles, {len(lines)} lines")
    if png and check(png, vb, all_tris) > 2000:
        raise SystemExit("the triangles do not cover the export")


if __name__ == "__main__":
    main()
