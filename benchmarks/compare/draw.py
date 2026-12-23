"""Tiny bitmap text, heatmaps and image grids for contact sheets and comparison images."""
import numpy as np

_GLYPHS = {  # 5 x 7, one integer per row
    "A": "0E11111F111111", "B": "1E11111E11111E", "C": "0E11101010110E", "D": "1E11111111111E",
    "E": "1F10101E10101F", "F": "1F10101E101010", "G": "0E11101713110F", "H": "1111111F111111",
    "I": "0E04040404040E", "J": "0702020202120C", "K": "11121418141211", "L": "1010101010101F",
    "M": "111B1515111111", "N": "11111915131111", "O": "0E11111111110E", "P": "1E11111E101010",
    "Q": "0E11111115120D", "R": "1E11111E141211", "S": "0F10100E01011E", "T": "1F040404040404",
    "U": "1111111111110E", "V": "11111111110A04", "W": "1111111515150A", "X": "11110A040A1111",
    "Y": "1111110A040404", "Z": "1F01020408101F", "0": "0E11131519110E", "1": "040C040404040E",
    "2": "0E11010204081F", "3": "1F02040201110E", "4": "02060A121F0202", "5": "1F101E0101110E",
    "6": "0608101E11110E", "7": "1F010204080808", "8": "0E11110E11110E", "9": "0E11110F01020C",
    " ": "00000000000000", "_": "0000000000001F", "-": "0000001F000000", ".": "00000000000C0C",
    ":": "000C0C000C0C00", "=": "00001F001F0000", "/": "00010204081000", "+": "0004041F040400",
    "%": "18190204081303", "(": "02040808080402", ")": "08040202020408", ",": "000000000C0408",
}


def text(img, s, x, y, scale=2, color=(1, 1, 1), shadow=True):
    for dx, col in (((scale // 2 or 1), (0, 0, 0)), (0, color)) if shadow else ((0, color),):
        cx = x + dx
        for ch in s.upper():
            rows = bytes.fromhex(_GLYPHS.get(ch, _GLYPHS[" "]))
            for j, bits in enumerate(rows):
                for i in range(5):
                    if bits >> (4 - i) & 1:
                        y0, x0 = y + dx + j * scale, cx + i * scale
                        img[y0:y0 + scale, x0:x0 + scale] = col
            cx += 6 * scale
    return img


def labelled(img, label):
    return text(img.copy(), label, 6, 6)


def downscale(img, factor):
    h, w = img.shape[0] // factor * factor, img.shape[1] // factor * factor
    return img[:h, :w].reshape(h // factor, factor, w // factor, factor, -1).mean(axis=(1, 3))


def grid(images, columns, pad=4):
    h, w = images[0].shape[:2]
    rows = (len(images) + columns - 1) // columns
    out = np.full((rows * (h + pad) - pad, columns * (w + pad) - pad, 3), 0.15)
    for k, im in enumerate(images):
        r, c = divmod(k, columns)
        out[r * (h + pad):r * (h + pad) + h, c * (w + pad):c * (w + pad) + w] = im
    return out


def ramp(values, stops):
    v = np.clip(values, 0, 1) * (len(stops) - 1)
    i = np.minimum(v.astype(int), len(stops) - 2)
    s = np.array(stops, float)
    return s[i] + (s[i + 1] - s[i]) * (v - i)[..., None]


def heat(values):
    """0..1 -> black, purple, red, orange, pale yellow."""
    return ramp(values, [(0, 0, 0), (0.25, 0.06, 0.4), (0.72, 0.2, 0.33), (0.98, 0.55, 0.1), (0.99, 1, 0.65)])


def diverging(values):
    """-1..1 -> blue (test darker), white, red (test brighter)."""
    return ramp((values + 1) / 2, [(0.02, 0.2, 0.6), (0.55, 0.75, 0.92), (1, 1, 1), (0.95, 0.6, 0.45),
                                   (0.6, 0.02, 0.08)])


def outline(img, poly, color=(0, 1, 0)):
    h, w = img.shape[:2]
    for (x0, y0), (x1, y1) in zip(poly, poly[1:] + poly[:1]):
        n = int(max(abs(x1 - x0) * w, abs(y1 - y0) * h)) + 2
        t = np.linspace(0, 1, n)
        xs = np.clip(((x0 + (x1 - x0) * t) * w).astype(int), 0, w - 1)
        ys = np.clip(((y0 + (y1 - y0) * t) * h).astype(int), 0, h - 1)
        img[ys, xs] = color
    return img
