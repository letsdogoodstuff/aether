"""The Stage 3 gate of docs/architecture/radiance.md. The texts are copied from its table and the self-check compares them;
never edit a limit to fit a result."""

PASS, BETWEEN, RETHINK, UNMEASURED = "pass", "between", "rethink", "not measured"

# key: (criterion, pass column, rethink column), verbatim from the table
TABLE = {
    "gi_time": ("Diffuse GI passes at 720p, median of 300 frames", "5.5 ms or less", "over 8 ms"),
    "ray_rate": ("Ray rate with cache lookup, real scene", "200 Mrays/s or more", "under 120"),
    "indirect": ("Mean indirect luminance against path tracer", "within 10%", "over 25% off"),
    "regions": ("Error against path tracer, by region", "no worse than Lumen's", "over 2x Lumen's"),
    "leak": ("Sealed-room leak", "under 1% of outdoor luminance", "visible"),
    "switch": ("Light switch to 90%", "15 frames or fewer", "over 45"),
    "flicker": ("Static camera flicker", "no worse than Lumen's", "visible boiling"),
}
NEEDS_LUMEN = ("regions", "flicker")


def gi_time(ms):
    return PASS if ms <= 5.5 else RETHINK if ms > 8 else BETWEEN


def ray_rate(mrays):
    return PASS if mrays >= 200 else RETHINK if mrays < 120 else BETWEEN


def indirect(bias):
    return PASS if abs(bias) <= 0.10 else RETHINK if abs(bias) > 0.25 else BETWEEN


def leak(share):
    """share: brightest 16x16 block over outdoor luminance. A leak of 1 % of daylight indoors is taken as visible: the
    table has nothing between its two columns that can be told without choosing an exposure."""
    return PASS if share < 0.01 else RETHINK


def switch(frames):
    """frames to 90 %, the frame of the switch counting as 1; -1: never got there."""
    if frames < 0:
        return RETHINK
    return PASS if frames <= 15 else RETHINK if frames > 45 else BETWEEN


JUDGES = {"gi_time": gi_time, "ray_rate": ray_rate, "indirect": indirect, "leak": leak, "switch": switch}


def judge(key, *value):
    """Verdict for a row. None anywhere in the value, or a row that needs Lumen: not measured, never a pass."""
    if key in NEEDS_LUMEN or not value or any(v is None or v != v for v in value):
        return UNMEASURED
    return JUDGES[key](*value)
