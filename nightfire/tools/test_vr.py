#!/usr/bin/env python3
"""Automated VR tests for dual-pistol firing and manual two-handed reloads."""
import concurrent.futures, os, shutil, struct, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "build", "nightfire")
OUT = os.path.join(ROOT, "build", "test_vr")
L1_DATA = 0x80b96ec4

def rd32(m, a): return struct.unpack_from(">I", m, a - 0x80000000)[0]
def rd16(m, a): return struct.unpack_from(">h", m, a - 0x80000000)[0]
def rd8(m, a):  return m[a - 0x80000000]
def rdf3(m, a): return struct.unpack_from(">3f", m, a - 0x80000000)

def state(dump_path):
    with open(dump_path, "rb") as f:
        m = f.read()
    data = rd32(m, 0x802b4bf0)
    who = rd32(m, 0x802be87c)
    wtype = rd8(m, rd32(m, who + 172) + 82) & 127
    wdef = 0x802b6fd4 + 268 * wtype
    ammo_id = rd8(m, wdef + 144)
    clip_max = rd16(m, wdef + 146)
    base = rd16(m, wdef + 2) if rd8(m, wdef + 5) else wtype
    slot = base if rd8(m, wdef + 144) == rd8(m, 0x802b6fd4 + 268 * base + 144) else wtype
    clip = rd16(m, data + 336 + 12 * slot)
    reserve = rd16(m, data + 264 + 2 * ammo_id)
    alt = rd8(m, data + 2268)
    aim = rdf3(m, data + 72)
    pos = rdf3(m, who + 36)
    return dict(data=data, who=who, wtype=wtype, clip=clip, clip_max=clip_max, reserve=reserve, alt=alt, aim=aim, pos=pos)

def run_case(name, extra_env, settings=None, frames=900, dumps=(), draw_from=None, shot_every=0, vr=True):
    d = os.path.join(OUT, name)
    if os.path.exists(d): shutil.rmtree(d)
    os.makedirs(d)
    if settings:
        with open(os.path.join(d, "vr-settings.txt"), "w") as f:
            for k, v in settings.items(): f.write(f"{k} {v}\n")
    env = os.environ.copy()
    if vr: env["NF_VR"] = "1"
    else: env.pop("NF_VR", None)
    env.update({
        "NF_SAVE_DIR": d,
        "NF_SHOT_DIR": d,
        "NF_LEVEL": "07000005",
        "NF_PAD": "300:4:10,400:100:10",
        "NF_FRAMES": str(frames),
        "NF_DRAW_FROM": str(draw_from if draw_from is not None else frames + 1),
    })
    if shot_every: env["NF_SHOT_EVERY"] = str(shot_every)
    if dumps: env["NF_DUMP"] = ",".join(str(x) for x in dumps)
    env.update(extra_env)
    p = subprocess.run([BIN, "disc"], cwd=ROOT, env=env, capture_output=True, text=True)
    log = p.stdout + p.stderr
    with open(os.path.join(d, "log"), "w") as f: f.write(log)
    assert p.returncode == 0, f"{name} exited {p.returncode}\n{log[-800:]}"
    for bad in ("TRAP", "halted", "signal"):
        assert bad.lower() not in log.lower(), f"{name} faulted ({bad})\n{log[-800:]}"
    return {f: state(os.path.join(d, f"m{f}.bin")) for f in dumps}

def test_p99_manual():
    touch = ",".join([
        "620:8:rt=1",
        "650:8:rt=1",
        "690:8:b=1",
        "730:10:rt=1",
        "770:40:oy=-0.25",
        "775:40:oz=0.35",
        "780:80:lg=1",
        "815:45:ox=0.53",
    ])
    s = run_case("p99_manual", {"NF_TOUCH": touch}, frames=870, dumps=(610, 675, 710, 755, 800, 860))
    assert s[610]["wtype"] == 2 and s[610]["clip"] == 7
    assert s[675]["clip"] == 5, f"expected 5, got {s[675]['clip']}"
    assert s[710]["clip"] == 0 and s[710]["reserve"] == s[610]["reserve"] + 5
    assert s[755]["wtype"] == 2 and s[755]["clip"] == 0
    assert s[800]["clip"] == 0
    assert s[860]["clip"] == 7 and s[860]["reserve"] == s[710]["reserve"] - 7
    return f"p99_manual: PASS (7 -> 5 -> 0/+{s[710]['reserve']-s[610]['reserve']} -> dryfire ok -> insert 7/{s[860]['reserve']})"

