#!/usr/bin/env python3
"""
mksounds.py - synthesizes the ApexOS sound schemes (MEDIA\\<SCHEME>\\<EVENT>.WAV).

Three schemes, each a family of event sounds built from the same instrument:

  APEX   ApexOS Default   glassy bells with a soft reverb tail (Aero-like)
  CALM   Calm             wooden marimba and gentle sine glides
  RETRO  Retro            square-wave chip tunes, like a 90s sound card

and (Milestone 27) one per theme family that hasn't got its own, picked with the theme:

  FLUENT Fluent           soft, rounded plucks with an airy tail (the Windows 11 era's feel)
  METRO  Metro            short, clean digital tones, close and dry (Windows 8 / 10)
  PLAY   Kid's Toy        bright, bouncy major chords and a woody pluck (the XP era)

(Aero uses ApexOS Default, Classic uses Retro.)

A scheme leaves an event out when it has no sound for it (the default scheme
is quiet for minimize/maximize, like Windows 7). ApexOS's startup sound isn't a
scheme's (MEDIA\\STARTUP.WAV, from mkassets, like Windows 7's); the schemes have
Logon, Logoff and Exit sounds, three different ones. The default scheme's Logon
is the old boot chime written by mkassets.
"""
import os, math, struct
import numpy as np
from scipy.signal import lfilter

RATE = 44100

EVENTS = ['SHUTDOWN', 'CRITICAL', 'EXCLAIM', 'ASTERISK', 'QUESTION', 'DING', 'NOTIFY',
          'RECYCLE', 'NAVIGATE', 'MINIMIZE', 'MAXIMIZE', 'RESTORE', 'MENU', 'OPEN', 'CLOSE', 'LOGON', 'LOGOFF']


def note(name):
    """'A4' -> Hz"""
    names = {'C': -9, 'D': -7, 'E': -5, 'F': -4, 'G': -2, 'A': 0, 'B': 2}
    semi = names[name[0]]
    rest = name[1:]
    if rest[0] == '#': semi += 1; rest = rest[1:]
    elif rest[0] == 'b': semi -= 1; rest = rest[1:]
    return 440.0 * 2 ** ((semi + (int(rest) - 4) * 12) / 12)


def write_wav(path, sig, peak=0.62):
    """mono or stereo float array -> 16-bit PCM, normalized to `peak`"""
    sig = np.asarray(sig, np.float64)
    m = np.abs(sig).max()
    if m > 0: sig = sig / m * peak
    ch = 1 if sig.ndim == 1 else sig.shape[1]
    # tiny fades so nothing clicks at the ends
    n = sig.shape[0]
    f = np.ones(n)
    k = min(64, n // 4)
    f[:k] = np.linspace(0, 1, k)
    f[-k * 4:] *= np.linspace(1, 0, k * 4)
    sig = sig * (f if ch == 1 else f[:, None])
    data = (np.clip(sig, -1, 1) * 32767).astype('<i2').tobytes()
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'wb') as fh:
        fh.write(b'RIFF' + struct.pack('<I', 36 + len(data)) + b'WAVE')
        fh.write(b'fmt ' + struct.pack('<IHHIIHH', 16, 1, ch, RATE, RATE * 2 * ch, 2 * ch, 16))
        fh.write(b'data' + struct.pack('<I', len(data)) + data)


def silence(sec): return np.zeros(int(RATE * sec))


def place(buf, sig, at):
    i = int(at * RATE)
    end = min(len(buf), i + len(sig))
    buf[i:end] += sig[:end - i]


def reverb(sig, mix=0.35, size=1.0):
    """Schroeder reverb: four combs into two allpasses (vectorized with lfilter)"""
    out = np.zeros(len(sig))
    for ms, g in ((29.7, 0.80), (37.1, 0.78), (41.1, 0.76), (43.7, 0.74)):
        d = int(RATE * ms * size / 1000)
        a = np.zeros(d + 1); a[0] = 1; a[d] = -g
        out += lfilter([1.0], a, sig) * 0.25
    for ms, g in ((5.0, 0.7), (1.7, 0.7)):
        d = int(RATE * ms / 1000)
        b = np.zeros(d + 1); b[0] = -g; b[d] = 1
        a = np.zeros(d + 1); a[0] = 1; a[d] = -g
        out = lfilter(b, a, out)
    return sig * (1 - mix) + out * mix


