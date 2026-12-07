#!/usr/bin/env python3
"""
mkschemes.py - the Milestone 38 sound schemes (MEDIA\\<FOLDER>\\<EVENT>.WAV), each with its own
startup sound. Everything is synthesized here: no recorded or borrowed sounds.

  FLUENT   Fluent (Default)  soft rounded plucks over an airy pad
  PLAY     Kid's Toy         bright marimba and bells, bouncy major chords
  CLASSIC  Classic           a 90s sound card: FM electric pianos and bells, a big synth-string swell
  AERO     Aero              light and open: glassy bells, a trickle of water, a bird far off
  METRO    Metro             short, clean, tappy digital tones (the Windows 8 era's feel)
  METRO15  Metro 2015        soft glassy marimba plucks with a warm room (the Windows 10 era's
                             feel; on the Apex Plus disc, installed with Apex Plus)
  SPACE    Space             synth drones, filter sweeps, radar pings and sci-fi blips
  SEA      Underwater        bubbles, sonar pings, slow whale-like glides and the swell of waves
  FIELD    Field             a plucked acoustic guitar, birdsong, a breeze and a wooden block

ApexOS Original (MEDIA\\APEX, mksounds.py) keeps the sounds ApexOS had; its startup sound is
MEDIA\\STARTUP.WAV (mkassets.py), the one in the boot files.

    mkschemes.py MEDIA_DIR [FOLDER ...]     (no folders: all but METRO15)

Mono, 22.05 kHz: small enough for every edition's disc.
"""
import os, sys, math, struct
import numpy as np
from scipy.signal import lfilter

RATE = 22050
EVENTS = ['STARTUP', 'SHUTDOWN', 'CRITICAL', 'EXCLAIM', 'ASTERISK', 'QUESTION', 'DING', 'NOTIFY', 'RECYCLE',
          'NAVIGATE', 'MINIMIZE', 'MAXIMIZE', 'RESTORE', 'MENU', 'OPEN', 'CLOSE', 'LOGON', 'LOGOFF']


# ---------------------------------------------------------------- basics
def N(name):
    names = {'C': -9, 'D': -7, 'E': -5, 'F': -4, 'G': -2, 'A': 0, 'B': 2}
    semi, rest = names[name[0]], name[1:]
    if rest[0] == '#': semi += 1; rest = rest[1:]
    elif rest[0] == 'b': semi -= 1; rest = rest[1:]
    return 440.0 * 2 ** ((semi + (int(rest) - 4) * 12) / 12)


def T(dur): return np.arange(int(RATE * dur)) / RATE
def silence(sec): return np.zeros(int(RATE * sec))


def place(buf, sig, at):
    i = int(at * RATE)
    end = min(len(buf), i + len(sig))
    if end > i: buf[i:end] += sig[:end - i]


def mix(parts, extra=0.1):
    """parts: (time, signal) -> one buffer"""
    end = max(t + len(s) / RATE for t, s in parts) + extra
    buf = silence(end)
    for t, s in parts: place(buf, s, t)
    return buf


def lowpass(sig, hz):
    a = math.exp(-2 * math.pi * hz / RATE)
    return lfilter([1 - a], [1, -a], sig)


def highpass(sig, hz): return sig - lowpass(sig, hz)


def reverb(sig, mixv=0.35, size=1.0, damp=None):
    sig = np.concatenate([sig, np.zeros(int(RATE * 0.6 * size))])
    out = np.zeros(len(sig))
    for ms, g in ((29.7, 0.80), (37.1, 0.78), (41.1, 0.76), (43.7, 0.74)):
        d = int(RATE * ms * size / 1000)
        a = np.zeros(d + 1); a[0] = 1; a[d] = -g
        out += lfilter([1.0], a, sig) * 0.25
    for ms, g in ((5.0, 0.7), (1.7, 0.7)):
        d = max(1, int(RATE * ms / 1000))
        b = np.zeros(d + 1); b[0] = -g; b[d] = 1
        a = np.zeros(d + 1); a[0] = 1; a[d] = -g
        out = lfilter(b, a, out)
    if damp: out = lowpass(out, damp)
    return sig * (1 - mixv) + out * mixv


def env_adsr(n, a=0.01, d=0.1, s=0.7, r=0.2):
    t = np.arange(n) / RATE
    dur = n / RATE
    e = np.where(t < a, t / a, np.where(t < a + d, 1 - (1 - s) * (t - a) / d, s))
    return e * np.clip((dur - t) / r, 0, 1)


def noise(dur, seed=1): return np.random.default_rng(seed).normal(0, 1, int(RATE * dur))


def write_wav(path, sig, peak=0.62):
    sig = np.asarray(sig, np.float64)
    # trim the silent end of reverb tails
    nz = np.nonzero(np.abs(sig) > np.abs(sig).max() * 0.004)[0]
    if len(nz): sig = sig[:min(len(sig), nz[-1] + int(RATE * 0.05))]
    m = np.abs(sig).max()
    if m > 0: sig = sig / m * peak
    n = len(sig)
    f = np.ones(n)
    k = min(48, n // 4)
    f[:k] = np.linspace(0, 1, k)
    f[-k * 4:] *= np.linspace(1, 0, k * 4)
    data = (np.clip(sig * f, -1, 1) * 32767).astype('<i2').tobytes()
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'wb') as fh:
        fh.write(b'RIFF' + struct.pack('<I', 36 + len(data)) + b'WAVE')
        fh.write(b'fmt ' + struct.pack('<IHHIIHH', 16, 1, 1, RATE, RATE * 2, 2, 16))
        fh.write(b'data' + struct.pack('<I', len(data)) + data)


# ---------------------------------------------------------------- instruments
def sine(f, dur, decay=None, attack=0.004):
    t = T(dur)
    s = np.sin(2 * math.pi * f * t)
    e = np.exp(-t / decay) if decay else np.ones_like(t)
    return s * e * (1 - np.exp(-t / attack))


def bell(f, dur=1.2, decay=0.5, bright=1.0):
    t = T(dur)
    s = np.zeros_like(t)
    for ratio, amp, dk in ((1.0, 1.0, 1.0), (2.0, 0.35, 0.6), (2.76, 0.30 * bright, 0.45), (5.40, 0.14 * bright, 0.25)):
        if f * ratio < RATE / 2.2: s += amp * np.sin(2 * math.pi * f * ratio * t) * np.exp(-t / (decay * dk))
    return s * (1 - np.exp(-t / 0.002))


