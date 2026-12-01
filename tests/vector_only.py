#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Lunduke Space is 100% vector at run time: no image, font or sprite files
# are loaded, and the code never uses a text-rendering library. The one
# allowed raster file is the Windows .ico generated from the vector ship
# model by tools/make-icon (data/windows/lunduke-space.ico).
import os
import re
import sys

root = sys.argv[1]
allowed_raster = {'data/windows/lunduke-space.ico'}
bad = []
raster = re.compile(r'\.(png|jpe?g|gif|bmp|tga|webp|ico|dds|ktx|ttf|otf|woff2?|fnt|psd|xcf)$', re.I)
for dirpath, dirs, files in os.walk(root):
    dirs[:] = [d for d in dirs if not d.startswith('.') and not d.startswith('build')
               and d not in ('subprojects', 'packaging_out')]
    for f in files:
        if raster.search(f):
            rel = os.path.relpath(os.path.join(dirpath, f), root).replace('\\', '/')
            if rel not in allowed_raster:
                bad.append(rel)

forbidden = re.compile(r'cairo_image_surface_create_from_png|IMG_Load|SDL_LoadBMP|pango|stb_image|'
                       r'FT_New_Face|TTF_OpenFont|cairo_show_text|cairo_select_font_face')
for dirpath, dirs, files in os.walk(os.path.join(root, 'src')):
    for f in files:
        p = os.path.join(dirpath, f)
        with open(p, encoding='utf-8') as fh:
            for n, line in enumerate(fh, 1):
                if forbidden.search(line):
                    bad.append(f'{os.path.relpath(p, root)}:{n}: {line.strip()}')

# The repo rules: no identifiers named near or far.
ident = re.compile(r'\b(near|far)\b')
for dirpath, dirs, files in os.walk(os.path.join(root, 'src')):
    for f in files:
        p = os.path.join(dirpath, f)
        with open(p, encoding='utf-8') as fh:
            for n, line in enumerate(fh, 1):
                code = line.split('//')[0]
                if ident.search(code):
                    bad.append(f'{os.path.relpath(p, root)}:{n}: identifier near/far')

ico = os.path.join(root, 'data', 'windows', 'lunduke-space.ico')
if not os.path.isfile(ico):
    bad.append('missing data/windows/lunduke-space.ico')
else:
    data = open(ico, 'rb').read()
    if len(data) < 6 or data[0:4] != b'\x00\x00\x01\x00':
        bad.append('data/windows/lunduke-space.ico is not an ICO')
    else:
        n = int.from_bytes(data[4:6], 'little')
        sizes = []
        for i in range(n):
            e = data[6 + i * 16:6 + (i + 1) * 16]
            w, h = e[0], e[1]
            sizes.append(256 if w == 0 else w)
        if sizes != [16, 32, 48, 256]:
            bad.append('data/windows/lunduke-space.ico sizes are %s, expected 16/32/48/256' % sizes)

if bad:
    print('not vector-only:')
    for b in bad:
        print('  ' + b)
    sys.exit(1)
print('vector-only ok')
