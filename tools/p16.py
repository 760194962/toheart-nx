#!/usr/bin/env python3
"""TH_VDxx.P16 -> WAV. Format: raw signed 16-bit little-endian mono PCM, no header
(files may carry one stray trailing byte). Sample rate assumed 22050 Hz (constant
found in LVNS3.EXE; verify by ear)."""
import sys, os, wave
RATE = 22050
out = sys.argv[1]; os.makedirs(out, exist_ok=True)
for p in sys.argv[2:]:
    d = open(p, 'rb').read(); d = d[:len(d) & ~1]
    with wave.open(os.path.join(out, os.path.basename(p)[:-4] + '.wav'), 'wb') as w:
        w.setnchannels(1); w.setsampwidth(2); w.setframerate(RATE); w.writeframes(d)