def marimba(f, dur=0.9, decay=0.25):
    t = T(dur)
    s = np.sin(2 * math.pi * f * t) * np.exp(-t / decay)
    if f * 3.93 < RATE / 2.2: s += 0.25 * np.sin(2 * math.pi * f * 3.93 * t) * np.exp(-t / (decay * 0.25))
    return s * (1 - np.exp(-t / 0.0015))


def pluck(f, dur=0.8, decay=0.22, soft=1.0):
    t = T(dur)
    s = np.sin(2 * math.pi * f * t) + 0.18 * soft * np.sin(2 * math.pi * f * 2 * t) * np.exp(-t / (decay * 0.5))
    return s * np.exp(-t / decay) * (1 - np.exp(-t / 0.006))


def fm(f, dur=1.0, ratio=1.0, index=2.0, decay=0.4, idecay=0.25, attack=0.003):
    """two-operator FM, the 90s sound card's voice"""
    t = T(dur)
    mod = index * np.exp(-t / idecay) * np.sin(2 * math.pi * f * ratio * t)
    return np.sin(2 * math.pi * f * t + mod) * np.exp(-t / decay) * (1 - np.exp(-t / attack))


def epiano(f, dur=1.2, decay=0.6):
    return fm(f, dur, 1.0, 1.6, decay, 0.3) * 0.8 + fm(f, dur, 14.0, 0.4, decay * 0.3, 0.05) * 0.2


def strings(freqs, dur, attack=0.6, release=0.8, bright=2500):
    """a detuned saw-ish pad"""
    t = T(dur)
    s = np.zeros_like(t)
    for f in freqs:
        for det in (-0.004, 0.0, 0.004):
            ph = 2 * math.pi * f * (1 + det) * t
            for h, g in ((1, 1.0), (2, 0.45), (3, 0.25), (4, 0.14), (5, 0.08)):
                if f * h < RATE / 2.2: s += np.sin(ph * h + det * 50) * g
    s = lowpass(lowpass(s, bright), bright)
    e = np.clip(t / attack, 0, 1) ** 1.6 * np.clip((dur - t) / release, 0, 1)
    return s * e / (len(freqs) * 3)


def pad(freqs, dur, attack=0.8, release=1.0, shimmer=0.0):
    t = T(dur)
    s = np.zeros_like(t)
    for f in freqs:
        for det in (-0.002, 0.002):
            s += np.sin(2 * math.pi * f * (1 + det) * t) + 0.25 * np.sin(4 * math.pi * f * (1 + det) * t)
            if shimmer: s += shimmer * np.sin(2 * math.pi * f * 4 * t) * (0.5 + 0.5 * np.sin(2 * math.pi * 3 * t + f))
    e = np.clip(t / attack, 0, 1) ** 1.5 * np.clip((dur - t) / release, 0, 1)
    return s * e / (len(freqs) * 2)


def glide(f0, f1, dur, decay=None, wave='sine'):
    t = T(dur)
    f = f0 * (f1 / f0) ** (t / dur)
    ph = 2 * math.pi * np.cumsum(f) / RATE
    s = np.sin(ph) if wave == 'sine' else lowpass(np.sign(np.sin(ph)), 4000)
    e = np.sin(np.pi * np.clip(t / dur, 0, 1)) if decay is None else np.exp(-t / decay) * (1 - np.exp(-t / 0.003))
    return s * e


def whoosh(dur, f0, f1, seed=3, q=1.0):
    """filtered noise sweeping from f0 to f1 (a swish)"""
    n = noise(dur, seed)
    t = T(dur)
    out = np.zeros_like(n)
    y = 0.0
    fc = f0 * (f1 / f0) ** (t / dur)
    a = np.exp(-2 * math.pi * fc / RATE)
    for i in range(len(n)):                       # one-pole with a moving corner
        y = (1 - a[i]) * n[i] + a[i] * y
        out[i] = y
    out = highpass(out, max(80, min(f0, f1) * 0.4))
    return out * np.sin(np.pi * t / dur) ** q


def tick(f=2400, dur=0.03, decay=0.004):
    t = T(dur)
    return np.sin(2 * math.pi * f * t) * np.exp(-t / decay)


def wood(f=900, dur=0.12):
    """a wooden block"""
    t = T(dur)
    return (np.sin(2 * math.pi * f * t) + 0.5 * np.sin(2 * math.pi * f * 2.57 * t)) * np.exp(-t / 0.025) * (1 - np.exp(-t / 0.0008))


def guitar(f, dur=1.6, bright=0.5, seed=1):
    """Karplus-Strong plucked string"""
    p = max(2, int(RATE / f))
    rng = np.random.default_rng(seed)
    buf = lowpass(rng.uniform(-1, 1, p), 2000 + 6000 * bright)
    n = int(RATE * dur)
    out = np.zeros(n)
    for i in range(n):
        v = buf[i % p]
        out[i] = v
        buf[i % p] = 0.996 * 0.5 * (v + buf[(i + 1) % p])
    return out


def bird(f0, dur=0.12, seed=1):
    """a chirp: a fast sweep with a warble"""
    t = T(dur)
    rng = np.random.default_rng(seed)
    f = f0 * (1 + 0.35 * np.sin(np.pi * t / dur) + 0.06 * np.sin(2 * math.pi * rng.uniform(40, 70) * t))
    ph = 2 * math.pi * np.cumsum(f) / RATE
    return np.sin(ph) * np.sin(np.pi * t / dur) ** 2


def birdsong(start=0.0, count=5, base=2800, seed=4):
    rng = np.random.default_rng(seed)
    parts, t = [], start
    for i in range(count):
        parts.append((t, bird(base * rng.uniform(0.85, 1.25), rng.uniform(0.06, 0.13), seed + i) * rng.uniform(0.5, 1)))
        t += rng.uniform(0.07, 0.16)
    return parts


def bubble(f, dur=0.09, seed=0):
    """a bubble: a sine rising quickly, gone at once"""
    t = T(dur)
    fr = f * (1 + 2.5 * t / dur)
    ph = 2 * math.pi * np.cumsum(fr) / RATE
    return np.sin(ph) * np.exp(-t / (dur * 0.35)) * (1 - np.exp(-t / 0.002))


def bubbles(count, start, span, lo=500, hi=1400, seed=2):
    rng = np.random.default_rng(seed)
    return [(start + rng.uniform(0, span), bubble(rng.uniform(lo, hi), rng.uniform(0.05, 0.11)) * rng.uniform(0.3, 0.9))
            for _ in range(count)]


