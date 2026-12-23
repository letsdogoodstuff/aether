"""Judges reflections by the reference path tracer. Run with a Python that has numpy and OpenImageIO, such as Blender's.

  compare.py settled <lab.exr> <reference.exr> <scene.json> --camera main [--png out.png] [--crop x0 y0 x1 y1]
  compare.py moved <frame.exr> <settled.exr> [--png out.png --exposure e] [--crop x0 y0 x1 y1]
      A frame out of a motion against the settled image of the same pose: what lags, smears or flickers.
  compare.py grain <frame.exr> <average.exr> [name x0 y0 x1 y1]...
      Noise of single pixels, which the blocks above average away: a frame against the mean of its neighbourhood, less the same
      in the average image. The 99.9th percentile shows speckle.
  compare.py specks <frame.exr> <average.exr> --exposure e [name x0 y0 x1 y1]...
      Pixels of the picture that stand out from their eight neighbours by more than 25 of 255 and do not in the average image, all
      over it and within boxes. For frames out of a motion, as in glossy_room, whose lamp shows in metal balls and those on the
      floor: refl_lab glossy_room.json --camera main --turn 0.5 --frames 41 --average 1, against the same with --hold 40
      --frames 200. Compare versions with several --first-frame.
  compare.py strip <out.png> <exposure> <layer> <file.exr>... [--crop x0 y0 x1 y1]
  compare.py view <in.exr> <out.png> [exposure]

What is judged is the light reflected by the specular lobe, without the highlights of analytic lights, which the direct pass owns.
Errors are of 8x8 blocks, relative to the block's reference and at least a tenth of the region's mean, so that the reference's noise
hardly counts. "noise" is the same measure between two halves of the reference, if two are given (separated by a comma).
"""
import json, sys
import numpy as np
import OpenImageIO as oiio

LUMA = np.array([0.2126, 0.7152, 0.0722], np.float32)

def read(path):
    f = oiio.ImageInput.open(path)
    if f is None: raise SystemExit(oiio.geterror())
    names, pixels = f.spec().channelnames, f.read_image("float")
    f.close()
    def layer(name):
        prefix = name + "." if name else ""
        return np.stack([pixels[..., names.index(prefix + c)] for c in "RGB"], -1)
    return layer

def tone(v, exposure):
    v = np.maximum(v, 0) * exposure
    v = np.clip(v * (2.51 * v + 0.03) / (v * (2.43 * v + 0.59) + 0.14), 0, 1)  # ACES fit by Narkowicz, as in the GI lab
    return np.where(v <= 0.0031308, v * 12.92, 1.055 * np.power(np.maximum(v, 1e-9), 1 / 2.4) - 0.055)

def save(path, image):
    out = oiio.ImageOutput.create(path)
    out.open(path, oiio.ImageSpec(image.shape[1], image.shape[0], 3, "uint8"))
    out.write_image((np.clip(image, 0, 1) * 255 + 0.5).astype(np.uint8))
    out.close()

def option(args, name, count):
    if name not in args: return None
    i = args.index(name)
    values = args[i + 1:i + 1 + count]
    del args[i:i + 1 + count]
    return values

def crop(image, box):
    if box is None: return image
    x0, y0, x1, y1 = (int(v) for v in box)
    return image[y0:y1, x0:x1]

def truth_of(paths):
    layers = [read(p) for p in paths.split(",")]
    mirrored = [l("direct_specular") + l("indirect_specular") - l("analytic_specular") for l in layers]
    total = sum(l("") for l in layers) / len(layers)
    return mirrored, total

