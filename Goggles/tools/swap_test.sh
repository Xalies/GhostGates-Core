#!/bin/bash
# Run swap_test on a phone or the goggles: bash swap_test.sh <adb serial>   (after build.ps1; needs adb and the NDK)
cd "$(dirname "$0")" && export MSYS_NO_PATHCONV=1
SDK=${ANDROID_SDK_ROOT:-$LOCALAPPDATA/Android/Sdk}; ADB=$SDK/platform-tools/adb; D=/data/local/tmp/g3swap; O=out/swap
CC=$(ls -d "$SDK"/ndk/*/toolchains/llvm/prebuilt/windows-x86_64/bin/aarch64-linux-android28-clang.cmd | tail -1)
mkdir -p $O
"$CC" -O1 -shared -fPIC -fsemantic-interposition -w -Wl,-soname,libOmxLiveDispSink.so -o $O/libOmxLiveDispSink.so swap_sink.c &&
"$CC" -O1 -shared -fPIC -fsemantic-interposition -w -Wl,-soname,libWorkModeLiveview.so -o $O/libWorkModeLiveview.so swap_lv.c &&
"$CC" -O1 -w -D_GNU_SOURCE -o $O/swap_test swap_test.c -ldl || exit 1
"$ADB" -s "$1" shell mkdir -p $D
for f in $O/libOmxLiveDispSink.so $O/libWorkModeLiveview.so $O/swap_test ../out/g3vidhook.so; do "$ADB" -s "$1" push $f $D/ >/dev/null 2>&1; done
"$ADB" -s "$1" shell "cd $D; chmod 755 swap_test; rm -f hook.log; LD_PRELOAD=$D/g3vidhook.so G3VID_DIR=$D ./swap_test"
