"""All benchmark scenes. Every builder returns a Scene; generation is deterministic."""
import math
import random

import mesh as M
import props as P
from scene import Scene, gradient_sky

WHITE = (0.75, 0.74, 0.72)
RAMP = [0.02, 0.08, 0.15, 0.22, 0.3, 0.4, 0.6, 0.9]


def palette(s):
    s.material("white", WHITE)
    s.material("plaster", (0.7, 0.67, 0.62))
    s.material("wood_floor", (0.32, 0.2, 0.11))
    s.material("wood", (0.4, 0.25, 0.13))
    s.material("wood_dark", (0.12, 0.075, 0.045))
    s.material("fabric_blue", (0.08, 0.14, 0.3))
    s.material("fabric_red", (0.42, 0.06, 0.05))
    s.material("fabric_green", (0.11, 0.26, 0.12))
    s.material("fabric_grey", (0.28, 0.27, 0.26))
    s.material("paint_ochre", (0.6, 0.38, 0.12))
    s.material("paint_teal", (0.06, 0.3, 0.32))
    s.material("concrete", (0.35, 0.34, 0.33))
    s.material("ground", (0.22, 0.19, 0.15))


def room(s, size, holes=(), mats=None, wall=0.25, slab=0.2, name="room", partitions=()):
    """Closed room shell with interior [0,w] x [0,h] x [0,d] as one watertight mesh.
    holes: (wall 'x0'|'x1'|'z0'|'z1', a0, a1, y0, y1). partitions: (x0, x1, door_z0, door_z1, door_height)."""
    w, h, d = size
    mats = {"floor": "wood_floor", "ceiling": "white", "wall": "plaster", "outer": "concrete", **(mats or {})}
    xs, ys, zs = [-wall, 0, w, w + wall], [-slab, 0, h, h + slab], [-wall, 0, d, d + wall]
    for side, a0, a1, y0, y1 in holes:
        (zs if side[0] == "x" else xs).extend([a0, a1])
        ys.extend([y0, y1])
    for x0, x1, z0, z1, dh in partitions:
        xs.extend([x0, x1])
        zs.extend([z0, z1])
        ys.append(dh)

    def solid(x, y, z):
        interior = 0 < x < w and 0 < y < h and 0 < z < d
        if interior:
            if not any(x0 < x < x1 and not (z0 < z < z1 and y < dh) for x0, x1, z0, z1, dh in partitions):
                return None
        else:
            for side, a0, a1, y0, y1 in holes:
                outside = {"x0": x < 0, "x1": x > w, "z0": z < 0, "z1": z > d}[side]
                a, inside = (z, 0 < z < d) if side[0] == "x" else (x, 0 < x < w)
                if outside and inside and a0 < a < a1 and y0 < y < y1:
                    return None

        def face(n):
            cx, cy, cz = x, y, z
            if y < 0 and n == (0, 1, 0) and 0 < cx < w and 0 < cz < d:
                return mats["floor"]
            if y > h and n == (0, -1, 0):
                return mats["ceiling"]
            outward = ((x < 0 and n[0] < 0) or (x > w and n[0] > 0) or (z < 0 and n[2] < 0) or
                       (z > d and n[2] > 0) or (y < 0 and n[1] < 0) or (y > h and n[1] > 0))
            return mats["outer"] if outward else mats["wall"]

        return face

    s.add(name, M.cells(xs, ys, zs, solid), group="shell")


def outside(s, extent=30.0, top=-0.2):
    s.add("ground_plane", M.box(-extent, extent, top - 0.3, top, -extent, extent, "ground"))


def daylight(s, toward, lux=100000.0, scale=1.0):
    s.sun(toward, lux)
    s.sky = gradient_sky(f"{s.name}_sky.hdr", [c * scale for c in (1800, 3600, 8000)],
                         [c * scale for c in (7000, 8000, 9500)], [c * scale for c in (5200, 4600, 3800)])


def panel(s, name, mat, x0, x1, y0, y1, z0, z1):
    s.add(name, M.box(x0, x1, y0, y1, z0, z1, mat))


