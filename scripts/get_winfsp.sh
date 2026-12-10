#!/bin/sh
# Fetches the WinFsp developer files that the Windows build of lightbulb-vdng (the Virtual
# CinemaDNG drive) compiles against, and the WinFsp installer that the Studio setup offers.
#   scripts/get_winfsp.sh DEST
# DEST/inc/fuse/*.h, DEST/lib/winfsp-x64.lib and DEST/winfsp.msi are written (DEST/msi holds the
# unpacked installer). Configure
# Studio with -DWINFSP_ROOT=DEST. Needs curl and 7z.
#
# WinFsp is GPLv3 with a FLOSS exception (github.com/winfsp/winfsp, License.txt): the helper
# only links its import library and loads the DLL that the WinFsp installer puts on the system.
set -eu
dest=${1:?usage: scripts/get_winfsp.sh DEST}
ver=2.2
msi=winfsp-2.2.26323.msi
sha=36ce01f9eedbbe6842b7fb4bedc79d7d4f71983e8aceb6877b46a07b331c7e19

mkdir -p "$dest"
dest=$(cd "$dest" && pwd)
work=$dest/msi  # the unpacked installer stays here
mkdir -p "$work"
curl -fsSL --retry 3 -o "$work/$msi" "https://github.com/winfsp/winfsp/releases/download/v$ver/$msi"
echo "$sha  $work/$msi" | sha256sum -c -
# 7z flattens the MSI's folders; the FUSE 2 headers keep their own names, the FUSE 3 ones get a 3.
mkdir -p "$work/x"
(cd "$work/x" && 7z x -y "../$msi" >/dev/null)
mkdir -p "$dest/inc/fuse" "$dest/lib"
for h in fuse.h fuse_common.h fuse_opt.h winfsp_fuse.h; do
  grep -q "WinFsp" "$work/x/$h" || { echo "unexpected $h in $msi" >&2; exit 1; }
  cp "$work/x/$h" "$dest/inc/fuse/$h"
done
cp "$work/x/winfsp_x64.lib" "$dest/lib/winfsp-x64.lib"
cp "$work/x/License.txt" "$dest/WinFsp-License.txt"
cp "$work/$msi" "$dest/winfsp.msi"
echo "WinFsp $ver files in $dest"
