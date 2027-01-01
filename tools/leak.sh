#!/bin/sh
# Walks Blip through all it can do and fails if memory, handles, windows objects or threads stay behind.
#   bash tools/leak.sh <folder with a few clips> [short] [app|recorder|jobs]
# Takes about half an hour, the short one 16. It needs build/test.exe (`bash build.sh test`) and runs next to the real Blip only if
# the names in native/control.c are others. All happens in leakrun/, without sound, in a window outside of the screen.
# The recorder part records the screen and the microphone; its files are deleted at once.
cd "$(dirname "$0")/.."
export PATH="$PATH:/c/Program Files/LLVM/bin"
from=$1; shift
many=3; [ "$1" = short ] && many=1 && shift
part=${1:-all}
run=$(pwd -W)/leakrun
L=build/leak.exe
[ -f build/test.exe ] && ls "$from"/*.mp4 > /dev/null || { echo "Needs build/test.exe and a folder with clips."; exit 2; }
clang -O2 -std=c23 -Wall -Wno-missing-braces -D_CRT_SECURE_NO_WARNINGS tools/leak.c native/clips.c native/montage.c native/shape.c -o $L \
    -lmfplat -lmfreadwrite -lmfuuid -lmf -ld3d11 -ldxgi -ldxguid -lole32 -loleaut32 -luuid -luser32 -lshell32 -lgdi32 -lpdh -lpsapi \
    -ladvapi32 -lpropsys -lshlwapi -lmmdevapi || exit 2
$L stop build/test.exe
trap '$L stop build/test.exe; sleep 1; rm -f leakrun/recorded/*.mp4 2> /dev/null; rm -f leakrun/mumble.exe' EXIT
trap 'exit 130' INT TERM
mkdir -p leakrun/app/Blip leakrun/recorder/Blip leakrun/temp leakrun/clips leakrun/recorded
cp -n "$from"/*.mp4 leakrun/clips/
export TEMP="$run/temp" TMP="$run/temp"
quiet='chime 0\nsound never\nsign never\nupdates off\nkey 0\nopen-key 0\nrec-key 0\npanel-key 0\n'
printf "folder $run/clips\n$quiet" > leakrun/app/Blip/settings.txt
printf "folder $run/recorded\ngame-folders off\nseconds 15\nmbps 10\n$quiet" > leakrun/one.txt
printf "folder $run/recorded\ngame-folders off\nseconds 20\nmbps 20\nfps 30\n$quiet" > leakrun/two.txt
printf "replay off\nfolder $run/recorded\ngame-folders off\n$quiet" > leakrun/off.txt
cp leakrun/one.txt leakrun/recorder/Blip/settings.txt
failed=0

# state <name> <rounds> <warm rounds> <limit in MB> <action>...    A game that starts ends all at once.
state() {
    $L run $p "$@" || { code=$?; failed=1; [ $code -gt 1 ] && exit $code; }
}
# go <action>...   once, without a look at the numbers
go() { $L run $p go 1 0 9999 "$@" > leakrun/go.txt || { code=$?; cat leakrun/go.txt; [ $code -gt 1 ] && exit $code; }; }
# A state as it is, then with nothing to see of the window, and back.
seen() {
    n=$((many * 10 + 5))
    state "$1" $((n + 5)) 10 8 wait,1000
    go minimize wait,500
    state "$1, minimized" $n 5 8 wait,1000
    go restore wait,500
}

app() {
    p=$(APPDATA="$run/app" $L start build/test.exe --app window)
    go wait,5000
    seen gallery
    # The player is as loud as the PC at first.
    go click,300,230 wait,1500 click,995,646 wait,300
    seen "clip paused"
    go key,32
    state "clip playing" $((many * 5 + 8)) 5 12 wait,2000 key,37
    go minimize
    state "clip playing, minimized" $((many * 5 + 5)) 3 12 wait,2000 key,37
    go restore hide
    state "clip playing, hidden" $((many * 5 + 5)) 3 12 wait,2000 key,37
    go show key,32 wait,300
    state "next and previous clip" $((many * 9 + 6)) 4 15 click,1154,64 wait,400 click,1154,64 wait,400 click,1118,64 wait,400 click,1118,64 wait,400
    go click,236,64 wait,500
    state "opening and closing a clip" $((many * 10 + 20)) 15 15 click,300,230 wait,500 click,236,64 wait,400
    go click,300,230 wait,1000 click,1050,512 wait,1500
    seen reframe
    go key,32
    state "reframe playing" $((many * 5 + 5)) 3 12 wait,2000 key,37
    go minimize
    state "reframe playing, minimized" $((many * 5 + 5)) 3 12 wait,2000 key,37
    go restore key,32 wait,300
    state "graphics device lost" $((many * 5 + 5)) 4 30 post,3,0 wait,1500
    go key,27 wait,500 click,236,64 wait,500 click,80,236 wait,500
    seen settings
    state "all pages" $((many * 5 + 5)) 4 8 click,80,148 wait,250 click,80,192 wait,250 click,80,236 wait,250 click,217,107 wait,250 click,279,107 wait,250 click,357,107 wait,250 click,424,107 wait,250 click,80,104 wait,500
    # A video from two clips
    go click,1020,72 click,300,230 click,560,230 click,1098,698 wait,2000
    seen editor
    state "effects" $((many * 10 + 8)) 5 15 click,300,604 wait,300 click,1036,582 wait,500 click,1068,373 wait,300
    go key,32
    state "editor playing" $((many * 8 + 8)) 5 15 wait,2000 click,500,604
    go minimize
    state "editor playing, minimized" $((many * 5 + 5)) 3 15 wait,2000
    go restore key,32 wait,500
    state "opening and closing the editor" $((many * 5 + 8)) 7 15 click,236,64 wait,700 click,1020,72 click,300,230 click,560,230 click,1098,698 wait,1200
    go click,236,64 wait,700
    # A paused video is closed while the window is minimized for a while
    go click,80,104 wait,500 click,300,230 wait,1000
    state "clip sleeping and back" $((many * 4 + 5)) 4 15 minimize wait,7000 restore wait,1500
    go click,236,64 wait,500
    go click,80,148 wait,500
    seen "recording page"
    go post,2,1 wait,1000
    state flyout $((many * 10 + 10)) 5 8 wait,1000
    state "flyout and window" $((many * 4 + 5)) 3 8 post,2,2 wait,900 post,2,1 wait,900
}

recorder() {
    r="$run/recorded"
    (APPDATA="$run/recorder" $L start build/test.exe --background --stats 10) > /dev/null
    export LEAK_PROGRAM="$(pwd -W | sed 's,/,\\,g')\\build\\test.exe"
    p=recorder # the newest, because most settings make it start again
    go wait,15000
    state "replay on" $((many * 15 + 20)) 10 12 wait,1000
    state "saving" $((many * 15 + 5)) 4 12 rec,0,5 wait,2200 "delete,$r/*.mp4"
    state "recording" $((many * 6 + 5)) 4 12 rec,6,0 wait,1500 rec,6,0 wait,3500 "delete,$r/*.mp4"
    printf "pc-volume 50\ncorner 2\n" | cat leakrun/one.txt - > leakrun/loud.txt
    state "other volume" $((many * 6 + 6)) 3 12 "copy,$run/loud.txt,$run/recorder/Blip/settings.txt" rec,1,0 wait,1000 "copy,$run/one.txt,$run/recorder/Blip/settings.txt" rec,1,0 wait,1000
    state "other settings" $((many * 4 + 5)) 4 12 "copy,$run/two.txt,$run/recorder/Blip/settings.txt" rec,1,0 wait,5000 "copy,$run/one.txt,$run/recorder/Blip/settings.txt" rec,1,0 wait,5000
    # A voice chat gets a sound track of its own while it runs. Blip would not see ours next to a real one.
    cp $L leakrun/mumble.exe
    tasklist | grep -qiE "^(discord|vesktop|teamspeak|ts3client|mumble)" && echo "voice chat: not tested, a real one runs" ||
    state "voice chat comes and goes" $((many * 6 + 3)) 3 12 "spawn,\"$run/mumble.exe\" idle 6500" wait,10500
    state "replay on and off" $((many * 4 + 5)) 4 12 "copy,$run/off.txt,$run/recorder/Blip/settings.txt" rec,1,0 wait,5000 "copy,$run/one.txt,$run/recorder/Blip/settings.txt" rec,1,0 wait,5000
    go "copy,$run/off.txt,$run/recorder/Blip/settings.txt" rec,1,0 wait,3000
    state "replay off" $((many * 10 + 10)) 5 4 wait,1000
}

jobs() { $L jobs "$run/clips" "$run/temp" $((many * 5 + 4)) 3 30 || { code=$?; failed=1; [ $code -gt 1 ] && exit $code; }; }

[ $part = jobs ] || [ $part = recorder ] || app
[ $part = jobs ] || [ $part = app ] || recorder
[ $part = app ] || [ $part = recorder ] || jobs
# What a run may leave on the disk: clips in the gallery, nothing half done and nothing in the temporary folder.
left=$(ls -d leakrun/temp/Blip/* leakrun/temp/*.mp4 leakrun/clips/*unfinished* leakrun/recorded/* 2> /dev/null)
[ -n "$left" ] && echo "left on the disk:" && echo "$left"
[ $failed = 0 ] && echo "No leaks." || echo "Something leaks."
exit $failed