def floor_patch(x0, x1, z0, z1, y=0.0):
    return [(x0, y, z0), (x1, y, z0), (x1, y, z1), (x0, y, z1)]


def wall_z(x0, x1, y0, y1, z):
    return [(x0, y0, z), (x1, y0, z), (x1, y1, z), (x0, y1, z)]


def wall_x(x, y0, y1, z0, z1):
    return [(x, y0, z0), (x, y0, z1), (x, y1, z1), (x, y1, z0)]


# ---------------------------------------------------------------- controlled scenes

def cornell():
    s = Scene("cornell", "Cornell box at room scale (10x the 0.55 m original), one downward rect light under the "
                         "ceiling.")
    s.material("white", (0.73, 0.73, 0.73))
    s.material("red", (0.63, 0.065, 0.05))
    s.material("green", (0.14, 0.45, 0.091))
    w, h, d, t = 5.528, 5.488, 5.592, 0.2

    def solid(x, y, z):
        if -w / 2 < x < w / 2 and 0 < y < h and -d < z:
            return None
        return lambda n: "red" if n == (1, 0, 0) and x < -w / 2 else "green" if n == (-1, 0, 0) and x > w / 2 else "white"

    s.add("shell", M.cells([-w / 2 - t, -w / 2, w / 2, w / 2 + t], [-t, 0, h, h + t], [-d - t, -d, 0], solid))
    s.add("short_box", M.block(1.65, 1.65, 1.65, "white"), (0.93, 0, -1.69), yaw=-17)
    s.add("tall_box", M.block(1.65, 3.3, 1.65, "white"), (-0.9, 0, -3.55), yaw=17)
    s.rect_light("ceiling", (0, h - 0.005, -d / 2), (0, -1, 0), (0, 0, -1), 1.3, 1.05, 80000.0, (1.0, 0.82, 0.6))
    s.camera("main", (0, h / 2, 8.0), (0, h / 2, 0), 39.3)
    s.ev100 = 8.0
    s.region("floor_red_bleed", floor_patch(-2.65, -2.0, -2.0, -0.4))
    s.region("floor_green_bleed", floor_patch(2.05, 2.65, -1.1, -0.2))
    s.region("floor_front", floor_patch(-1.0, 0.2, -1.2, -0.2))
    s.region("back_wall", wall_z(0.2, 2.0, 3.6, 4.7, -d))
    s.region("ceiling", floor_patch(-2.2, -1.1, -3.5, -1.5, h))
    s.region("red_wall", wall_x(-w / 2, 3.6, 4.8, -3.0, -1.5))
    s.region("green_wall", wall_x(w / 2, 3.0, 4.5, -3.0, -1.5))
    s.notes.append("Scaled 10x from the physical box so walls can be 0.2 m thick and game-engine GI works at its "
                   "intended scale. Light power is scaled 100x, so radiance matches the small box.")
    return s


def window_room():
    s = Scene("window_room", "Interior lit only by sun and sky through one window.")
    palette(s)
    room(s, (5.0, 2.7, 4.0), holes=[("x0", 0.9, 2.9, 0.85, 2.25)])
    outside(s)
    daylight(s, (-0.62, 0.68, 0.22))
    s.add("table", P.table(1.3, 0.8, 0.75, "wood"), (1.9, 0, 1.6), group="dining")
    s.add("chair_a", P.chair("wood_dark", "fabric_red"), (1.5, 0, 2.4), yaw=180)
    s.add("chair_b", P.chair("wood_dark", "fabric_green"), (2.4, 0, 0.8))
    s.add("vase", P.vase("paint_teal", 0.32, 0.09, 3), (2.1, 0.75, 1.5))
    s.add("cabinet", M.block(1.4, 0.9, 0.45, "paint_ochre"), (3.3, 0, 0.225))
    s.add("ball", M.icosphere(0.18, "white", 4), (3.2, 0.9, 0.23))
    s.add("partition_screen", M.block(0.06, 1.1, 0.8, "fabric_blue"), (1.1, 0, 3.15))
    s.camera("main", (4.7, 1.65, 3.8), (1.6, 0.85, 1.1), 66)
    s.ev100 = 10.0
    s.region("floor_sunlit_side", floor_patch(0.4, 1.0, 1.0, 1.5))
    s.region("back_wall", wall_z(1.0, 2.0, 1.6, 2.3, 0.0))
    s.region("ceiling", floor_patch(0.3, 1.0, 0.3, 0.9, 2.7))
    s.region("window_wall", wall_x(0.0, 1.0, 2.2, 0.15, 0.75))
    s.region("behind_screen", floor_patch(1.25, 1.6, 2.8, 3.3))
    return s


