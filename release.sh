#!/bin/sh
# Builds Blip and its installer, build/Blip-Setup.exe, which is all that others need. Run it in Git Bash.
set -e
cd "$(dirname "$0")"
bash build.sh release
export PATH="/c/Program Files/LLVM/bin:$PATH"
version=$(sed -n 's/^    version: "\(.*\)"$/\1/p' package.blood)
# Not every PC has this one.
cp "$(ls "/c/Program Files"*"/Microsoft Visual Studio/"*/*/VC/Redist/MSVC/*/x64/Microsoft.VC*.CRT/vcruntime140.dll | tail -1)" build/lib/vcruntime140.dll

make() { # <name> <what it is>
    numbers=$(echo "$version" | tr . ,),0
    cat > build/lib/$1.rc <<R
1 ICON "icon/blip.ico"
1 24 "setup/setup.manifest"
1 VERSIONINFO FILEVERSION $numbers PRODUCTVERSION $numbers
BEGIN
  BLOCK "StringFileInfo" BEGIN BLOCK "040904b0" BEGIN
    VALUE "ProductName", "Blip"
    VALUE "FileDescription", "$2"
    VALUE "FileVersion", "$version"
    VALUE "ProductVersion", "$version"
    VALUE "LegalCopyright", "MIT License, FadhilHere"
  END END
  BLOCK "VarFileInfo" BEGIN VALUE "Translation", 0x409, 1200 END
END
$3
R
    llvm-rc -nologo -I . -FO build/lib/$1.res build/lib/$1.rc
    # Nothing but Windows itself is needed.
    clang -O2 -std=c23 -Wall -municode -fms-runtime-lib=static -D_CRT_SECURE_NO_WARNINGS "-DVERSION=L\"$version\"" setup/setup.c build/lib/$1.res -o build/$4 \
        -Wl,/SUBSYSTEM:WINDOWS,/MANIFEST:NO -lcomctl32 -lshell32 -lole32 -luser32 -ladvapi32 -luuid -lcabinet
}
clang -O2 -municode -D_CRT_SECURE_NO_WARNINGS tools/pack.c -o build/lib/pack.exe -lcabinet
build/lib/pack.exe build/voice/en.tzf build/lib/en.packed
build/lib/pack.exe voice/silero_vad.onnx build/lib/vad.packed
make uninstall "Blip Uninstaller" "" lib/uninstall.exe
make setup "Blip Setup" '101 RCDATA "build/lib/Blip.exe"
102 RCDATA "build/lib/vcruntime140.dll"
103 RCDATA "build/lib/uninstall.exe"
104 RCDATA "LICENSE"
105 RCDATA "build/lib/en.packed"
106 RCDATA "build/lib/vad.packed"
107 RCDATA "voice/LICENSES.txt"' Blip-Setup.exe
ls -l build/Blip-Setup.exe
