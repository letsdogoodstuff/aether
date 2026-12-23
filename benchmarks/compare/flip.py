"""LDR-FLIP, implemented from Andersson et al., "FLIP: A Difference Evaluator for Alternating Images",
Proc. ACM Comput. Graph. Interact. Tech. 3(2), 2020. Inputs are sRGB-encoded (h, w, 3) images in [0, 1]."""
import numpy as np

DEFAULT_PPD = 0.7 * 3840 / 0.7 * np.pi / 180  # 0.7 m from a 0.7 m wide 3840 px display: 67.02

_M = np.array([[10135552 / 24577794, 8788810 / 24577794, 4435075 / 24577794],
               [2613072 / 12288897, 8788810 / 12288897, 887015 / 12288897],
               [1425312 / 73733382, 8788810 / 73733382, 70074185 / 73733382]])  # linear sRGB -> XYZ, D65
_WHITE = _M @ np.ones(3)


def _linear(c):
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def _ycxcz(linear):
    x = (linear @ _M.T) / _WHITE
    return np.stack([116 * x[..., 1] - 16, 500 * (x[..., 0] - x[..., 1]), 200 * (x[..., 1] - x[..., 2])], axis=-1)


def _ycxcz_to_linear(c):
    y = (c[..., 0] + 16) / 116
    xyz = np.stack([y + c[..., 1] / 500, y, y - c[..., 2] / 200], axis=-1) * _WHITE
    return xyz @ np.linalg.inv(_M).T


def _lab(linear):
    t = (linear @ _M.T) / _WHITE
    d = 6 / 29
    f = np.where(t > d ** 3, np.cbrt(t), t / (3 * d ** 2) + 4 / 29)
    return np.stack([116 * f[..., 1] - 16, 500 * (f[..., 0] - f[..., 1]), 200 * (f[..., 1] - f[..., 2])], axis=-1)


def _hunt(lab):
    out = lab.copy()
    out[..., 1:] *= 0.01 * lab[..., :1]
    return out


def _hyab(a, b):
    d = a - b
    return np.abs(d[..., 0]) + np.hypot(d[..., 1], d[..., 2])


def _convolve(img, kernel):
    """2D convolution with edge replication, via FFT."""
    ry, rx = kernel.shape[0] // 2, kernel.shape[1] // 2
    p = np.pad(img, ((ry, ry), (rx, rx)), mode="edge")
    shape = (p.shape[0] + 2 * ry, p.shape[1] + 2 * rx)
    out = np.fft.irfft2(np.fft.rfft2(p, shape) * np.fft.rfft2(kernel, shape), shape)
    return out[2 * ry:2 * ry + img.shape[0], 2 * rx:2 * rx + img.shape[1]]


def _csf_filter(ycc, ppd):
    # (a1, b1, a2, b2) for achromatic, red-green, blue-yellow (paper, table of contrast sensitivity fits)
    params = ((1.0, 0.0047, 0.0, 1e-5), (1.0, 0.0053, 0.0, 1e-5), (34.1, 0.04, 13.5, 0.025))
    radius = int(np.ceil(3 * np.sqrt(0.04 / (2 * np.pi ** 2)) * ppd))
    x = np.arange(-radius, radius + 1) / ppd
    d2 = x[None, :] ** 2 + x[:, None] ** 2
    out = np.empty_like(ycc)
    for c, (a1, b1, a2, b2) in enumerate(params):
        g = (a1 * np.sqrt(np.pi / b1) * np.exp(-np.pi ** 2 * d2 / b1) +
             a2 * np.sqrt(np.pi / b2) * np.exp(-np.pi ** 2 * d2 / b2))
        out[..., c] = _convolve(ycc[..., c], g / g.sum())
    return out


def _features(y, ppd):
    """Edge and point feature strengths of the normalised achromatic channel."""
    sigma = 0.5 * 0.082 * ppd
    radius = int(np.ceil(3 * sigma))
    x = np.arange(-radius, radius + 1, dtype=float)
    X, Y = np.meshgrid(x, x)
    g = np.exp(-(X ** 2 + Y ** 2) / (2 * sigma ** 2))
    result = []
    for kernel in (-X * g, (X ** 2 / sigma ** 2 - 1) * g):
        pos, neg = kernel[kernel > 0].sum(), -kernel[kernel < 0].sum()
        k = np.where(kernel > 0, kernel / pos, kernel / neg)
        result.append(np.hypot(_convolve(y, k), _convolve(y, k.T)))
    return result


def ldr_flip(reference, test, ppd=DEFAULT_PPD):
    """Per-pixel FLIP error in [0, 1]."""
    qc, qf, pc, pt = 0.7, 0.5, 0.4, 0.95
    ycc = [_ycxcz(_linear(np.clip(np.asarray(i, np.float64), 0, 1))) for i in (reference, test)]
    lab = [_hunt(_lab(np.clip(_ycxcz_to_linear(_csf_filter(c, ppd)), 0, 1))) for c in ycc]
    color = _hyab(lab[0], lab[1]) ** qc
    cmax = _hyab(_hunt(_lab(np.array([0.0, 1, 0]))), _hunt(_lab(np.array([0.0, 0, 1])))) ** qc
    limit = pc * cmax
    color = np.where(color < limit, pt / limit * color, pt + (color - limit) / (cmax - limit) * (1 - pt))
    (er, pr), (et, pt_) = (_features((c[..., 0] + 16) / 116, ppd) for c in ycc)
    feature = (np.maximum(np.abs(er - et), np.abs(pr - pt_)) / np.sqrt(2)) ** qf
    return np.clip(color, 0, 1) ** (1 - np.clip(feature, 0, 1))