def emissive_room():
    s = Scene("emissive_room", "Closed dark room lit only by emissive surfaces.")
    palette(s)
    s.material("glow_warm", (0, 0, 0), emissive=(420, 250, 110))
    s.material("glow_cyan", (0, 0, 0), emissive=(60, 420, 600))
    s.material("glow_lamp", (0, 0, 0), emissive=(700, 560, 380))
    room(s, (5.0, 2.7, 4.0))
    panel(s, "panel_warm", "glow_warm", 2.7, 3.9, 1.2, 1.9, 0.0, 0.02)
    panel(s, "strip_cyan", "glow_cyan", 0.0, 0.02, 0.08, 0.14, 0.6, 2.8)
    s.add("table", P.table(0.9, 0.9, 0.55, "wood"), (1.5, 0, 1.3))
    s.add("lamp_cube", M.block(0.18, 0.18, 0.18, "glow_lamp"), (1.35, 0.55, 1.2), yaw=30)
    s.add("vase", P.vase("white", 0.3, 0.085, 5), (1.75, 0.55, 1.45))
    s.add("chair", P.chair("wood_dark", "fabric_red"), (2.45, 0, 1.6), yaw=-70)
    s.add("plinth", M.block(0.5, 0.8, 0.5, "white"), (3.9, 0, 1.0))
    s.add("sculpture", M.icosphere(0.22, "paint_ochre", 4, P.noise(7, 0.04, 6)), (3.9, 0.84, 1.0))
    s.switch_light("glow_warm", [(0, True), (60, False)], 180)
    s.camera("main", (4.6, 1.65, 3.75), (1.8, 0.85, 0.9), 62)
    s.ev100 = 5.0
    s.region("back_wall_near_panel", wall_z(2.0, 2.6, 1.2, 1.9, 0.0))
    s.region("floor_cyan", floor_patch(0.15, 0.55, 1.8, 2.5))
    s.region("ceiling", floor_patch(0.7, 1.7, 0.4, 1.1, 2.7))
    s.region("floor_under_table", floor_patch(1.25, 1.75, 1.1, 1.5))
    s.region("floor_mid", floor_patch(3.1, 3.5, 1.6, 2.1))
    return s


def glossy_room():
    s = Scene("glossy_room", "Mirror, glossy roughness ramp, emissive ceiling panel and a ball that crosses the view.")
    palette(s)
    s.material("mirror", (0.95, 0.95, 0.95), 0.0, 1.0)
    s.material("floor_gloss", (0.1, 0.1, 0.11), 0.12, 0.0, 0.5)
    s.material("ball_red", (0.6, 0.03, 0.02), 0.25, 0.0, 0.5)
    s.material("glow_ceiling", (0, 0, 0), emissive=(900, 860, 800))
    for i, r in enumerate(RAMP):
        s.material(f"ramp_{i}", (0.75, 0.75, 0.75), r, 1.0)
    room(s, (6.0, 3.0, 5.0), mats={"floor": "floor_gloss"})
    panel(s, "ceiling_panel", "glow_ceiling", 2.2, 3.8, 2.98, 3.0, 1.6, 3.0)
    panel(s, "mirror", "mirror", 1.4, 4.6, 0.55, 2.25, 0.0, 0.02)
    for i in range(8):
        x = 0.6 + i * 0.6
        s.add(f"plate_{i}", M.box(0.01, 0.59, 0, 0.012, -0.5, 0.5, f"ramp_{i}"), (x, 0, 2.3))
        s.add(f"sphere_{i}", M.icosphere(0.17, f"ramp_{i}", 4), (x + 0.3, 0, 0.9))
    s.add("pillar_red", M.block(0.3, 1.6, 0.3, "fabric_red"), (0.45, 0, 0.9))
    s.add("pillar_green", M.block(0.3, 1.6, 0.3, "fabric_green"), (5.55, 0, 0.9))
    s.add("moving_ball", M.icosphere(0.25, "ball_red", 5), (1.4, 0.012, 2.95))
    s.animate("moving_ball", [(0, (1.4, 0.012, 2.95)), (119, (4.6, 0.012, 2.95))], 120)
    s.camera("main", (3.0, 2.1, 4.95), (3.0, 0.4, 1.4), 60)
    s.ev100 = 8.0
    s.region("mirror_left", wall_z(1.6, 2.4, 1.2, 2.0, 0.02))
    for i in (0, 2, 4, 6):
        x = 0.6 + i * 0.6
        s.region(f"plate_{i}", floor_patch(x + 0.05, x + 0.55, 1.85, 2.25, 0.012))
    s.region("floor_gloss", floor_patch(2.2, 3.8, 1.3, 1.65))
    s.region("back_wall", wall_z(4.8, 5.4, 1.8, 2.5, 0.0))
    return s


