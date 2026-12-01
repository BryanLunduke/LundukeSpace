#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Lunduke Space is 100% vector: no image, font or sprite files in the tree,
# and the code never loads pixels from disk or uses a text-rendering library.
import os
import re
import sys

root = sys.argv[1]
bad = []
raster = re.compile(r'\.(png|jpe?g|gif|bmp|tga|webp|ico|dds|ktx|ttf|otf|woff2?|fnt|psd|xcf)$', re.I)
for dirpath, dirs, files in os.walk(root):
    dirs[:] = [d for d in dirs if not d.startswith('.') and not d.startswith('build')
               and d not in ('subprojects', 'packaging_out')]
    for f in files:
        if raster.search(f):
            bad.append(os.path.relpath(os.path.join(dirpath, f), root))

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

if bad:
    print('not vector-only:')
    for b in bad:
        print('  ' + b)
    sys.exit(1)
print('vector-only ok')
