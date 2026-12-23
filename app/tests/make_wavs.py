"""Genera los WAV que usa tests/host_test.c.

Uso: python tests/make_wavs.py <carpeta>
  a_stereo44.wav  44,1 kHz estereo: L = 1 kHz a 0,5, R = silencio, 1 s
  b_six48.wav     48 kHz 6 canales: el canal c vale 0,1*(c+1) constante, 1 s
  c_empty.wav     48 kHz estereo sin datos
"""
import math
import os
import struct
import sys
import wave

out = sys.argv[1] if len(sys.argv) > 1 else "wavs"
os.makedirs(out, exist_ok=True)


def write(name, rate, chans, fn, n):
    w = wave.open(os.path.join(out, name), "wb")
    w.setnchannels(chans)
    w.setsampwidth(2)
    w.setframerate(rate)
    data = bytearray()
    for i in range(n):
        for c in range(chans):
            data += struct.pack("<h", int(max(-1.0, min(1.0, fn(i, c))) * 32767))
    w.writeframes(bytes(data))
    w.close()


write("a_stereo44.wav", 44100, 2, lambda i, c: 0.5 * math.sin(2 * math.pi * 1000 * i / 44100) if c == 0 else 0.0, 44100)
write("b_six48.wav", 48000, 6, lambda i, c: 0.1 * (c + 1), 48000)
write("c_empty.wav", 48000, 2, lambda i, c: 0.0, 0)
print("WAV escritos en", os.path.abspath(out))