def offscreen_emitter():
    s = Scene("offscreen_emitter", "All light comes from emitters behind the camera; nothing emissive is in view.")
    palette(s)
    s.material("glow_warm", (0, 0, 0), emissive=(900, 520, 220))
    s.material("glow_cool", (0, 0, 0), emissive=(120, 420, 800))
    s.material("metal_brushed", (0.8, 0.8, 0.8), 0.12, 1.0)
    room(s, (6.0, 2.8, 5.0))
    panel(s, "emitter_warm", "glow_warm", 0.0, 0.03, 0.5, 1.9, 3.9, 4.8)
    panel(s, "emitter_cool", "glow_cool", 5.97, 6.0, 0.5, 1.9, 3.9, 4.8)
    panel(s, "metal_plate", "metal_brushed", 3.9, 5.1, 0.7, 1.9, 0.0, 0.03)
    s.add("block_a", M.block(0.6, 0.9, 0.6, "white"), (1.8, 0, 1.3), yaw=25)
    s.add("block_b", M.block(0.5, 0.45, 0.5, "paint_ochre"), (4.1, 0, 1.5), yaw=-15)
    s.add("sphere", M.icosphere(0.35, "white", 5), (3.0, 0, 1.0))
    s.add("post", M.cylinder(0.08, 1.8, "white"), (2.4, 0, 2.0))
    s.camera("main", (3.0, 1.55, 3.7), (3.0, 0.9, 0.6), 52)
    s.ev100 = 5.5
    s.region("back_wall_left", wall_z(0.9, 1.4, 1.2, 2.2, 0.0))
    s.region("back_wall_mid", wall_z(2.7, 3.5, 1.6, 2.3, 0.0))
    s.region("metal_plate", wall_z(4.0, 5.0, 0.9, 1.7, 0.03))
    s.region("floor_left", floor_patch(1.1, 1.5, 0.6, 1.1))
    s.region("floor_right", floor_patch(4.5, 4.9, 0.6, 1.1))
    return s