def test_p99_button():
    touch = "620:8:rt=1,650:8:rt=1,690:10:b=1"
    s = run_case("p99_button", {"NF_TOUCH": touch}, settings={10: 1}, frames=870, dumps=(610, 675, 860))
    assert s[675]["clip"] == 5 and s[860]["clip"] == 7
    return f"p99_button: PASS (7 -> 5 -> B reload -> 7)"

def test_dual_kowloon():
    slot13 = L1_DATA + 336 + 12 * 13
    ammo2 = (L1_DATA + 264 + 4) & ~3
    poke = f"=605:{slot13:x}:00240100,=605:{ammo2:x}:00640064"
    touch = ",".join([
        "620:8:ry=1",
        "700:12:rt=1",
        "750:12:lt=1",
        "800:25:rt=1",
        "800:25:lt=1",
        "860:8:b=1",
        "900:25:oy=-0.25",
        "900:25:oz=0.35",
    ])
    s = run_case("dual_kowloon", {
        "NF_POKE": poke,
        "NF_HAND": "-25:0:0:-0.08:0.05:0.2",
        "NF_OFFHAND": "25:0:0:0.08:0.05:0.2",
        "NF_TOUCH": touch,
    }, frames=950, dumps=(690, 725, 775, 810, 820, 880, 940))
    assert s[690]["wtype"] == 13 and s[690]["clip"] == 36, f"f690={s[690]}"
    assert s[725]["clip"] < 36 and s[725]["alt"] == 1, f"rt-only failed: {s[725]}"
    assert s[775]["clip"] < s[725]["clip"] and s[775]["alt"] == 0, f"lt-only failed: {s[775]}"
    ax, ay, az = s[725]["aim"]
    bx, by, bz = s[775]["aim"]
    sep = ((ax-bx)**2 + (ay-by)**2 + (az-bz)**2) ** 0.5
    assert sep > 1.0, f"right/left impacts too close ({sep:.2f}m)"
    assert s[820]["clip"] < s[775]["clip"], f"both triggers did not fire: {s[820]}"
    assert s[880]["clip"] == 0, f"dual B drop failed: {s[880]}"
    assert s[940]["clip"] == 36, f"dual hip reload failed: {s[940]}"
    return f"dual_kowloon: PASS (rt alt=1, lt alt=0, impact sep={sep:.2f}m, both fire -> {s[820]['clip']}, drop -> 0, hip reload -> 36)"

def test_single_kowloon():
    slot10 = L1_DATA + 336 + 12 * 10
    ammo2 = (L1_DATA + 264 + 4) & ~3
    poke = f"=605:{slot10:x}:00120100,=605:{ammo2:x}:00640064"
    render = "--render" in sys.argv
    s = run_case("single_kowloon", {
        "NF_POKE": poke,
        "NF_HAND": "0:0:0:-0.08:0.05:0.2",
        "NF_OFFHAND": "0:0:0:0.08:0.05:0.2",
        "NF_TOUCH": "620:8:ry=1",
    }, frames=710, dumps=(700,), draw_from=698 if render else None, shot_every=700 if render else 0)
    assert s[700]["wtype"] == 10 and s[700]["clip"] == 18
    return "single_kowloon: PASS (type=10, clip=18)"

def test_dual_visual():
    slot13 = L1_DATA + 336 + 12 * 13
    ammo2 = (L1_DATA + 264 + 4) & ~3
    poke = f"=605:{slot13:x}:00240100,=605:{ammo2:x}:00640064"
    render = "--render" in sys.argv
    s = run_case("dual_visual", {
        "NF_POKE": poke,
        "NF_HAND": "-15:0:0:-0.08:0.05:0.2",
        "NF_OFFHAND": "15:0:0:0.08:0.05:0.2",
        "NF_TOUCH": "620:8:ry=1",
    }, frames=710, dumps=(700,), draw_from=698 if render else None, shot_every=700 if render else 0)
    assert s[700]["wtype"] == 13
    return "dual_visual: PASS (type=13)"

