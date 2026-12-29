# Luigi's Mansion

![Luigi's Mansion running in the port](screenshot.png)

*From the Mac test build, one eye. On the headset, your room shows where the image is black.*

Luigi's Mansion on the Quest, as a 3D window in your room, a miniature dollhouse, a floating screen or full VR. The build also makes a picture frame, Boos and paintings from the models on your disc.

You need your own disc image of **Luigi's Mansion (USA, `GLME01`, revision 0)** in `.iso`, `.gcm` or `.rvz` format. First follow [Set up once](../README.md#set-up-once). Run every command below from this folder.

## 1. Extract your disc

Replace the path with the path to your image.

```bash
python3 tools/extract.py "/path/to/your/game.iso" disc
```

Check that the output shows game id `GLME01`, revision `0`, and this line:

```
main.dol sha1 77d49225e7d28b9777916cdbe5809345c570ecbc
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

This makes `build/luigis-mansion-quest.apk`, signed with a debug key that the script creates on your computer.

## 3. Install on the Quest

Connect the headset by USB and allow USB debugging when the headset asks. If more than one Android device is connected, add `-s SERIAL` after `adb`. `adb devices` lists the serial numbers.

```bash
adb install -r build/luigis-mansion-quest.apk
```

Start the app once so that it creates its folder, then close it. It will report that the game files are missing.

```bash
adb shell 'am start -n local.luigismansion.vr/android.app.NativeActivity && sleep 2 && am force-stop local.luigismansion.vr'
```

Copy the game files. This can take a few minutes.

```bash
COPYFILE_DISABLE=1 tar -cf - disc | adb exec-in "tar -xf - -C /sdcard/Android/data/local.luigismansion.vr/files"
```

Start **Luigi's Mansion AR** from **Library → Unknown Sources** on the headset.

## Controls

| Input | Action |
|---|---|
| Left stick | Walk |
| Right stick | Aim the flashlight and vacuum |
| Right trigger | Vacuum |
| Left trigger | Blow out an element |
| A, B, X, Y | Same buttons as the GameCube (B is the flashlight, X is the Game Boy Horror) |
| Y and B together | Skip dialogue and cutscenes |
| Menu button | Start |
| One grip | Move and turn the window or dollhouse |
| Both grips | Resize it |
| Both stick clicks | Open the settings panel |

The settings panel changes the view, dollhouse size, roof cutaway, HUD, decorations, turning, passthrough, height and dominant hand.

## If something goes wrong

The app writes a log next to the game files:

```bash
adb shell cat /sdcard/Android/data/local.luigismansion.vr/files/log.txt
```
