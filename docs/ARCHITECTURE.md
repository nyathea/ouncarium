# How Ouncarium works

```
Android (arm64, unmodified)
   system calls, page faults
Linux 6.18, User-Mode Linux, native arm64 code        kernel/
   calls of the host             virtio devices
CPU engine, software MMU         devices              Kernarium + host/port, runtime/
Horizon: heap, threads, kaiHEN's RO, OunceVK          host/horizon, apps/boot
```

The numbers here are from a console with firmware 23.0.1 unless they name the Mac.

## Why Kernarium is the base

Android needs `fork` (every app is forked from zygote), separate address spaces, 4 KiB pages and
binder. Kernarium gives every guest process its own 47-bit address space through a software MMU, and it
already ran LineageOS. The other way, Linux in the program with native guest code in one shared address space,
suits a desktop, but Android's zygote does not fit in it.

## What Horizon allows

| Fact | Consequence |
| --- | --- |
| A system call outside the host game's rights ends the process | `tools/check_svc.py` looks through each build for them |
| `svcMapPhysicalMemory` works with Ocarina of Time's rights, but not with Mario Kart World's. It takes from the same 9 GiB as the heap | All memory is heap. A page of guest RAM has one address in the program |
| Executable memory comes only from kaiHEN's RO, never writable and executable at once | The JIT writes to a buffer and asks for each piece of code to be published |
| Programs cannot read the CPU's ID registers | A fixed table of features, `host/port/host_cpu.cpp` |
| Programs read `CNTPCT_EL0` only | The engine and the guest's vDSO make the virtual counter from it |
| No signals, and a fault ends the process | Interrupts are a flag that the engine checks. "No-fault" reads check the address first |
| A thread keeps its core from others of its priority | Each guest CPU has a core of its own. The threads of devices and of the GPU's driver stand above the guest CPUs on cores 4 and 5 |
| The kernel maps blocks of 2 MiB only when address and memory are equally far into one | `host/horizon/code_address.hpp` picks such addresses. A read anywhere in RAM then takes about as long as the memory itself |
| Six cores and about 9 GiB of heap for an application | Six guest CPUs, and all RAM for Android but 1,500 MiB |

"Check what the console allows" among the options (`apps/boot/console_check.cpp`) tried some of this on firmware 23.0.1. Memory on
request works: 4 KiB in 15 us, 2 MiB in 134 us, back in under 10 us. kaiHEN's loader passes a fault on to the program, but the
program still ended at the first one; why is not known. The system does not tell how much memory its menus use (`pm:info`, 0x615). The
check also saves the signed rights of the system's programs for `tools/rights.py`. The web browser's have cores 0 to 7 and the menus'
memory, so a plugin that kaiHEN starts with them would live there. That is not tried.

`TPIDR_EL0` is free for the program. Clang finds thread-local variables through it, while libounce keeps its
thread pointer elsewhere, so each thread copies the pointer when it starts (`host/horizon/host.cpp`).

## The CPU engine

Upstream's engine is written for Apple's assembler and Mach. Apple's clang compiles it here too, for ELF:
`tools/elfize.py` converts sections and visibility, `tools/assemble.py` takes the leading underscore off the
symbols, and devkitA64 links. `host/compat` has the few Darwin headers that it includes, `host/port` what replaces files that
depend on Mach. `patches/kernarium` has the other changes.

There are three ways to run guest code, and `host/port/tiered_engine.cpp` chooses:

1. **The interpreter** (upstream's "gadgets") runs everything first.
2. **The JIT** gets what has run for about 4,096 instructions. A request to publish code goes to another process and takes some
   50 µs, so a thread of its own sends up to 256 pieces at once (`code_publisher.cpp`), and no guest CPU waits
   for it. The interpreter goes on until the code can run.
3. **Code made ahead of time**, `aot.bin`, has Android's libraries. Nearly all instructions of a start run there.

- **Changes between them** happen millions of times a minute. A guest entry is one for all three: the JIT joins the address space
  that the interpreter's side entered, and the floating-point environment stays in the CPU's registers (patch 0014). A function made ahead of time
  that the JIT's code calls over and over for a moment only, such as `malloc()`, goes to the JIT too, after 1,024 times.
- **When one of them cannot go on**, for want of memory for example, the program does not end: the interpreter does what the
  JIT could not, and tries its own work again for 10 s, while the code of apps goes. The log has the reason: `engine: the JIT could not go on at …`
  (patch 0015). If the program ends after all, Linux adds which one it was and in which library.
- **Exclusive loads and stores** (`LDXR`, `STXR`) are the host's own, also when other code runs between the two (patches 0011
  and 0016). If the host refuses a store, the guest does the pair again. Comparing the value instead is wrong: it does not see
  that the value was away and is back, and the lists without locks in Unity's games lose elements by that. Only after 65,536
  refusals in a row does the value decide, which the log counts. Upstream's JIT stops all other CPUs for each pair that does
  not fit into one unit, which took up to 30 µs with six busy threads.