def furniture_room():
    s = Scene("furniture_room", "Furnished living room, window daylight plus a lamp; a chair and table move.")
    palette(s)
    room(s, (6.0, 2.7, 5.0), holes=[("x0", 1.4, 3.4, 0.7, 2.2)])
    outside(s)
    daylight(s, (-0.6, 0.7, -0.2), 60000.0, 0.8)
    s.add("sofa", P.sofa("wood_dark", "fabric_blue", 11), (3.3, 0, 0.55))
    s.add("coffee_table", P.table(1.1, 0.6, 0.4, "wood"), (3.3, 0, 1.75))
    s.add("vase", P.vase("paint_ochre", 0.28, 0.08, 8), (3.0, 0.4, 1.75))
    s.add("chair", P.chair("wood_dark", "fabric_red"), (4.9, 0, 2.0), yaw=-90)
    frame, books = P.bookshelf("wood", ["fabric_red", "fabric_blue", "fabric_green", "white", "paint_ochre"], 4, 1.8, 5)
    s.add("shelf", frame, (5.85, 0, 1.0), yaw=-90, group="library")
    s.add("books", books, (5.85, 0, 1.0), yaw=-90, group="library")
    s.add("plant", P.plant("concrete", "fabric_green", "wood_dark", 2, 220, 5, 6), (0.55, 0, 0.55))
    s.add("lamp_pole", M.cylinder(0.02, 1.55, "wood_dark"), (1.45, 0, 0.45), group="lamp")
    s.add("lamp_foot", M.lathe([(0, 0), (0.14, 0), (0.14, 0.02), (0.021, 0.02), (0.021, 0.03), (0, 0.03)],
                               "wood_dark"), (1.45, 0, 0.45), group="lamp", solid=False)
    s.point_light("lamp", (1.45, 1.65, 0.45), 900.0, (1.0, 0.7, 0.4))
    s.animate("chair", [(0, (4.9, 0, 2.0), -90), (30, (4.9, 0, 2.0), -90), (90, (2.2, 0, 3.1), -90)], 120)
    s.animate("coffee_table", [(0, (3.3, 0, 1.75)), (60, (3.3, 0, 1.75)), (110, (3.6, 0, 3.0))], 120)
    s.animate("vase", [(0, (3.0, 0.4, 1.75)), (60, (3.0, 0.4, 1.75)), (110, (3.3, 0.4, 3.0))], 120)
    s.camera("main", (5.3, 1.65, 4.7), (2.3, 0.7, 1.0), 55)
    s.ev100 = 9.5
    s.region("floor_open", floor_patch(2.0, 2.8, 2.4, 3.0))
    s.region("back_wall", wall_z(2.4, 4.2, 1.5, 2.2, 0.0))
    s.region("ceiling", floor_patch(0.8, 2.0, 0.5, 1.2, 2.7))
    s.region("under_coffee_table", floor_patch(2.9, 3.7, 1.6, 1.9))
    s.region("behind_chair_start", floor_patch(4.2, 4.6, 1.8, 2.2))
    return s


def furnace():
    s = Scene("furnace", "White furnace: uniform 1000 nit sky, floating convex objects. Albedo 1 must vanish.")
    for name, a in (("albedo_100", 1.0), ("albedo_050", 0.5), ("albedo_018", 0.18)):
        s.material(name, (a, a, a))
    for name, r in (("metal_r002", 0.02), ("metal_r025", 0.25), ("metal_r050", 0.5), ("metal_r100", 1.0)):
        s.material(name, (1, 1, 1), r, 1.0)
    s.material("dielectric", (0.5, 0.5, 0.5), 0.3, 0.0, 0.5)
    names = ["albedo_100", "albedo_050", "albedo_018", "dielectric",
             "metal_r002", "metal_r025", "metal_r050", "metal_r100"]
    for i, m in enumerate(names):
        x, y = (i % 4 - 1.5) * 1.1, 1.1 if i < 4 else 0.0
        s.add("sphere_" + m, M.icosphere(0.33, m, 5), (x, y - 0.33, 0))
    s.sky = {"type": "uniform", "radiance_nits": [1000.0, 1000.0, 1000.0]}
    s.camera("main", (0, 0.55, 6.0), (0, 0.55, 0), 24)
    s.ev100 = 10.0
    for i, m in enumerate(names):
        x, y = (i % 4 - 1.5) * 1.1, 1.1 if i < 4 else 0.0
        s.region(m, wall_z(x - 0.15, x + 0.15, y - 0.15, y + 0.15, 0.31), shrink=0.0)
    s.region("sky", wall_z(-2.15, -1.95, 0.4, 0.7, 0.0), shrink=0.0)
    s.notes.append("Expected radiance: albedo_100 = 1000 nits, albedo_050 = 500, albedo_018 = 180 (minus under 1% "
                   "from neighbouring spheres). Single-scatter GGX loses energy as roughness grows.")
    return s