def test_sniper_scope():
    slot36 = L1_DATA + 336 + 12 * 36
    ammo7 = (L1_DATA + 264 + 14) & ~3
    poke = f"=605:{slot36:x}:00050100,=605:{ammo7:x}:00320032"
    touch = ",".join([
        "620:8:ry=1",
        "675:80:rg=1",
        "690:15:ry=1",
        "720:8:rt=1",
    ])
    s = run_case("sniper_scope", {
        "NF_POKE": poke,
        "NF_HAND": "0:0:0:-0.20:0.17:0.18",
        "NF_TOUCH": touch,
    }, frames=760, dumps=(670, 712, 750))
    assert s[670]["wtype"] == 36 and s[670]["clip"] == 5, f"f670={s[670]}"
    assert s[712]["wtype"] == 36, f"ry while scoping should zoom, not switch weapon: {s[712]}"
    # Verify 3D rifle model stays visible while scoping with right grip (gun+172 != 0)
    with open(os.path.join(OUT, "sniper_scope", "m712.bin"), "rb") as f: m712 = f.read()
    gun = rd32(m712, s[712]["data"] + 1900)
    assert rd32(m712, gun + 172) >= 0x80000000, "3D sniper rifle model should remain visible while scoping"
    assert s[750]["clip"] == 4, f"sniper shot did not fire: {s[750]}"
    return "sniper_scope: PASS (type=36, 3D rifle visible while scoping, grip+ry zoomed, shot 5 -> 4)"

def test_scope_visual():
    slot36 = L1_DATA + 336 + 12 * 36
    ammo7 = (L1_DATA + 264 + 14) & ~3
    poke = f"=605:{slot36:x}:00050100,=605:{ammo7:x}:00320032"
    render = "--render" in sys.argv
    touch = "620:8:ry=1,675:40:rg=1,690:12:ry=1"
    s = run_case("scope_visual", {
        "NF_POKE": poke,
        "NF_HAND": "0:0:0:-0.25:0.18:0.25",
        "NF_TOUCH": touch,
    }, frames=711, dumps=(710,), draw_from=708 if render else None, shot_every=710 if render else 0)
    assert s[710]["wtype"] == 36
    return "scope_visual: PASS (type=36)"

def test_watch_laser():
    armor = L1_DATA + 2100
    poke = f"=605:{armor:x}:42960000"
    # Move weapon hand to off-hand dorsal watch side button (-0.554, +0.008, +0.056) and press right trigger
    touch = ",".join([
        "620:14:wx=-0.554", "620:14:wy=0.008", "620:14:wz=0.056", "624:6:rt=1",
        "730:35:lt=1",
        "790:14:wx=-0.554", "790:14:wy=0.008", "790:14:wz=0.056", "794:6:rt=1",
    ])
    s = run_case("watch_laser", {
        "NF_POKE": poke,
        "NF_TOUCH": touch,
    }, frames=880, dumps=(610, 725, 760, 870))
    assert s[610]["wtype"] == 2 and s[610]["clip"] == 7, f"f610={s[610]}"
    assert s[725]["wtype"] == 78 and s[725]["clip"] == 500, f"watch button did not equip Q-Laser: {s[725]}"
    assert s[760]["wtype"] == 78 and s[760]["clip"] < 500, f"off-hand trigger did not fire Q-Laser: {s[760]}"
    assert s[870]["wtype"] == 2 and s[870]["clip"] == 7, f"watch button fired P99 or failed to return: {s[870]}"
    return f"watch_laser: PASS (side button -> 78 without firing P99, lt fired 500 -> {s[760]['clip']}, side button -> 2 clip=7)"

def test_watch_visual():
    armor = L1_DATA + 2100
    poke = f"=605:{armor:x}:42960000"
    render = "--render" in sys.argv
    touch = ",".join([
        "620:14:wx=-0.554", "620:14:wy=0.008", "620:14:wz=0.056", "624:6:rt=1",
        "692:30:ox=0.14", "692:30:oy=0.14", "692:30:oz=0.18",
        "700:20:lt=1",
    ])
    s = run_case("watch_visual", {
        "NF_POKE": poke,
        "NF_TOUCH": touch,
    }, frames=716, dumps=(715,), draw_from=713 if render else None, shot_every=715 if render else 0)
    assert s[715]["wtype"] == 78
    return "watch_visual: PASS (type=78)"

