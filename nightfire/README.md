# 007 Nightfire

![Nightfire running in the port](screenshot.png)

*From the Mac test build, one eye.*

007: Nightfire in stereo VR. Guns sit in your hands and fire where they point. Driving levels play on a floating screen.

You need your own disc image of **007 Nightfire (USA, `GO7E69`, revision 0)** in `.iso`, `.gcm` or `.rvz` format. First follow [Set up once](../README.md#set-up-once). Run every command below from this folder.

## 1. Extract your disc

Replace the path with the path to your image.

```bash
python3 tools/extract.py "/path/to/your/game.iso" disc
```

Check that the output shows game id `GO7E69`, revision `0`, and this line:

```
main.dol sha1 a46cdb4fb3034ffe12d4b6bb44626a6c878ccb44
```

A different value means you have a different version, and the port will probably crash.

The port also translates two other programs on the disc. These are the values from the disc used to build it:

| File | sha1 |
|---|---|
| `disc/files/Nightfire.elf` | `acd82a94e1b19ffb2f36bbb5dabe8e0041a9454f` |
| `disc/files/driving.elf` | `c5c921bf065dad90d2f2414765dbf5de0f182339` |

## 2. Build

```bash
./build.sh
```

This translates the game into C in `build/gen/` and builds the Mac test program. The build takes under a minute on an Apple silicon Mac.

```bash
./quest/build.sh
```

This makes `build/nightfire-quest.apk`, signed with a debug key that the script creates on your computer.

## 3. Install on the Quest

Connect the headset by USB and allow USB debugging when the headset asks. If more than one Android device is connected, add `-s SERIAL` after `adb`. `adb devices` lists the serial numbers.

```bash
adb install -r build/nightfire-quest.apk
```

Start the app once so that it creates its folder, then close it. It will report that the game files are missing.

```bash
adb shell 'am start -n local.nightfire.vr/android.app.NativeActivity && sleep 2 && am force-stop local.nightfire.vr'
```

Copy the game files. This can take a few minutes.

```bash
COPYFILE_DISABLE=1 tar -cf - disc | adb exec-in "tar -xf - -C /sdcard/Android/data/local.nightfire.vr/files"
```

Start **Nightfire VR** from **Library → Unknown Sources** on the headset.

## Controls

| Input | Action |
|---|---|
| Weapon hand trigger | Fire |
| Weapon hand grip | Aim mode and scope |
| Weapon hand stick | Left and right to turn, up and down to change weapon or zoom |
| Weapon hand A | Jump |
| Weapon hand B | Drop the magazine, or reload |
| Other hand stick | Walk; click to pick a gadget |
| Other hand trigger | Use, or fire the second pistol |
| Other hand grip | At the hip, take a new magazine; near a long gun, hold with both hands |
| Other hand X and Y | Crouch, and silencer or fire mode |
| Trigger at the watch's side button | Turn the wrist laser on or off |
| Menu button | Short press pauses; long press opens VR settings |

## Status

The first level runs at full speed on a Quest 3S. Later levels have had little or no testing on a headset.

## Test on the Mac

```bash
python3 tools/test_vr.py
```

## If something goes wrong

The app writes a log next to the game files:

```bash
adb shell cat /sdcard/Android/data/local.nightfire.vr/files/log.txt
```