def lowpass(sig, hz):
    a = math.exp(-2 * math.pi * hz / RATE)
    return lfilter([1 - a], [1, -a], sig)


# ---------------------------------------------------------------- instruments
def bell(f, dur=1.2, decay=0.5, bright=1.0):
    """glassy bell: inharmonic partials, fast attack"""
    t = np.arange(int(RATE * dur)) / RATE
    s = np.zeros_like(t)
    for ratio, amp, dk in ((1.0, 1.0, 1.0), (2.0, 0.35, 0.6), (2.76, 0.30 * bright, 0.45),
                           (5.40, 0.14 * bright, 0.25), (8.93, 0.06 * bright, 0.15)):
        if f * ratio > RATE / 2.2: continue
        s += amp * np.sin(2 * math.pi * f * ratio * t) * np.exp(-t / (decay * dk))
    return s * (1 - np.exp(-t / 0.002))


def marimba(f, dur=0.9, decay=0.25):
    t = np.arange(int(RATE * dur)) / RATE
    s = np.sin(2 * math.pi * f * t) * np.exp(-t / decay)
    s += 0.25 * np.sin(2 * math.pi * f * 3.93 * t) * np.exp(-t / (decay * 0.25))
    s += 0.06 * np.sin(2 * math.pi * f * 9.2 * t) * np.exp(-t / (decay * 0.08))
    return s * (1 - np.exp(-t / 0.0015))


def square(f, dur, duty=0.5, decay=None, vib=0.0):
    t = np.arange(int(RATE * dur)) / RATE
    ph = (f * t + vib * np.sin(2 * math.pi * 6 * t) / 6) % 1.0
    s = np.where(ph < duty, 1.0, -1.0)
    s = lowpass(s, 7000)
    env = np.ones_like(t) if decay is None else np.exp(-t / decay)
    rel = np.clip((dur - t) / 0.01, 0, 1)
    return s * env * rel


def glide(f0, f1, dur, wave='sine', decay=None):
    t = np.arange(int(RATE * dur)) / RATE
    f = f0 * (f1 / f0) ** (t / dur)
    ph = 2 * math.pi * np.cumsum(f) / RATE
    s = np.sin(ph) if wave == 'sine' else np.where(np.sin(ph) >= 0, 1.0, -1.0)
    if wave != 'sine': s = lowpass(s, 6000)
    env = np.sin(np.pi * np.clip(t / dur, 0, 1)) if decay is None else np.exp(-t / decay)
    return s * env


def noise(dur, seed=1):
    return np.random.default_rng(seed).normal(0, 1, int(RATE * dur))


def lfsr_noise(dur, period=16):
    """NES-style noise: a 15-bit LFSR held for `period` samples"""
    n = int(RATE * dur)
    reg, out, v = 1, np.zeros(n), 1.0
    for i in range(n):
        if i % period == 0:
            bit = (reg ^ (reg >> 1)) & 1
            reg = (reg >> 1) | (bit << 14)
            v = 1.0 if reg & 1 else -1.0
        out[i] = v
    return out


def seq(notes, inst, tail=0.8, **kw):
    """notes: (time, freq, gain)"""
    end = max(t for t, _, _ in notes) + tail
    buf = silence(end + 0.1)
    for t, f, g in notes:
        place(buf, inst(f, **kw) * g, t)
    return buf


def click():
    t = np.arange(int(RATE * 0.045)) / RATE
    s = np.sin(2 * math.pi * 1900 * t) * np.exp(-t / 0.006) * 0.5
    s += np.sin(2 * math.pi * 3800 * t) * np.exp(-t / 0.003) * 0.2
    s += np.random.default_rng(1).normal(0, 1, len(t)) * np.exp(-t / 0.002) * 0.15
    return s