def swell(dur, lo=200, hi=900, seed=5):
    """the sea's swell: low noise rising and falling"""
    t = T(dur)
    n = lowpass(lowpass(noise(dur, seed), hi), hi)
    return highpass(n, lo * 0.3) * np.sin(np.pi * t / dur) ** 1.5


def wind(dur, seed=6, hz=1200):
    t = T(dur)
    n = lowpass(lowpass(noise(dur, seed), hz), hz)
    return n * (0.6 + 0.4 * np.sin(2 * math.pi * 0.7 * t + 1)) * np.sin(np.pi * t / dur)


def crumple(dur=0.5, seed=7, hz=(1500, 5000)):
    buf = silence(dur + 0.1)
    rng = np.random.default_rng(seed)
    for i in range(14):
        b = noise(0.03, seed=i + seed) * np.exp(-T(0.03) / 0.008)
        place(buf, lowpass(b, rng.uniform(*hz)) * rng.uniform(0.3, 1.0), rng.uniform(0, dur * 0.7))
    return buf


def seq(notes, inst, **kw):
    return mix([(t, inst(f, **kw) * g) for t, f, g in notes])


# ---------------------------------------------------------------- Fluent (Default)
def fluent():
    P = lambda notes, **kw: reverb(seq(notes, pluck, **kw), 0.45, 1.5)
    o = {}
    # startup: a pad blooms under four rising plucks in E, then a high sparkle
    st = mix([(0.0, pad([N('E3'), N('B3'), N('E4'), N('G#4')], 3.4, 1.2, 1.4, 0.15) * 0.9)] +
             [(0.25 + i * 0.22, pluck(N(n), 1.8, 0.7) * g) for i, (n, g) in enumerate((('E4', .5), ('B4', .55), ('E5', .6), ('G#5', .55)))] +
             [(1.25, pluck(N('B5'), 1.6, 0.8) * 0.4), (1.25, pluck(N('E6'), 1.6, 0.8) * 0.25)])
    o['STARTUP'] = reverb(st, 0.5, 1.6)
    o['LOGON'] = P([(0.0, N('E4'), 0.6), (0.12, N('B4'), 0.6), (0.24, N('E5'), 0.7), (0.36, N('G#5'), 0.6), (0.36, N('E4'), 0.3)], dur=1.6, decay=0.55)
    o['LOGOFF'] = P([(0.0, N('B4'), 0.6), (0.14, N('E4'), 0.6)], dur=1.0, decay=0.4)
    o['SHUTDOWN'] = P([(0.0, N('G#5'), 0.6), (0.15, N('E5'), 0.6), (0.30, N('B4'), 0.65), (0.48, N('E4'), 0.8)], dur=1.5, decay=0.55)
    o['CRITICAL'] = P([(0.0, N('C#5'), 0.8), (0.12, N('G4'), 0.8)], dur=0.7, decay=0.22)
    o['EXCLAIM'] = P([(0.0, N('A5'), 0.7), (0.0, N('E5'), 0.4)], dur=0.7, decay=0.22)
    o['ASTERISK'] = P([(0.0, N('E5'), 0.6), (0.09, N('A5'), 0.6)], dur=0.7, decay=0.22)
    o['QUESTION'] = P([(0.0, N('B4'), 0.6), (0.09, N('E5'), 0.6), (0.18, N('F#5'), 0.6)], dur=0.7, decay=0.22)
    o['DING'] = P([(0.0, N('B5'), 0.7)], dur=0.6, decay=0.18)
    o['NOTIFY'] = P([(0.0, N('E5'), 0.5), (0.08, N('B5'), 0.6)], dur=0.8, decay=0.28)
    o['RECYCLE'] = reverb(lowpass(noise(0.3, 9), 1800) * np.exp(-T(0.3) / 0.07), 0.3)
    o['NAVIGATE'] = tick(1700, 0.03) * 0.6
    o['MENU'] = tick(1200, 0.04) * 0.5
    return o


# ---------------------------------------------------------------- Kid's Toy
def play():
    K = lambda notes, **kw: reverb(seq(notes, marimba, **kw), 0.3, 1.0)
    B = lambda notes, **kw: reverb(seq(notes, bell, **kw), 0.35, 1.0)
    o = {}
    # startup: a bouncy marimba run up a major scale, a warm chord blooming under bells
    run = [(i * 0.09, marimba(N(n), 1.0, 0.3) * 0.6) for i, n in enumerate(['C5', 'D5', 'E5', 'G5', 'A5', 'C6'])]
    o['STARTUP'] = reverb(mix(run + [(0.55, strings([N('C4'), N('E4'), N('G4'), N('C5')], 2.8, 0.25, 1.4, 3200) * 1.4),
                                    (0.55, bell(N('E6'), 2.0, 0.8) * 0.35), (0.80, bell(N('G6'), 1.8, 0.8) * 0.3),
                                    (1.05, bell(N('C7'), 1.8, 0.9) * 0.25)]), 0.35, 1.2)
    logon = K([(0.0, N('C5'), 0.7), (0.11, N('E5'), 0.7), (0.22, N('G5'), 0.7), (0.33, N('C6'), 0.8)], dur=1.2, decay=0.4)
    o['LOGON'] = reverb(mix([(0, logon), (0.33, sum(bell(N(n), 1.4, 0.6) for n in ('C4', 'E4', 'G4', 'C5')) * 0.25)]), 0.35, 1.2)
    o['LOGOFF'] = K([(0.0, N('G5'), 0.7), (0.11, N('E5'), 0.7), (0.22, N('C5'), 0.7)], dur=0.8, decay=0.3)
    o['SHUTDOWN'] = B([(0.0, N('C6'), 0.6), (0.14, N('G5'), 0.6), (0.28, N('E5'), 0.6), (0.42, N('C5'), 0.7), (0.42, N('C4'), 0.4)], dur=1.4, decay=0.55)
    o['CRITICAL'] = K([(0.0, N('F4'), 1.0), (0.13, N('B3'), 1.0)], dur=0.6, decay=0.2)
    o['EXCLAIM'] = K([(0.0, N('A5'), 0.9), (0.1, N('F5'), 0.7)], dur=0.5, decay=0.18)
    o['ASTERISK'] = B([(0.0, N('G5'), 0.7), (0.1, N('C6'), 0.7)], dur=0.7, decay=0.28)
    o['QUESTION'] = K([(0.0, N('C5'), 0.7), (0.1, N('F5'), 0.7), (0.2, N('A5'), 0.7)], dur=0.5, decay=0.18)
    o['DING'] = B([(0.0, N('G5'), 0.8)], dur=0.6, decay=0.22)
    o['NOTIFY'] = K([(0.0, N('E5'), 0.7), (0.09, N('G5'), 0.7), (0.18, N('C6'), 0.8)], dur=0.6, decay=0.22)
    o['RECYCLE'] = reverb(lowpass(noise(0.4, 11), 2500) * np.exp(-T(0.4) / 0.1), 0.25)
    o['NAVIGATE'] = tick(2100, 0.03) * 0.7
    o['MINIMIZE'] = glide(800, 420, 0.13)
    o['MAXIMIZE'] = glide(420, 800, 0.13)
    o['MENU'] = tick(1500, 0.04) * 0.6
    return o


