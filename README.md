# Ouncarium

Android on the Nintendo Switch 2, as a homebrew program for [kaiHEN](https://github.com/ouncebrew/kaihen).

It is a port of [Kernarium](https://github.com/imxieyi/Kernarium) from Apple systems to Horizon. A real
Linux kernel runs as part of the program, and Android's arm64 code runs on a CPU engine with a software
MMU. The console's GPU draws the picture. [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) says how it works.

It is an experiment. Many apps are slow, some show graphical glitches, and games are hit and miss.

| | |
| --- | --- |
| Android | LineageOS 24 (Android 17), unmodified. It is up after about 32 seconds |
| Graphics | OpenGL ES 3.2 and Vulkan, on the console's GPU. 3DMark Wild Life: 4,913 points |
| Video | H.264 and VP9 with the console's decoder, HEVC and the rest on the CPU |
| Sound, touch, battery | Work. There is no microphone |
| Network | The console's connection, IPv4 only |
| Apps | `adb install` from a PC, or an app store in Android. They need a version for 64-bit ARM |
| Not there yet | Buttons, sticks and USB keyboards in Android, Google's services, Bluetooth, camera |

## Install

You need a Switch 2 with kaiHEN that can start homebrew over a game, and 10 GB of free space on the SD card.
It was tried on firmware 23.0.1 only.

1. Copy `ouncarium.nro` from the [releases](https://github.com/nyathea/ouncarium/releases) into `/switch/` on the SD card.
2. Get Android (1.2 GB) on a computer with Python 3.9 or newer. With the SD card in the computer:

   ```sh
   python3 get-android.py /Volumes/SWITCH    # your SD card; on Windows for example E:\
   ```

   Without a path it makes `build/sdcard`, whose folder `switch` goes to the root of the card.
3. Start Ouncarium from the homebrew menu, over a game, and press R.

The first start makes the disk that Android writes to, 8 GB in `/switch/ouncarium/android/data.img`. Delete
that file to begin with a new Android.

## Use

| In the menu | |
| --- | --- |
| R | Starts Android |
| ZR | Tests the graphics and the video decoder |
| ZL | Higher clocks on or off |
| Up | Apps from a PC on or off |
| Down | Six CPUs for Android, or four |
| + | Leaves |

While Android runs, − changes between its picture and its log. **To end it**, use Android's own power
menu: swipe down from the top of the screen and touch the power sign. Pressing + twice ends it at once and
can lose what was changed in the last seconds.

**Higher clocks are on unless you turn them off.** The CPU then runs at 1,702 MHz, which is above what the system
itself uses. The RAM runs at 3,200 MHz in the hand if the CPU keeps its speed with that, and in the dock at the most
that the system allows (3,750 MHz on the console where this was tried). The voltages are the system's own. The usual
clocks come back when the program ends or the chip gets to 85 °C. It is your console and your risk.

**Apps from a PC:** press Up in the menu, which shows the console's address, and start Android. When the log says
"Android is ready for a PC":

```sh
adb connect 192.168.1.23    # the address from the menu
adb install app.apk
```

Android asks once whether it may. A computer that you allow can do all that `adb shell` can, and the
connection is not encrypted. Use it only in a network that you trust, and turn it off again.

**Files in `/switch/ouncarium/android/`:** `off.txt` lists programs of Android that are turned off, and says how to turn
them on. A number in `gpu-memory.txt` (MiB, 1400 to 5000) is what stays outside of Android for the GPU and the
program, instead of 1500.

**When something fails**, open an issue with `/switch/ouncarium/linux-android.txt` (or `linux-graphics.txt` for ZR), and
kaiHEN's crash report if there is one. The log has what Android's programs write to it and the console's address in your
network, so look through it first. If the program hangs, press + until it ends: that makes a crash report that shows where.

## Build

This needs a Mac with Apple silicon, about 20 GB of free space, and:

- Xcode's command line tools: `xcode-select --install`
- [Homebrew](https://brew.sh) with `brew install cmake ninja make python llvm zstd`
- the Switch 2 devkit in `/opt/devkitpro`, from [ounce-devkit](https://github.com/ouncebrew/ounce-devkit), and
  `sudo dkp-pacman -S switch-zlib`
- Docker, running

```sh
git clone https://github.com/nyathea/ouncarium
cd ouncarium
./build.sh                # build/sdcard/switch/ouncarium.nro
python3 get-android.py    # build/sdcard/switch/ouncarium/android
```

`build.sh` says what is missing, gets the sources of the other projects at fixed versions, applies the
patches and builds everything. The first time takes long; after that only what has changed is built again. The logs are
in `build/logs`.

To try something in the kernel or the engine without a console, `tools/build-linux.sh` and
`tools/boot-android.sh` start the same Android in a container on the Mac, drawn in software.

| | |
| --- | --- |
| `apps/boot` | the console's program |
| `runtime` | the kernel's loader and the devices: graphics, video, sound, network, touch |
| `host` | what the engine and the kernel need of Horizon (and of Linux, for the container) |
| `kernel` | Linux's settings, patches and the part of it that talks to `host` |
| `patches` | changes to Kernarium, Mesa and FFmpeg |
| `tools` | scripts for the build, and some for work on it |

## Thanks and licences

Ouncarium is under the GPL 2.0 or later ([LICENSE](LICENSE)), as is Kernarium. It would not exist without:

- [Kernarium](https://github.com/imxieyi/Kernarium): the engine, the Linux port, and the Android that this runs
- [OunceVK](https://github.com/ouncebrew/ouncevk) and [Mesa](https://mesa3d.org): the graphics drivers
- [virglrenderer](https://gitlab.freedesktop.org/virgl/virglrenderer): the receiver of Android's Vulkan calls (MIT)
- [FFmpeg](https://ffmpeg.org): decoders, under the LGPL 2.1 or later
- [kaiHEN](https://github.com/ouncebrew/kaihen) and [libounce](https://github.com/ouncebrew/libounce)
- [KaiVideo](https://github.com/mizuiroame/kaivideo): how the console's decoder wants its input, and the FFmpeg patch (MIT)
- [NX2PC](https://github.com/EreCore/NX2PC): what a program on the console may and may not do

Android's image and the code converted from it have the licences of LineageOS and its parts. This project has nothing to
do with Nintendo or Google.
