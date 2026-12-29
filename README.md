# GameCube games on Meta Quest

Native ports of GameCube games to the Meta Quest 3 and 3S, with mixed reality and VR views.

I built these projects with AI tools. I'm sharing them as is, with no guarantees about the quality of the work.

**This repository contains no game files.** You need your own disc image of each game. The build translates the program on your disc into C on your computer, then compiles it into an Android app (APK).

Do not share the APK, the `build` folder or the `disc` folder. They contain code and data from the game.

| [Luigi's Mansion](luigis-mansion/) | [Super Monkey Ball](super-monkey-ball/) | [Pikmin](pikmin/) | [Nightfire](nightfire/) |
|---|---|---|---|
| <img src="luigis-mansion/screenshot.png" width="200" alt="Luigi's Mansion"> | <img src="super-monkey-ball/screenshot.png" width="200" alt="Super Monkey Ball"> | <img src="pikmin/screenshot.png" width="200" alt="Pikmin"> | <img src="nightfire/screenshot.png" width="200" alt="Nightfire"> |

*Screenshots come from the Mac test builds. Black areas show your room on the headset, except in Nightfire.*

## Games

| Folder | Game | Disc ID (USA, revision 0) | What you get |
|---|---|---|---|
| [luigis-mansion](luigis-mansion/) | Luigi's Mansion | `GLME01` | 3D window, dollhouse, floating screen and full VR |
| [super-monkey-ball](super-monkey-ball/) | Super Monkey Ball | `GMBE8P` | Floating stages that you tilt with your hands |
| [pikmin](pikmin/) | Pikmin | `GPIE01` | Tabletop garden with pointer aiming |
| [nightfire](nightfire/) | 007: Nightfire | `GO7E69` | Stereo VR shooter with motion-controller aiming |

Other regions and revisions will not work. Each port relies on the exact memory addresses of the disc listed here.

## What you need

- A Mac with Apple silicon. The scripts are written for macOS and Homebrew, and have only been run there.
- A Meta Quest 3 or 3S with [developer mode](https://developers.meta.com/horizon/documentation/native/android/mobile-device-setup/) turned on, and a USB cable.
- About 5 GB of free space for the Android tools, plus a few GB for each game.

## Set up once

1. Install the command-line tools:

```bash
xcode-select --install
```

```bash
brew install python sdl3 zstd openjdk@17
```

```bash
brew install --cask android-commandlinetools android-platform-tools
```

```bash
python3 -m pip install pillow
```

2. Install the Android build tools. `ANDROID_HOME` tells the build scripts where they are. The scripts look in `~/Library/Android/sdk` by default.

```bash
sdkmanager --sdk_root="$HOME/Library/Android/sdk" "build-tools;35.0.0" "platforms;android-35"
```

3. Clone this repository, then download the Android NDK and the OpenXR loader into it. The NDK download is about 840 MB.

```bash
./setup.sh
```

## Build a game

Open the game's folder and follow its README. The steps are the same for each game:

1. Extract your disc image into `disc/`.
2. Run `./build.sh` to translate the game and build a Mac test program.
3. Run `./quest/build.sh` to build the APK.
4. Install the APK and copy `disc/` to the headset.

## How it works

- `tools/recomp.py` turns each PowerPC function in the game into one C function.
- `runtime/` replaces the console: threads, disc, controller, graphics and sound.
- `config/hle.txt` lists the game functions that the port replaces by hand.
- `quest/` is the headset app, and `mac/` is the test program.

Each game folder is complete on its own, so a fix in one game does not change another.

## Legal

This is a fan project. It is not affiliated with or endorsed by Nintendo, Sega, Electronic Arts or any other rights holder. All game names and trademarks belong to their owners. Only use disc images that you made from discs you own, where your local law allows it.

## Acknowledgments

- [OpenSpyGame](https://codeberg.org/RyanJGray/OpenSpyGame) by RyanJGray: its PlayStation 2 symbol lists helped us find Nightfire's functions.
- [Dolphin](https://dolphin-emu.org): years of work on documenting GameCube hardware.
- [Xelee](https://github.com/rhythmerc/xelee) and [Quest Ports](https://questports.com): ideas for how GameCube games can work on Quest.
- Built with [SDL](https://libsdl.org), [Zstandard](https://github.com/facebook/zstd), the [Khronos OpenXR loader](https://github.com/KhronosGroup/OpenXR-SDK-Source), the Android NDK, and the Aileron font through [Pillow](https://python-pillow.org).

## Similar efforts

Other people are working on these games in VR and AR. These projects do not use their code.

- [DolphinXR](https://github.com/iChris4/dolphinXR): an emulator that runs GameCube and Wii games in VR, including standalone on Quest.
- [Project Honeydew](https://questports.com/ports/pikmin-vr): a Pikmin VR mod with a Quest 3 build.
- [A Quest 3 version of Luigi's Mansion](https://github.com/rob646464/luigis-mansion-recompiled/issues/77), based on Luigi's Mansion Recompiled. Not released when I checked on December 29, 2026.
- [Luigi's Mansion VR for Apple Vision Pro](https://github.com/edgytoast/avp-ports-index/pull/84).
- [A Quest 3 version of 007: Nightfire](https://github.com/YodaMMM/NightfirePort/issues/10), based on NightfirePort. Not released when I checked on December 29, 2026.

I knew about DolphinXR and Project Honeydew from early research. I did not know about the other three until I was getting ready to share this.

## License

The code in this repository is under the [MIT License](LICENSE). The license does not cover the games, the screenshots of them, or anything built from their disc images.
