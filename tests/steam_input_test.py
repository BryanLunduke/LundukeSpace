#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# The Steam Input files parse as VDF, and the manifest names existing layouts.
import os
import re
import sys

steam = os.path.join(sys.argv[1], 'packaging', 'steam')


def parse(text):
    text = '\n'.join(l for l in text.split('\n') if not l.lstrip().startswith('//'))
    toks = re.findall(r'"((?:[^"\\]|\\.)*)"|([{}])', text)
    pos = 0

    def obj():
        nonlocal pos
        d = []
        while pos < len(toks):
            s, br = toks[pos]
            if br == '}':
                pos += 1
                return d
            key = s
            pos += 1
            s2, br2 = toks[pos]
            if br2 == '{':
                pos += 1
                d.append((key, obj()))
            else:
                pos += 1
                d.append((key, s2))
        return d
    out = obj()
    return out


def find(d, key):
    for k, v in d:
        if k == key:
            yield v
        if isinstance(v, list):
            yield from find(v, key)


errors = []
for f in sorted(os.listdir(steam)):
    if not f.endswith('.vdf'):
        continue
    text = open(os.path.join(steam, f), encoding='utf-8').read()
    if text.count('{') != text.count('}'):
        errors.append(f + ': unbalanced braces')
        continue
    tree = parse(text)
    if f == 'steam_input_manifest.vdf':
        paths = list(find(tree, 'path'))
        if len(paths) < 2:
            errors.append('manifest lists no layouts')
        for p in paths:
            if not os.path.exists(os.path.join(steam, p)):
                errors.append('manifest path missing: ' + p)
        if 'controller_neptune' not in text:
            errors.append('manifest has no Steam Deck entry')
    else:
        if 'Lunduke Space' not in text:
            errors.append(f + ': title is not Lunduke Space')
        binds = list(find(tree, 'binding'))
        if 'deck' in f and '"absolute_mouse"' in text:
            errors.append(f + ': the right trackpad should act as the right stick (point-to-steer)')
        if 'Right stick: unused' in text:
            errors.append(f + ': right stick description is out of date')
        for want in ['xinput_button A', 'xinput_button B', 'TRIGGER_RIGHT', 'TRIGGER_LEFT', 'xinput_button START']:
            if not any(want in b for b in binds):
                errors.append(f'{f}: no binding for {want}')
if errors:
    print('\n'.join(errors))
    sys.exit(1)
print('steam input ok')