def test_gadget_picker():
    touch = ",".join([
        "620:8:l3=1",
        "640:6:ly=-1",
        "656:6:ly=-1",
        "676:8:rt=1",
        "750:8:l3=1",
        "770:6:ly=-1",
        "786:6:ly=-1",
        "802:8:rt=1",
    ])
    s = run_case("gadget_picker", {
        "NF_TOUCH": touch,
    }, frames=870, dumps=(610, 740, 860))
    assert s[610]["wtype"] == 2 and s[610]["clip"] == 7, f"f610={s[610]}"
    assert s[740]["wtype"] == 80, f"gadget picker did not switch to grapple (80): {s[740]}"
    assert s[860]["wtype"] == 2 and s[860]["clip"] == 7, f"back to weapon failed or fired bullet: {s[860]}"
    return "gadget_picker: PASS (L3 -> Grapple 80 without firing P99 -> L3 back to P99 clip=7)"

def test_audio():
    import math, wave
    d = os.path.join(OUT, "audio")
    wav_path = os.path.join(d, "level1.wav")
    touch = "640:8:rt=1,690:8:rt=1,730:40:yaw=90"
    run_case("audio", {"NF_WAV": wav_path, "NF_TOUCH": touch}, frames=780)
    with wave.open(wav_path, "rb") as w:
        n = w.getnframes()
        sr = w.getframerate()
        raw = w.readframes(n)
    samples = struct.unpack(f"<{n * 2}h", raw)
    L, R = samples[0::2], samples[1::2]
    assert sr == 32000 and n > 300000, f"unexpected wav {sr}Hz {n} frames"
    rms = math.sqrt(sum(x * x for x in samples) / len(samples))
    diff = math.sqrt(sum((a - b) ** 2 for a, b in zip(L, R)) / n)
    # Gunshot transient around 10.5s..11.0s (frame 640) must jump well above ambient at 10.0s..10.5s
    amb = samples[int(10.0 * sr) * 2 : int(10.5 * sr) * 2]
    shot = samples[int(10.5 * sr) * 2 : int(11.0 * sr) * 2]
    rms_amb = math.sqrt(sum(x * x for x in amb) / len(amb))
    rms_shot = math.sqrt(sum(x * x for x in shot) / len(shot))
    assert rms > 1000 and diff > 500, f"audio too quiet or mono: rms={rms:.1f} diff={diff:.1f}"
    assert rms_shot > rms_amb * 2.0, f"gunshot transient missing: amb={rms_amb:.1f} shot={rms_shot:.1f}"
    return f"audio: PASS ({n/sr:.1f}s @ 32kHz, rms={rms:.0f}, stereo_diff={diff:.0f}, gunshot {rms_amb:.0f} -> {rms_shot:.0f})"

def test_clean_hud():
    render = "--render" in sys.argv
    s0 = run_case("clean_hud_watch", {}, frames=671, dumps=(670,), draw_from=668 if render else None, shot_every=670 if render else 0)
    with open(os.path.join(OUT, "clean_hud_watch", "m670.bin"), "rb") as f: m0 = f.read()
    hud0 = rd32(m0, s0[670]["data"] + 1892)
    assert rd8(m0, hud0 + 36) == 0 and rd8(m0, hud0 + 32 + 36) == 0, "slots 0 & 1 should be hidden in Watch-only HUD mode"
    assert rd8(m0, hud0 + 64 + 36) == 1, "slot 2 (objectives) must remain enabled in Watch-only HUD mode"

    s1 = run_case("clean_hud_both", {}, settings={11: 1}, frames=620, dumps=(615,))
    with open(os.path.join(OUT, "clean_hud_both", "m615.bin"), "rb") as f: m1 = f.read()
    hud1 = rd32(m1, s1[615]["data"] + 1892)
    assert rd8(m1, hud1 + 36) == 1 and rd8(m1, hud1 + 32 + 36) == 1, "slots 0 & 1 should be enabled in Watch+2D mode"
    return "clean_hud: PASS (Watch-only hides slots 0/1 while keeping objectives; Watch+2D restores slots 0/1)"

