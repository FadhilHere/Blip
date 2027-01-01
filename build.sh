#!/bin/sh
# Builds build/blip.exe. Run it in Git Bash. `build.sh release` writes build/lib/Blip.exe: Windows shows the name
# a program was built with in the Task Manager.
set -e
cd "$(dirname "$0")"
export PATH="$LOCALAPPDATA/Programs/Blood/bin:/c/Program Files/LLVM/bin:$PATH"
name=${1:-blip}
out=build/$name.exe
[ "$name" = release ] && out=build/lib/Blip.exe
# A window behind all others that never takes the keyboard, for tests next to the real one.
extra=; [ "$name" = test ] && extra=-DBU_TEST
mkdir -p build/voice build/lib
for tool in seticon checkclip corner ask; do
    clang -O2 -municode -D_CRT_SECURE_NO_WARNINGS tools/$tool.c -o build/$tool.exe -lmfplat -lmfreadwrite -lmfuuid -lole32 -luser32
done
# The version is written once, in package.blood.
version=$(sed -n 's/^    version: "\(.*\)"$/\1/p' package.blood)
[ "$(cat native/version.h 2>/dev/null)" = "#define BLIP_VERSION \"$version\"" ] || echo "#define BLIP_VERSION \"$version\"" > native/version.h
# Blood builds the C files by itself, but not C++.
for part in ui ui_video ui_show; do
    clang++ -std=c++20 -O2 -fno-exceptions -fno-rtti -fno-threadsafe-statics -fms-runtime-lib=dll -Wall $extra -Wno-missing-braces -c native/$part.cpp -o build/lib/$part.obj
done
llvm-lib -nologo -out:build/lib/blipui.lib build/lib/ui.obj build/lib/ui_video.obj build/lib/ui_show.obj
blood check
blood test
blood build blip.main -o $out
build/seticon.exe $out icon/blip.ico
cp voice/silero_vad.onnx voice/LICENSES.txt build/voice/
clang -O2 -D_CRT_SECURE_NO_WARNINGS -fms-runtime-lib=dll tools/bake.c voice/bloodvoice.lib -o build/bake.exe -luserenv -lws2_32 -ldbghelp -lsynchronization -lbcrypt -lntdll
build/bake.exe voice/en.tzf build/voice/en.tzf
