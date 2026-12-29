# Super Monkey Ball

![Super Monkey Ball running in the port](screenshot.png)

*From the Mac test build, one eye. On the headset, your room shows where the image is black.*

Super Monkey Ball with each course floating in your room. Grab the course and tilt it with your hands, or use the thumbstick. The build translates the main program and the 11 modules that hold the menus and party games.

You need your own disc image of **Super Monkey Ball (USA, `GMBE8P`, revision 0)** in `.iso`, `.gcm` or `.rvz` format. First follow [Set up once](../README.md#set-up-once). Run every command below from this folder.

## 1. Extract your disc

Replace the path with the path to your image.

```bash
python3 tools/extract.py "/path/to/your/game.iso" disc
```

Check that the output shows game id `GMBE8P`, revision `0`, and this line:

```
main.dol sha1 424e8ce10135686de0709a147e6a3a5a3fda02f1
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

This makes `build/monkey-ball-quest.apk`, signed with a debug key that the script creates on your computer.

## 3. Install on the Quest

Connect the headset by USB and allow USB debugging when the headset asks. If more than one Android device is connected, add `-s SERIAL` after `adb`. `adb devices` lists the serial numbers.

```bash
adb install -r build/monkey-ball-quest.apk
```

Start the app once so that it creates its folder, then close it. It will report that the game files are missing.

```bash
adb shell 'am start -n local.monkeyball.ar/android.app.NativeActivity && sleep 2 && am force-stop local.monkeyball.ar'
```

Copy the game files. This can take a few minutes.

```bash
COPYFILE_DISABLE=1 tar -cf - disc | adb exec-in "tar -xf - -C /sdcard/Android/data/local.monkeyball.ar/files"
```

Start **Super Monkey Ball AR** from **Library → Unknown Sources** on the headset.

## Controls

| Input | Action |
|---|---|
| One grip and wrist tilt | Grab and tilt the course |
| Both grips | Hold the course like a tray |
| Left stick | Tilt the course, or move in menus |
| Right stick | Camera and map zoom |
| Both triggers | Move, turn and resize the course |
| A, B, X, Y | Same buttons as the GameCube |
| Menu button or right stick click | Start |
| Both stick clicks | Open the settings panel |

## Test on the Mac

```bash
python3 tools/test_smb.py
```

## If something goes wrong

The app writes a log next to the game files:

```bash
adb shell cat /sdcard/Android/data/local.monkeyball.ar/files/log.txt
```