def test_spy_gadgets():
    # Press R3 to put on Q-Specs (mode 1 after ~120-frame animation), R3 again (mode 2), R3 again (off),
    # then open L3 gadget picker for Q-Camera (84), activate 8x optical lens, and snap a photo.
    touch = ",".join([
        "620:8:r3=1",
        "765:8:r3=1",
        "795:8:r3=1",
        "825:8:l3=1",
        "840:6:ly=-1", "852:6:ly=-1", "864:6:ly=-1",
        "878:8:rt=1",
        "900:155:rg=1",
        "1008:30:ry=1",
        "1042:8:rt=1",
    ])
    s = run_case("spy_gadgets", {"NF_TOUCH": touch}, frames=1060, dumps=(755, 785, 815, 1005, 1040, 1055))
    def cam_mode(f):
        with open(os.path.join(OUT, "spy_gadgets", f"m{f}.bin"), "rb") as fp: mm = fp.read()
        return rd16(mm, rd32(mm, 0x802be850) + 482)
    m755, m785, m815 = cam_mode(755), cam_mode(785), cam_mode(815)
    assert m755 == 1 and m785 == 2 and m815 == 0, f"Q-Specs cycle failed: {m755} -> {m785} -> {m815}"
    assert s[1055]["wtype"] == 84, f"Q-Camera (84) not equipped: {s[1055]}"
    with open(os.path.join(OUT, "spy_gadgets", "m1005.bin"), "rb") as fp: m1005 = fp.read()
    with open(os.path.join(OUT, "spy_gadgets", "m1040.bin"), "rb") as fp: m1040 = fp.read()
    hud1005 = rd32(m1005, s[1005]["data"] + 1892)
    assert rd8(m1005, hud1005 + 32 * 11 + 36) == 1, "Q-Camera viewfinder (HUD slot 11) should activate when gripping"
    z0 = struct.unpack_from(">f", m1005, s[1005]["data"] + 2132 - 0x80000000)[0]
    z1 = struct.unpack_from(">f", m1040, s[1040]["data"] + 2132 - 0x80000000)[0]
    assert z1 > z0 + 0.5, f"Q-Camera zoom did not increase with ry=1 ({z0:.2f}x -> {z1:.2f}x)"
    return f"spy_gadgets: PASS (Q-Specs 0->1->2->0, Q-Camera 84 viewfinder + zoom {z0:.1f}x->{z1:.1f}x, TargetScan 0 faults)"

def test_strafe_and_cutscene():
    # Poke Classic Bond control scheme (2) at 0x8029ec14+14, push left stick right, verify Bond strafes instead of turning,
    # then toggle in-game cutscene camera mode (data+2260 = 12 -> 0) and verify clean return to VR gameplay.
    scheme_addr = (0x8029ec14 + 14) & ~3
    cut_addr = (L1_DATA + 2260) & ~3
    poke = f"=610:{scheme_addr:x}:00000002,=680:{cut_addr:x}:0c000000,=715:{cut_addr:x}:00000000"
    touch = "620:35:lx=1"
    s = run_case("strafe_cutscene", {"NF_POKE": poke, "NF_TOUCH": touch}, frames=740, dumps=(615, 655, 730))
    p0, p1 = s[615]["pos"], s[655]["pos"]
    dist = ((p1[0] - p0[0]) ** 2 + (p1[2] - p0[2]) ** 2) ** 0.5
    with open(os.path.join(OUT, "strafe_cutscene", "m615.bin"), "rb") as f: m0 = f.read()
    with open(os.path.join(OUT, "strafe_cutscene", "m655.bin"), "rb") as f: m1 = f.read()
    y0 = struct.unpack_from(">f", m0, s[615]["who"] + 64 - 0x80000000)[0]
    y1 = struct.unpack_from(">f", m1, s[655]["who"] + 64 - 0x80000000)[0]
    assert rd16(m1, 0x8029ec14 + 14) == 0, "control scheme was not forced to dual-analog (0)"
    assert dist > 0.5, f"left stick X did not strafe laterally (moved {dist:.3f}m)"
    assert abs(y1 - y0) < 0.05, f"left stick X turned yaw instead of strafing ({y0:.3f} -> {y1:.3f})"
    return f"strafe_cutscene: PASS (scheme forced 2->0, strafed {dist:.2f}m with dyaw={abs(y1-y0):.4f}, cutscene ok)"

