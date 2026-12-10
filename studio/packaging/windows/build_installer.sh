#!/bin/sh
# Builds lightbulb-studio-setup.exe from a Windows build folder (needs makensis, e.g. apt install nsis):
#   packaging/windows/build_installer.sh build/win [OUT_DIR]
# The folder must hold lightbulb-studio.exe and lightbulb-vdng.exe (configure with WinFsp, see
# scripts/get_winfsp.sh).
set -eu
build=$(cd "${1:?usage: build_installer.sh BUILD_DIR [OUT_DIR]}" && pwd)
out=$(cd "${2:-$build}" && pwd)
here=$(cd "$(dirname "$0")" && pwd)
studio=$(cd "$here/../.." && pwd)

ver=$(sed -n 's/^project(lightbulb_studio VERSION \([0-9.]*\) .*/\1/p' "$studio/CMakeLists.txt")
[ -n "$ver" ] || { echo "version not found" >&2; exit 1; }
vi=$(printf %s "$ver.0.0.0" | cut -d. -f1-4)  # Windows wants four numbers
for f in lightbulb-studio.exe lightbulb-vdng.exe; do
  [ -f "$build/$f" ] || { echo "missing $build/$f" >&2; exit 1; }
done

makensis -V2 -INPUTCHARSET UTF8 \
  -DVERSION="$ver" -DVIVERSION="$vi" -DBUILD="$build" -DOUTFILE="$out/lightbulb-studio-setup.exe" \
  -DLICENSE="$studio/../LICENSE" -DICON="$here/lightbulb.ico" \
  "$here/installer.nsi"
echo "$out/lightbulb-studio-setup.exe"