# ---------------------------------------------------------------- Classic (the 90s)
def classic():
    o = {}
    R = lambda s, m=0.3: reverb(s, m, 1.1, 5000)
    # startup: a sweeping synth-string swell, an FM bell motif over it and a soft cymbal-like wash
    sw = strings([N('F3'), N('C4'), N('A4'), N('F5')], 4.0, 1.0, 1.5, 2200) * 1.6
    sw2 = strings([N('Bb2'), N('F3'), N('D4')], 4.0, 1.4, 1.5, 1500) * 0.9
    motif = [(0.6, fm(N('C6'), 2.0, 3.5, 2.2, 0.9, 0.4) * 0.35), (0.95, fm(N('A5'), 2.0, 3.5, 2.2, 0.9, 0.4) * 0.35),
             (1.3, fm(N('F5'), 2.2, 3.5, 2.2, 1.0, 0.4) * 0.35), (1.65, fm(N('C6'), 2.4, 3.5, 2.4, 1.2, 0.5) * 0.4),
             (1.65, fm(N('F4'), 2.4, 1.0, 1.4, 1.2, 0.5) * 0.3)]
    wash = highpass(lowpass(noise(2.5, 8), 7000), 3000) * np.exp(-T(2.5) / 0.7) * (1 - np.exp(-T(2.5) / 0.4)) * 0.12
    o['STARTUP'] = R(mix([(0, sw), (0.4, sw2), (1.6, wash)] + motif), 0.35)
    # logon: a short brassy FM fanfare (rising fourths)
    brass = lambda f, d=0.5: fm(f, d, 1.0, 3.0, 0.5, 0.15, 0.02) * env_adsr(int(RATE * d), 0.02, 0.1, 0.8, 0.12)
    o['LOGON'] = R(mix([(0, brass(N('C5'), 0.18) * 0.7), (0.16, brass(N('F5'), 0.18) * 0.7), (0.32, brass(N('A5'), 0.9)),
                        (0.32, brass(N('F4'), 0.9) * 0.5), (0.32, brass(N('C5'), 0.9) * 0.5)]))
    o['LOGOFF'] = R(mix([(0, epiano(N('A4'), 1.0) * 0.7), (0.18, epiano(N('F4'), 1.2) * 0.7)]))
    o['SHUTDOWN'] = R(mix([(0, strings([N('F4'), N('A4'), N('C5')], 2.6, 0.2, 1.6, 2500)),
                           (0.0, epiano(N('C6'), 1.4) * 0.4), (0.3, epiano(N('A5'), 1.4) * 0.4), (0.6, epiano(N('F5'), 1.6) * 0.4),
                           (0.9, epiano(N('C5'), 2.0) * 0.5)]))
    o['CRITICAL'] = R(mix([(0, fm(N('D3'), 0.6, 1.41, 4, 0.25, 0.1) * 0.9), (0, fm(N('G#3'), 0.6, 1.41, 3, 0.25, 0.1) * 0.6)]), 0.2)
    # the "chord": a bright FM electric piano triad
    o['EXCLAIM'] = R(sum(epiano(N(n), 0.9, 0.35) for n in ('C5', 'E5', 'G5')) * 0.5)
    o['ASTERISK'] = R(mix([(0, fm(N('E6'), 1.0, 3.5, 2, 0.4, 0.2) * 0.6), (0.06, fm(N('B6'), 1.0, 3.5, 1.5, 0.35, 0.2) * 0.4)]))
    o['QUESTION'] = R(sum(epiano(N(n), 0.9, 0.35) for n in ('D5', 'G5', 'B5')) * 0.5)
    o['DING'] = R(fm(N('A5'), 0.8, 3.5, 2.0, 0.28, 0.12))
    o['NOTIFY'] = R(mix([(0, fm(N('G5'), 0.6, 3.5, 2, 0.25, 0.12) * 0.6), (0.1, fm(N('D6'), 0.8, 3.5, 2, 0.3, 0.12) * 0.6)]))
    o['RECYCLE'] = R(crumple(0.5, 21, (1200, 4000)), 0.15)
    o['NAVIGATE'] = tick(1600, 0.035, 0.006) * 0.7
    o['MINIMIZE'] = whoosh(0.22, 3000, 600, 31) * 0.6
    o['MAXIMIZE'] = whoosh(0.22, 600, 3000, 32) * 0.6
    o['MENU'] = tick(1100, 0.03, 0.005) * 0.4
    o['OPEN'] = R(fm(N('E5'), 0.25, 2.0, 1.5, 0.08, 0.05) * 0.6, 0.15)
    o['CLOSE'] = R(fm(N('B4'), 0.25, 2.0, 1.5, 0.08, 0.05) * 0.6, 0.15)
    return o


