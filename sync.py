#!/usr/bin/env python3
"""Copy the shared UI code and the generated assets (800x480, the phone's native landscape size) into this project.
Run from this folder after changing ../xpi:  python3 sync.py"""
import os, shutil, subprocess, re
X = "../xpi"; C = "app/src/main/cpp"; A = "app/src/main/assets"
subprocess.check_call(["python3", "tools_mkassets_wrapper"] if False else ["python3", "tools/mkassets.py", "800", "480", "/tmp/xpi_android_build"], cwd=X)
subprocess.check_call(["python3", "tools/mksounds.py", "/tmp/xpi_android_build"], cwd=X)
for f in ("ui.c", "ui.h", "font.h", "cursors.h"): shutil.copy(f"{X}/src/{f}", f"{C}/{f}")
shutil.copy("/tmp/xpi_android_build/assets.h", f"{C}/assets.h")
shutil.copy("/tmp/xpi_android_build/assets.bin", f"{A}/assets.bin")
names = re.findall(r'\("[A-Z]+", "(Windows_[^"]+)"\)', open(f"{X}/tools/mksounds.py").read())
for i, n in enumerate(names): shutil.copy(f"{X}/assets/sounds/{n}.wav", f"{A}/sounds/s{i:02d}.wav")
# the PC disk image at the phone's size, for the emulator (built in a scratch copy so ../xpi keeps its 800x600 build)
B = "/tmp/xpi_android_img"
shutil.rmtree(B, ignore_errors=True)
shutil.copytree(X, B, ignore=shutil.ignore_patterns("build", "build86", "build_*"))
subprocess.check_call(["make", "W=800", "H=480"], cwd=B)
shutil.copy(f"{B}/build86/xpi.img", f"{A}/xpi.img")
print("synced", len(names), "sounds")
