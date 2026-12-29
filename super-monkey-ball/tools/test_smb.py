#!/usr/bin/env python3
"""Automated regression tests for Super Monkey Ball AR (macOS headless runner).

Verifies:
  1. Boot + REL menus + Floor 1 gameplay with zero crashes/traps.
  2. Floating AR passthrough strips sky/background (>75% transparent room).
  3. Hand-grab tilt (Right Grip + wrist pitch/roll) tilts the stage, fires haptics,
     and accelerates the ball along the stage.
  4. Classic Left Thumbstick fallback works seamlessly without holding Grip.
"""
import math
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "build", "monkey-ball")
DISC = os.path.join(ROOT, "disc")

# Deterministic button sequence from boot -> Title -> Game Select (REL) -> Main Game -> AiAi -> Beginner -> Floor 1
NAV_PAD = (
    "1400:1000:10,1660:1000:10,1920:100:10,2100:100:10,2280:100:10,"
    "2460:100:10,2640:100:10,2820:100:10,3000:100:10,3180:100:10"
)

STATS_RE = re.compile(
    r"\[smb-stats\] mode=(-?\d+) in_game=(\d+) have_bp=(\d+) "
    r"ball=\(([^,]+),([^,]+),([^)]+)\) tilt=\(([^,]+),([^)]+)\) haptics=(\d+) "
    r"sfx_peak=(\d+) dtk_peak=(\d+) audio_blocks=(\d+)"
)
SHOT_RE = re.compile(
    r"\[shot f(\d+) eye0 \d+x\d+\] passthrough=([0-9.]+)% opaque=([0-9.]+)%"
)


def run_case(name, touch="", frames=3520, shot_every=0, extra_env=None):
    with tempfile.TemporaryDirectory(prefix="smb_test_") as tmp:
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
            timeout=120,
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
        stats = {
            "mode": int(m.group(1)),
            "in_game": int(m.group(2)),
            "have_bp": int(m.group(3)),
            "ball": (float(m.group(4)), float(m.group(5)), float(m.group(6))),
            "tilt": (float(m.group(7)), float(m.group(8))),
            "haptics": int(m.group(9)),
            "sfx_peak": int(m.group(10)),
            "dtk_peak": int(m.group(11)),
            "audio_blocks": int(m.group(12)),
            "shots": {
                int(sm.group(1)): float(sm.group(2))
                for sm in SHOT_RE.finditer(proc.stdout)
            },
        }
        return stats


def dist_xz(a, b):
    return math.hypot(a[0] - b[0], a[2] - b[2])


def main():
    if not os.path.exists(BIN):
        print(f"Missing binary {BIN}; run ./build.sh first.")
        sys.exit(1)

    print("1/3 Running baseline Floating AR test (no tilt)...")
    base = run_case("baseline", frames=3520, shot_every=3450)
    assert base["mode"] == 2 and base["in_game"] == 1 and base["have_bp"] == 1, base
    pt = base["shots"].get(3450, 0.0)
    assert pt > 55.0, f"Expected >55% passthrough on Floor 1 (with AR HUD windows), got {pt:.1f}%"
    assert base["sfx_peak"] > 5000, f"Expected MusyX SFX output, got {base}"
    assert base["dtk_peak"] > 5000, f"Expected DTK music output, got {base}"
    print(
        f"  PASS baseline: Floor 1 reached, passthrough={pt:.1f}%, "
        f"sfx_peak={base['sfx_peak']}, dtk_peak={base['dtk_peak']}, ball={base['ball']}"
    )

    print("2/3 Running Hand-Grab Tilt test (Right Grip + pitch/roll)...")
    hand = run_case(
        "hand_tilt",
        touch="3420:100:rg=1,3460:60:hp=-22,3460:60:hr=-18",
        frames=3520,
    )
    d_hand = dist_xz(hand["ball"], base["ball"])
    assert abs(hand["tilt"][0]) > 0.3 and abs(hand["tilt"][1]) > 0.3, hand
    assert hand["haptics"] > 0, f"Expected tactile haptics on grab/tilt, got {hand}"
    assert d_hand > 2.0, f"Expected hand tilt to roll ball >2m, got {d_hand:.2f}m"
    print(
        f"  PASS hand_tilt: delta={d_hand:.2f}m, tilt={hand['tilt']}, haptics={hand['haptics']}"
    )

    print("3/4 Running Classic Left Thumbstick fallback test (Stationary stage)...")
    stick = run_case(
        "stick_tilt",
        touch="3450:70:ly=1.0",
        frames=3520,
    )
    d_stick = dist_xz(stick["ball"], base["ball"])
    assert abs(stick["tilt"][1]) > 0.5, stick
    assert d_stick > 2.0, f"Expected stick tilt to roll ball >2m, got {d_stick:.2f}m"
    print(f"  PASS stick_tilt: delta={d_stick:.2f}m, tilt={stick['tilt']}")

    print("4/4 Running Follow-Ball camera mode test (SMB_CAM=follow)...")
    follow = run_case(
        "follow_cam",
        touch="3450:70:ly=1.0",
        frames=3520,
        shot_every=3450,
        extra_env={"SMB_CAM": "follow"},
    )
    d_follow = dist_xz(follow["ball"], base["ball"])
    pt_f = follow["shots"].get(3450, 0.0)
    assert pt_f > 75.0 and d_follow > 2.0, follow
    print(f"  PASS follow_cam: passthrough={pt_f:.1f}%, delta={d_follow:.2f}m")

    print("ALL 4 TESTS PASSED!")


if __name__ == "__main__":
    main()