# ---------------------------------------------------------------- ApexOS Default (glass)
def scheme_apex():
    out = {}
    out['SHUTDOWN'] = reverb(seq([(0.00, note('Ab5'), 0.7), (0.16, note('Eb5'), 0.7), (0.32, note('C5'), 0.75),
                                  (0.50, note('Ab4'), 0.9), (0.50, note('Ab3'), 0.5)],
                                 bell, tail=2.2, dur=2.2, decay=0.9), 0.45, 1.2)
    out['CRITICAL'] = reverb(seq([(0.0, note('E5'), 1.0), (0.0, note('E4'), 0.4), (0.14, note('A4'), 1.0),
                                  (0.14, note('Bb4'), 0.25)], bell, tail=0.9, dur=0.9, decay=0.35), 0.3)
    out['EXCLAIM'] = reverb(seq([(0.0, note('C6'), 0.9), (0.0, note('G5'), 0.6)], bell, tail=0.9,
                                dur=0.9, decay=0.35, bright=1.3), 0.3)
    out['ASTERISK'] = reverb(seq([(0.0, note('E5'), 0.8), (0.11, note('B5'), 0.8)], bell, tail=0.9,
                                 dur=0.9, decay=0.35), 0.3)
    out['QUESTION'] = reverb(seq([(0.0, note('C5'), 0.7), (0.10, note('E5'), 0.7), (0.20, note('A5'), 0.8)],
                                 bell, tail=0.9, dur=0.9, decay=0.32), 0.3)
    out['DING'] = reverb(bell(note('A5'), 0.7, 0.25), 0.25)
    out['NOTIFY'] = reverb(seq([(0.0, note('G5'), 0.6), (0.07, note('C6'), 0.6), (0.14, note('E6'), 0.7),
                                (0.21, note('G6'), 0.5)], bell, tail=1.0, dur=1.0, decay=0.4), 0.4)
    # paper crumple: bursts of filtered noise
    buf = silence(0.55)
    rng = np.random.default_rng(7)
    for i in range(14):
        t0 = rng.uniform(0, 0.35)
        b = noise(0.03, seed=i) * np.exp(-np.arange(int(RATE * 0.03)) / RATE / 0.008)
        place(buf, lowpass(b, rng.uniform(1500, 5000)) * rng.uniform(0.3, 1.0), t0)
    place(buf, glide(900, 300, 0.35) * 0.2, 0.1)
    out['RECYCLE'] = reverb(buf, 0.2)
    out['NAVIGATE'] = click()
    # logoff: a short, soft falling pair (Exit ApexOS is the long four-note fall)
    out['LOGOFF'] = reverb(seq([(0.00, note('Eb5'), 0.7), (0.18, note('Bb4'), 0.65), (0.18, note('Eb4'), 0.3)],
                               bell, tail=1.3, dur=1.3, decay=0.55), 0.4, 1.1)
    return out


