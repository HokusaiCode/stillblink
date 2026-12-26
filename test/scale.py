#!/usr/bin/env python3
"""Saves screens of the game at a given size: scale.py BINARY OUTPREFIX WIDTH HEIGHT"""
import os
import sys

import play

b, out, w, h = os.path.abspath(sys.argv[1]), sys.argv[2], int(sys.argv[3]), int(sys.argv[4])
g = play.Game([b, '-difficult', '5', '-seed', '7'], w, h)
for i, t in enumerate((2.6, .7, 2.6)):
    g.pump(t); g.png(f'{out}-{i}.png')
g.key('haaaafddddfdf'); g.pump(1); g.png(f'{out}-3.png')
g.key('p'); g.pump(.3); g.png(f'{out}-4.png'); g.key('z')
for a, c in ((80, 25), (w, h), (62, 22), (300, 112), (w, h)):   # the size changes while playing
    g.size(a, c); g.pump(.5); g.key('f'); g.pump(.3)
g.png(f'{out}-5.png'); g.key(b'\x03')
print(f'{w}x{h}: exit={g.end()}')