def outdoor():
    s = Scene("outdoor", "Default outdoor look: sun, gradient sky, ground and simple objects.")
    palette(s)
    s.material("chrome", (0.9, 0.9, 0.9), 0.05, 1.0)
    s.material("gold", (1.0, 0.77, 0.34), 0.3, 1.0)
    s.material("paint_red", (0.55, 0.04, 0.03), 0.35, 0.0, 0.5)
    s.material("matte_white", (0.8, 0.8, 0.8), 0.8, 0.0, 0.5)
    s.material("stone", (0.3, 0.27, 0.22), 0.9, 0.0, 0.5)
    s.material("grass", (0.09, 0.13, 0.04), 0.9, 0.0, 0.5)
    s.material("slab", (0.28, 0.27, 0.25), 0.7, 0.0, 0.5)
    s.material("leaf", (0.06, 0.16, 0.03), 0.6, 0.0, 0.5)
    s.material("bark", (0.11, 0.07, 0.045), 0.9, 0.0, 0.5)
    s.add("ground_plane", M.box(-60, 60, -0.5, -0.05, -60, 60, "grass"))
    s.add("paving", M.box(-4, 4, -0.05, 0, -3, 3, "slab"))
    s.add("sphere_white", M.icosphere(0.5, "matte_white", 5), (-2.2, 0, 0.3))
    s.add("sphere_chrome", M.icosphere(0.5, "chrome", 5), (-0.8, 0, 0.9))
    s.add("sphere_gold", M.icosphere(0.4, "gold", 5), (0.5, 0, 1.5))
    s.add("cube_red", M.rounded_box(0.9, 0.9, 0.9, 0.04, "paint_red", step=0.1), (1.8, 0, 0.4), yaw=30)
    for i, x in enumerate((-2.4, -0.8, 0.8, 2.4)):
        s.add(f"column_{i}", M.lathe([(0, 0), (0.26, 0), (0.26, 0.12), (0.19, 0.12), (0.17, 2.3), (0.26, 2.3),
                                      (0.26, 2.42), (0, 2.42)], "stone", 48), (x, 0, -2.2))
    s.add("lintel", M.box(-2.75, 2.75, 2.42, 2.72, -2.5, -1.9, "stone"))
    s.add("block_wall", M.block(0.35, 1.3, 2.2, "stone"), (3.4, 0, -0.6))
    rng = random.Random(9)
    for i, (x, z) in enumerate([(-6.5, -5), (6.0, -4), (8.5, -10), (-9, -12), (2.0, -14)]):
        h = rng.uniform(1.4, 2.2)
        s.add(f"trunk_{i}", M.cylinder(0.18, h, "bark", 16), (x, -0.05, z), group=f"tree_{i}")
        s.add(f"crown_{i}", M.icosphere(1.2, "leaf", 4, P.noise(20 + i, 0.3, 7)), (x, h - 0.55, z),
              group=f"tree_{i}")
    daylight(s, (0.45, 0.64, 0.62))
    s.camera("main", (0.6, 1.7, 7.2), (0.0, 0.9, 0.0), 45)
    s.ev100 = 14.0
    s.region("paving_lit", floor_patch(-1.6, -0.6, 2.0, 2.6))
    s.region("paving_front", floor_patch(1.5, 2.7, 1.8, 2.7))
    s.region("grass", floor_patch(-4.8, -4.2, 0.0, 1.0, -0.05))
    s.region("lintel", wall_z(-1.5, 1.5, 2.45, 2.69, -1.9))
    return s


# ---------------------------------------------------------------- Stage 3