# ---------------------------------------------------------------- Calm (marimba)
def scheme_calm():
    out = {}
    pent = ['C4', 'D4', 'E4', 'G4', 'A4', 'C5', 'D5', 'E5', 'G5', 'A5', 'C6']
    nts = [(i * 0.13, note(n), 0.8) for i, n in enumerate(['C4', 'G4', 'D5', 'E5', 'G5', 'A5', 'C6'])]
    st = seq(nts, marimba, tail=2.0, dur=1.6, decay=0.45)
    t = np.arange(len(st)) / RATE
    pad = sum(np.sin(2 * math.pi * note(n) * t) for n in ('C4', 'G4', 'E5')) * 0.12
    pad *= np.clip(t / 0.8, 0, 1) * np.clip((t[-1] - t) / 1.2, 0, 1)
    out['LOGON'] = reverb(st + pad, 0.4, 1.3)
    out['LOGOFF'] = reverb(seq([(i * 0.14, note(n), 0.75) for i, n in enumerate(['G5', 'E5', 'C5'])],
                               marimba, tail=1.0, dur=1.0, decay=0.35), 0.35, 1.2)
    out['SHUTDOWN'] = reverb(seq([(i * 0.16, note(n), 0.8) for i, n in enumerate(['A5', 'E5', 'D5', 'A4', 'G4', 'C4'])],
                                 marimba, tail=1.6, dur=1.5, decay=0.45), 0.4, 1.3)
    out['CRITICAL'] = reverb(seq([(0.0, note('D4'), 1.0), (0.16, note('A3'), 1.0)], marimba, tail=0.8, dur=0.8), 0.25)
    out['EXCLAIM'] = reverb(seq([(0.0, note('G5'), 0.9), (0.12, note('G5'), 0.7)], marimba, tail=0.6, dur=0.6, decay=0.18), 0.25)
    out['ASTERISK'] = reverb(seq([(0.0, note('C5'), 0.8), (0.12, note('G5'), 0.8)], marimba, tail=0.7, dur=0.7), 0.25)
    out['QUESTION'] = reverb(seq([(0.0, note('G4'), 0.8), (0.11, note('D5'), 0.8), (0.22, note('G5'), 0.6)],
                                 marimba, tail=0.7, dur=0.7), 0.25)
    out['DING'] = reverb(marimba(note('E5'), 0.6), 0.2)
    out['NOTIFY'] = reverb(seq([(0.0, note('C5'), 0.7), (0.08, note('E5'), 0.7), (0.16, note('G5'), 0.8)],
                               marimba, tail=0.8, dur=0.8), 0.3)
    out['RECYCLE'] = reverb(lowpass(noise(0.35, 4), 1200) * np.exp(-np.arange(int(RATE * 0.35)) / RATE / 0.09), 0.25)
    t = np.arange(int(RATE * 0.03)) / RATE
    out['NAVIGATE'] = np.sin(2 * math.pi * 1200 * t) * np.exp(-t / 0.005)
    out['MINIMIZE'] = glide(700, 380, 0.16)
    out['MAXIMIZE'] = glide(380, 700, 0.16)
    out['RESTORE'] = np.concatenate([glide(500, 650, 0.08), glide(650, 450, 0.09)])
    t = np.arange(int(RATE * 0.05)) / RATE
    out['MENU'] = np.sin(2 * math.pi * 900 * t) * np.exp(-t / 0.01) * 0.6
    _ = pent
    return out


