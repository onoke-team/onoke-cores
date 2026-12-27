#!/usr/bin/env python3
"""patch-retroarch.py <RetroArch source>: its sound output, for a game that changes it.

A Dreamcast game picks 50 or 60 Hz while it boots and RetroArch reopens the sound. iOS keeps
an AudioContext opened outside a touch silent, and with no sound nothing paces the game. The
context is kept, and shown as OpenAL's: that is where EmulatorJS looks for the volume and
Onoke for a context to wake up.
"""
import sys

p = f'{sys.argv[1]}/emscripten/library_rwebaudio.js'
s = open(p).read()
if 'RWA.gain' in s:
    print('already done')
    raise SystemExit
for old, new in [
    ('      context: null,\n', '      context: null,\n      gain: null,\n'),
    ('      RWA.context = new ac();\n',
     '      if (!RWA.context) {\n         RWA.context = new ac();\n         RWA.gain = RWA.context.createGain();\n'
     '         RWA.gain.connect(RWA.context.destination);\n      }\n'
     '      if (Module["AL"]) Module["AL"].currentCtx = { audioCtx: RWA.context, sources: [{ gain: RWA.gain }] };\n'),
    ('bufferSource.connect(RWA.context.destination);', 'bufferSource.connect(RWA.gain);'),
    ('      RWA.context.close();\n', ''),
]:
    if s.count(old) != 1:
        raise SystemExit(f'{s.count(old)} times {old!r}')
    s = s.replace(old, new)
open(p, 'w').write(s)
print('done')
