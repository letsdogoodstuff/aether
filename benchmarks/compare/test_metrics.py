"""Every metric on synthetic inputs with known answers.

    BPY benchmarks/compare/test_metrics.py
"""
import math
import os
import sys
import tempfile
import unittest

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import flip  # noqa: E402
import imageio as io  # noqa: E402
import metrics as M  # noqa: E402


def flat(v, h=32, w=48):
    return np.ones((h, w, 3)) * v


class Still(unittest.TestCase):
    def test_rel_mse(self):
        self.assertEqual(M.rel_mse(flat(1), flat(1), 1.0), 0)
        self.assertAlmostEqual(M.rel_mse(flat(2), flat(1), 1.0), 1 / 1.01)
        self.assertAlmostEqual(M.rel_mse(flat(200), flat(100), 0.01), 1 / 1.01)  # exposure applies first
        spike = flat(1.0)
        spike[0, 0] = 1000
        self.assertGreater(M.rel_mse(spike, flat(1), 1.0), 100)
        self.assertEqual(M.rel_mse(spike, flat(1), 1.0, trim=0.001), 0)

    def test_bias_is_signed(self):
        self.assertAlmostEqual(M.luminance_bias(flat(1.1), flat(1)), 0.1)
        self.assertAlmostEqual(M.luminance_bias(flat(0.9), flat(1)), -0.1)
        self.assertIsNone(M.luminance_bias(flat(1), flat(0)))

    def test_color_ratio_and_mask(self):
        ref, test = flat(0.5), flat(0.5)
        test[:, :24] *= (1.2, 1.0, 0.8)
        mask = np.zeros(ref.shape[:2], bool)
        mask[:, :24] = True
        ratio, chroma = M.color_ratio(test, ref, mask)
        np.testing.assert_allclose(ratio, (1.2, 1.0, 0.8))
        y = np.dot((1.2, 1.0, 0.8), M.LUMA)
        np.testing.assert_allclose(chroma, np.array((1.2, 1.0, 0.8)) / y)
        np.testing.assert_allclose(M.color_ratio(ref * 3, ref)[1], (1, 1, 1))

    def test_polygon_mask(self):
        m = M.polygon_mask([[0.25, 0.0], [0.75, 0.0], [0.75, 0.5], [0.25, 0.5]], 40, 80)
        self.assertEqual(m.sum(), 40 * 20)
        self.assertTrue(m[0, 20] and m[19, 59])
        self.assertFalse(m[20, 20] or m[0, 60])
        tri = M.polygon_mask([[0, 0], [1, 0], [0, 1]], 100, 100)
        self.assertAlmostEqual(tri.sum() / 1e4, 0.5, delta=0.006)

    def test_noise_estimate(self):
        rng = np.random.default_rng(1)
        sigma = 0.1  # per-chunk noise; 3 and 5 chunks
        a = 1 + rng.normal(0, sigma / math.sqrt(3), (400, 400, 1)).repeat(3, axis=2)
        b = 1 + rng.normal(0, sigma / math.sqrt(5), (400, 400, 1)).repeat(3, axis=2)
        got = M.noise_estimate(a, b, 1.0, (3, 5))["rel_mse"]
        self.assertAlmostEqual(got / (sigma ** 2 / 8 / 1.01), 1, delta=0.03)