- **Address tables.** Each guest CPU keeps the tables of the four programs that ran last, 512 KiB each, and the interpreter, the
  JIT and the code made ahead of time share them (patch 0012). A kept table catches up with what has changed in its program's
  memory when that program runs again.
- A link between two pieces of translated code is visible only after a few milliseconds. Until then it counts as made (patch
  0004), or a hot loop fills the table of links and the JIT throws all its code away.

### Code made ahead of time

Kernarium rewrites Android's libraries into code that the engine can jump to: each memory access goes through the
software MMU, and some registers are borrowed. `convert/` makes that leaner, for Android's libraries on the PC and for apps on the
console. It borrows the registers that compilers use least. `plan.cpp` decides what each instruction needs:

- One check serves several accesses to the stack or off one address, also across branches forward and copies of a register. Two
  addresses can have a register at a time. Where a check fails, the code goes on in a second version that takes nothing for granted.
- The time slice is counted where a branch leads back, where functions that call each other in a circle begin, and by each
  branch to a register. So every loop pays, and most functions do not.
- A call is a `BL` and a return a `RET` for the console's CPU too, so it foresees where the return leads.
- `CPY` and `SET`, by which Android copies memory, are done in place up to 64 bytes.

- `host/port/ahead_code.cpp` reads the file before the kernel starts, and kaiHEN maps it like the kernel.
- It cannot run for the wrong code: the kernel says which pages cannot change (files on EROFS, and files on ext4 that no one
  has open for writing), and the engine compares each with its SHA-256 before it enters.
- SHA-512 and I8MM instructions, which the A78C lacks, go to the engine.
- System UI and the home screen are too large to convert as a whole. `tools/android-functions` names the functions
  that run, and `tools/record-code` says how that list is made.

To make the file, unpack Kernarium's `…-aot.tar.gz` of the same release, get the libraries that its `manifest.json` lists out of a
running Android with `adb pull`, and run `tools/convert-android.py`, which takes 40 s on a Mac. Kernarium's
`tools/aot/rewrite.py` finds the functions there, `tools/convert-library.cpp` makes the code. `tools/make-aot.py` makes a slower one from Kernarium's own
code, without the libraries.

### Code of apps

What apps bring along runs the slow way the first time, and the program makes code of it for the next time:

1. The JIT notes each place that it translates (`host/port/ran_code.hpp`), as only busy code gets that far.
2. Linux knows the file at that address (`os-Ounce/app_code.c`). Only installed apps count, `/data/app`. It reads the file for
   the program too: apps have their libraries inside of the APK.
3. `convert/` makes code of the functions that ran: `library.cpp` finds them by the table for unwinding the stack, `unit.cpp` writes
   the code. A million instructions take 0.2 s on a Mac. After a change of the code, `own_version` in `library.cpp` goes up, and the
   program makes each file again when its app is opened.
4. `runtime/kernel/app_code.cpp` has the thread that does this once nothing new came for 15 s, or when the app is no longer in use. It
   runs behind the guest's CPUs. The file goes to `android/apps`, named after the hash of the library's first page.
5. When code of that library is busy again, the file is loaded. 30 s after the app went to the background its memory is free again.
   Functions that ran since then are added to the file.

The code that is loaded stays below 64 MiB. Making code takes 120 bytes for each instruction, so for those seconds it is 128 MiB. The
rest of the program always keeps 128 MiB. What does not fit waits until the app ends, or is left out. When less than 64 MiB are left, or a guest CPU
waits for memory, this code goes again: what is not in use first, then the largest.

## The Linux kernel

Linux 6.18.67 with Kernarium's patches, ours (`kernel/patches`) and our host layer
(`kernel/overlay/arch/um/os-Ounce`). `vmlinux` is a position-independent ELF file that uses no C library. It asks for
everything by name: the engine's functions and those of `os-Ounce/host/uml_ounce_host.h`. The same file runs
on the console and in the container on the Mac.

- **One address per page.** The image comes first in one block of memory, and guest RAM follows. `vmalloc()` uses a part of RAM
  that is set aside at boot. `vmap()` of pages that are not in a row works on a copy. BPF's ring buffer, which wants its data
  mapped twice in a row, has a second area instead.