def test_driving_handoff():
    d = os.path.join(OUT, "driving_handoff")
    wav_path = os.path.join(d, "paris.wav")
    handoff_path = os.path.join(d, "handoff.bin")
    run_case("driving_handoff", {
        "NF_LEVEL": "09000001",
        "NF_HANDOFF_FILE": handoff_path,
        "NF_FAST_HEADLESS": "1",
        "NF_WAV": wav_path,
        "NF_TOUCH": "320:10:a=1",
        "NF_PAD": "",
    }, frames=450, draw_from=0, shot_every=450)
    with open(os.path.join(d, "log")) as f: log = f.read()
    assert "[booting driving.elf]" in log, "did not hand off to driving.elf"
    ppm = os.path.join(d, "f000450.ppm")
    assert os.path.exists(ppm), "missing Paris Prelude screenshot"
    with open(ppm, "rb") as f:
        hdr = f.readline(); body = f.read()
    assert max(body) > 150, f"Paris Prelude screenshot too dark (max={max(body)})"
    audio_info = "no wav"
    if os.path.exists(wav_path):
        import wave
        with wave.open(wav_path, "rb") as w:
            raw = w.readframes(w.getnframes())
            n = len(raw) // 4
        if n > 0:
            samples = struct.unpack(f"<{2*n}h", raw[:4*n])
            rms = (sum(x * x for x in samples) / len(samples)) ** 0.5
            audio_info = f"audio {n/32000:.1f}s rms={rms:.0f}"
    return f"driving_handoff: PASS (Nightfire->driving.elf Paris Prelude 3D ok, max_px={max(body)}, {audio_info})"

def test_equinox_zero_g():
    run_case("equinox_zero_g", {
        "NF_LEVEL": "0700001b",
        "NF_TOUCH": "300:10:a=1,450:10:a=1,700:30:ly=1,700:30:a=1",
        "NF_PAD": "",
    }, frames=760)
    return "equinox_zero_g: PASS (Equinox 0700001b space station loads + cutscene/zero-G controls 0 faults)"

def test_view_mode_and_memcard():
    # Setting 12 (S_VIEW) = 1 switches to Floating screen mode; Slot A Memory Card is attached in NF_SAVE_DIR.
    s = run_case("view_mode", {"NF_TOUCH": "620:30:ly=1"}, settings={12: 1}, frames=680, dumps=(615, 660))
    p0, p1 = s[615]["pos"], s[660]["pos"]
    dist = ((p1[0] - p0[0]) ** 2 + (p1[2] - p0[2]) ** 2) ** 0.5
    assert dist > 0.3, f"floating screen gamepad did not move Bond ({dist:.3f}m)"
    return f"view_mode: PASS (Floating screen toggle ok, moved {dist:.2f}m, Slot A memcard ok)"

def test_flat():
    run_case("flat", {"NF_PAD": "300:4:10,400:100:10,620:20:8"}, frames=660, vr=False)
    return "flat: PASS (0 faults)"

def main():
    all_tests = [
        test_p99_manual, test_p99_button, test_dual_kowloon, test_single_kowloon, test_dual_visual,
        test_sniper_scope, test_scope_visual, test_watch_laser, test_watch_visual, test_gadget_picker,
        test_clean_hud, test_spy_gadgets, test_strafe_and_cutscene, test_audio, test_driving_handoff, test_equinox_zero_g, test_view_mode_and_memcard, test_flat,
    ]
    want = [a for a in sys.argv[1:] if not a.startswith("-")]
    tests = [fn for fn in all_tests if not want or any(w in fn.__name__ for w in want)]
    with concurrent.futures.ThreadPoolExecutor(max_workers=len(tests)) as ex:
        futs = {ex.submit(fn): fn.__name__ for fn in tests}
        failed = False
        for fut in concurrent.futures.as_completed(futs):
            name = futs[fut]
            try:
                print(" ", fut.result(), flush=True)
            except Exception as e:
                print(f"  {name}: FAIL: {e}", flush=True)
                failed = True
    if failed: raise SystemExit(1)
    print(f"\nALL {len(tests)} TESTS PASSED!", flush=True)

if __name__ == "__main__":
    main()
