#!/usr/bin/env python3
"""Clears four lines with a drop and saves screens: clear.py BINARY OUTPREFIX WIDTH HEIGHT (use a spare HOME)

Build the binary with: make clear"""
import os
import sys

import play

b, out, w, h = os.path.abspath(sys.argv[1]), sys.argv[2], int(sys.argv[3]), int(sys.argv[4])
g = play.Game([b, '-difficult', '1', '-no-intro'], w, h)
g.pump(.6); g.key('e'); g.pump(.2); g.png(f'{out}-0.png'); g.key('f')
for i in range(1, 9):
    g.pump(.075); g.png(f'{out}-{i}.png')
g.pump(.6)
print(f'{w}x{h}:', next((r for r in g.text().split('\n') if 'cleared' in r), '(drawn message)').strip(' ░▒·.*+'), end=' ')
g.key(b'\x03'); print('exit', g.end())