- **The disk** is a file, with User-Mode Linux's own driver. A request goes as a whole to a thread of the host's,
  and other tasks run meanwhile. When Linux flushes its disk, the program syncs the file.
- **The clock** is read in the vDSO, without a system call.
- **The page-table lock** is not held while the engine stops an app's threads: more rights need no stop, and a page
  that is no longer used loses its rights at the next replay.
- **The power button** (+ twice) works like Ctrl-Alt-Del. Android's own menu saves more.

### Android

The image is Kernarium's build, unchanged. The program gets it from the release on GitHub (`apps/boot/android.cpp`), unpacks
it while it comes in and compares its SHA-256. `fetch.cpp` asks GitHub again at the same place when the connection breaks. The
kernel's options are the release's, without `audit=1`, which would log every system call that SELinux looks at.

- **The data disk** (`apps/boot/partitions.cpp`) is a partition table and zeros for the start of each partition. To make it larger, the
  program makes the file larger, then writes the table at its end and then the one at its start, so one of the two is good at
  any time. Android makes the file system larger itself: it runs `resize2fs` at each start.
- **Swap** is a third disk. Android does not know of it: the kernel turns it on when Android has turned on its compressed swap in RAM
  (`kernel/patches/0012`), so it is used when that is full.

- SELinux's rules know the graphics card and the battery by their places, so they must be the first two devices.
- With the kernel option `logcat=I` the kernel prints Android's log (`os-Ounce/logcat.c`).
- Eight programs that a console hardly needs are turned off, through a direct line to `adbd`
  (`apps/boot/programs.cpp`, `runtime/devices/socket.cpp`). No check is turned off for that. The key is made in memory
  for one start.

## Graphics

### OpenGL

    Android's Mesa (Virgl) -> devices/gpu.cpp -> graphics/virgl.cpp, context.cpp -> Zink -> OunceVK

Virgl is Mesa's own driver interface, Gallium, sent through a queue. virglrenderer turns that back into OpenGL. Here
`runtime/graphics` calls the driver itself, so nothing goes through OpenGL twice. Shaders come as TGSI text;
`patches/mesa/0005` teaches Mesa's reader of it all of OpenGL ES 3.2. `virgl_capabilities.cpp` offers what the driver has.

- **A buffer can come without a use**, when a program fills it through `GL_COPY_WRITE_BUFFER` first. It may hold vertices or indices
  later, so it is a buffer of the GPU's like all others. Only Virgl's own staging buffers stay in the guest's memory.
- **The windows** are put together by the GPU. The guest's graphics card has overlay planes (`kernel/patches/0005`), Android's
  composer finds them by itself, and `composer.cpp` draws the layers.
- **Android's beat follows the real screen** (`runtime/kernel/beat.cpp`, `kernel/patches/0014`). Android draws by a 60 Hz timer in
  Linux. The console has no signal for its refresh (`vi` hangs in an application, VI2 has none), but a counter says when a
  picture has left the screen, and that is at a refresh. The driver reads it about each millisecond; `screen_horizon.cpp`
  gets those readings through the linker's `--wrap`. Each tick of Linux's timer then moves by up to 0.1 ms. How far the
  beat is ahead gets less until a picture comes too late for its refresh, after some that came at each one. A game that draws less
  often does not count. The window declines a variable refresh rate, which libounce asks for by itself. The log's `screen:` lines have what came of it; the
  first 250 pictures are without it, to compare.
- **One GPU session.** Horizon gives a program one at a time, so libounce's framebuffer is closed before the GPU opens. From then
  on the text screen is a picture that the renderer puts over the guest's.
- **What Zink needed for OunceVK's finished library** is in `patches/mesa/0002`: device functions are looked up through
  the exported `vkGetInstanceProcAddr`, and the swapchain has no flags.
- Compiled shaders are kept in `/switch/ouncarium/shader-cache`.

### Vulkan

    Android's Mesa (Venus) -> devices/gpu.cpp -> virglrenderer's Venus -> venus/door.cpp -> OunceVK

A Vulkan call is packed by the guest and carried out by the driver as it is. The receiver wants file descriptors for memory
and a driver that exports it. `memory.cpp` hands out numbers instead, and `door.cpp` stands between it and the driver.

- **The window.** Android maps the GPU's memory into its programs. The graphics card has 4 GiB of addresses above all RAM for
  that. They are addresses, no memory: `runtime/kernel/window.cpp` knows what is there.
- **Android's windows** are drawn with Vulkan too (`skiavk`): the program changes that in Android's start options. A file
  `opengl.on` in `/switch/ouncarium/android/` brings OpenGL ES back. Each of Android's programs asks for a device of its own,
  which costs 32 MiB in the driver, so `door.cpp` gives all of them the same one. Programs that use Vulkan themselves have theirs.