# ---------------------------------------------------------------- Aero (light and open)
def aero():
    o = {}
    R = lambda s, m=0.42, sz=1.5: reverb(s, m, sz, 7000)
    water = lambda dur, seed=12: highpass(lowpass(noise(dur, seed), 5000), 1500) * (0.5 + 0.5 * np.abs(np.sin(2 * math.pi * 3.3 * T(dur)))) * np.sin(np.pi * T(dur) / dur) * 0.05
    drop = lambda f: bubble(f, 0.07) * 0.5
    # startup: a bright open pad (Gmaj9), a glassy rising motif, water and a bird far away
    o['STARTUP'] = R(mix([(0, pad([N('G3'), N('D4'), N('A4'), N('B4'), N('F#5')], 4.0, 1.4, 1.6, 0.2) * 1.1),
                          (0.2, water(3.4)), (2.3, bird(3600, 0.12, 3) * 0.12), (2.45, bird(4000, 0.09, 4) * 0.1)] +
                         [(0.35 + i * 0.28, bell(N(n), 2.0, 0.9, 0.6) * g) for i, (n, g) in
                          enumerate((('D5', .4), ('G5', .42), ('A5', .42), ('D6', .45)))] +
                         [(1.55, bell(N('F#6'), 2.0, 1.0, 0.5) * 0.22)]))
    o['LOGON'] = R(mix([(0, pad([N('G4'), N('D5'), N('B5')], 1.8, 0.5, 1.0) * 0.6)] +
                       [(0.1 + i * 0.13, bell(N(n), 1.4, 0.6, 0.6) * 0.5) for i, n in enumerate(['D5', 'G5', 'B5', 'D6'])]))
    o['LOGOFF'] = R(mix([(0, bell(N('B5'), 1.2, 0.5, 0.6) * 0.5), (0.16, bell(N('G5'), 1.2, 0.5, 0.6) * 0.5),
                         (0.32, bell(N('D5'), 1.4, 0.6, 0.6) * 0.5)]))
    o['SHUTDOWN'] = R(mix([(0, pad([N('G3'), N('D4'), N('B4')], 2.6, 0.3, 1.6) * 0.7)] +
                          [(i * 0.2, bell(N(n), 1.8, 0.8, 0.6) * 0.45) for i, n in enumerate(['D6', 'B5', 'G5', 'D5'])]))
    o['CRITICAL'] = R(mix([(0, bell(N('F#4'), 0.9, 0.35) * 0.9), (0.13, bell(N('C4'), 1.0, 0.4) * 0.9)]), 0.3)
    o['EXCLAIM'] = R(mix([(0, bell(N('D6'), 0.9, 0.35, 0.8) * 0.8), (0, bell(N('A5'), 0.9, 0.35) * 0.4)]), 0.35)
    o['ASTERISK'] = R(mix([(0, bell(N('G5'), 0.9, 0.35) * 0.7), (0.1, bell(N('D6'), 0.9, 0.35) * 0.6), (0.05, drop(1400))]), 0.35)
    o['QUESTION'] = R(mix([(0, bell(N('D5'), 0.8, 0.3) * 0.6), (0.1, bell(N('G5'), 0.8, 0.3) * 0.6), (0.2, bell(N('A5'), 0.9, 0.3) * 0.6)]), 0.35)
    o['DING'] = R(bell(N('B5'), 0.7, 0.25, 0.7), 0.3)
    o['NOTIFY'] = R(mix([(0, bell(N('D6'), 0.8, 0.3, 0.6) * 0.5), (0.08, bell(N('G6'), 0.9, 0.35, 0.5) * 0.45), (0.04, drop(1700))]), 0.4)
    o['RECYCLE'] = R(mix([(0, crumple(0.45, 41, (2000, 6000)) * 0.6), (0.3, drop(900))]), 0.2)       # leaves, then a droplet
    o['NAVIGATE'] = drop(1500) * 0.7
    o['MINIMIZE'] = whoosh(0.2, 4000, 1200, 42) * 0.35
    o['MAXIMIZE'] = whoosh(0.2, 1200, 4000, 43) * 0.35
    o['MENU'] = tick(2600, 0.025) * 0.35
    return o


# ---------------------------------------------------------------- Metro (Windows 8 era)
def metro():
    o = {}
    def tone(f, dur=0.18, decay=0.06):
        t = T(dur)
        return (np.sin(2 * math.pi * f * t) + 0.3 * np.sin(2 * math.pi * f * 3 * t) * np.exp(-t / 0.01)) * np.exp(-t / decay)
    Tn = lambda notes, **kw: reverb(seq(notes, tone, **kw), 0.12, 0.6)
    # startup: three crisp digital notes and a clean shimmering chord, short and modern
    o['STARTUP'] = reverb(mix([(0, tone(N('D5'), 0.5, 0.15) * 0.6), (0.14, tone(N('A5'), 0.5, 0.15) * 0.6),
                               (0.28, tone(N('E6'), 0.6, 0.2) * 0.6),
                               (0.42, pad([N('D4'), N('A4'), N('E5'), N('F#5')], 2.2, 0.15, 1.2, 0.3) * 0.9)]), 0.25, 0.9)
    o['LOGON'] = Tn([(0.0, N('D5'), 0.7), (0.10, N('A5'), 0.7), (0.20, N('D6'), 0.8)], dur=0.8, decay=0.22)
    o['LOGOFF'] = Tn([(0.0, N('A5'), 0.7), (0.10, N('D5'), 0.7)], dur=0.5, decay=0.14)
    o['SHUTDOWN'] = Tn([(0.0, N('D6'), 0.7), (0.11, N('A5'), 0.7), (0.22, N('F#5'), 0.7), (0.33, N('D5'), 0.8)], dur=0.8, decay=0.28)
    o['CRITICAL'] = Tn([(0.0, N('F4'), 0.9), (0.10, N('C4'), 0.9)], dur=0.3, decay=0.09)
    o['EXCLAIM'] = Tn([(0.0, N('C6'), 0.8), (0.08, N('C6'), 0.6)], dur=0.2, decay=0.05)
    o['ASTERISK'] = Tn([(0.0, N('A5'), 0.7)], dur=0.25, decay=0.08)
    o['QUESTION'] = Tn([(0.0, N('D5'), 0.7), (0.09, N('G5'), 0.7)], dur=0.22, decay=0.07)
    o['DING'] = Tn([(0.0, N('E6'), 0.6)], dur=0.2, decay=0.06)
    o['NOTIFY'] = Tn([(0.0, N('F#5'), 0.6), (0.07, N('C#6'), 0.6), (0.14, N('F#6'), 0.5)], dur=0.25, decay=0.08)
    o['RECYCLE'] = lowpass(noise(0.18, 3), 3000) * np.exp(-T(0.18) / 0.04)
    o['NAVIGATE'] = tick(3000, 0.02) * 0.5
    o['MENU'] = tick(2200, 0.025) * 0.4
    return o


