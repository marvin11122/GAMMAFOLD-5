#!/usr/bin/env python3
"""Render assets/hero.png — 1600x900 GammaFold 5 poster.

Pure Pillow + DejaVu fonts, no network. Re-run with: python3 scripts/render_hero.py
"""
from __future__ import annotations

import math
import random
from pathlib import Path

from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = Path(__file__).resolve().parents[1]
ASSETS = ROOT / "assets"
ASSETS.mkdir(exist_ok=True)
W, H = 1600, 900

FONT_DIR = Path("/usr/share/fonts/truetype/dejavu")
FONT_BOLD = str(FONT_DIR / "DejaVuSans-Bold.ttf")
FONT_COND_BOLD = str(FONT_DIR / "DejaVuSansCondensed-Bold.ttf")
FONT_MONO = str(FONT_DIR / "DejaVuSansMono.ttf")
FONT_MONO_BOLD = str(FONT_DIR / "DejaVuSansMono-Bold.ttf")

CYAN = (34, 229, 255)
MAGENTA = (255, 47, 185)
YELLOW = (224, 255, 68)
BLUE = (74, 125, 255)
GREEN = (72, 255, 154)


def font(path: str, size: int) -> ImageFont.FreeTypeFont:
    return ImageFont.truetype(path, size)


def lerp(a, b, t):
    return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(3))


def multi_lerp(stops, t):
    if t <= stops[0][0]:
        return stops[0][1]
    for i in range(len(stops) - 1):
        t0, c0 = stops[i]
        t1, c1 = stops[i + 1]
        if t0 <= t <= t1:
            return lerp(c0, c1, (t - t0) / (t1 - t0))
    return stops[-1][1]


def gradient_text(
    target: Image.Image,
    text: str,
    fnt: ImageFont.FreeTypeFont,
    pos: tuple[int, int],
    stops,
    anchor: str = "mm",
    glow: tuple[int, int, int, int] | None = None,
    glow_radius: int = 22,
    stroke: int = 0,
):
    mask = Image.new("L", (W, H), 0)
    md = ImageDraw.Draw(mask)
    md.text(pos, text, font=fnt, fill=255, anchor=anchor, stroke_width=stroke, stroke_fill=255)
    bbox = md.textbbox(pos, text, font=fnt, anchor=anchor, stroke_width=stroke)
    x0, y0, x1, y1 = bbox
    if glow is not None:
        glow_layer = Image.new("RGBA", (W, H), (0, 0, 0, 0))
        blurred = mask.filter(ImageFilter.GaussianBlur(glow_radius))
        alpha = blurred.point(lambda v: int(v * glow[3] / 255))
        colored = Image.new("RGBA", (W, H), (glow[0], glow[1], glow[2], 0))
        colored.putalpha(alpha)
        target.alpha_composite(colored)
    grad = Image.new("RGB", (W, H), (0, 0, 0))
    gp = grad.load()
    width = max(1, x1 - x0)
    for x in range(max(0, x0), min(W, x1 + 1)):
        t = (x - x0) / width
        c = multi_lerp(stops, t)
        for y in range(max(0, y0), min(H, y1 + 1)):
            gp[x, y] = c
    target.paste(grad, (0, 0), mask)