- **Pictures** of windows get memory that is neither compressed nor part of a larger piece (`patches/mesa/0004`), and both
  sides use that. Smaller ones are copied into such memory when a Vulkan program takes them.
- **Pictures of films** in a window (`planes.cpp`) lie row by row in memory that the CPU writes, as the driver wants it.
- **Limits:** eight Vulkan devices at once, one of them ours. A program's own pipeline cache is ignored.

### Borrowed RAM

A reserved byte is a used byte on Horizon, so little is kept back for the GPU. Two fifths of Android's RAM are an area (Linux's CMA) that
holds only pages that can move. `runtime/kernel/lending.cpp` asks for blocks of it when a Vulkan program allocates 4 MiB or
more, and gives them back later. `tools/build-mesa.sh` renames the driver's `malloc` for that
(`runtime/venus/borrow_horizon.cpp`). The GPU uses that memory as fast as its own. Wild Life borrowed 824 MiB.

Android's ordinary windows borrow too, but only when the heap has less than 512 MiB left or no block that is large enough
(`find_room()`). The heap is for what cannot be borrowed: a game took 300 MiB of it for the engine, the driver's small
blocks and its own code, and the video decoder needs some too. Linux can take seconds to clear a block while it writes much to
the disk, so pictures do not wait for it: the heap helps out until the block is there (`lending::expect()`), as long as it has
240 MiB. A running program's blocks stay with the GPU up to 64 MiB. What nobody took for 60 s goes back to Android, except
one block for the next picture (`settle()`). A window of 1920x1080 needs 8.4 MiB in one piece. Without that, apps ended because they got no picture.
A new Vulkan device needs 32 MiB in one piece and finds it in the same way.
What a program still had when Android ended it is given back at once; its instance goes after its last device (`door.cpp`).

The heap can have much left and still no large block. libounce's allocator puts blocks above 4 MiB into sections of 32 MiB,
which hold three such windows or one of the driver's blocks of 16 MiB, and the rest of a section is for smaller ones only.
So the engine, whose memory grows by 8 MiB at a time, takes smaller pieces when there is no such block (patch 0010).
Without memory it cannot go on: the guest's program ends then, or the whole console program.

As it comes, that allocator also takes 4 MiB in one piece for blocks of 84 to 512 KiB. Without such a piece 100 KiB could not
be had any more, while 1 MiB could. `host/horizon/heap.c` builds it again without those pages, in the library's place.
What a block above 32 MiB leaves free of its last section was also lost, about 200 MiB in all; `patches/libounce` gives that
to blocks of other sizes.
A thread's stack has 2 MiB, or less when there is no such piece (`host.cpp`). A Vulkan program whose thread still does not
start ends alone (`patches/virglrenderer`).

The log's `heap:` line has what is free in the sections of each kind, and its `speed:` line the largest block. When the
program must end itself, its last line names the reason and the functions that led there
(`tools/symbolize.py < linux-android.txt` names them), and kaiHEN makes a crash report.

The driver's first block of 64 MiB holds all small memory that the CPU sees, and each submission needs some KiB of it. When
programs filled it, Vulkan said "device lost". `room_horizon.cpp` keeps its last 1 MiB for submissions.

## The other devices

They are virtio devices in C++ (`runtime/devices`), each with a thread of its own. They check everything that the guest gives
them.

- **Video** (`video.cpp`, `runtime/video`): Android's `c2.v4l2` decoders use `/dev/video0`. The console's decoder does H.264 and VP9 of 8
  bits up to 1920x1088, two at a time. FFmpeg does HEVC, 10 bits, and whatever the other refuses. The decoder counts in
  microseconds and rounds times. H.264's height has to be told in whole squares of 16. A flush makes libounce
  forget the picture that it took early, so the program keeps it.
- **Sound** (`sound.cpp`, `apps/boot/speaker.cpp`): two streams, mixed in pieces of 10 ms. Without a sound card videos
  skip, since players take their time from the sound.
- **Network** (`network.cpp`, `runtime/network/router.cpp`): the router ends each TCP connection and UDP exchange of the guest's and makes it again
  with a socket of the program's. It reaches what the console reaches, but not the console itself. No IPv6 and no multicast.
- **Apps from a PC:** while that is on, the router puts port 5555 of the console through to Android's `adbd`. Android's own check of
  keys stays on.
- **Android's screen** has the console's 1920x1080 (`console_screen` in `gpu.hpp`) and 320 dots per inch, so everything is as
  large as it was with 1280x720. A display size that the user chose then is changed to match, once (`programs.cpp`).
