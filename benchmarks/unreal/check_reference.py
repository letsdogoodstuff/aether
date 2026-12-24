"""Is a reference of an unchanged scene the stored one, within the noise of the two?  Exit 1 if not.
    $BPY benchmarks/unreal/check_reference.py new.exr stored.exr          ($BPY: see benchmarks/README.md)
Both are files of reference_view. Over the surfaces: the means agree within 0.5 %, and the relMSE between the two is no
larger than the sum of the relMSE that their own standard errors stand for."""
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "compare"))
import imageio as io
import metrics as M


def main(new_path, stored_path):
    new, stored = io.read(new_path), io.read(stored_path)
    a, b = io.rgb(new), io.rgb(stored)
    if a.shape != b.shape:
        print(f"sizes differ: {a.shape[1]}x{a.shape[0]} and {b.shape[1]}x{b.shape[0]}")
        return 1
    hit = stored["depth.Z"] < 1e9
    s = 1 / float(M.luminance(b)[hit].mean())
    noise = sum(float(np.mean(((c["error.Y"] * s) ** 2 / ((M.luminance(b) * s) ** 2 + M.EPS))[hit])) for c in (new, stored))
    ratio = float(M.luminance(a)[hit].mean() / M.luminance(b)[hit].mean())
    apart = M.rel_mse(a, b, s, hit)
    ok = abs(ratio - 1) <= 0.005 and apart <= noise
    print(f"mean ratio {ratio:.5f}, relMSE between the two {apart:.6f}, expected of their noise {noise:.6f}: "
          f"{'the same within noise' if ok else 'NOT the same'}")
    return 0 if ok else 1


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    sys.exit(main(*sys.argv[1:]))
