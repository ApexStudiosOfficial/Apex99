#!/usr/bin/env python3
"""
mkmusic.py - the Sample Music for Media Player: three short original pieces,
synthesized here (22,050 Hz mono, so they stay small on the disc).

  MORNING.WAV  "Morning Light"   a slow, warm pad with a bell arpeggio
  GLASS.WAV    "Glass City"      a laid-back electronic groove
  PIXEL.WAV    "Pixel Parade"    an upbeat chiptune
"""
import math, os
import numpy as np
import mksounds as ms

SR = 22050


def T(n):
    return np.arange(int(SR * n)) / SR


def saw_pad(freqs, dur, cutoff=1400):
    t = T(dur)
    s = np.zeros_like(t)
    for f in freqs:
        for det in (-0.004, 0.0, 0.005):
            ph = (f * (1 + det) * t) % 1.0
            s += 2 * ph - 1
    s = ms.lowpass(s, cutoff)
    att = np.clip(t / 0.6, 0, 1)
    rel = np.clip((dur - t) / 0.5, 0, 1)
    return s * att * rel / (len(freqs) * 3)


def kick():
    t = T(0.35)
    f = 110 * np.exp(-t / 0.05) + 42
    return np.sin(2 * math.pi * np.cumsum(f) / SR) * np.exp(-t / 0.12)


def snare():
    t = T(0.22)
    n = np.random.default_rng(3).normal(0, 1, len(t))
    n = n - ms.lowpass(n, 1800)
    return (n * 0.6 + 0.4 * np.sin(2 * math.pi * 190 * t)) * np.exp(-t / 0.06)


def hat(seed=5):
    t = T(0.06)
    n = np.random.default_rng(seed).normal(0, 1, len(t))
    n = n - ms.lowpass(n, 6000)
    return n * np.exp(-t / 0.015) * 0.35


def chords(names):
    return [[ms.note(n) for n in c.split()] for c in names]


def morning():
    beat = 60 / 84
    prog = chords(['C3 E3 G3 B3', 'A2 C3 E3 G3', 'F2 A2 C3 E3', 'G2 B2 D3 E3'])
    roots = [ms.note(n) for n in ('C2', 'A1', 'F1', 'G1')]
    bars = 16
    buf = np.zeros(int(SR * (bars * 4 * beat + 3)))
    arp = [0, 1, 2, 3, 2, 1, 2, 3]
    melody = ['E5', 'G5', 'A5', 'G5', 'E5', 'D5', 'C5', 'D5', 'E5', 'C5', 'A4', 'C5', 'D5', 'B4', 'G4', 'B4']
    for b in range(bars):
        c = prog[b % 4]
        t0 = b * 4 * beat
        ms.place(buf, saw_pad(c, 4 * beat + 0.4) * 0.9, t0)
        ms.place(buf, ms.marimba(roots[b % 4], 2.0, 0.6) * 0.5, t0)
        ms.place(buf, ms.marimba(roots[b % 4], 1.5, 0.4) * 0.3, t0 + 2 * beat)
        if b >= 2:
            for k, i in enumerate(arp):
                ms.place(buf, ms.bell(c[i] * 4, 1.0, 0.35, 0.6) * 0.18, t0 + k * beat / 2)
        if 4 <= b < 12:
            m = melody[(b - 4) * 2:(b - 4) * 2 + 2]
            for k, n in enumerate(m):
                ms.place(buf, ms.marimba(ms.note(n), 1.6, 0.45) * 0.35, t0 + k * 2 * beat)
    return ms.reverb(buf, 0.35, 1.3)


