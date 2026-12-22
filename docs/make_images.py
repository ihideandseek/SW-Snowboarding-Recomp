#!/usr/bin/env python3
"""Draws the README's graphics (docs/img/*.svg) in the style of the setup tool and the recomp menu.
Usage: python3 docs/make_images.py Anton-Regular.ttf     (Anton, SIL Open Font License; needs fonttools)
Text is drawn as outlines, so the images look the same everywhere and carry no font."""
import os, random, sys
from fontTools.ttLib import TTFont
from fontTools.pens.svgPathPen import SVGPathPen
from fontTools.pens.transformPen import TransformPen

font = TTFont(sys.argv[1]); glyphs = font.getGlyphSet(); cmap = font.getBestCmap(); UPM = font['head'].unitsPerEm
CAP = font['OS/2'].sCapHeight or int(UPM * 0.73)
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'img')
INK, PAPER = '#101010', '#eceeed'
BADGE = {'A': '#4caf3c', 'B': '#d62c28', 'X': '#286edc', 'Y': '#ebb414'}

def text(s, x, cap_y, cap, fill):
    """s with its left edge at x and its capitals' top at cap_y, cap tall. Returns (svg, width)."""
    k = cap / CAP; pen = SVGPathPen(glyphs, ntos=lambda v: f'{v:.1f}'.rstrip('0').rstrip('.')); cx = x
    for ch in s:
        g = glyphs[cmap.get(ord(ch), '.notdef')]
        g.draw(TransformPen(pen, (k, 0, 0, -k, cx, cap_y + cap))); cx += g.width * k
    return f'<path fill="{fill}" d="{pen.getCommands()}"/>', cx - x

def brush(x, y, w, h, seed, fill=INK):
    """A strip of paint: rough top and bottom edges, frayed right end."""
    r = random.Random(seed); step = h * 0.22; j = h * 0.07; p = []
    n = max(2, int(w / step))
    p += [(x + w * i / n, y + r.uniform(-j, j)) for i in range(n)]
    teeth = 5
    for i in range(teeth):
        p += [(x + w + r.uniform(.12, .38) * h, y + h * (i + .3) / teeth), (x + w - r.uniform(.02, .16) * h, y + h * (i + .85) / teeth)]
    p += [(x + w * i / n, y + h + r.uniform(-j, j)) for i in range(n - 1, -1, -1)]
    return f'<path fill="{fill}" d="M' + 'L'.join(f'{a:.1f} {b:.1f}' for a, b in p) + 'Z"/>'

def wash(w, h, seed):
    """Paper with a few pale slopes on it."""
    r = random.Random(seed); s = f'<rect width="{w}" height="{h}" rx="6" fill="{PAPER}"/>'
    for i in range(5):
        a, b, c = r.uniform(.1, 1) * h, r.uniform(.0, .9) * h, r.uniform(.2, 1) * h
        s += f'<path fill="#fff" fill-opacity="{r.uniform(.25, .6):.2f}" d="M0 {a:.0f}C{w*.3:.0f} {b:.0f} {w*.6:.0f} {c:.0f} {w} {b*.6:.0f}V{h}H0Z"/>' if i % 2 else \
             f'<path fill="#c9cccb" fill-opacity="{r.uniform(.2, .45):.2f}" d="M0 {a:.0f}C{w*.25:.0f} {c:.0f} {w*.7:.0f} {b:.0f} {w} {a*.8:.0f}V{h}H0Z"/>'
    return s

def save(name, w, h, label, body):
    with open(os.path.join(OUT, name + '.svg'), 'w') as f:
        f.write(f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w} {h}" width="{w}" height="{h}" role="img" aria-label="{label}">'
                f'<clipPath id="c"><rect width="{w}" height="{h}" rx="6"/></clipPath><g clip-path="url(#c)">{body}</g></svg>\n')

def badge(letter, cx, cy, r):
    t, w = text(letter, 0, 0, r * .95, '#fff')
    return (f'<circle cx="{cx}" cy="{cy}" r="{r}" fill="#fff"/><circle cx="{cx}" cy="{cy}" r="{r*.9:.1f}" fill="{BADGE[letter]}"/>'
            f'<g transform="translate({cx - w/2:.1f} {cy - r*.475:.1f})">{t}</g>')

def section(name, label, seed):
    t, w = text(label, 34, 24, 30, '#fff')
    save(name, 1200, 78, label, wash(1200, 78, seed) + brush(14, 11, w + 44, 56, seed) + t)

def button(name, letter, label, seed):
    t, w = text(label, 74, 23, 26, '#fff'); W = int(w + 118)
    save(name, W, 72, label, brush(36, 12, w + 56, 48, seed) + t + badge(letter, 36, 36, 32))

os.makedirs(OUT, exist_ok=True)
t1, w1 = text('SHAUN WHITE SNOWBOARDING', 58, 54, 82, INK)
t2, w2 = text('PC RECOMP  /  RETAIL + TARGET EDITION', 78, 192, 40, '#fff')
t3, w3 = text('YOUR DISC. YOUR PC. NO EMULATOR.', 56, 282, 24, '#5c5f5e')
save('banner', 1200, 340, 'Shaun White Snowboarding - PC recomp, retail and Target edition',
     wash(1200, 340, 7) + brush(40, 34, w1 + 30, 124, 3, '#cfd2d1') + t1 + brush(48, 172, w2 + 64, 80, 11) + t2 + t3)
for i, (n, l) in enumerate([('install', 'HOW TO INSTALL'), ('menu', 'THE RECOMP MENU'), ('picture', 'PICTURE AND GRAPHICS CARDS'), ('modes', 'BASE GAME OR BASE GAME +'),
                            ('saves', 'YOUR SAVES'), ('help', 'KNOWN ISSUES AND HELP'), ('build', 'FOR DEVELOPERS'), ('credits', 'CREDITS')]):
    section('h-' + n, l, 20 + i)
for i, (n, b, l) in enumerate([('install', 'A', 'INSTALL'), ('menu', 'X', 'MENU'), ('picture', 'Y', 'GRAPHICS'), ('help', 'B', 'HELP')]):
    button('b-' + n, b, l, 50 + i)