- **Touch** (`touchscreen.cpp`): read every 4 ms. Once per picture was too seldom, and Android left pictures out. No finger that comes
  or leaves is lost.
- **Battery** (`battery.cpp`): the charge that the console's own menu shows.
- **The menu** (`menu.cpp`) is text for the same terminal that shows Linux's log. It looks like GRUB, and Android starts after
  5 s without a button. Clocks, CPU cores and the overlay are kept in `settings.txt`.
- **The performance overlay** (`apps/boot/overlay.cpp`, X while Android runs) measures once a second. `runtime/terminal/meters.cpp`
  draws the numbers, and the GPU blends them over each finished picture (`Overlay::draw()`), so Android knows nothing of it.
  Linux says itself how much RAM it has left (`os-Ounce/memory.c`). While nothing moves, the last picture is shown again for
  new numbers; that does not count as one of the FPS.

## Memory

| What | How much |
| --- | --- |
| Android's RAM | what is free but 1,500 MiB, at most 8 GiB (`choose_ram()`), some 6.4 GiB |
| `aot.bin` | 581 MiB |
| Code of apps | at most 64 MiB, for seconds 128 MiB while it is made; none without an app in use |
| Translated code, twice | 2 x 96 MiB |
| Engine's own heap | grows by 8 MiB |
| Linux's `vmalloc` area, in Android's RAM | 96 MiB |

The log's `speed:` lines say how much heap was free at the least, and `memory gets short:` who had it then.

## Clocks

With a charger or in the dock, `apps/boot/clocks.cpp` sets the CPU to 1,702 MHz and the RAM to 3,200 MHz in the hand and
the system's highest in the dock (3,750 on the console tried), through `clkrst`. On battery it lets go of them. It reads the
voltages and never sets one.

- A rate ends with the session that set it, so the session stays open. Rates that are lost are set again.
- **On battery, a RAM above 2,133 MHz halves the CPU's clock**, at each rate and with a full battery too, while `clkrst`
  still names the full one. The system itself allows its dock's rates and 1,702 MHz only when `psm` says that the charger
  gives enough power. What halves the clock is not in `ptm`, `pcv` or `psc`; it is the program behind `clkrst` or the chip's
  firmware.
- A charger can be too weak. So the program measures the CPU. When it is below 90% twice in a row, first the RAM and then
  the CPU goes back. A charger that comes later gives the higher rates two tries, after 3 s and 20 s.
- The usual rates come back at the end, and at 85 °C. What a crashed run left raised is put back at the next start.

## What limits the speed

Android is up after 31 to 32 s (82 s in the first version that showed a picture). What an app needs to open is
the CPU time of its main thread: 44 to 65% in the code made ahead of time, 8 to 14% in the engine, 5 to 11% in Linux, and 4 to 22% in
preparing and interpreting code that is not in `aot.bin`. It is the speed of one core, spread over a thousand functions with less than 4% each. The GPU and more cores do not help there.

`cpu-profile.bin` beside the log has what each CPU did, 500 times a second from "Android is up" on. `tools/profile.py` shows
it. The log has the GPU's load, and each 30 s how often the engine had to choose the next code, did an atomic instruction the slow
way, found a program's address table still there, and threw translated code away. `cycles:` at its start is what a checked
read and a return through the table of branches cost on this CPU. `tools/symbolize.py` names the places in kaiHEN's crash reports.

These were tried and are not worth another try without a new idea:

| Tried | Result |
| --- | --- |
| An idle CPU looks for work for 50 µs before it sleeps | It rarely finds any |
| Publishing translated code at once instead of every 5 ms | No difference |
| Linux's tick at 250 Hz, more weight for the app in front | Not smoother |
| Compiling apps with ART's `speed`, class images | Apps open no faster |
| A kaiHEN plugin that unpacks files on cores 6 and 7 | Works, no gain |
| Guest CPUs on cores 6 and 7 through a plugin | The kernel refuses: it places only the caller's own threads |
| Engine and Linux in a plugin | A plugin gets about 130 MiB |
| Android's calls answered by Horizon instead of Linux | Calls are cheap already. Fork, shared libraries, binder and page faults need the software MMU |

## In the container on the Mac

`tools/build-linux.sh` builds the engine, the kernel's loader and the devices for arm64 Linux, with Mesa's
software drivers. `tools/boot-android.sh` starts Android with it. That is good for finding mistakes in the kernel, the engine and the
devices. It says nothing about OunceVK, Horizon's scheduling, its limits on memory or speed: the console's
CPU is 2.4 to 5 times slower than a Mac's.