# ---------------------------------------------------------------- Retro (chip)
def scheme_retro():
    out = {}
    def sq(f, d=0.12, duty=0.5, decay=None): return square(f, d, duty, decay)
    buf = silence(2.6)
    for i, n in enumerate(['C5', 'E5', 'G5', 'C6', 'E5', 'G5', 'C6', 'E6']):
        place(buf, sq(note(n), 0.09, 0.25) * 0.5, i * 0.09)
    for n in ('C5', 'E5', 'G5', 'C6'):
        place(buf, square(note(n), 1.6, 0.5, 0.7, vib=4) * 0.22, 0.8)
    place(buf, square(note('C3'), 1.6, 0.5, 0.8) * 0.35, 0.8)
    out['LOGON'] = reverb(buf, 0.15)
    buf = silence(0.9)
    for i, n in enumerate(['G5', 'E5', 'C5']):
        place(buf, sq(note(n), 0.12, 0.25, 0.1) * 0.5, i * 0.12)
    out['LOGOFF'] = reverb(buf, 0.15)
    buf = silence(2.0)
    for i, n in enumerate(['C6', 'G5', 'E5', 'C5', 'G4', 'E4', 'C4']):
        place(buf, sq(note(n), 0.14, 0.25, 0.12) * 0.5, i * 0.13)
    place(buf, square(note('C3'), 1.0, 0.5, 0.4) * 0.3, 0.9)
    out['SHUTDOWN'] = reverb(buf, 0.15)
    buf = silence(0.5)
    place(buf, sq(note('E3'), 0.16, 0.5) * 0.6, 0.0)
    place(buf, sq(note('A2'), 0.28, 0.5, 0.2) * 0.6, 0.17)
    out['CRITICAL'] = buf
    buf = silence(0.4)
    place(buf, sq(note('A5'), 0.08, 0.25), 0)
    place(buf, sq(note('A5'), 0.2, 0.25, 0.08), 0.1)
    out['EXCLAIM'] = buf
    out['ASTERISK'] = glide(note('E5'), note('E6'), 0.14, 'square', 0.1)
    buf = silence(0.5)
    for i, n in enumerate(['C5', 'E5', 'A5']):
        place(buf, sq(note(n), 0.09, 0.25, 0.08), i * 0.09)
    out['QUESTION'] = buf
    out['DING'] = sq(880, 0.22, 0.5, 0.09)
    buf = silence(0.5)
    place(buf, sq(note('B5'), 0.07, 0.5), 0)
    place(buf, sq(note('E6'), 0.32, 0.5, 0.12), 0.07)
    out['NOTIFY'] = buf
    d = 0.4
    nz = lfsr_noise(d, 8)
    t = np.arange(len(nz)) / RATE
    out['RECYCLE'] = lowpass(nz, 4000) * np.exp(-t / 0.12) * 0.8
    out['NAVIGATE'] = sq(2000, 0.02, 0.5)
    out['MINIMIZE'] = glide(1200, 300, 0.12, 'square', 0.08)
    out['MAXIMIZE'] = glide(300, 1200, 0.12, 'square', 0.08)
    out['RESTORE'] = np.concatenate([glide(400, 900, 0.06, 'square'), glide(900, 500, 0.06, 'square')])
    out['MENU'] = sq(1500, 0.03, 0.25)
    out['OPEN'] = np.concatenate([sq(note('G5'), 0.05, 0.25), sq(note('D6'), 0.08, 0.25, 0.05)])
    out['CLOSE'] = np.concatenate([sq(note('D6'), 0.05, 0.25), sq(note('G5'), 0.08, 0.25, 0.05)])
    return out


# ---------------------------------------------------------------- Milestone 27: the family schemes
def pluck(f, dur=0.8, decay=0.22, soft=1.0):
    """a soft rounded pluck: sine with a little second harmonic, a slow-ish attack"""
    t = np.arange(int(RATE * dur)) / RATE
    s = np.sin(2 * math.pi * f * t) + 0.18 * soft * np.sin(2 * math.pi * f * 2 * t) * np.exp(-t / (decay * 0.5))
    return s * np.exp(-t / decay) * (1 - np.exp(-t / 0.006))


def tick(f=2400, dur=0.03):
    t = np.arange(int(RATE * dur)) / RATE
    return np.sin(2 * math.pi * f * t) * np.exp(-t / 0.004)


