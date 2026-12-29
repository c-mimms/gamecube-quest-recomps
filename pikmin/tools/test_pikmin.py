#!/usr/bin/env python3
"""Automated regression tests for Pikmin AR (macOS headless runner).

Verifies:
  1. Full boot through title screen, Memory Card save select, crash intro, and The Impact Site (Day 1).
  2. Floating AR tabletop terrarium passthrough + JAudio v1 stereo audio output (sfx_peak > 5000).
  3. Left thumbstick control moves Olimar cleanly across The Impact Site.
"""
import math
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "build", "pikmin")
DISC = os.path.join(ROOT, "disc")

NAV_PAD = (
    "400:1000:15,560:100:15,720:100:15,900:100:15,1200:100:15,"
    "1500:1000:15,2000:1000:15,2500:1000:15,3000:1000:15,3500:1000:15,"
    "4000:1000:15,4500:1000:15,5000:100:15,5400:100:15,5800:100:15,"
    "6200:100:15,6600:100:15,7000:100:15,7400:100:15,7800:100:15"
)

STATS_RE = re.compile(
    r"\[smb-stats\] mode=(-?\d+) in_game=(\d+) have_bp=(\d+) "
    r"ball=\(([^,]+),([^,]+),([^)]+)\) tilt=\(([^,]+),([^)]+)\) haptics=(\d+) "
    r"sfx_peak=(\d+) dtk_peak=(\d+) audio_blocks=(\d+) ptr=\((\d+),([^,]+),([^)]+)\) focus=\(([^,]+),([^)]+)\)"
)
SHOT_RE = re.compile(
    r"\[shot f(\d+) eye0 \d+x\d+\] passthrough=([0-9.]+)% opaque=([0-9.]+)%"
)


def run_case(name, touch="", frames=8550, shot_every=0, extra_env=None):
    with tempfile.TemporaryDirectory(prefix="pikmin_test_") as tmp:
        env = os.environ.copy()
        env.update(
            {
                "SMB_VR": "1",
                "SMB_TEST_STATS": "1",
                "NF_FRAMES": str(frames),
                "NF_FAST_HEADLESS": "1",
                "NF_SHOT_EVERY": str(shot_every),
                "NF_SHOT_DIR": tmp,
                "NF_HEAD": "0:-32:0:0:0.15:0",
                "NF_PAD": NAV_PAD,
            }
        )
        if touch:
            env["NF_TOUCH"] = touch
        if extra_env:
            env.update(extra_env)
        proc = subprocess.run(
            [BIN, DISC],
            cwd=ROOT,
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            timeout=150,
        )
        if proc.returncode != 0:
            print(f"FAIL [{name}]: exit={proc.returncode}")
            print(proc.stderr[-1000:])
            sys.exit(1)
        m = STATS_RE.search(proc.stdout)
        if not m:
            print(f"FAIL [{name}]: missing [smb-stats] output")
            print(proc.stdout[-1000:])
            sys.exit(1)
        return {
            "mode": int(m.group(1)),
            "in_game": int(m.group(2)),
            "have_bp": int(m.group(3)),
            "pos": (float(m.group(4)), float(m.group(5)), float(m.group(6))),
            "sfx_peak": int(m.group(10)),
            "audio_blocks": int(m.group(12)),
            "ptr": (int(m.group(13)), float(m.group(14)), float(m.group(15))),
            "focus": (float(m.group(16)), float(m.group(17))),
            "shots": {
                int(sm.group(1)): float(sm.group(2))
                for sm in SHOT_RE.finditer(proc.stdout)
            },
        }


def dist_xz(a, b):
    return math.hypot(a[0] - b[0], a[2] - b[2])


def main():
    if not os.path.exists(BIN):
        print(f"Missing binary {BIN}; run ./build.sh first.")
        sys.exit(1)

    print("1/3 Running baseline Floating AR Terrarium test (Impact Site)...")
    base = run_case("baseline", frames=8550, shot_every=8500)
    assert base["mode"] == 2 and base["in_game"] == 1 and base["have_bp"] == 1, base
    pt = base["shots"].get(8500, 0.0)
    assert pt > 20.0, f"Expected >20% passthrough around floating terrarium, got {pt:.1f}%"
    assert base["sfx_peak"] > 5000, f"Expected JAudio v1 output, got {base}"
    print(
        f"  PASS baseline: Impact Site reached, passthrough={pt:.1f}%, "
        f"audio_peak={base['sfx_peak']}, olimar={base['pos']}"
    )

    print("2/3 Running Left Thumbstick movement test (Olimar walking)...")
    walk = run_case("walk", touch="8200:250:ly=1.0", frames=8550)
    d = dist_xz(walk["pos"], base["pos"])
    assert d > 20.0, f"Expected Olimar to walk >20 units, got {d:.2f}"
    print(f"  PASS walk: delta={d:.1f} units, olimar={walk['pos']}")

    print("3/4 Running Hand-Ray Pointer Aiming test (dominant hand -> terrarium floor)...")
    ptr = run_case("pointer", touch="8400:160:wy=0.22,8400:160:hp=-24", frames=8550)
    assert ptr["ptr"][0] == 1, f"Expected hand-ray pointer active on terrarium, got {ptr['ptr']}"
    pr = math.hypot(ptr["ptr"][1], ptr["ptr"][2])
    assert 10.0 < pr <= 265.0, f"Expected pointer offset within throw range, got {ptr['ptr']}"
    print(f"  PASS pointer: active=1, gc_offset=({ptr['ptr'][1]:.1f}, {ptr['ptr'][2]:.1f}), dist={pr:.1f}")

    print("4/4 Running Stationary Garden camera test (SMB_CAM=stationary)...")
    stat = run_case(
        "stationary",
        touch="8200:250:ly=1.0",
        frames=8550,
        shot_every=8000,
        extra_env={"SMB_CAM": "stationary"},
    )
    d_olimar = dist_xz(stat["pos"], base["pos"])
    d_focus = math.hypot(stat["focus"][0] - base["pos"][0], stat["focus"][1] - base["pos"][2])
    assert d_olimar > 200.0, f"Expected Olimar to walk in Stationary mode, got {d_olimar:.1f}"
    assert d_focus < 50.0, f"Expected Stationary focus to stay parked near start, got focus={stat['focus']} vs start={base['pos']}"
    print(f"  PASS stationary: Olimar walked {d_olimar:.1f} units while focus stayed parked (drift={d_focus:.1f})")

    print("ALL 4 TESTS PASSED!")


if __name__ == "__main__":
    main()
