#!/bin/sh
# Builds Blip and packs what others need into build/Blip-<version>.zip. Run it in Git Bash.
set -e
cd "$(dirname "$0")"
bash build.sh next
version=$(sed -n 's/^    version: "\(.*\)"$/\1/p' package.blood)
to="build/release-$version/Blip"
mkdir -p "$to/voice"
cp build/next.exe "$to/blip.exe"
cp build/voice/en.tzf build/voice/silero_vad.onnx build/voice/LICENSES.txt "$to/voice/"
# Not every PC has this one.
cp "$(ls "/c/Program Files"*"/Microsoft Visual Studio/"*/*/VC/Redist/MSVC/*/x64/Microsoft.VC*.CRT/vcruntime140.dll | tail -1)" "$to/"
powershell -NoProfile -Command "Compress-Archive -Force -Path '$to' -DestinationPath 'build/Blip-$version.zip'"
ls -l "build/Blip-$version.zip"