def scheme_fluent():
    out = {}
    P = lambda notes, tail=1.2, **kw: reverb(seq(notes, pluck, tail=tail, **kw), 0.45, 1.5)
    out['LOGON'] = P([(0.0, note('E4'), 0.6), (0.12, note('B4'), 0.6), (0.24, note('E5'), 0.7), (0.36, note('G#5'), 0.6),
                      (0.36, note('E4'), 0.3)], tail=2.2, dur=2.0, decay=0.6)
    out['LOGOFF'] = P([(0.0, note('B4'), 0.6), (0.14, note('E4'), 0.6)], tail=1.4, dur=1.2, decay=0.45)
    out['SHUTDOWN'] = P([(0.0, note('G#5'), 0.6), (0.15, note('E5'), 0.6), (0.30, note('B4'), 0.65), (0.48, note('E4'), 0.8)],
                        tail=2.0, dur=1.8, decay=0.6)
    out['CRITICAL'] = P([(0.0, note('C#5'), 0.8), (0.12, note('G4'), 0.8)], dur=0.8, decay=0.25)
    out['EXCLAIM'] = P([(0.0, note('A5'), 0.7), (0.0, note('E5'), 0.4)], dur=0.8, decay=0.25)
    out['ASTERISK'] = P([(0.0, note('E5'), 0.6), (0.09, note('A5'), 0.6)], dur=0.8, decay=0.25)
    out['QUESTION'] = P([(0.0, note('B4'), 0.6), (0.09, note('E5'), 0.6), (0.18, note('F#5'), 0.6)], dur=0.8, decay=0.25)
    out['DING'] = P([(0.0, note('B5'), 0.7)], dur=0.7, decay=0.2)
    out['NOTIFY'] = P([(0.0, note('E5'), 0.5), (0.08, note('B5'), 0.6)], tail=1.0, dur=0.9, decay=0.3)
    out['RECYCLE'] = reverb(lowpass(noise(0.3, 9), 1800) * np.exp(-np.arange(int(RATE * 0.3)) / RATE / 0.07), 0.3)
    out['NAVIGATE'] = tick(1700, 0.03) * 0.6
    out['MENU'] = tick(1200, 0.04) * 0.5
    return out


def scheme_metro():
    out = {}
    def tone(f, dur=0.18, decay=0.06):
        t = np.arange(int(RATE * dur)) / RATE
        return (np.sin(2 * math.pi * f * t) + 0.3 * np.sin(2 * math.pi * f * 3 * t) * np.exp(-t / 0.01)) * np.exp(-t / decay)
    T = lambda notes, tail=0.5, **kw: reverb(seq(notes, tone, tail=tail, **kw), 0.12, 0.6)
    out['LOGON'] = T([(0.0, note('D5'), 0.7), (0.10, note('A5'), 0.7), (0.20, note('D6'), 0.8)], tail=1.0, dur=0.9, decay=0.25)
    out['LOGOFF'] = T([(0.0, note('A5'), 0.7), (0.10, note('D5'), 0.7)], tail=0.8, dur=0.6, decay=0.15)
    out['SHUTDOWN'] = T([(0.0, note('D6'), 0.7), (0.11, note('A5'), 0.7), (0.22, note('F5'), 0.7), (0.33, note('D5'), 0.8)],
                        tail=1.0, dur=0.9, decay=0.3)
    out['CRITICAL'] = T([(0.0, note('F4'), 0.9), (0.10, note('C4'), 0.9)], dur=0.3, decay=0.09)
    out['EXCLAIM'] = T([(0.0, note('C6'), 0.8), (0.08, note('C6'), 0.6)], dur=0.2, decay=0.05)
    out['ASTERISK'] = T([(0.0, note('A5'), 0.7)], dur=0.25, decay=0.08)
    out['QUESTION'] = T([(0.0, note('D5'), 0.7), (0.09, note('G5'), 0.7)], dur=0.22, decay=0.07)
    out['DING'] = T([(0.0, note('E6'), 0.6)], dur=0.2, decay=0.06)
    out['NOTIFY'] = T([(0.0, note('F5'), 0.6), (0.07, note('C6'), 0.6), (0.14, note('F6'), 0.5)], dur=0.25, decay=0.08)
    out['RECYCLE'] = lowpass(noise(0.18, 3), 3000) * np.exp(-np.arange(int(RATE * 0.18)) / RATE / 0.04)
    out['NAVIGATE'] = tick(3000, 0.02) * 0.5
    out['MENU'] = tick(2200, 0.025) * 0.4
    return out