class Flip(unittest.TestCase):
    def test_identical_is_zero(self):
        img = np.random.default_rng(2).random((64, 64, 3))
        self.assertLess(flip.ldr_flip(img, img).max(), 1e-12)

    def test_black_against_white(self):
        # Colour difference only: HyAB = 100 (L* 0 to 100). Maximum: Hunt-adjusted green against blue, using the
        # published CIELab coordinates of the sRGB primaries.
        green, blue = (87.7347, -86.1827, 83.1793), (32.2970, 79.1875, -107.8602)
        g = (green[0], 0.01 * green[0] * green[1], 0.01 * green[0] * green[2])
        b = (blue[0], 0.01 * blue[0] * blue[1], 0.01 * blue[0] * blue[2])
        cmax = (abs(g[0] - b[0]) + math.hypot(g[1] - b[1], g[2] - b[2])) ** 0.7
        d, limit = 100 ** 0.7, 0.4 * cmax
        want = 0.95 + (d - limit) / (cmax - limit) * 0.05
        got = flip.ldr_flip(flat(0.0), flat(1.0))
        np.testing.assert_allclose(got, want, atol=2e-3)

    def test_green_against_blue_is_one(self):
        g, b = flat(0.0), flat(0.0)
        g[..., 1], b[..., 2] = 1, 1
        np.testing.assert_allclose(flip.ldr_flip(g, b), 1.0, atol=2e-3)

    def test_symmetric_and_local(self):
        a = flat(0.5, 96, 96)
        b = a.copy()
        b[40:56, 40:56] = 0.8
        e = flip.ldr_flip(a, b)
        np.testing.assert_allclose(e, flip.ldr_flip(b, a), atol=1e-9)
        self.assertGreater(e[48, 48], 0.1)
        self.assertLess(e[:16, :16].max(), 1e-9)

    def test_fine_detail_is_filtered_by_viewing_distance(self):
        a = flat(0.5, 64, 64)
        checker = a + 0.1 * (np.indices((64, 64)).sum(0) % 2 * 2 - 1)[..., None]
        self.assertLess(flip.ldr_flip(a, checker, ppd=200).mean(), flip.ldr_flip(a, checker, ppd=30).mean())


class Sequences(unittest.TestCase):
    def test_temporal_variance(self):
        still = [flat(2.0)] * 10
        self.assertEqual(M.temporal_variance(still, 1.0)["mean_variance"], 0)
        flicker = [flat(1.0 if i % 2 else 3.0) for i in range(100)]
        self.assertAlmostEqual(M.temporal_variance(flicker, 1.0)["mean_variance"], 100 / 99)

    def test_convergence_and_step_response(self):
        self.assertEqual(M.convergence_frames([1, 0.5, 0.005, 0.02, 0.005, 0.001], 0.01), 4)
        self.assertIsNone(M.convergence_frames([0.001, 0.5], 0.01))
        rise = [1 - 0.9 ** k for k in range(60)]  # 0.9^k <= 0.5 at k = 7, <= 0.1 at k = 22
        self.assertEqual(M.step_response(rise, 0, 1, 0.5), 7)
        self.assertEqual(M.step_response(rise, 0, 1, 0.9), 22)
        self.assertEqual(M.step_response([5 * 0.9 ** k for k in range(60)], 5, 0, 0.9), 22)

    def test_ghosting(self):
        refs = [flat(1.0)] * 3
        frames = [flat(1.0), flat(2.0), flat(1.0)]
        mask = np.ones((32, 48), bool)
        np.testing.assert_allclose(M.ghosting(frames, refs, 1.0, mask), [0, 1 / 1.01, 0])


class Files(unittest.TestCase):
    def test_exr_keeps_hdr_values_and_names(self):
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "a.exr")
            v = np.array([[0.0, 1e-4], [1e5, -2.0]], np.float32)
            io.write_exr(p, {"R": v, "G": v * 2, "B": v * 3, "depth.Z": v + 1})
            ch = io.read(p)
            self.assertEqual(set(ch), {"R", "G", "B", "depth.Z"})
            np.testing.assert_array_equal(ch["G"], v * 2)


class Unevenness(unittest.TestCase):
    def test_blotch_ignores_bias_and_sees_patches(self):
        ref = np.full((64, 64, 3), 100.0)
        self.assertAlmostEqual(M.blotch(ref * 0.8, ref)["rms"], 0.0)
        patched = ref.copy()
        patched[:16, :16] *= 2
        self.assertAlmostEqual(M.blotch(patched, ref)["rms"], 0.25)
        self.assertAlmostEqual(M.blotch(patched * 1000, ref * 1000)["rms"], 0.25)

    def test_block_flicker(self):
        still = np.full((64, 64, 3), 5.0)
        self.assertEqual(M.block_flicker([still] * 4)["rms"], 0.0)
        self.assertGreater(M.block_flicker([still, still * 1.2] * 4)["rms"], 0.09)


if __name__ == "__main__":
    unittest.main()
