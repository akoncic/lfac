# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
"""Synthetic sources for the lfacenc tests.

Nothing here is real audio, and no test that uses it says anything about
how the encoder treats real audio. The signals exist to drive each stage
with something whose properties are known in advance: where the pauses
are, what a pure tone's peak is, which class a window should fall in.

Everything is deterministic: a fixed generator, no time, no os.urandom.
"""

import array
import math
import struct
import wave


class Lcg:
    """A fixed pseudo-random source, the same on every platform."""

    def __init__(self, seed=0x1F2E3D4C):
        self.s = seed & 0xFFFFFFFF

    def noise(self):
        self.s = (self.s * 1664525 + 1013904223) & 0xFFFFFFFF
        return (self.s >> 8) / 8388608.0 - 1.0


ROOM = 0.0005  # room tone, about -66 dBFS RMS


def speech(seconds, rate, seed=1, phrase=2.0, pause=0.4, level=0.25, start_quiet=0.0):
    """Something with the two properties the classifier looks for in speech.

    Phrases of `phrase` seconds, each ending in `pause` seconds of room
    tone. Inside a phrase, four syllables a second: 150 ms of a pitched,
    harmonic sound, 50 ms of a noise burst standing in for a consonant, and
    50 ms of near silence. `start_quiet` seconds of room tone come first.
    """
    g = Lcg(seed)
    out = array.array("d")
    ph = 0.0
    for n in range(int(seconds * rate)):
        t = n / rate - start_quiet
        room = ROOM * g.noise()
        if t < 0:
            out.append(room)
            continue
        in_phrase = t % phrase
        if in_phrase >= phrase - pause:
            out.append(room)
            continue
        syl = in_phrase % 0.25
        if syl < 0.15:
            f0 = 120.0 + 20.0 * math.sin(2 * math.pi * 0.3 * t)
            ph += 2 * math.pi * f0 / rate
            env = math.sin(math.pi * syl / 0.15)
            s = (math.sin(ph) + 0.6 * math.sin(2 * ph) + 0.5 * math.sin(4 * ph)
                 + 0.3 * math.sin(7 * ph) + 0.15 * math.sin(11 * ph))
            out.append(level * env * s / 1.6 + room)
        elif syl < 0.20:
            out.append(0.25 * level * g.noise() + room)
        else:
            out.append(room)
    return out


def music(seconds, rate, level=0.2):
    """A held chord with a slow swell: steady energy, steady crossings."""
    freqs = (220.0, 277.18, 329.63, 440.0, 659.26, 880.0)
    out = array.array("d")
    for n in range(int(seconds * rate)):
        t = n / rate
        s = sum(math.sin(2 * math.pi * f * t + i) for i, f in enumerate(freqs)) / len(freqs)
        out.append(level * (1.0 + 0.1 * math.sin(2 * math.pi * 0.5 * t)) * s)
    return out


def tone(seconds, rate, freq, amplitude):
    return array.array("d", (amplitude * math.sin(2 * math.pi * freq * n / rate)
                             for n in range(int(seconds * rate))))


def room_tone(seconds, rate, seed=7, level=ROOM):
    g = Lcg(seed)
    return array.array("d", (level * g.noise() for _ in range(int(seconds * rate))))


def write_wav(path, rate, *channels):
    """16-bit PCM. Values are rounded, and clamped at full scale."""
    n = len(channels[0])
    frames = bytearray()
    for i in range(n):
        for ch in channels:
            v = int(round(ch[i] * 32767.0))
            frames += struct.pack("<h", max(-32768, min(32767, v)))
    with wave.open(path, "wb") as w:
        w.setnchannels(len(channels))
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(bytes(frames))
    return n
