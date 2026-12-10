#!/bin/sh
# Marks this checkout as nightly build N, for the nightly workflow:
#   Lightbulb Studio 2.3.4  -> 2.3.4.N
#   Lightbulb OS v1.6.2     -> v1.6.2.N
# A fourth number keeps a nightly newer than the release it starts from and older than the next
# one. Only the working tree changes; nothing is committed.
set -eu
n=${1:?usage: scripts/nightly_version.sh N}
case $n in *[!0-9]*) echo "N must be a number" >&2; exit 1 ;; esac
cd "$(dirname "$0")/.."

studio=$(sed -n 's/^project(lightbulb_studio VERSION \([0-9.]*\) .*/\1/p' studio/CMakeLists.txt)
os=$(sed -n 's/.*LANTERN_VERSION_STR *"Lightbulb OS v\([0-9.]*\)".*/\1/p' s5ii_os/include/lantern_mem.h)
[ -n "$studio" ] && [ -n "$os" ] || { echo "version numbers not found" >&2; exit 1; }
# Always produce a 4-part version (X.Y -> X.Y.0.N, X.Y.Z -> X.Y.Z.N) so a nightly never collides with X.Y.1.
pad3() { case "$1" in *.*.*) printf %s "$1" ;; *.*) printf %s "$1.0" ;; *) printf %s "$1.0.0" ;; esac; }
studio_next="$(pad3 "$studio").$n"
os_next="$(pad3 "$os").$n"
sre=$(printf %s "$studio" | sed 's/\./\\./g')
ore=$(printf %s "$os" | sed 's/\./\\./g')

# Every "Lightbulb OS v1.6.2" in code, tests and the catalogs (the same places a release bumps).
git grep -lz "Lightbulb OS v$os" -- s5ii_os studio ':!*.md' |
  xargs -0 sed -i "s/Lightbulb OS v$ore\([^0-9.]\|\$\)/Lightbulb OS v$os_next\1/g"
sed -i "s/^project(lightbulb_studio VERSION $sre /project(lightbulb_studio VERSION $studio_next /" studio/CMakeLists.txt
sed -i "s/android:versionName=\"$sre\"/android:versionName=\"$studio_next\"/" studio/packaging/android/AndroidManifest.xml
sed -i "s/\"FileVersion\", \"$sre\"/\"FileVersion\", \"$studio_next\"/" studio/packaging/windows/lightbulb.rc
sed -i "s/^\(FILEVERSION\|PRODUCTVERSION\) \([0-9]*\),\([0-9]*\),\([0-9]*\),0\$/\1 \2,\3,\4,$n/" studio/packaging/windows/lightbulb.rc

echo "Lightbulb Studio $studio_next, Lightbulb OS $os_next"