# ---------------------------------------------------------------- Metro 2015 (Windows 10 era)
def metro15():
    o = {}
    def mglass(f, dur=0.9, decay=0.3):        # marimba body with a glassy overtone
        return marimba(f, dur, decay) * 0.8 + bell(f * 2, dur, decay * 0.6, 0.4) * 0.25
    M = lambda notes, **kw: reverb(seq(notes, mglass, **kw), 0.35, 1.2, 6000)
    o['STARTUP'] = reverb(mix([(0, pad([N('Eb4'), N('Bb4'), N('G5')], 3.0, 0.6, 1.4) * 0.8)] +
                              [(0.1 + i * 0.16, mglass(N(n), 1.4, 0.45) * 0.55) for i, n in enumerate(['Bb4', 'Eb5', 'G5', 'Bb5'])] +
                              [(0.85, mglass(N('Eb6'), 1.6, 0.6) * 0.4)]), 0.4, 1.3, 6000)
    o['LOGON'] = M([(0.0, N('Eb5'), 0.6), (0.12, N('G5'), 0.6), (0.24, N('Bb5'), 0.7)], dur=1.0, decay=0.35)
    o['LOGOFF'] = M([(0.0, N('Bb5'), 0.6), (0.13, N('Eb5'), 0.6)], dur=0.8, decay=0.3)
    o['SHUTDOWN'] = M([(0.0, N('Bb5'), 0.6), (0.14, N('G5'), 0.6), (0.28, N('Eb5'), 0.65), (0.42, N('Bb4'), 0.7)], dur=1.2, decay=0.45)
    o['CRITICAL'] = M([(0.0, N('E4'), 0.9), (0.12, N('Bb3'), 0.9)], dur=0.6, decay=0.2)
    o['EXCLAIM'] = M([(0.0, N('F5'), 0.8), (0.0, N('C5'), 0.4)], dur=0.6, decay=0.2)
    o['ASTERISK'] = M([(0.0, N('C5'), 0.6), (0.09, N('G5'), 0.6)], dur=0.6, decay=0.2)
    o['QUESTION'] = M([(0.0, N('Bb4'), 0.6), (0.09, N('Eb5'), 0.6), (0.18, N('F5'), 0.6)], dur=0.6, decay=0.2)
    o['DING'] = M([(0.0, N('G5'), 0.7)], dur=0.6, decay=0.2)
    o['NOTIFY'] = M([(0.0, N('Bb5'), 0.6), (0.11, N('Eb6'), 0.6)], dur=0.7, decay=0.25)        # the notification's two notes
    o['RECYCLE'] = reverb(lowpass(noise(0.3, 15), 2200) * np.exp(-T(0.3) / 0.07), 0.25)
    o['NAVIGATE'] = tick(1900, 0.03) * 0.55
    o['MENU'] = tick(1400, 0.03) * 0.4
    return o


# ---------------------------------------------------------------- Space
def space():
    o = {}
    R = lambda s, m=0.45, sz=2.0: reverb(s, m, sz, 4500)
    def drone(freqs, dur, sweep=(300, 3000)):
        t = T(dur)
        s = strings(freqs, dur, 1.2, 1.4, 6000) * 2
        lfo = sweep[0] * (sweep[1] / sweep[0]) ** (0.5 - 0.5 * np.cos(2 * math.pi * t / dur))
        out = np.zeros_like(s); y = 0.0; a = np.exp(-2 * math.pi * lfo / RATE)
        for i in range(len(s)): y = (1 - a[i]) * s[i] + a[i] * y; out[i] = y
        return out
    ping = lambda f, d=1.2: sine(f, d, 0.25) * 0.6 + sine(f * 2.01, d, 0.1) * 0.15
    blip = lambda f, d=0.06: sine(f, d, 0.02) * (1 + 0.3 * np.sign(np.sin(2 * math.pi * 40 * T(d))))
    o['STARTUP'] = R(mix([(0, drone([N('A1'), N('E2'), N('A2'), N('E3')], 4.0)), (0.6, glide(200, 1600, 2.0) * 0.12),
                          (1.2, ping(N('E6'))), (1.9, ping(N('B6')) * 0.8),
                          (0.2, pad([N('A4'), N('E5'), N('B5')], 3.6, 1.6, 1.4, 0.6) * 0.5)]))
    o['LOGON'] = R(mix([(0, glide(220, 880, 0.6) * 0.4), (0.45, ping(N('A5'))), (0.6, ping(N('E6')) * 0.7)]))
    o['LOGOFF'] = R(mix([(0, ping(N('E6')) * 0.7), (0.18, ping(N('A5'))), (0.2, glide(880, 220, 0.6) * 0.35)]))
    o['SHUTDOWN'] = R(mix([(0, drone([N('A2'), N('E3')], 2.6, (2500, 300)) * 0.9), (0.1, glide(1200, 150, 2.0) * 0.25),
                           (0.0, ping(N('B6'))), (0.4, ping(N('E6')) * 0.8)]))
    o['CRITICAL'] = R(mix([(0, glide(400, 90, 0.5, 0.25, 'square') * 0.6), (0.0, sine(55, 0.6, 0.3) * 0.6)]), 0.3)
    o['EXCLAIM'] = R(mix([(0, blip(1800)), (0.09, blip(1800)), (0.18, blip(2400))]), 0.3)
    o['ASTERISK'] = R(ping(N('D6'), 0.9), 0.4)
    o['QUESTION'] = R(mix([(0, blip(1200)), (0.08, blip(1600)), (0.16, glide(1600, 2600, 0.15, 0.08))]), 0.35)
    o['DING'] = R(ping(N('A6'), 0.7), 0.35)
    o['NOTIFY'] = R(mix([(0, ping(N('E6'), 0.8) * 0.7), (0.1, ping(N('A6'), 0.9) * 0.6)]), 0.4)
    o['RECYCLE'] = R(mix([(0, whoosh(0.5, 300, 4000, 51) * 0.7), (0.3, glide(2000, 200, 0.3, 0.1) * 0.3)]), 0.3)
    o['NAVIGATE'] = blip(2200, 0.03) * 0.6
    o['MINIMIZE'] = glide(1400, 300, 0.18, 0.1) * 0.5
    o['MAXIMIZE'] = glide(300, 1400, 0.18, 0.1) * 0.5
    o['MENU'] = blip(1600, 0.025) * 0.4
    o['OPEN'] = R(glide(500, 1500, 0.15, 0.06) * 0.5, 0.25)
    o['CLOSE'] = R(glide(1500, 500, 0.15, 0.06) * 0.5, 0.25)
    return o


