#!/bin/sh
# Builds a zip you flash from a custom recovery (CWM / TWRP) that puts XPi on the phone as a system app.
#   ./make-flashable.sh path/to/app-debug.apk   -> xpi-install.zip
#   ./make-flashable.sh uninstall               -> xpi-uninstall.zip
# Only /system/app/XPi.apk is touched; the bootloader, kernel and the rest of the ROM stay as they are.
set -e
cd "$(dirname "$0")"
W=$(mktemp -d)
mkdir -p "$W/META-INF/com/google/android"
cp flashable/update-binary-$( [ "$1" = uninstall ] && echo uninstall || echo install ) "$W/META-INF/com/google/android/update-binary"
echo "# not used: update-binary is a shell script" > "$W/META-INF/com/google/android/updater-script"
if [ "$1" = uninstall ]; then OUT=xpi-uninstall.zip; else
  [ -f "$1" ] || { echo "give the path of the built APK"; exit 1; }
  mkdir -p "$W/system/app"; cp "$1" "$W/system/app/XPi.apk"; OUT=xpi-install.zip
fi
rm -f "$OUT"; (cd "$W" && zip -qr "$OLDPWD/$OUT" .); rm -rf "$W"
echo "made $OUT"
