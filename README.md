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
| Sound, touch, battery | Work |
| Network | The console's connection, IPv4 only |
| Apps | `adb install` from a PC, or an app store in Android. They need a version for 64-bit ARM |
| Not there yet | Buttons, sticks and USB keyboards in Android, Google's services, Bluetooth, camera, mic |

## Install

You need a Switch 2 with kaiHEN, 11 GB free on its SD card, and a network with internet for the console.

1. Copy `ouncarium.nro` from the [releases](https://github.com/nyathea/ouncarium/releases) into `/switch/` on the SD card.
2. Start Ouncarium from the homebrew menu and choose *Install Android*. It comes from GitHub, 1.2 GB. When the
   connection breaks in between, it goes on by itself.
3. Choose *Android*. From then on it starts by itself after 5 seconds, unless you press something.

The first start makes the disk that Android writes to, 8 GB unless you choose a larger one in *Options* before.

## Use

The menu works like a boot loader's: the directional buttons or the left stick choose an entry, A starts it, B goes back
and + leaves. Everything else is in *Options*: clocks, CPU cores, the performance overlay, Android's disk, swap, apps from a PC, and a test of the
graphics and the video decoder. Ouncarium remembers what you choose.

While Android runs, − changes between its picture and its log, and X shows frames per second, load and memory in a
corner. **To end it**, use Android's own power
menu: swipe down from the top of the screen and touch the power sign. Pressing + twice ends it at once and
can lose what was changed in the last seconds.

**Higher clocks are on unless you turn them off.** With a charger or in the dock, the CPU then runs at 1,702 MHz and the RAM
at 3,200 MHz or more. On battery both stay as the system has them.

**Android's disk** is `/switch/ouncarium/android/data.img`. *Options* makes it larger, up to 256 GB, and what is on it stays. The file
takes all of its size on the card at once, and it cannot be made smaller again. Delete it to begin with a new Android.

**Swap** is off unless you turn it on in *Options*. Android then moves memory that it has not used for long to the SD card when its RAM
is full, so more apps stay open. The card is far slower than RAM, so coming back to such an app takes a moment, and all the
writing wears the card. Android packs memory in its RAM already, and the card comes after that.

**Apps from a PC:** turn them on in *Options*, which shows the console's address, and start Android. When the log says
"Android is ready for a PC":

```sh
adb connect 192.168.1.23    # the address from the menu
adb install app.apk
```

Android asks once whether it may. A computer that you allow can do all that `adb shell` can.

**Files in `/switch/ouncarium/android/`:** `off.txt` lists programs of Android that are turned off, and says how to turn
them on. A number in `gpu-memory.txt` (MiB, 1400 to 5000) is what stays outside of Android for the GPU and the
program, instead of 1500.

**When something fails**, open an issue with `/switch/ouncarium/linux-android.txt`, The log has what Android's programs write to it and the console's address in your
network, so look through it first. If the program hangs, press + until it ends: that makes a crash report that shows where.

## Build

This works on Linux, macOS and Windows with WSL. It needs git, [Docker](https://www.docker.com), running, and about
30 GB of free space.

```sh
git clone https://github.com/nyathea/ouncarium
cd ouncarium
./build.sh    # build/sdcard/switch/ouncarium.nro
```

`build.sh` makes a container with all tools, gets the sources of the other projects at fixed versions, applies the
patches and builds everything. The first time takes long; after that only what has changed is built again. The logs are
in `build/logs`.

A Mac with Apple silicon can build without the container, which is faster. It still needs Docker for Mesa, and:

- Xcode's command line tools: `xcode-select --install`
- [Homebrew](https://brew.sh) with `brew install cmake ninja make python llvm zstd`
- the Switch 2 devkit in `/opt/devkitpro`, from [ounce-devkit](https://github.com/ouncebrew/ounce-devkit), and
  `sudo dkp-pacman -S switch-zlib switch-curl`

`build.sh` does that by itself when all of it is there. `DOCKER=1 ./build.sh` takes the container anyway.

To try something in the kernel or the engine without a console, `tools/build-linux.sh` and
`tools/boot-android.sh` start the same Android in a container, drawn in software. That is for a Mac that builds without the
container. `tools/get-android.py` gets Android there, and also for a console without internet.

| | |
| --- | --- |
| `apps/boot` | the console's program |
| `runtime` | the kernel's loader and the devices: graphics, video, sound, network, touch |
| `host` | what the engine and the kernel need of Horizon (and of Linux, for the container) |
| `kernel` | Linux's settings, patches and the part of it that talks to `host` |
| `patches` | changes to Kernarium, Mesa and FFmpeg |
| `third_party` | the unpacker for .xz files |
| `tools` | scripts for the build, and some for work on it |

## Thanks and licences

Ouncarium is under the GPL 2.0 or later ([LICENSE](LICENSE)), as is Kernarium. It would not exist without:

- [Kernarium](https://github.com/imxieyi/Kernarium): the engine, the Linux port, and the Android that this runs
- [OunceVK](https://github.com/ouncebrew/ouncevk) and [Mesa](https://mesa3d.org): the graphics drivers
- [virglrenderer](https://gitlab.freedesktop.org/virgl/virglrenderer): the receiver of Android's Vulkan calls (MIT)
- [curl](https://curl.se), [zlib](https://zlib.net) and [XZ Embedded](https://tukaani.org/xz/embedded.html): the download of Android
- [FFmpeg](https://ffmpeg.org): decoders, under the LGPL 2.1 or later
- [kaiHEN](https://github.com/ouncebrew/kaihen) and [libounce](https://github.com/ouncebrew/libounce)
- [KaiVideo](https://github.com/mizuiroame/kaivideo): how the console's decoder wants its input, and the FFmpeg patch (MIT)
- [NX2PC](https://github.com/EreCore/NX2PC): what a program on the console may and may not do

Android's image and the code converted from it have the licences of LineageOS and its parts. This project has nothing to
do with Nintendo or Google.

The icon: the Android robot is reproduced or modified from work created and shared by Google and used according to terms
described in the [Creative Commons](https://creativecommons.org/licenses/by/3.0/) 3.0 Attribution License. Android is a trademark of Google LLC.