def stage3(variant="main"):
    name = "stage3" if variant == "main" else "stage3_" + variant
    s = Scene(name, {"main": "Stage 3 gate: two rooms, about 1 M unique triangles, small distant window, door, "
                             "emissive panel, mirror, roughness ramp and a moving ball.",
                     "overlap": "Stage 3 with 100 interpenetrating stacked meshes in room A.",
                     "sealed": "Stage 3 with the door closed and no window: room B must be black."}[variant])
    sealed = variant == "sealed"
    palette(s)
    s.material("mirror", (0.95, 0.95, 0.95), 0.0, 1.0)
    s.material("glow_panel", (0, 0, 0), emissive=(600, 500, 380))
    s.material("stone_relief", (0.42, 0.36, 0.28))
    s.material("curtain", (0.45, 0.12, 0.09))
    s.material("rug", (0.32, 0.1, 0.08))
    for i in range(6):
        s.material(f"ramp_{i}", (0.8, 0.8, 0.8), RAMP[i + (1 if i > 3 else 0) + (1 if i > 4 else 0)], 1.0)
    h = 2.8
    holes = [] if sealed else [("x1", 2.1, 2.7, 1.3, 1.8)]
    room(s, (10.2, h, 5.0), holes=holes, partitions=[(6.0, 6.2, 2.0, 2.9, 2.1)])
    outside(s)
    daylight(s, (0.75, 0.6, 0.22))

    # door
    if sealed:
        s.add("door", M.box(6.08, 6.12, 0, 2.1, 2.0, 2.9, "wood"), group="shell")
    else:
        s.add("door", M.box(0, 0.9, 0.005, 2.095, -0.04, 0, "wood"), (6.25, 0, 2.0), yaw=-10)

    # room A
    panel(s, "panel", "glow_panel", 4.3, 5.5, 1.45, 2.05, 0.0, 0.02)
    panel(s, "mirror", "mirror", 2.5, 3.8, 0.85, 2.15, 0.0, 0.02)
    s.add("sideboard", M.block(2.0, 0.6, 0.45, "wood_dark"), (3.3, 0, 0.225))
    for i in range(6):
        s.add(f"ramp_sphere_{i}", M.icosphere(0.12, f"ramp_{i}", 4), (2.55 + i * 0.3, 0.6, 0.25))
    s.add("sofa", P.sofa("wood_dark", "fabric_blue", 21, 3, 0.015), (3.0, 0, 4.5), yaw=180)
    rug = M.rounded_box(2.5, 0.016, 1.7, 0.007, "rug", step=0.0125, bevel=3, displace=P.noise(31, 0.0025, 140))
    s.add("rug", rug, (3.0, 0.0025, 3.0))
    top = 0.0025 + max(p[1] for p in rug["rug"].p)  # table feet rest on the highest rug fibre
    s.add("coffee_table", P.table(1.0, 0.55, 0.4, "wood"), (3.0, top, 3.25))
    s.add("vase_a", P.vase("paint_teal", 0.3, 0.085, 1, 160, 60), (2.75, top + 0.4, 3.25))
    s.add("vase_b", P.vase("white", 0.18, 0.1, 2, 160, 60), (3.3, top + 0.4, 3.2))
    s.add("plant_a", P.plant("concrete", "fabric_green", "wood_dark", 6, 300, 7, 9), (5.55, 0, 4.5))
    s.add("plinth_a", M.block(0.45, 0.75, 0.45, "white"), (5.5, 0, 0.8))
    s.add("sculpture_a", M.icosphere(0.2, "paint_ochre", 6, P.noise(41, 0.05, 9)), (5.5, 0.8, 0.8))
    s.add("lamp_pole", M.cylinder(0.02, 1.6, "wood_dark"), (1.3, 0, 0.6))
    s.point_light("lamp", (1.3, 1.72, 0.6), 700.0, (1.0, 0.72, 0.45))
    s.add("moving_ball", M.icosphere(0.18, "fabric_red", 5), (4.7, 0, 4.0))
    s.animate("moving_ball", [(0, (4.7, 0, 4.0)), (119, (4.7, 0, 1.2))], 120)

    # room B
    frame, books = P.bookshelf("wood", ["fabric_red", "fabric_blue", "fabric_green", "white", "paint_ochre",
                                        "fabric_grey"], 12, 2.6, 6)
    s.add("shelf", frame, (8.2, 0, 0.15), group="library")
    s.add("books", books, (8.2, 0, 0.15), group="library")
    s.add("relief", M.rounded_box(2.4, 1.3, 0.08, 0.02, "stone_relief", step=0.014, bevel=3,
                                  displace=P.noise(51, 0.02, 24)), (8.3, 0.8, 4.93))
    for k, (z, seed) in enumerate(((1.82, 1), (2.98, 2))):
        s.add(f"curtain_{k}", P.curtain("curtain", 0.45, 2.45, 4, seed, 90, 190), (10.12, 0.02, z), yaw=-90)
    s.add("desk", P.table(0.7, 1.4, 0.74, "wood"), (9.55, 0, 1.0))
    s.add("vase_c", P.vase("paint_ochre", 0.34, 0.09, 3, 160, 60), (9.55, 0.74, 1.3))
    s.add("chair_b", P.chair("wood_dark", "fabric_green"), (8.85, 0, 1.0), yaw=90)
    s.add("plinth_b", M.block(0.45, 0.7, 0.45, "white"), (7.2, 0, 4.2))
    s.add("sculpture_b", M.icosphere(0.22, "white", 6, P.noise(61, 0.06, 7)), (7.2, 0.76, 4.2))
    s.add("plant_b", P.plant("paint_teal", "fabric_green", "wood_dark", 7, 300, 7, 9), (9.7, 0, 4.4))

    if variant == "overlap":
        slab = M.rounded_box(0.7, 0.03, 0.45, 0.012, "fabric_grey", step=0.05)
        rng = random.Random(77)
        for i in range(100):
            s.add(f"stack_{i:03d}", slab, (5.42 + rng.uniform(-0.03, 0.03), i * 0.005, 3.2 + rng.uniform(-0.03, 0.03)),
                  yaw=rng.uniform(-12, 12), key="stack_slab", group="stack")

    if sealed:
        s.animation = {"fps": 60, "frames": 1, "objects": [], "cameras": [], "lights": []}
        s.camera("main", (9.9, 1.6, 3.9), (6.2, 0.9, 1.6), 58)
        s.ev100 = 6.0
        s.region("whole_image", _screen_patch(s), shrink=0.0,
                 note="truth is exactly black; compare against outdoor luminance, about 20000 nits for lit ground")
        s.region("door", wall_x(6.2, 0.2, 1.9, 2.1, 2.8))
    else:
        s.switch_light("lamp", [(0, True), (60, False)], 120)
        s.camera("main", (0.5, 1.6, 3.35), (5.5, 0.95, 1.95), 58)
        s.camera("room_b", (7.8, 1.6, 4.5), (9.3, 1.15, 1.2), 62, ev100=8.0)
        s.ev100 = 6.0
        s.region("floor_a", floor_patch(4.1, 4.4, 1.3, 1.9))
        s.region("ceiling_a", floor_patch(4.5, 5.8, 1.0, 2.0, h))
        s.region("wall_near_door", wall_x(6.0, 1.0, 2.2, 0.9, 1.7))
        s.region("back_wall_a", wall_z(4.3, 5.4, 2.25, 2.65, 0.0))
        s.region("mirror", wall_z(2.7, 3.6, 1.2, 1.9, 0.02))
        s.region("sideboard_front", wall_z(2.5, 4.1, 0.08, 0.5, 0.45))
        s.region("doorway_room_b", wall_x(6.2, 0.9, 1.9, 2.3, 2.8))
        s.region("room_b_floor", floor_patch(8.7, 9.3, 1.6, 2.2), camera="room_b")
        s.region("room_b_ceiling", floor_patch(9.7, 10.15, 0.5, 1.4, h), camera="room_b")
        s.region("room_b_far_wall", wall_x(10.2, 1.25, 1.9, 0.8, 1.45), camera="room_b")
    return s


def _screen_patch(s):
    """Four world points that project to the image corners (slightly inset)."""
    from scene import camera_basis
    cam = s.cameras[0]
    r, u, f = camera_basis(cam)
    t = math.tan(math.radians(cam["vfov_deg"]) / 2)
    return [M.add(cam["position"], M.add(f, M.add(M.mul(r, x * t * 16 / 9), M.mul(u, y * t))))
            for x, y in ((-0.98, 0.98), (0.98, 0.98), (0.98, -0.98), (-0.98, -0.98))]


SCENES = {
    "cornell": cornell, "window_room": window_room, "emissive_room": emissive_room, "glossy_room": glossy_room,
    "offscreen_emitter": offscreen_emitter, "furniture_room": furniture_room, "furnace": furnace,
    "outdoor": outdoor, "stage3": stage3, "stage3_overlap": lambda: stage3("overlap"),
    "stage3_sealed": lambda: stage3("sealed"),
}