# ---------------------------------------------------------------- Underwater
def sea():
    o = {}
    R = lambda s, m=0.5, sz=2.2: reverb(s, m, sz, 2500)          # dark, big, damp: under water
    sonar = lambda f=N('E5'), d=1.4: lowpass(sine(f, d, 0.45) + 0.2 * sine(f * 2, d, 0.15), 3000)
    whale = lambda f0, f1, d: lowpass(glide(f0, f1, d), 1500) * 0.6
    o['STARTUP'] = R(mix([(0, swell(4.0, 150, 600) * 0.7), (0.2, pad([N('D3'), N('A3'), N('F4')], 3.8, 1.5, 1.5) * 0.7),
                          (0.9, whale(180, 320, 1.4)), (2.0, whale(320, 240, 1.2) * 0.8), (1.5, sonar() * 0.6)] +
                         bubbles(16, 0.1, 3.4, seed=61)))
    o['LOGON'] = R(mix([(0, sonar(N('A4'))), (0.25, sonar(N('E5')) * 0.8)] + bubbles(8, 0.0, 0.8, seed=62)))
    o['LOGOFF'] = R(mix([(0, sonar(N('E5')) * 0.8), (0.25, sonar(N('A4')))] + bubbles(5, 0.1, 0.5, seed=63)))
    o['SHUTDOWN'] = R(mix([(0, swell(2.6, 150, 500) * 0.6), (0.2, whale(300, 160, 1.6)), (0.0, sonar(N('D5')) * 0.7)] +
                          bubbles(10, 0.0, 1.5, 700, 1600, 64)))
    o['CRITICAL'] = R(mix([(0, lowpass(sine(N('D3'), 0.8, 0.3) + 0.4 * sine(N('G#3'), 0.8, 0.25), 900))] + bubbles(6, 0.05, 0.3, 300, 700, 65)), 0.4)
    o['EXCLAIM'] = R(mix([(0, sonar(N('C6'), 0.6)), (0.12, sonar(N('C6'), 0.6) * 0.7)]), 0.4)
    o['ASTERISK'] = R(mix([(0, sonar(N('G5'), 0.8))] + bubbles(3, 0.05, 0.2, seed=66)), 0.45)
    o['QUESTION'] = R(mix([(0, sonar(N('D5'), 0.6) * 0.8), (0.12, sonar(N('A5'), 0.8) * 0.8)]), 0.45)
    o['DING'] = R(mix(bubbles(3, 0.0, 0.12, 800, 1500, 67)), 0.4)
    o['NOTIFY'] = R(mix([(0, sonar(N('B5'), 0.8) * 0.7)] + bubbles(6, 0.0, 0.3, 900, 1800, 68)), 0.45)
    o['RECYCLE'] = R(mix([(0, swell(0.6, 200, 900) * 0.8)] + bubbles(12, 0.1, 0.4, 400, 1200, 69)), 0.3)
    o['NAVIGATE'] = bubble(1200, 0.06) * 0.8
    o['MINIMIZE'] = mix(bubbles(4, 0, 0.12, 1200, 1600, 70)) * 0.5
    o['MAXIMIZE'] = mix(bubbles(4, 0, 0.12, 600, 900, 71)) * 0.5
    o['MENU'] = bubble(900, 0.05) * 0.5
    return o


# ---------------------------------------------------------------- Field
def field():
    o = {}
    R = lambda s, m=0.25, sz=0.9: reverb(s, m, sz, 6000)
    G = lambda f, d=1.6, s=1: guitar(f, d, 0.5, s)
    strum = lambda notes, at=0.0, gap=0.025, g=0.5: [(at + i * gap, G(N(n), 1.8, i + 7) * g) for i, n in enumerate(notes)]
    # startup: a warm open G chord strummed, a little melody, birds and a breeze across the field
    o['STARTUP'] = R(mix([(0, wind(4.0, 6, 900) * 0.25)] + strum(['G2', 'D3', 'G3', 'B3', 'D4', 'G4'], 0.15) +
                         strum(['C3', 'G3', 'C4', 'E4', 'G4'], 1.25, 0.03, 0.4) +
                         [(2.1, G(N('D5'), 1.6, 3) * 0.5), (2.35, G(N('B4'), 1.6, 4) * 0.45), (2.6, G(N('G4'), 1.8, 5) * 0.5)] +
                         birdsong(0.7, 4, 3000, 81) + birdsong(2.9, 3, 3400, 82)))
    o['LOGON'] = R(mix(strum(['G3', 'B3', 'D4', 'G4'], 0, 0.04, 0.6) + birdsong(0.4, 3, 3200, 83)))
    o['LOGOFF'] = R(mix([(0, G(N('D4'), 1.2) * 0.6), (0.2, G(N('G3'), 1.4, 2) * 0.6)]))
    o['SHUTDOWN'] = R(mix([(0, wind(2.6, 9, 800) * 0.3)] + strum(['D4', 'B3', 'G3', 'D3', 'G2'], 0.0, 0.09, 0.55) + birdsong(1.0, 2, 2600, 84)))
    o['CRITICAL'] = R(mix([(0, wood(420) * 0.9), (0.12, wood(300) * 0.9)]), 0.15)
    o['EXCLAIM'] = R(mix([(0, wood(1100)), (0.1, wood(1100) * 0.8)]), 0.15)
    o['ASTERISK'] = R(mix(birdsong(0.0, 2, 3600, 85)), 0.2)
    o['QUESTION'] = R(mix([(0, G(N('G4'), 0.8) * 0.6), (0.11, G(N('B4'), 0.8, 2) * 0.6), (0.22, G(N('D5'), 0.9, 3) * 0.6)]))
    o['DING'] = R(mix([(0, G(N('D5'), 0.8) * 0.7)]))
    o['NOTIFY'] = R(mix([(0, G(N('B4'), 0.7) * 0.5), (0.09, G(N('G5'), 0.9, 2) * 0.5)] + birdsong(0.15, 1, 3800, 86)))
    o['RECYCLE'] = R(crumple(0.5, 87, (800, 3000)) * 0.9, 0.15)          # straw being tossed
    o['NAVIGATE'] = wood(1400, 0.06) * 0.6
    o['MINIMIZE'] = whoosh(0.22, 2000, 500, 88) * 0.4
    o['MAXIMIZE'] = whoosh(0.22, 500, 2000, 89) * 0.4
    o['MENU'] = wood(1800, 0.05) * 0.35
    return o


def halve_rate(path):
    """a 44.1 kHz WAV (mono or stereo, 16-bit) rewritten at 22.05 kHz"""
    from scipy.signal import resample_poly
    with open(path, 'rb') as fh: raw = fh.read()
    ch, rate = struct.unpack('<HI', raw[22:28])
    if rate != 44100: return
    i = raw.index(b'data')
    n = struct.unpack('<I', raw[i + 4:i + 8])[0]
    x = np.frombuffer(raw[i + 8:i + 8 + n], '<i2').astype(np.float64).reshape(-1, ch)
    y = resample_poly(x, 1, 2, axis=0)
    data = np.clip(np.round(y), -32768, 32767).astype('<i2').tobytes()
    r = rate // 2
    with open(path, 'wb') as fh:
        fh.write(b'RIFF' + struct.pack('<I', 36 + len(data)) + b'WAVE')
        fh.write(b'fmt ' + struct.pack('<IHHIIHH', 16, 1, ch, r, r * 2 * ch, 2 * ch, 16))
        fh.write(b'data' + struct.pack('<I', len(data)) + data)


