#!/bin/sh
# Builds build/blip.exe. Run it in Git Bash.
set -e
cd "$(dirname "$0")"
export PATH="$LOCALAPPDATA/Programs/Blood/bin:/c/Program Files/LLVM/bin:$PATH"
mkdir -p build/voice
for tool in seticon checkclip corner; do
    clang -O2 -municode tools/$tool.c -o build/$tool.exe -lmfplat -lmfreadwrite -lmfuuid -lole32 -luser32
done
blood check
blood test
blood build blip.main -o build/blip.exe
build/seticon.exe build/blip.exe icon/blip.ico
cp voice/en.tzf voice/silero_vad.onnx voice/LICENSES.txt build/voice/
