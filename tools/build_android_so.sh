#!/bin/sh
# Build libacrecomp.so for arm64-v8a with the NDK and drop it into jniLibs.
#   tools/build_android_so.sh [GEN_DIR] [ninja-target...]
# env: ANDROID_SDK (default /sdk), GUEST_OPT (default -O1), JOBS (default 6: -O1 on the big
# lifted files needs several GB per compiler process).
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SDK=${ANDROID_SDK:-/sdk}
NDK=$SDK/ndk/27.3.13750724
CMAKE=$SDK/cmake/3.31.6/bin/cmake
GEN=${1:-$ROOT/gen}; [ $# -gt 0 ] && shift
BD=$ROOT/work/build-android
$CMAKE -S $ROOT/android/native -B $BD -G Ninja -DCMAKE_MAKE_PROGRAM=$SDK/cmake/3.31.6/bin/ninja \
  -DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 \
  -DANDROID_STL=c++_static -DCMAKE_BUILD_TYPE=Release -DGUEST_OPT=${GUEST_OPT:--O1} "-DGUEST_HOT_OPT=${GUEST_HOT_OPT:--O2}" -DGEN_DIR=$GEN > $BD.cmake.log 2>&1 || { tail -30 $BD.cmake.log; exit 1; }
if [ $# -gt 0 ]; then $SDK/cmake/3.31.6/bin/ninja -C $BD -j${JOBS:-6} "$@"; exit $?; fi
$SDK/cmake/3.31.6/bin/ninja -C $BD -j${JOBS:-6}
mkdir -p $ROOT/android/app/src/main/jniLibs/arm64-v8a
$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip --strip-debug -o $ROOT/android/app/src/main/jniLibs/arm64-v8a/libacrecomp.so $BD/libacrecomp.so
if [ -d "$BD/adrenotools" ]; then
  $SDK/cmake/3.31.6/bin/ninja -C $BD -j${JOBS:-6} main_hook file_redirect_hook gsl_alloc_hook hook_impl
  for h in libmain_hook.so libfile_redirect_hook.so libgsl_alloc_hook.so libhook_impl.so; do
    SRC=$(find "$BD/adrenotools" -name "$h" | head -n1)
    [ -n "$SRC" ] && $NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip --strip-unneeded -o "$ROOT/android/app/src/main/jniLibs/arm64-v8a/$h" "$SRC"
  done
fi
if [ -f "$ROOT/third_party/turnip/libvulkan_turnip.so" ]; then
  cp "$ROOT/third_party/turnip/libvulkan_turnip.so" "$ROOT/android/app/src/main/jniLibs/arm64-v8a/libvulkan_turnip.so"
fi
ls -la $BD/libacrecomp.so $ROOT/android/app/src/main/jniLibs/arm64-v8a/