def scheme_play():
    out = {}
    K = lambda notes, tail=1.0, **kw: reverb(seq(notes, marimba, tail=tail, **kw), 0.3, 1.0)
    B = lambda notes, tail=1.0, **kw: reverb(seq(notes, bell, tail=tail, **kw), 0.35, 1.0)
    logon = K([(0.0, note('C5'), 0.7), (0.11, note('E5'), 0.7), (0.22, note('G5'), 0.7), (0.33, note('C6'), 0.8)], tail=1.6, dur=1.4, decay=0.4)
    chord = sum(bell(note(n), 1.6, 0.7) for n in ('C4', 'E4', 'G4', 'C5')) * 0.25
    buf = silence(len(logon) / RATE + 0.1); place(buf, logon, 0); place(buf, chord, 0.33)
    out['LOGON'] = reverb(buf, 0.35, 1.2)
    out['LOGOFF'] = K([(0.0, note('G5'), 0.7), (0.11, note('E5'), 0.7), (0.22, note('C5'), 0.7)], dur=0.9, decay=0.3)
    out['SHUTDOWN'] = B([(0.0, note('C6'), 0.6), (0.14, note('G5'), 0.6), (0.28, note('E5'), 0.6), (0.42, note('C5'), 0.7),
                         (0.42, note('C4'), 0.4)], tail=1.8, dur=1.6, decay=0.6)
    out['CRITICAL'] = K([(0.0, note('F4'), 1.0), (0.13, note('B3'), 1.0)], dur=0.6, decay=0.2)
    out['EXCLAIM'] = K([(0.0, note('A5'), 0.9), (0.1, note('F5'), 0.7)], dur=0.6, decay=0.2)
    out['ASTERISK'] = B([(0.0, note('G5'), 0.7), (0.1, note('C6'), 0.7)], dur=0.8, decay=0.3)
    out['QUESTION'] = K([(0.0, note('C5'), 0.7), (0.1, note('F5'), 0.7), (0.2, note('A5'), 0.7)], dur=0.6, decay=0.2)
    out['DING'] = B([(0.0, note('G5'), 0.8)], dur=0.7, decay=0.25)
    out['NOTIFY'] = K([(0.0, note('E5'), 0.7), (0.09, note('G5'), 0.7), (0.18, note('C6'), 0.8)], dur=0.7, decay=0.25)
    out['RECYCLE'] = reverb(lowpass(noise(0.4, 11), 2500) * np.exp(-np.arange(int(RATE * 0.4)) / RATE / 0.1), 0.25)
    out['NAVIGATE'] = tick(2100, 0.03) * 0.7
    out['MINIMIZE'] = glide(800, 420, 0.14)
    out['MAXIMIZE'] = glide(420, 800, 0.14)
    out['MENU'] = tick(1500, 0.04) * 0.6
    return out


def make_all(media_dir, apex_startup=None):
    """writes MEDIA\\APEX, MEDIA\\CALM, MEDIA\\RETRO; apex_startup = the old boot chime, the APEX Logon"""
    for folder, fn in (('APEX', scheme_apex), ('CALM', scheme_calm), ('RETRO', scheme_retro),
                       ('FLUENT', scheme_fluent), ('METRO', scheme_metro), ('PLAY', scheme_play)):
        sounds = fn()
        for ev, sig in sounds.items():
            assert ev in EVENTS, ev
            peak = 0.70 if ev in ('LOGON', 'SHUTDOWN') else 0.66 if ev == 'LOGOFF' else 0.55 if ev in ('MENU', 'NAVIGATE', 'MINIMIZE',
                                                                           'MAXIMIZE', 'RESTORE', 'OPEN', 'CLOSE') else 0.62
            write_wav(os.path.join(media_dir, folder, ev + '.WAV'), sig, peak)
    if apex_startup:                    # the old boot chime: the default scheme's Logon
        with open(apex_startup, 'rb') as a, open(os.path.join(media_dir, 'APEX', 'LOGON.WAV'), 'wb') as b:
            b.write(a.read())
    for folder in ('APEX', 'CALM', 'RETRO', 'FLUENT', 'METRO', 'PLAY'):       # schemes have no startup sound any more
        try: os.remove(os.path.join(media_dir, folder, 'STARTUP.WAV'))
        except OSError: pass


if __name__ == '__main__':
    import sys
    make_all(sys.argv[1])
