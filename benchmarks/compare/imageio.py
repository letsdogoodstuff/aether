"""EXR/PNG I/O through OpenImageIO, as bundled with Blender's Python."""
import numpy as np
import OpenImageIO as oiio


def read(path):
    """All channels as {name: float32 (h, w)}."""
    img = oiio.ImageInput.open(path)
    if img is None:
        raise FileNotFoundError(f"{path}: {oiio.geterror()}")
    spec = img.spec()
    px = img.read_image(oiio.FLOAT)
    img.close()
    return {n: px[..., i] for i, n in enumerate(spec.channelnames)}


def rgb(channels, prefix=""):
    return np.stack([channels[prefix + c] for c in "RGB"], axis=-1).astype(np.float64)


def read_rgb(path):
    return rgb(read(path))


def write_exr(path, channels):
    names = list(channels)
    h, w = channels[names[0]].shape
    spec = oiio.ImageSpec(w, h, len(names), oiio.FLOAT)
    spec.channelnames = tuple(names)
    spec.attribute("compression", "zip")
    out = oiio.ImageOutput.create(path)
    if not out.open(path, spec):
        raise OSError(out.geterror())
    out.write_image(np.stack([channels[n] for n in names], axis=-1).astype(np.float32))
    out.close()


def write_png(path, image):
    """image: (h, w, 3) display values in [0, 1]."""
    data = (np.clip(image, 0, 1) * 255 + 0.5).astype(np.uint8)
    h, w = data.shape[:2]
    out = oiio.ImageOutput.create(path)
    if not out.open(path, oiio.ImageSpec(w, h, 3, oiio.UINT8)):
        raise OSError(out.geterror())
    out.write_image(data)
    out.close()


def read_png(path):
    ch = read(path)
    return np.stack([ch[c] for c in "RGB"], axis=-1)
