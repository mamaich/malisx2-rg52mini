#!/bin/bash
# malisx2-rg52mini as an adrenotools package for azahar-nano, LTO with profile guided optimisation:
#   build-android-pgo.sh gen   instrumented (pkg-pgogen): writes /data/local/tmp/mx2pgo/mx2-<pid>.profraw
#   build-android-pgo.sh use   optimised by pgo/mx2.profdata (merged from the pulled .profraw files)
# M: a work directory (pgo/mx2.profdata, the logs, the packages pkg-pgogen and pkg-pgo); S: the
# malisx2 tree (this one by default), its Mesa at meson.build's commit; NDK: the Android NDK
# (r28c). The profile is tied to the tree's path (docs/building.md); the build directories lie
# in the tree.
set -uo pipefail
MODE=${1:?gen or use}
H=$(dirname "$(readlink -f "$0")")
M=${M:?M: a work directory}
S=${S:-$(readlink -f "$H/../../..")}
NDK=${NDK:?NDK: the Android NDK}
BIN=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
exec > $M/build-android-pgo$MODE.log 2>&1
echo "=== $(date -Is) start $MODE $(git -C $S log --oneline -1)"
export PATH=$M/venv/bin:$HOME/.cargo/bin:$PATH
MC=$(grep -o "^mesa_commit = .[0-9a-f]*" $S/meson.build | grep -o "[0-9a-f]\{40\}")
[ "$(git -C $S/mesa rev-parse HEAD)" = "$MC" ] || { echo "=== mesa is not at $MC"; exit 3; }
sed "s#^ndk = .*#ndk = '$NDK'#" $S/cross/android-aarch64.ini > $M/android-aarch64.ini
grep -q "^ndk = '$NDK'" $M/android-aarch64.ini || exit 4
cd $S || exit 4
case $MODE in
gen)
  mkdir -p $M/pgo
  $BIN/clang --target=aarch64-linux-android29 -O2 -fPIC -c $H/pgo-dump.c -o $M/pgo/pgo-dump.o || exit 5
  # (as the Linux profile is taken, docs/building.md: no LTO, atomic counters - the driver is
  # called from several threads)
  F="'-mcpu=cortex-a53','-fprofile-generate=/data/local/tmp/mx2pgo','-fprofile-update=atomic'"
  L="'-fprofile-generate=/data/local/tmp/mx2pgo','$M/pgo/pgo-dump.o'"
  LTO=false; B=build-rg52-android-pgogen; P=$M/pkg-pgogen; TAG="PGO-gen" ;;
use)
  [ -f $M/pgo/mx2.profdata ] || { echo "=== no $M/pgo/mx2.profdata"; exit 5; }
  F="'-mcpu=cortex-a53','-fprofile-use=$M/pgo/mx2.profdata','-Wno-profile-instr-unprofiled','-Wno-profile-instr-out-of-date','-Wno-backend-plugin'"
  L="'-fprofile-use=$M/pgo/mx2.profdata'"
  LTO=true; B=build-rg52-android-pgouse; P=$M/pkg-pgo; TAG="LTO PGO" ;;
*) exit 2 ;;
esac
# (a new profile changes every object without changing the flags: the use build starts over)
if [ "$MODE" = use ] && [ -f $B/build.ninja ] && [ "$(cat $B/.profile-sha 2>/dev/null)" != "$(sha256sum < $M/pgo/mx2.profdata)" ]; then
  rm -rf $B
fi
if [ ! -f $B/build.ninja ]; then
  meson setup $B -Dbuildtype=release -Db_lto=$LTO "-Dc_args=[$F]" "-Dcpp_args=[$F]" \
    "-Dc_link_args=[$L]" "-Dcpp_link_args=[$L]" --cross-file $M/android-aarch64.ini || exit 5
  [ "$MODE" = use ] && sha256sum < $M/pgo/mx2.profdata > $B/.profile-sha
fi
ninja -C $B -j 10 || exit 6
mkdir -p $P
$BIN/llvm-strip -o $P/libvulkan_malisx2.so $B/src/libvulkan_malisx2.so || exit 7
C=$(git log -1 --format=%h); git diff --quiet || C=$C+local
cat > $P/meta.json <<JSON
{
  "schemaVersion": 1,
  "name": "malisx2-rg52mini $C $TAG",
  "description": "malisx2 Vulkan driver for Mali (mamaich/malisx2-rg52mini $C)",
  "author": "bmdhacks, mamaich",
  "packageVersion": "2",
  "vendor": "ARM",
  "driverVersion": "0.7.1-$C",
  "minApi": 29,
  "libraryName": "libvulkan_malisx2.so"
}
JSON
ls -la $P; sha256sum $P/*
$BIN/llvm-readelf -d $P/libvulkan_malisx2.so | grep NEEDED
[ "$MODE" = gen ] && { $BIN/llvm-nm -D $P/libvulkan_malisx2.so | grep -c "__llvm_profile" ; $BIN/llvm-readelf -s $B/src/libvulkan_malisx2.so | grep -c "__llvm_profile_write_file"; }
echo "=== $(date -Is) ГОТОВО"
