Which functions of a library run (for tools/android-functions, read by tools/convert-android.py):

1. In `GadgetExecutor::translate` (darwin/cpu/arm64/gadgets/executor.cpp of build/kernarium), for a Linux build only,
   write 40 bytes a call to a file: `pc` (8 bytes), then the first 8 words of `window`, zeros where it is shorter.
2. Start Android with it and run `use-interface.sh` in `adb shell`.
3. `match.py RECORD LIBRARY OUTPUT` finds where the library was loaded and the functions that hold the recorded code.
   A file of tools/android-functions is the library's path in Android, its SHA-256, and the address of each function.
4. Undo step 1.

Left out: `*.dump` and the `SwitchingProvider` functions, large ones that run once (or never) in use.