def glass():
    beat = 60 / 104
    prog = chords(['A3 C4 E4', 'F3 A3 C4', 'C4 E4 G4', 'G3 B3 D4'])
    bass = [ms.note(n) for n in ('A1', 'F1', 'C2', 'G1')]
    bars = 16
    buf = np.zeros(int(SR * (bars * 4 * beat + 2)))
    k, s, h = kick(), snare(), hat()
    lead = ['E5', 'D5', 'C5', 'A4', 'C5', 'D5', 'E5', 'G5', 'E5', 'D5', 'C5', 'D5', 'B4', 'A4', 'B4', 'D5']
    for b in range(bars):
        t0 = b * 4 * beat
        for q in range(4):
            if b >= 1 and q in (0, 2): ms.place(buf, k * 0.9, t0 + q * beat)
            if b >= 2 and q in (1, 3): ms.place(buf, s * 0.6, t0 + q * beat)
            for e in range(2):
                if b >= 1: ms.place(buf, h * (0.7 if e else 0.4), t0 + q * beat + e * beat / 2)
        # bass: root on the beat, octave on the off-beats
        f = bass[b % 4]
        for e in range(8):
            ff = f * (2 if e % 2 else 1)
            ms.place(buf, ms.square(ff, beat / 2 * 0.9, 0.5, 0.18) * 0.22, t0 + e * beat / 2)
        # electric piano chords, a little syncopated
        for at in (0, 1.5, 2.5):
            for n in prog[b % 4]:
                ms.place(buf, ms.bell(n, 1.2, 0.4, 0.3) * 0.12, t0 + at * beat)
        if 8 <= b < 16:
            n = lead[(b - 8) * 2:(b - 8) * 2 + 2]
            for i, x in enumerate(n):
                ms.place(buf, ms.square(ms.note(x), beat * 1.8, 0.25, 0.6, 0.3) * 0.08, t0 + i * 2 * beat)
    return ms.reverb(buf, 0.25, 1.0)


def pixel():
    beat = 60 / 140
    bars = 24
    buf = np.zeros(int(SR * (bars * 4 * beat + 1.5)))
    ms.RATE = SR
    noise = ms.lfsr_noise(0.12, 8) * np.exp(-T(0.12) / 0.03)
    tick = ms.lfsr_noise(0.04, 2) * np.exp(-T(0.04) / 0.01)
    tune = ('C5 E5 G5 E5 F5 A5 G5 E5 D5 F5 E5 C5 D5 B4 C5 - '
            'E5 G5 C6 G5 A5 F5 G5 E5 F5 D5 E5 C5 D5 G4 C5 -').split()
    bassline = ('C3 C3 G2 G2 F2 F2 G2 G2 A2 A2 E2 E2 F2 F2 G2 G2').split()
    for b in range(bars):
        t0 = b * 4 * beat
        for e in range(8):
            if b >= 2: ms.place(buf, tick * 0.25, t0 + e * beat / 2)
            if b >= 4 and e in (2, 6): ms.place(buf, noise * 0.4, t0 + e * beat / 2)
        for q in range(4):
            n = bassline[(b % 4) * 4 + q]
            ms.place(buf, ms.square(ms.note(n), beat * 0.9, 0.5, None) * 0.16, t0 + q * beat)
        if b >= 4:
            half = tune[((b - 4) % 4) * 8:((b - 4) % 4) * 8 + 8]
            for e, n in enumerate(half):
                if n == '-': continue
                ms.place(buf, ms.square(ms.note(n), beat / 2 * 0.95, 0.25, 0.25, 0.15) * 0.14, t0 + e * beat / 2)
    return buf


def make_all(out_dir):
    old = ms.RATE
    ms.RATE = SR
    try:
        mp3 = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'assets', 'PIXEL.MP3')
        for name, fn in (('MORNING', morning), ('GLASS', glass), ('PIXEL', pixel)):
            ms.RATE = SR
            if name == 'PIXEL' and os.path.exists(mp3):      # shipped as an MP3, to show Media Player's MP3 support
                os.makedirs(out_dir, exist_ok=True)
                with open(mp3, 'rb') as a, open(os.path.join(out_dir, 'PIXEL.MP3'), 'wb') as b: b.write(a.read())
                continue
            ms.write_wav(os.path.join(out_dir, name + '.WAV'), fn(), 0.8)
    finally:
        ms.RATE = old


if __name__ == '__main__':
    import sys
    make_all(sys.argv[1])