# ---------------------------------------------------------------- Apex99 (Apex99's default: the turn of the century)
def apex99():
    """Apex99's own sounds, in the spirit of 2000's: warm pads, a clear piano and bells, every one
       short and clean so it's easy to tell apart"""
    o = {}
    R = lambda s, m=0.3, sz=1.2: reverb(s, m, sz, 7500)
    piano = lambda n, d=1.6, dec=0.7: epiano(N(n), d, dec)
    # startup: an Eb major pad swelling in, a piano rising through the chord, a bright bell on top
    pad1 = pad([N('Eb3'), N('Bb3'), N('G4'), N('Eb5')], 5.2, 1.2, 1.8, shimmer=0.25) * 1.3
    pad2 = pad([N('Ab2'), N('Eb3'), N('C4')], 2.2, 0.8, 1.0) * 0.8
    rise = [(0.55 + i * 0.28, piano(n, 2.8, 1.1) * 0.55) for i, n in enumerate(('Eb4', 'G4', 'Bb4', 'Eb5', 'G5'))]
    top = [(2.0, bell(N('Bb5'), 2.6, 0.9, 0.8) * 0.35), (2.0, bell(N('Eb6'), 2.8, 0.9, 0.6) * 0.3)]
    wash = highpass(lowpass(noise(3.0, 41), 8000), 3500) * np.exp(-T(3.0) / 1.0) * (1 - np.exp(-T(3.0) / 0.5)) * 0.06
    o['STARTUP'] = R(mix([(0, pad2), (0.9, pad1), (1.9, wash)] + rise + top), 0.38, 1.6)
    # shutdown: the piano coming back down over a fading pad
    o['SHUTDOWN'] = R(mix([(0, pad([N('Eb3'), N('Bb3'), N('G4')], 3.4, 0.3, 2.0) * 1.1)] +
                          [(i * 0.32, piano(n, 2.4, 0.9) * 0.6) for i, n in enumerate(('G5', 'Eb5', 'Bb4', 'G4'))] +
                          [(1.3, piano('Eb4', 2.6, 1.2) * 0.5)]), 0.38, 1.5)
    o['LOGON'] = R(mix([(0, piano('Bb4', 1.2) * 0.6), (0.14, piano('Eb5', 1.2) * 0.6), (0.28, bell(N('G5'), 1.4, 0.6) * 0.5)]))
    o['LOGOFF'] = R(mix([(0, piano('G5', 1.2) * 0.6), (0.16, piano('Eb5', 1.2) * 0.6), (0.32, piano('Bb4', 1.6) * 0.6)]))
    # critical stop: a low, firm two-note hit (a fourth apart), clear and short
    hit = lambda n, g: fm(N(n), 0.7, 1.0, 3.2, 0.32, 0.12, 0.004) * g
    o['CRITICAL'] = R(mix([(0, hit('D3', 0.8)), (0, hit('A3', 0.6)), (0, hit('D4', 0.35)), (0.09, hit('G3', 0.7)), (0.09, hit('D4', 0.4))]), 0.22)
    # exclamation: two bright bells, high then lower
    o['EXCLAIM'] = R(mix([(0, bell(N('E6'), 0.9, 0.35, 1.0) * 0.6), (0.13, bell(N('B5'), 1.1, 0.42, 1.0) * 0.6)]), 0.25)
    # error (Asterisk) and question: the "chord": a piano triad with a bell on top
    o['ASTERISK'] = R(mix([(0, sum(piano(n, 1.2, 0.45) for n in ('C5', 'E5', 'G5')) * 0.45), (0, bell(N('C6'), 1.0, 0.4) * 0.3)]), 0.25)
    o['QUESTION'] = R(mix([(0, sum(piano(n, 1.2, 0.45) for n in ('D5', 'F#5', 'A5')) * 0.45), (0.05, bell(N('D6'), 1.0, 0.4) * 0.25)]), 0.25)
    o['DING'] = R(bell(N('A5'), 0.9, 0.32, 1.1) * 0.8, 0.2)
    # notify: a soft two-note marimba, up a fifth
    o['NOTIFY'] = R(mix([(0, marimba(N('G5'), 0.6, 0.22) * 0.7), (0.12, marimba(N('D6'), 0.8, 0.28) * 0.7)]), 0.25)
    o['RECYCLE'] = R(crumple(0.55, 23, (1200, 4500)), 0.15)
    o['NAVIGATE'] = tick(1500, 0.035, 0.006) * 0.6
    o['MINIMIZE'] = whoosh(0.2, 2800, 700, 33) * 0.5
    o['MAXIMIZE'] = whoosh(0.2, 700, 2800, 34) * 0.5
    o['RESTORE'] = whoosh(0.18, 1500, 1000, 35) * 0.4
    o['MENU'] = tick(1100, 0.03, 0.005) * 0.35
    o['OPEN'] = R(marimba(N('E5'), 0.25, 0.08) * 0.5, 0.15)
    o['CLOSE'] = R(marimba(N('B4'), 0.25, 0.08) * 0.5, 0.15)
    return o


SCHEMES = {'APEX99': apex99, 'FLUENT': fluent, 'PLAY': play, 'CLASSIC': classic, 'AERO': aero, 'METRO': metro, 'METRO15': metro15,
           'SPACE': space, 'SEA': sea, 'FIELD': field}


def make(media_dir, folders=None):
    for folder in folders or [k for k in SCHEMES if k != 'METRO15']:
        sounds = SCHEMES[folder]()
        for ev, sig in sounds.items():
            assert ev in EVENTS, ev
            peak = 0.72 if ev in ('STARTUP', 'LOGON', 'SHUTDOWN') else 0.66 if ev == 'LOGOFF' else \
                0.5 if ev in ('MENU', 'NAVIGATE', 'MINIMIZE', 'MAXIMIZE', 'RESTORE', 'OPEN', 'CLOSE') else 0.62
            write_wav(os.path.join(media_dir, folder, ev + '.WAV'), sig, peak)


if __name__ == '__main__':
    make(sys.argv[1], sys.argv[2:] or None)
