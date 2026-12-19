"""
Visual-novel style bust portraits for the farm game's dialogs (64x72 pixel art, shown 3x).

Each portrait is built from flat shapes (PIL masks without smoothing): back hair, body, neck,
face, eyes, bangs. Then every region gets its own outline colour and simple cel shading.
Used by make_farm_art.py; run this file alone for a preview (tools/portraits_preview.png).
"""
from PIL import Image, ImageDraw

W, H = 64, 72
CX = 32                                 # centre line of the face


def shade(c, f):
    """Darker (f < 1) or lighter (f > 1) version of a colour."""
    if f < 1:
        return tuple(int(v * f) for v in c)
    return tuple(min(255, int(v + (255 - v) * (f - 1))) for v in c)


def mask():
    return Image.new("1", (W, H), 0)


def sym_poly(d, pts, fill=1):
    """Polygon given by its left half (x, y); mirrored about the centre line."""
    left = list(pts)
    right = [(2 * CX - 1 - x, y) for x, y in reversed(pts)]
    d.polygon(left + right, fill=fill)


def eye(d_px, cx, cy, iris, flip, lash=(40, 26, 30), small=False):
    """Big anime eye centred near (cx, cy). d_px: dict (x, y) -> colour. flip: right eye on screen."""
    I_D, I_M = shade(iris, 0.42), iris
    I_L = tuple(min(255, int(v * 1.35) + 30) for v in iris)
    WHT, HL = (250, 248, 246), (255, 255, 255)
    K, k = lash, shade(lash, 1.7)
    rows = [
        "..KKKKKKK.",
        "KKKKKKKKKK",
        ".KDDDDDDK.",
        ".WDHHDDDW.",
        ".WDHHMMDW.",
        ".WDMMMMDW.",
        ".WMMLLHMW.",
        "..WLLLLW..",
        "...kkkk...",
    ] if not small else [
        ".KKKKKKK.",
        "KKKKKKKKK",
        ".WDHDDDW.",
        ".WDHMMDW.",
        ".WMLLLMW.",
        "..kkkkk..",
    ]
    pal = {"K": K, "k": k, "D": I_D, "M": I_M, "L": I_L, "W": WHT, "H": HL}
    h, w = len(rows), len(rows[0])
    for y, row in enumerate(rows):
        for x, ch in enumerate(row):
            if ch == ".":
                continue
            xx = w - 1 - x if flip else x
            d_px[(cx - w // 2 + xx, cy - h // 2 + y)] = pal[ch]


class Portrait:
    def __init__(self):
        self.layers = []        # (mask, base colour, outline colour, name)

    def add(self, m, col, line, name):
        self.layers.append((m, col, line, name))


def render(spec):
    """spec: dict with skin, hair, eyes, clothes, style, ... -> canvas rows (64x72, None = clear)."""
    skin = spec["skin"]
    hair = spec["hair"]
    cloth = spec["cloth"]
    style = spec["style"]
    male = spec.get("male", False)
    old = spec.get("old", False)

    # ---- masks
    back = mask()
    db = ImageDraw.Draw(back)
    if style in ("long", "wavy"):
        sym_poly(db, [(13, 18), (10, 40), (8, 60), (10, 72), (CX, 72)])
        db.ellipse((12, 6, 51, 46), fill=1)
    elif style == "ponytail":
        db.ellipse((12, 6, 51, 46), fill=1)
        db.polygon([(44, 20), (54, 26), (58, 44), (56, 60), (50, 66), (48, 50), (46, 34)], fill=1)
    elif style == "bob":
        db.ellipse((11, 6, 52, 46), fill=1)
        sym_poly(db, [(12, 26), (11, 44), (14, 52), (CX, 52)])
    elif style == "braid":
        db.ellipse((12, 6, 51, 46), fill=1)
        for i, y in enumerate(range(40, 70, 6)):            # braid over the left shoulder
            db.ellipse((13 - i % 2, y, 21 - i % 2, y + 7), fill=1)
    elif style == "bun":
        db.ellipse((12, 7, 51, 44), fill=1)
        db.ellipse((24, 0, 39, 13), fill=1)
    elif style == "short":
        db.ellipse((13, 7, 50, 42), fill=1)
    elif style == "hijab":
        db.ellipse((10, 5, 53, 50), fill=1)
        sym_poly(db, [(14, 34), (8, 56), (6, 72), (CX, 72)])

    body = mask()
    dbo = ImageDraw.Draw(body)
    sym_poly(dbo, [(4, 72), (6, 63), (12, 57), (22, 53), (CX, 53)] if not male else
             [(2, 72), (4, 61), (10, 56), (22, 52), (CX, 52)])

    neck = mask()
    ImageDraw.Draw(neck).rectangle((28, 42, 35, 56), fill=1)

    face = mask()
    df = ImageDraw.Draw(face)
    df.ellipse((17, 14, 46, 44), fill=1)
    if male:
        sym_poly(df, [(17, 30), (18, 40), (23, 47), (28, 50), (CX, 50)])
    else:
        sym_poly(df, [(17, 30), (19, 40), (24, 46), (29, 49), (CX, 50)])

    bangs = mask()
    dg = ImageDraw.Draw(bangs)
    if style == "hijab":
        pass
    elif style == "short" and male:
        dg.ellipse((14, 7, 49, 30), fill=1)
        for x0, tip in ((16, (18, 30)), (22, (24, 26)), (28, (30, 28)), (34, (38, 27)), (40, (44, 29)), (44, (47, 32))):
            dg.polygon([(x0, 14), (x0 + 8, 14), tip], fill=1)
    else:
        dg.ellipse((14, 6, 49, 30), fill=1)
        tips = spec.get("tips", [(15, 40), (19, 34), (24, 31), (29, 33), (33, 29), (38, 33), (43, 31), (47, 36), (48, 42)])
        prev = (14, 18)
        for t in tips:              # zig-zag strands across the forehead
            dg.polygon([prev, (t[0] + 3, 16), t], fill=1)
            dg.polygon([(t[0] - 3, 16), (t[0] + 4, 16), t], fill=1)
            prev = (t[0], 18)
        spec["_tips"] = tips
        if style in ("long", "wavy", "bob", "braid", "ponytail"):     # side locks framing the face
            ll = 52 if style != "bob" else 48
            dg.polygon([(14, 20), (19, 22), (19, 40), (17, ll), (13, 44)], fill=1)
            dg.polygon([(49, 20), (44, 22), (44, 40), (46, ll), (50, 44)], fill=1)

    hijab_front = None
    if style == "hijab":
        hijab_front = mask()
        dh = ImageDraw.Draw(hijab_front)
        dh.ellipse((10, 5, 53, 50), fill=1)
        sym_poly(dh, [(14, 30), (6, 72), (CX, 72)])
        hole = mask()
        dho = ImageDraw.Draw(hole)
        dho.ellipse((19, 17, 44, 46), fill=1)
        sym_poly(dho, [(19, 32), (22, 42), (26, 47), (30, 50), (CX, 50)])
        hijab_front = Image.composite(mask(), hijab_front, hole)

    # ---- compose: region id per pixel
    order = [("back", back), ("body", body), ("neck", neck), ("face", face)]
    if hijab_front is not None:
        order.append(("hijab", hijab_front))
    else:
        order.append(("hair", bangs))
    reg = [[None] * W for _ in range(H)]
    for name, m in order:
        px = m.load()
        for y in range(H):
            for x in range(W):
                if px[x, y]:
                    reg[y][x] = name
    if style == "hijab":
        for y in range(H):
            for x in range(W):
                if reg[y][x] == "back":
                    reg[y][x] = "hijab"

    hair_base = hair
    hijab_col = spec.get("hijab", hair)
    base = {"back": shade(hair_base, 0.78), "hair": hair_base, "face": skin, "neck": shade(skin, 0.86),
            "body": cloth, "hijab": hijab_col}
    line = {"back": shade(hair_base, 0.35), "hair": shade(hair_base, 0.35), "face": shade(skin, 0.45),
            "neck": shade(skin, 0.45), "body": shade(cloth, 0.4), "hijab": shade(hijab_col, 0.45)}

    out = [[base[r] if r else None for r in row] for row in reg]

    def r_at(x, y):
        return reg[y][x] if 0 <= x < W and 0 <= y < H else None

    # ---- cel shading
    for y in range(H):
        for x in range(W):
            r = reg[y][x]
            if r == "face":
                # shadow cast by the bangs / hijab: two rows under them
                if r_at(x, y - 1) in ("hair", "hijab") or r_at(x, y - 2) in ("hair", "hijab"):
                    out[y][x] = shade(skin, 0.88)
                # chin and jaw sides
                if r_at(x - 2, y) not in ("face",) or r_at(x + 2, y) not in ("face",):
                    if y > 36:
                        out[y][x] = shade(skin, 0.9)
            elif r == "neck":
                if r_at(x, y - 1) == "face" or r_at(x, y - 2) == "face" or r_at(x, y - 3) == "face":
                    out[y][x] = shade(skin, 0.74)
            elif r == "hair":
                # angel ring highlight on the crown, darker strands low down
                arc = 12 + int(((x - CX + 0.5) / 13.0) ** 2 * 4)
                ring = 19 <= x <= 44 and y in (arc, arc + 1) and not (27 <= x <= 29 or 37 <= x <= 38)
                if ring:
                    out[y][x] = shade(hair_base, 1.35)
                elif y > 24:
                    out[y][x] = shade(hair_base, 0.88)
            elif r == "body":
                if x < 12 or x > 51:
                    out[y][x] = shade(cloth, 0.82)
            elif r == "hijab":
                if (x < 16 or x > 47) and y > 20:
                    out[y][x] = shade(hijab_col, 0.86)
                if 9 <= y <= 11 and 20 <= x <= 43 and (x + y) % 5 < 3:
                    out[y][x] = shade(hijab_col, 1.3)

    for t in spec.get("_tips", []):         # strand lines down to each tip
        for i in range(1, 7):
            x, y = t[0] + (1 if t[0] < CX else -1) * (i // 3), t[1] - 2 - i
            if 0 <= y < H and reg[y][x] == "hair":
                out[y][x] = shade(hair_base, 0.7)

    # ---- outlines: edge pixels of each region, against nothing or a region "behind" it
    depth = {"back": 0, "body": 1, "neck": 2, "face": 3, "hair": 4, "hijab": 4}
    final = [row[:] for row in out]
    for y in range(H):
        for x in range(W):
            r = reg[y][x]
            if not r:
                continue
            for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                n = r_at(x + dx, y + dy)
                if n is None or (depth[n] < depth[r] and not (r == "neck" and n == "body" and dy == 1)):
                    if r == "body" and n == "neck":
                        continue
                    final[y][x] = line[r]
                    break

    # ---- details on the face
    px = {}
    iris = spec["eyes"]
    ey = spec.get("eye_y", 34)
    small = male or old
    eye(px, 25, ey, iris, False, small=small)
    eye(px, 39, ey, iris, True, small=small)
    for (x, y), c in px.items():
        final[y][x] = c
    brow = shade(hair_base, 0.45)
    by = ey - (6 if not small else 5)
    for x in range(21, 28):
        if reg[by][x] == "face" or reg[by][x] == "hair":
            final[by][x] = brow
        if male and reg[by - 1][x] == "face":
            final[by - 1][x] = brow
    for x in range(36, 43):
        if reg[by][x] == "face" or reg[by][x] == "hair":
            final[by][x] = brow
        if male and reg[by - 1][x] == "face":
            final[by - 1][x] = brow
    final[ey + 6][CX - 1] = shade(skin, 0.72)            # nose
    mouth = shade(skin, 0.5) if male else (190, 90, 100)
    my = ey + 10
    for x in range(CX - 2, CX + 2):
        final[my][x] = mouth
    if spec.get("smile", True):
        final[my - 1][CX - 3] = mouth
        final[my - 1][CX + 2] = mouth
    if not male:                                          # blush
        blush = (240, 150, 150) if skin[0] > 200 else (210, 120, 110)
        for x in (21, 22, 23, 40, 41, 42):
            if reg[ey + 6][x] == "face":
                final[ey + 6][x] = blush
    if old:                                               # smile lines
        final[my - 2][CX - 5] = shade(skin, 0.75)
        final[my - 2][CX + 4] = shade(skin, 0.75)

    # ---- clothes details
    for fn in spec.get("extras", []):
        fn(final, reg, spec)
    return final


# ---------------------------------------------------------------- clothing details

def put(c, x, y, col):
    if 0 <= x < W and 0 <= y < H and c[y][x] is not None:
        c[y][x] = col


def v_collar(col):
    def f(c, reg, spec):
        for i in range(8):
            for x in range(CX - 4 + i // 2, CX + 4 - i // 2):
                if reg[56 + i][x] == "body":
                    c[56 + i][x] = spec["skin"] if i < 5 else col
        for i in range(9):
            put(c, CX - 5 + i // 2, 56 + i, col)
            put(c, CX + 4 - i // 2, 56 + i, col)
    return f


def lab_coat(c, reg, spec):
    coat, coat_d, line = (244, 246, 250), (206, 212, 226), (120, 126, 150)
    for y in range(55, H):
        for x in range(W):
            if reg[y][x] == "body" and (x < CX - 6 + (y - 55) // 3 or x > CX + 5 - (y - 55) // 3):
                c[y][x] = coat if 12 <= x <= 51 else coat_d
    for y in range(55, H):           # lapel lines
        put(c, CX - 6 + (y - 55) // 3, y, line)
        put(c, CX + 5 - (y - 55) // 3, y, line)
    for x, y in ((14, 66), (15, 66), (16, 66), (17, 66)):
        put(c, x, y, (90, 160, 220))     # pen in the pocket
    put(c, 15, 64, (200, 60, 60))


def apron(col):
    def f(c, reg, spec):
        for y in range(60, H):
            for x in range(CX - 11, CX + 11):
                if reg[y][x] == "body":
                    c[y][x] = col if x not in (CX - 11, CX + 10) else shade(col, 0.6)
        for x in range(CX - 11, CX + 11):
            put(c, x, 60, shade(col, 0.6))
        for y in range(55, 60):          # straps
            put(c, CX - 9, y, shade(col, 0.8))
            put(c, CX + 8, y, shade(col, 0.8))
    return f


def name_tag(c, reg, spec):
    for x in range(40, 47):
        for y in range(62, 65):
            put(c, x, y, (250, 250, 250))
    for x in range(41, 46):
        put(c, x, 63, (60, 90, 200))


def ribbon(col):
    def f(c, reg, spec):
        for x, y in ((CX - 3, 57), (CX - 2, 58), (CX - 1, 58), (CX, 58), (CX + 1, 58), (CX + 2, 57),
                     (CX - 3, 59), (CX + 2, 59), (CX - 1, 59), (CX, 59), (CX - 1, 60), (CX, 61)):
            put(c, x, y, col)
    return f


def flower(col):
    def f(c, reg, spec):        # flower clip in the hair
        x0, y0 = 45, 15
        for dx, dy in ((0, -1), (-1, 0), (1, 0), (0, 1)):
            put(c, x0 + dx, y0 + dy, col)
        put(c, x0, y0, (255, 230, 120))
    return f


def kebaya(col):
    def f(c, reg, spec):        # lace edge along a round neckline
        for x in range(CX - 7, CX + 7):
            y = 56 + abs(x - CX + 0.5) // 3
            put(c, x, int(y), shade(col, 1.4))
            if x % 2:
                put(c, x, int(y) + 1, shade(col, 1.25))
    return f


def bandana(col):
    def f(c, reg, spec):
        for x in range(15, 49):
            for y in (16, 17, 18):
                if reg[y][x] == "hair":
                    c[y][x] = col if y != 18 else shade(col, 0.7)
        put(c, 47, 19, col), put(c, 48, 20, col), put(c, 49, 21, shade(col, 0.7))
    return f


def hijab_pin(c, reg, spec):
    put(c, 41, 50, (255, 240, 200))
    put(c, 41, 51, (230, 200, 120))


# ---------------------------------------------------------------- the cast

SKIN = (246, 214, 186)
SKIN_TAN = (226, 180, 140)
SKIN_OLD = (232, 196, 166)

CAST = [
    ("LARAS", dict(skin=SKIN, hair=(52, 40, 52), eyes=(122, 72, 52), cloth=(150, 190, 220), style="ponytail",
                   extras=[lab_coat])),
    ("SARI", dict(skin=SKIN, hair=(120, 72, 46), eyes=(150, 96, 50), cloth=(52, 160, 150), style="wavy",
                  extras=[ribbon((250, 236, 160)), flower((240, 120, 150))])),
    ("NISA", dict(skin=SKIN, hair=(40, 30, 40), eyes=(96, 64, 48), cloth=(244, 244, 248), style="hijab",
                  hijab=(236, 140, 170), extras=[hijab_pin])),
    ("WATI", dict(skin=SKIN_TAN, hair=(44, 32, 36), eyes=(110, 70, 46), cloth=(140, 96, 180), style="braid",
                  extras=[apron((120, 170, 90)), bandana((220, 70, 60))])),
    ("RINA", dict(skin=SKIN, hair=(70, 46, 40), eyes=(120, 80, 60), cloth=(214, 56, 60), style="bob",
                  extras=[v_collar((250, 250, 250)), name_tag])),
    ("SRI", dict(skin=SKIN_OLD, hair=(150, 146, 150), eyes=(90, 60, 44), cloth=(200, 120, 60), style="bun",
                 old=True, extras=[kebaya((200, 120, 60))])),
    ("BAYU", dict(skin=SKIN_TAN, hair=(36, 30, 34), eyes=(80, 56, 40), cloth=(70, 100, 160), style="short",
                  male=True, extras=[apron((140, 100, 70))])),
]


def portraits():
    """[(NAME, canvas)] for make_farm_art.py (canvas: rows of (r, g, b) or None)."""
    return [(n, render(s)) for n, s in CAST]


if __name__ == "__main__":
    import os
    pics = portraits()
    sc = 4
    im = Image.new("RGB", (len(pics) * (W * sc + 8), H * sc + 8), (80, 120, 90))
    for i, (_, c) in enumerate(pics):
        for y in range(H):
            for x in range(W):
                if c[y][x] is not None:
                    for yy in range(sc):
                        for xx in range(sc):
                            im.putpixel((4 + i * (W * sc + 8) + x * sc + xx, 4 + y * sc + yy), c[y][x])
    out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "portraits_preview.png")
    im.save(out)
    print(out)
