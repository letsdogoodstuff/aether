"""Small scenes with closed-form answers, written through the same exporter as the benchmarks."""
import mesh as M
from scene import Scene, gradient_sky

RHO = 0.5


def _plane(name, description):
    s = Scene(name, description)
    s.material("grey", (RHO, RHO, RHO))
    s.add("floor", M.box(-20, 20, -0.1, 0, -20, 20, "grey"))
    s.camera("main", (0, 3.0, 0), (0, 0, 0), 60, up=(0, 0, -1))
    s.ev100 = 6.0
    return s


def point():
    s = _plane("an_point", "Point light 2 m above a Lambert plane, offset from the centre.")
    s.point_light("p", (0.7, 2.0, 0.3), 1000.0, (1.0, 0.6, 0.3))
    return s


def rect():
    s = _plane("an_rect", "Tilted one-sided rect light above a Lambert plane, plus one that faces away.")
    s.rect_light("r", (-0.5, 1.2, 0.2), (0.4, -1.0, 0.2), (0, 0, -1), 0.9, 0.5, 1000.0, (0.4, 0.8, 1.0))
    s.rect_light("away", (1.5, 1.0, 0.0), (0, 1, 0), (0, 0, -1), 0.5, 0.5, 5000.0)
    return s


def sun():
    s = _plane("an_sun", "Sun 50 degrees above a Lambert plane.")
    s.sun((0.6427876, 0.7660444, 0.0), 100000.0)
    return s


def emissive():
    """A mesh emitter: checks emissive strength against the same form factor as the rect light."""
    s = _plane("an_emissive", "Emissive quad facing down, 1.2 m above a Lambert plane.")
    s.material("glow", (0, 0, 0), emissive=(300, 200, 100))
    s.add("emitter", M.box(-0.4, 0.4, 1.2, 1.201, -0.3, 0.3, "glow"))
    s.camera("main", (0, 1.1, 0), (0, 0, 0), 90, up=(0, 0, -1))
    s.cameras.pop(0)
    return s


def furnace_sphere():
    s = Scene("an_furnace", "Isolated spheres in a uniform 1000 nit sky.")
    for n, a, r, m in (("white", 1.0, 1.0, 0.0), ("grey", 0.5, 1.0, 0.0), ("metal", 0.8, 0.0, 1.0)):
        s.material(n, (a, a, a), r, m)
    for i, n in enumerate(("white", "grey", "metal")):
        s.add(n, M.icosphere(0.3, n, 6), ((i - 1) * 3.0, -0.3, 0))
    s.material("plastic", (0.5,) * 3, 0.02, 0.0, 0.5)
    s.add("plastic", M.icosphere(0.3, "plastic", 6), (0, -1.8, 0))
    s.sky = {"type": "uniform", "radiance_nits": [1000.0] * 3}
    s.camera("main", (0, 0, 9.0), (0, 0, 0), 26)
    s.ev100 = 10.0
    return s


def sky():
    """Sky only, four cameras, to check the lat-long orientation convention."""
    s = Scene("an_sky", "Asymmetric sky map seen directly.")
    s.material("grey", (RHO,) * 3)
    s.add("speck", M.box(-0.001, 0.001, -50.0, -49.999, -0.001, 0.001, "grey"))
    w, h = 256, 128
    pixels = []
    for j in range(h):
        for i in range(w):
            pixels.append((100 + 800 * i / w, 100 + 800 * j / h, 400.0))
    s.sky = {"type": "latlong", "file": "an_sky.hdr", "width": w, "height": h, "pixels": pixels}
    for name, target, up in (("fwd", (0, 0, -1), (0, 1, 0)), ("right", (1, 0, 0), (0, 1, 0)),
                             ("back_up", (0, 0.6, 1), (0, 1, 0))):
        s.camera(name, (0, 0, 0), target, 40, up)
    s.ev100 = 9.0
    return s


SCENES = {"an_point": point, "an_rect": rect, "an_sun": sun, "an_emissive": emissive,
          "an_furnace": furnace_sphere, "an_sky": sky}
