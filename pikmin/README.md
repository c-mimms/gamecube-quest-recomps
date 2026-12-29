# Pikmin

![Pikmin running in the port](screenshot.png)

*From the Mac test build, one eye. On the headset, your room shows where the image is black.*

Pikmin with each area as a miniature garden in your room. Point your controller at the ground to throw Pikmin and blow the whistle.

You need your own disc image of **Pikmin (USA, `GPIE01`, revision 0)** in `.iso`, `.gcm` or `.rvz` format. First follow [Set up once](../README.md#set-up-once). Run every command below from this folder.

## 1. Extract your disc

Replace the path with the path to your image.

```bash
python3 tools/extract.py "/path/to/your/game.iso" disc
```

Check that the output shows game id `GPIE01`, revision `0`, and this line:

```
main.dol sha1 30a3850f203a4a910eaccb8fdc697f518d22a687
```

A different value means you have a different version, and the port will probably crash.

## 2. Build

```bash
./build.sh
```

This translates the game into C in `build/gen/` and builds the Mac test program. The build takes under a minute on an Apple silicon Mac.

```bash
./quest/build.sh
```

This makes `build/pikmin-quest.apk`, signed with a debug key that the script creates on your computer.

## 3. Install on the Quest

Connect the headset by USB and allow USB debugging when the headset asks. If more than one Android device is connected, add `-s SERIAL` after `adb`. `adb devices` lists the serial numbers.

```bash
adb install -r build/pikmin-quest.apk
```

Start the app once so that it creates its folder, then close it. It will report that the game files are missing.

```bash
adb shell 'am start -n local.pikmin.ar/android.app.NativeActivity && sleep 2 && am force-stop local.pikmin.ar'
```

Copy the game files. This can take a few minutes.

```bash
COPYFILE_DISABLE=1 tar -cf - disc | adb exec-in "tar -xf - -C /sdcard/Android/data/local.pikmin.ar/files"
```

Start **Pikmin AR** from **Library → Unknown Sources** on the headset.

## Controls

| Input | Action |
|---|---|
| Point with your dominant hand | Aim throws and the whistle |
| Left stick | Move Olimar |
| Right stick | Swarm |
| A, B, X, Y | Pluck and throw, whistle, dismiss, map |
| Left trigger | Center the camera |
| Right trigger | Camera zoom and angle |
| Right grip | Overhead camera |
| Both grips | Move, turn and resize the garden |
| Menu button or right stick click | Start |
| Both stick clicks | Open the settings panel |

## Test on the Mac

```bash
python3 tools/test_pikmin.py
```

This test needs a Pikmin save in `build/memcard.raw`. Without one, it fails at the first step because its scripted button presses do not reach a level. This does not affect building or playing the game.

## If something goes wrong

The app writes a log next to the game files:

```bash
adb shell cat /sdcard/Android/data/local.pikmin.ar/files/log.txt
```