def blocks(v, mask):
    h, w = v.shape[0] // 8 * 8, v.shape[1] // 8 * 8
    m = mask[:h, :w].reshape(h // 8, 8, w // 8, 8).mean((1, 3))
    b = (v * mask)[:h, :w].reshape(h // 8, 8, w // 8, 8).mean((1, 3))
    return b[m > 0.99] / m[m > 0.99]

def error(a, b, mask):
    p, q = blocks(a, mask), blocks(b, mask)
    if len(q) == 0: return None
    e = np.abs(p - q) / np.maximum(q, 0.1 * q.mean())
    return e.mean(), np.percentile(e, 95), len(q)

def settled(args):
    png, box, camera = option(args, "--png", 1), option(args, "--crop", 4), option(args, "--camera", 1) or ["main"]
    lab, scene = read(args[0]), json.load(open(args[2]))
    halves, total = truth_of(args[1])
    truth = sum(halves) / len(halves)
    ours, share = lab("specular"), lab("reflectance")
    # The lab stores roughness beside the reflectance only for single frames, so regions come from the materials' names.
    y, t = ours @ LUMA, truth @ LUMA
    seen = share.max(-1) > 1e-4
    print(f"{scene['name']} {camera[0]}: reflected light, mean {y[seen].mean():.4g} nits, reference {t[seen].mean():.4g} ({(y[seen].mean() / t[seen].mean() - 1) * 100:+.1f}%)")
    e = error(y, t, seen.astype(np.float32))
    n = error(halves[0] @ LUMA, halves[1] @ LUMA, seen.astype(np.float32)) if len(halves) > 1 else None
    print(f"  {'all':22} blocks: mean {e[0] * 100:5.1f}%  95th percentile {e[1] * 100:5.1f}%" + (f"  noise {n[0] * 100:.1f}%" if n else ""))
    h, w = y.shape
    gy, gx = np.mgrid[0:h, 0:w]
    px, py = (gx + 0.5) / w, (gy + 0.5) / h
    for r in scene["regions"]:
        if r["camera"] != camera[0]: continue
        inside, pts = np.zeros((h, w), bool), r["polygon"]
        for (x0, y0), (x1, y1) in zip(pts, pts[-1:] + pts[:-1]):
            if y0 != y1: inside ^= ((y0 > py) != (y1 > py)) & (px < (x1 - x0) * (py - y0) / (y1 - y0) + x0)
        inside &= seen
        if inside.sum() < 64: continue
        e = error(y, t, inside.astype(np.float32))
        if e is None: continue
        a, b = ours[inside].mean(0), truth[inside].mean(0)
        print(f"  {r['name']:22} ours {y[inside].mean():9.4g}  reference {t[inside].mean():9.4g}  ratio {' '.join(f'{v:.2f}' for v in a / np.maximum(b, 1e-9))}  blocks: mean {e[0] * 100:5.1f}%  95th {e[1] * 100:5.1f}%")
    if png:
        exposure = next(c for c in scene["cameras"] if c["name"] == camera[0])["exposure_multiplier"]
        full = lab("specular") + lab("gi") + lab("emission") + lab("lights") + lab("highlights")
        d = (y - t) / np.maximum(t + y, 0.02 * t[seen].mean()) * 2
        signed = 1 - np.stack([np.clip(-d, 0, 1), np.abs(np.clip(d, -1, 1)), np.clip(d, 0, 1)], -1)  # red: too bright, blue: too dark
        rows = [np.concatenate([crop(tone(full, exposure), box), crop(tone(total, exposure), box)], 1),
                np.concatenate([crop(tone(ours, exposure), box), crop(tone(truth, exposure), box)], 1)]
        save(png[0], np.concatenate(rows, 0))
        save(png[0].replace(".png", "-error.png"), crop(signed, box))

def moved(args):
    png, box, exposure = option(args, "--png", 1), option(args, "--crop", 4), option(args, "--exposure", 1) or ["1"]
    a, b = read(args[0]), read(args[1])
    x, y = crop(a("specular"), box), crop(b("specular"), box)
    seen = (crop(b("reflectance"), box).max(-1) > 1e-4) & (crop(a("reflectance"), box).max(-1) > 1e-4)
    e = error(x @ LUMA, y @ LUMA, seen.astype(np.float32))
    f = error(crop(a("radiance"), box) @ LUMA, crop(b("radiance"), box) @ LUMA, np.ones(seen.shape, np.float32))
    print(f"  in motion against settled: reflected light, blocks: mean {e[0] * 100:.1f}%  95th {e[1] * 100:.1f}%; arriving light at every pixel: mean {f[0] * 100:.1f}%  95th {f[1] * 100:.1f}%")
    if png: save(png[0], np.concatenate([tone(crop(a("radiance"), box), float(exposure[0])), tone(crop(b("radiance"), box), float(exposure[0]))], 0))

def fine(v):  # what differs from the 5x5 pixels around, relative to them
    p = np.pad(v, 2, mode="edge")
    around = sum(p[2 + y:p.shape[0] - 2 + y, 2 + x:p.shape[1] - 2 + x] for y in range(-2, 3) for x in range(-2, 3)) / 25
    return (v - around) / np.maximum(around, 1e-6)

def grain(args):
    a, b = (read(p)("radiance") @ LUMA for p in args[:2])
    seen = read(args[1])("reflectance").max(-1) > 1e-4
    e = np.abs(fine(a) - fine(b))
    boxes = [("reflecting", None)] + [(args[i], args[i + 1:i + 5]) for i in range(2, len(args), 5)]
    for name, box in boxes:
        v = e[seen] if box is None else crop(e, box).ravel()
        print(f"  grain {name:12} mean {v.mean() * 100:5.2f}%  99.9th percentile {np.percentile(v, 99.9) * 100:6.1f}%")

def specks(args):
    exposure = float(option(args, "--exposure", 1)[0])
    def stands_out(path):
        f = read(path)
        v = tone(f("specular") + f("gi") + f("emission") + f("lights") + f("highlights"), exposure).mean(-1) * 255
        p = np.pad(v, 1, mode="edge")
        around = sum(p[1 + y:p.shape[0] - 1 + y, 1 + x:p.shape[1] - 1 + x] for y in (-1, 0, 1) for x in (-1, 0, 1) if x or y) / 8
        return v - around > 25
    new = stands_out(args[0]) & ~stands_out(args[1])
    for name, box in [("picture", None)] + [(args[i], args[i + 1:i + 5]) for i in range(2, len(args), 5)]:
        print(f"  specks {name:12} {int(crop(new, box).sum())}")

def strip(args):
    box = option(args, "--crop", 4)
    exposure, layer = float(args[1]), args[2]
    images = []
    for p in args[3:]:
        lab = read(p)
        v = lab("specular") + lab("gi") + lab("emission") + lab("lights") + lab("highlights") if layer == "full" else lab(layer)
        images.append(crop(tone(v, exposure), box))
    save(args[0], np.concatenate(images, 1 if images[0].shape[0] > images[0].shape[1] else 0))

if __name__ == "__main__":
    command, args = sys.argv[1], sys.argv[2:]
    if command == "settled": settled(args)
    elif command == "strip": strip(args)
    elif command == "moved": moved(args)
    elif command == "grain": grain(args)
    elif command == "specks": specks(args)
    else:
        v = read(args[0])("")
        save(args[1], tone(v, float(args[2])) if len(args) > 2 else np.clip(v, 0, 1))
