# XPi  for Android and pc (built for the Samsung GT-I8262(is a test device); installs on Android 4.0 and newer; 800x480 landscape)

The app has two ways to run XPi on an 800x480 surface - exactly this phone's screen turned sideways:

* **XPi (emulated)** - the main icon, and the one you pick as the home screen. It contains a small x86 emulator (`xpemu.c`,
  made only for XPi, like QEMU is for a whole PC) and boots the **real XPi PC kernel** from `assets/xpi.img`: boot screen,
  desktop, apps, disk saving and sound all come from the same code as the PC image. Needs no root.
* **XPi (native)** - the second icon. It runs the same UI code (`ui.c`) directly on the phone: much faster, but it is not the
  real OS. It is also the automatic fallback: if the emulator ever stops on something it cannot run, the app shows a message
  and carries on in native mode.

Touch works like a mouse; Back / Menu opens the Start menu. Saved files and settings live in the app's private storage
(`xpi-save.dat` for the emulated OS, `xpi.dat` for native mode, 256 KiB each; they are separate).

**Speed:** the emulator runs the kernel's machine code one instruction at a time. On a PC it is fast (a window-drag step is
about 230,000 instructions, opening the Start menu about 3.4 million); on the phone's 1.2 GHz Cortex-A9 it has not been
measured. If the emulated desktop feels sluggish, use the native icon.

## Try it in the Android emulator (no phone needed)
1. Android Studio -> Device Manager -> Create device: **Nexus One / WVGA 480x800**, system image **Android 4.0.3 (API 15), x86**
   (SDK Manager -> SDK Platforms -> Show Package Details if it is not listed). Turn on "Hardware - GLES" and give it 512 MB.
2. Rotate it to landscape (Ctrl+F12), Run the app. The emulator is x86, so the build includes an x86 library next to the phone's ARM one.
3. The mouse acts as the finger; hold the left button still for half a second for a right click.
Note: the phone itself runs Android 4.1.2 according to Samsung; the app also runs on 4.0.

## Touch
* tap = click   * drag a title bar / edge = move / resize   * **press and hold** = right click (Minesweeper flag)
* Back or Menu key = Start menu.   Keyboard keys from a hardware keyboard work; there is no on-screen keyboard yet.

## Build in the cloud (no computer software needed)
Create a free GitHub account, make a new repository, upload everything in this folder (including `.github`), open the
**Actions** tab, wait for "build-xpi" to finish, and download the artifact **xpi-for-i8262**: it holds `app-debug.apk`,
`xpi-install.zip` (flash in TWRP/CWM) and `xpi-uninstall.zip`. Untested - if the build fails, send me the log.

## Build on a computer (needs with Android Studio + the NDK, because the APK has to be compiled)
1. Android Studio -> Open this folder. When asked, install NDK **21.4.7075529** (it still supports Android 4.1) and CMake.
2. Build -> Build APK(s) -> `app/build/outputs/apk/debug/app-debug.apk`.
3. Install it: copy the APK to the phone and open it (allow "unknown sources"), or `adb install app-debug.apk`.
4. Press Home -> choose **XPi** -> "Always" to make it the phone's home screen.

## As a "ROM" (system app, flashed from recovery)
`./make-flashable.sh app-debug.apk` -> `xpi-install.zip`; flash it in CWM/TWRP. It copies the APK to `/system/app/XPi.apk`
and nothing else. `./make-flashable.sh uninstall` makes a zip that removes it again. The stock bootloader, kernel and
Samsung firmware are untouched. NOT TESTED on a phone - make a recovery backup (nandroid) first.

## Keeping it in sync with the PC version
`python3 sync.py` copies ../xpi/src, regenerates the 800x480 assets and builds the 800x480 `xpi.img` the emulator boots.
`hosttest/` runs the glue on a PC (from inside that folder):
* native mode: `gcc -std=gnu99 -D_GNU_SOURCE -I../app/src/main/cpp -o t main.c ../app/src/main/cpp/core.c ../app/src/main/cpp/ui.c ../app/src/main/cpp/xpemu.c -lm && ./t`
* emulated mode (boots the real kernel, types, saves, restarts, turns off; writes screenshots to the folder you give it):
  `gcc -std=gnu99 -O2 -I../app/src/main/cpp -o e emucore.c ../app/src/main/cpp/core.c ../app/src/main/cpp/xpemu.c ../app/src/main/cpp/ui.c -lm && mkdir -p out && ./e ../app/src/main/assets/xpi.img out`

The Windows icons, wallpaper and sounds are Microsoft's: keep builds that contain them private.