def main():
    random.seed(5)
    # --- background gradient ---
    bg = Image.new("RGB", (W, H))
    bp = bg.load()
    for y in range(H):
        t = y / (H - 1)
        c = lerp((3, 6, 13), (10, 13, 30), t)
        for x in range(W):
            bp[x, y] = c
    img = bg.convert("RGBA")

    # --- radial glows ---
    glow = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    gd = ImageDraw.Draw(glow)
    gd.ellipse((480, 60, 1120, 700), fill=(24, 90, 180, 110))
    gd.ellipse((850, 180, 1350, 680), fill=(160, 20, 120, 90))
    gd.ellipse((120, 520, 620, 900), fill=(20, 130, 120, 80))
    glow = glow.filter(ImageFilter.GaussianBlur(120))
    img.alpha_composite(glow)

    # --- technical grid + diagonal scanlines ---
    grid = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    dr = ImageDraw.Draw(grid)
    for x in range(0, W, 40):
        dr.line([(x, 0), (x, H)], fill=(90, 160, 255, 16), width=1)
    for y in range(0, H, 40):
        dr.line([(0, y), (W, y)], fill=(90, 160, 255, 16), width=1)
    for i in range(-H, W, 16):
        dr.line([(i, 0), (i + H, H)], fill=(255, 255, 255, 4), width=1)
    img.alpha_composite(grid)

    # --- hexagon lattice ---
    lattice = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    ld = ImageDraw.Draw(lattice)
    r = 70
    dx = r * math.sqrt(3)
    dy = r * 1.5
    for row in range(-1, 10):
        for col in range(-1, 16):
            cx = col * dx + (dx / 2 if row % 2 else 0)
            cy = row * dy
            pts = [
                (cx + r * math.cos(math.radians(60 * k + 30)),
                 cy + r * math.sin(math.radians(60 * k + 30)))
                for k in range(6)
            ]
            ld.line(pts + [pts[0]], fill=(64, 200, 255, 20), width=1)
    img.alpha_composite(lattice)

    # --- circuit traces on the sides ---
    traces = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    td = ImageDraw.Draw(traces)
    for _ in range(26):
        side = random.choice([0, 1])
        x = random.randint(20, 360) if side == 0 else random.randint(1240, 1580)
        y = random.randint(80, 820)
        seg = [(x, y)]
        for _ in range(random.randint(2, 5)):
            if random.random() < 0.5:
                x += random.choice([-1, 1]) * random.randint(30, 110)
            else:
                y += random.choice([-1, 1]) * random.randint(20, 70)
            seg.append((x, y))
        color = random.choice([CYAN, MAGENTA, YELLOW, GREEN])
        td.line(seg, fill=color + (46,), width=2)
        ex, ey = seg[-1]
        td.ellipse((ex - 4, ey - 4, ex + 4, ey + 4), fill=color + (150,))
    img.alpha_composite(traces)

    # --- central hexagon + orbit rings ---
    motif = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    md = ImageDraw.Draw(motif)
    cx, cy = 800, 390
    for radius, color, width in [(312, CYAN, 4), (258, (220, 255, 255), 1), (352, MAGENTA, 2)]:
        pts = [
            (cx + radius * math.cos(math.radians(60 * k + 30)),
             cy + radius * math.sin(math.radians(60 * k + 30)))
            for k in range(6)
        ]
        md.line(pts + [pts[0]], fill=color + (220,), width=width)
    # orbit arcs
    for r_out, start, end, color in [
        (430, 200, 330, CYAN), (430, 20, 150, MAGENTA), (430, 245, 300, YELLOW)
    ]:
        md.arc((cx - r_out, cy - r_out, cx + r_out, cy + r_out), start, end,
               fill=color + (170,), width=3)
    # vertex nodes
    for k in range(6):
        ang = math.radians(60 * k + 30)
        px = cx + 312 * math.cos(ang)
        py = cy + 312 * math.sin(ang)
        md.ellipse((px - 6, py - 6, px + 6, py + 6), fill=CYAN + (255,))
    motif_glow = motif.filter(ImageFilter.GaussianBlur(9))
    img.alpha_composite(Image.new("RGBA", (W, H), tuple([0, 0, 0, 0])))
    img.alpha_composite(motif_glow)
    img.alpha_composite(motif)

    # --- giant neon "5" with gradient ---
    f5 = font(FONT_COND_BOLD, 560)
    gradient_text(
        img,
        "5",
        f5,
        (cx, cy - 8),
        [(0.0, CYAN), (0.45, BLUE), (0.75, MAGENTA), (1.0, YELLOW)],
        anchor="mm",
        glow=CYAN + (215,),
        glow_radius=34,
    )

    # --- top header ---
    d = ImageDraw.Draw(img)
    d.line([(70, 66), (1530, 66)], fill=(80, 200, 255, 90), width=1)
    f_small = font(FONT_MONO_BOLD, 18)
    d.text((70, 36), "GF5 // ULTRA // 2026", font=f_small, fill=CYAN, anchor="lm")
    d.text((1530, 36), "x86-64  ·  LINUX  ·  NO RUNTIME", font=f_small, fill=(170, 195, 220), anchor="rm")
    d.rectangle((70, 62, 250, 70), fill=CYAN)
    d.rectangle((1500, 62, 1530, 70), fill=MAGENTA)

    # --- left terminal panel ---
    panel = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    pd = ImageDraw.Draw(panel)
    pd.rounded_rectangle((68, 150, 468, 432), radius=14, fill=(4, 8, 18, 205),
                         outline=(70, 210, 255, 120), width=2)
    pd.line([(90, 188), (446, 188)], fill=(70, 210, 255, 70), width=1)
    img.alpha_composite(panel)
    fterm = font(FONT_MONO, 17)
    fterm_b = font(FONT_MONO_BOLD, 17)
    d = ImageDraw.Draw(img)
    d.ellipse((90, 162, 102, 174), fill=MAGENTA)
    d.ellipse((112, 162, 124, 174), fill=YELLOW)
    d.ellipse((134, 162, 146, 174), fill=GREEN)
    d.text((170, 168), "asm/mix64.asm", font=fterm, fill=(170, 195, 220), anchor="lm")
    asm_lines = [
        ("; FNV-1a 64 over prompt bytes", (125, 145, 170)),
        ("mov  rax, 0xcbf29ce484222325", CYAN),
        ("mov  r8,  0x100000001b3", CYAN),
        (".loop:", YELLOW),
        ("movzx rcx, byte [rdi]", (225, 235, 245)),
        ("xor  rax, rcx", (225, 235, 245)),
        ("imul rax, r8", (225, 235, 245)),
        ("inc  rdi / dec rsi / jnz .loop", (225, 235, 245)),
        ("; mix64: splitmix finalizer", (125, 145, 170)),
        ("; route = hash64 % 4", GREEN),
    ]
    ty = 208
    for line, color in asm_lines:
        d.text((90, ty), line, font=fterm_b if color in (CYAN, GREEN, YELLOW) else fterm,
               fill=color)
        ty += 21

    # --- right status panel ---
    panel2 = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    p2 = ImageDraw.Draw(panel2)
    p2.rounded_rectangle((1140, 150, 1532, 432), radius=14, fill=(5, 8, 20, 205),
                         outline=(255, 70, 190, 120), width=2)
    p2.line([(1162, 188), (1510, 188)], fill=(255, 70, 190, 70), width=1)
    img.alpha_composite(panel2)
    d = ImageDraw.Draw(img)
    d.text((1162, 168), "libgammafold.so", font=fterm, fill=(170, 195, 220), anchor="lm")
    stats = [
        ("AGENTS", "04", CYAN),
        ("TEAM STAGES", "05", MAGENTA),
        ("HASH", "FNV1a + MIX64", YELLOW),
        ("LLAMA.CPP", ":8080 / gemma4-beast", GREEN),
        ("PROOFS", "LEAN 4  ·  NATIVE_DECIDE", (225, 235, 245)),
    ]
    sy = 214
    for label, value, color in stats:
        d.text((1162, sy), label, font=fterm, fill=(140, 162, 188))
        d.text((1162, sy + 19), value, font=fterm_b, fill=color)
        sy += 44

    # --- title block ---
    title_font = font(FONT_COND_BOLD, 132)
    gradient_text(
        img,
        "GAMMAFOLD 5",
        title_font,
        (800, 722),
        [(0.0, CYAN), (0.35, (240, 250, 255)), (0.68, MAGENTA), (1.0, YELLOW)],
        anchor="mm",
        glow=MAGENTA + (150,),
        glow_radius=26,
    )
    d = ImageDraw.Draw(img)
    sub_font = font(FONT_MONO_BOLD, 30)
    d.text((800, 806), "N A T I V E   T E A M - A I   C O R E", font=sub_font,
           fill=(225, 238, 250), anchor="mm")
    stack_font = font(FONT_MONO_BOLD, 21)
    d.text((800, 850), "x86-64 ASM  ·  C  ·  COMMON LISP  ·  LEAN 4",
           font=stack_font, fill=CYAN, anchor="mm")

    # corner marks + footer line
    d.line([(70, 878), (1530, 878)], fill=(90, 200, 255, 80), width=1)
    d.text((70, 858), "GAMMAFOLD-5 / ULTRA", font=font(FONT_MONO, 15),
           fill=(130, 155, 185), anchor="lm")
    d.text((1530, 858), "4 AGENTS · 5 STAGES · 1 SINGLE MODEL", font=font(FONT_MONO, 15),
           fill=(130, 155, 185), anchor="rm")
    for x, y, sx, sy in [(40, 100, 1, 1), (1560, 100, -1, 1), (40, 800, 1, -1), (1560, 800, -1, -1)]:
        d.line([(x, y), (x + 30 * sx, y)], fill=CYAN, width=2)
        d.line([(x, y), (x, y + 30 * sy)], fill=CYAN, width=2)

    # subtle vignette
    vig = Image.new("L", (W, H), 0)
    vd = ImageDraw.Draw(vig)
    vd.ellipse((-300, -220, W + 300, H + 220), fill=255)
    vig = vig.filter(ImageFilter.GaussianBlur(160))
    dark = Image.new("RGBA", (W, H), (0, 0, 0, 255))
    dark.putalpha(vig.point(lambda v: int((255 - v) * 0.55)))
    img.alpha_composite(dark)

    out = ASSETS / "hero.png"
    img.convert("RGB").save(out, "PNG", optimize=True)
    print(f"wrote {out} ({out.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
