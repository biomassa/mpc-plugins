#!/usr/bin/env python3
"""Generate the test material in Content/Samples (synthesised here, so there are no licence issues).

Four mono 16-bit 44.1 kHz WAVs for the four voices of a new instance. Run from anywhere:

    python3 plugins/driftLoop/tools/make_test_samples.py
"""
import os
import wave

import numpy as np

SR = 44100
OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "Content", "Samples")
rng = np.random.default_rng(7)


def save(name, x):
    x = x / (np.max(np.abs(x)) + 1e-9) * 0.89
    fade = int(0.01 * SR)
    x[:fade] *= np.linspace(0, 1, fade)
    x[-fade:] *= np.linspace(1, 0, fade)
    with wave.open(os.path.join(OUT, name + ".wav"), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(SR)
        w.writeframes((x * 32767).astype("<i2").tobytes())


def onepole(x, a):
    y = np.empty_like(x)
    s = 0.0
    for i in range(len(x)):
        s += a * (x[i] - s)
        y[i] = s
    return y


def drone(sec=8.0):
    t = np.arange(int(sec * SR)) / SR
    x = np.zeros_like(t)
    for f, a in ((55.0, 1.0), (55.4, 0.8), (82.6, 0.5), (110.9, 0.35), (164.3, 0.2)):
        x += a * np.sin(2 * np.pi * f * t + rng.uniform(0, 6.28))
    x *= 0.7 + 0.3 * np.sin(2 * np.pi * 0.13 * t)
    x += 0.15 * onepole(rng.standard_normal(len(t)), 0.02)
    return x


def metal(sec=6.0):
    t = np.arange(int(sec * SR)) / SR
    x = np.zeros_like(t)
    for hit in (0.0, 1.7, 2.9, 4.6):
        tt = np.clip(t - hit, 0, None)
        on = t >= hit
        for f, d in ((311.0, 1.8), (497.3, 1.2), (743.9, 0.9), (1187.2, 0.6), (1913.4, 0.4)):
            x += on * np.sin(2 * np.pi * f * tt) * np.exp(-tt / d) / (1 + f / 600)
    return x


def clicks(sec=5.0):
    n = int(sec * SR)
    x = np.zeros(n)
    pos = 0
    while pos < n - 400:
        pos += int(rng.exponential(0.09) * SR) + 40
        if pos >= n - 400:
            break
        L = int(rng.uniform(20, 300))
        x[pos:pos + L] += rng.standard_normal(L) * np.exp(-np.arange(L) / (L / 4)) * rng.uniform(0.2, 1.0)
    return x


def swells(sec=7.0):
    n = int(sec * SR)
    t = np.arange(n) / SR
    x = onepole(rng.standard_normal(n), 0.05) - onepole(rng.standard_normal(n), 0.004)
    return x * (0.25 + 0.75 * np.sin(np.pi * t / sec * 3) ** 2)


if __name__ == "__main__":
    os.makedirs(OUT, exist_ok=True)
    save("test1-drone", drone())
    save("test2-metal", metal())
    save("test3-clicks", clicks())
    save("test4-swells", swells())
    print("written to", OUT)
