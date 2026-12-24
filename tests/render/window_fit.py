"""Where kNarrow in shaders/upscale.slang comes from. Run by hand, a few seconds.

The weight of a sample, exp(-k d^2) for a distance of d pixels, is to follow a Blackman-Harris window 3.3 pixels wide: F. Harris, "On the Use of
Windows for Harmonic Analysis with the Discrete Fourier Transform" (Proc. IEEE 66, 1978), 4 terms, -92 dB. Found is the k with the least
squared difference, for d along a line and for d as a radius over the plane, where a ring counts by its length.
"""
import math

WIDTH = 3.3
TERMS = (0.35875, 0.48829, 0.14128, 0.01168)


def window(d):
    if abs(d) > WIDTH / 2:
        return 0
    x = 2 * math.pi * (d / WIDTH + 0.5)
    return sum((-1) ** i * a * math.cos(i * x) for i, a in enumerate(TERMS))


def off(k, ring):
    steps, reach = 1500, 3.0
    total = 0
    for i in range(steps):
        d = (i + 0.5) * reach / steps
        total += (math.exp(-k * d * d) - window(d)) ** 2 * (d if ring else 1)
    return total


def best(ring):
    low, high = 1.0, 5.0
    while high - low > 1e-5:  # there is one valley
        a, b = low + (high - low) / 3, high - (high - low) / 3
        low, high = (low, b) if off(a, ring) < off(b, ring) else (a, high)
    return (low + high) / 2


if __name__ == "__main__":
    for name, ring in (("along a line", False), ("over the plane", True)):
        k = best(ring)
        print(f"{name}: k = {k:.3f}, largest difference {max(abs(math.exp(-k * d * d) - window(d)) for d in (i / 500 for i in range(1500))):.3f}")
