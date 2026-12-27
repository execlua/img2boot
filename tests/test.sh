#!/bin/bash
# Tests img2boot on Linux or macOS: converts real files, boots them in QEMU, looks
# at the screen and listens to the sound. Says what is not installed and skips that.
#   ./test.sh [path/to/img2boot]
# Works with the old bash 3.2 that macOS has. Never touches a real disk.

here=$(cd "$(dirname "$0")" && pwd)
app=$1
for p in "$here/../img2boot" "$here/img2boot" ./img2boot; do
    [ -z "$app" ] && [ -f "$p" ] && app=$p
done
if [ ! -x "$app" ]; then
    echo "img2boot not found. Usage: $0 path/to/img2boot"
    exit 2
fi
app=$(cd "$(dirname "$app")" && pwd)/$(basename "$app")

tmp=$(mktemp -d) || exit 2
tmp=$(cd "$tmp" && pwd -P)
trap 'rm -rf "$tmp"' EXIT
cd "$tmp" || exit 2

passed=0 failed=0 skipped=0
ok()   { echo "ok      $1"; passed=$((passed + 1)); }
bad()  { echo "FAILED  $1"; failed=$((failed + 1)); [ -s log ] && tail -n 5 log | sed 's/^/          /'; }
skip() { echo "skipped $1 ($2 not installed)"; skipped=$((skipped + 1)); }
check() { name=$1; shift; if "$@"; then ok "$name"; else bad "$name"; fi; }
have() { command -v "$1" > /dev/null 2>&1; }

# ---- what is installed ----

mac=false
[ "$(uname)" = Darwin ] && mac=true
if $mac; then echo "macOS $(sw_vers -productVersion), $(uname -m)"; else echo "$(uname -sr), $(uname -m)"; fi
echo "testing $app"
echo
need() {   # program, name, what it is for, Homebrew package, Arch package
    if have "$1"; then echo "$2: installed"; return 0; fi
    if $mac; then how="brew install $4"; else how="sudo pacman -S $5"; fi
    echo "$2: NOT INSTALLED, needed for $3 ($how)"
    return 1
}
magick=false ffmpeg=false qemu=false
if have convert && ! have magick; then echo "ImageMagick: installed (old version)"; magick=true
else need magick ImageMagick images imagemagick imagemagick && magick=true; fi
need ffmpeg ffmpeg videos ffmpeg ffmpeg && need ffprobe ffprobe videos ffmpeg ffmpeg && ffmpeg=true
need qemu-system-x86_64 QEMU "--run and the boot tests" qemu qemu-desktop && qemu=true
$mac && ! have brew && echo "Homebrew: NOT INSTALLED, get it from https://brew.sh to install the others"
echo

# ---- helpers ----

pack() { "$app" "$@" > log 2>&1 < /dev/null; }                          # run img2boot quietly
refuses() { ! "$app" "$@" > log 2>&1 < /dev/null && grep -q '^img2boot: ' log; }
field() { od -An -tu4 -j $((512 + $2 * 4)) -N 4 "$1" | tr -d ' '; }     # header number $2 of image $1
size_is() { [ "$(field "$1" 1)x$(field "$1" 2)" = "$3x$4" ] && [ "$(field "$1" 7)" = "$2" ]; }  # img frames w h
bootable() { [ "$(od -An -tx1 -j 510 -N 2 "$1" | tr -d ' ')" = 55aa ] && [ $(($(wc -c < "$1") % 1048576)) = 0 ]; }
pixels_are() { tail -c +1048577 "$1" | head -c "$(wc -c < "$2" | tr -d ' ')" | cmp -s - "$2"; }
solid() { awk -v n="$1" -v c="$2" 'BEGIN { for (i = 0; i < n; i++) printf "%s", c }'; }

# Boots $1 without a window until the last pixel on screen is about "$2" (R G B).
boot_shows() {
    image=$1 want=$2
    shift 2
    rm -f screen.ppm seen
    (
        for i in $(seq 45); do
            sleep 1
            echo "screendump $tmp/screen.ppm"
            sleep 1
            got=$(tail -c 3 screen.ppm 2> /dev/null | od -An -tu1)
            if echo "$got $want" | awk '{ for (i = 1; i < 4; i++) { d = $i - $(i + 3); if (d < -12 || d > 12) exit 1 } exit NF != 6 }'; then
                touch seen
                sleep 3                                                  # let some sound play
                break
            fi
        done
        echo quit
    ) | qemu-system-x86_64 -accel "$accel" -display none -m 512 -vga none -monitor stdio \
        -device VGA,vgamem_mb=64,refresh_rate=30000,xres=1280,yres=720 \
        -drive "if=virtio,format=raw,snapshot=on,file=$tmp/$image" "$@" > log 2>&1
    [ -f seen ] && head -c 15 screen.ppm | grep -q '1280 720'
}
accel=tcg
[ -w /dev/kvm ] && accel=kvm

# ---- options and errors, which need nothing installed ----

check "--help works" eval '"$app" --help > log 2>&1 && grep -q "usage: img2boot" log'
check "missing file is an error" refuses nope.png
: > empty.png
check "empty file is an error" refuses empty.png
check "unknown option is an error" refuses empty.png --nope
for area in 20x20x5 20x20xxx 20x20+1 0x5; do check "--crop $area is an error" refuses empty.png --crop $area; done
check "--res 10 is an error" refuses empty.png --res 10
check "--rotate 45 is an error" refuses empty.png --rotate 45
check "--bars red is an error" refuses empty.png --bars red
check "failed runs leave nothing behind" eval '! ls *.img *.part > /dev/null 2>&1'

# ---- images ----

# 3x2 pixels: red green blue / white black grey
printf '\377\0\0\0\377\0\0\0\377\377\377\377\0\0\0\200\200\200' > raw
{ printf 'P6\n3 2\n255\n'; cat raw; } > tiny.ppm
{ printf 'P6\n64 64\n255\n'; solid 4096 'xyz' | LC_ALL=C tr xyz '\377\200\000'; } > orange.ppm   # LC_ALL=C: Apple's tr wants valid text otherwise
if $magick; then
    im=magick; have magick || im=convert
    $im tiny.ppm tiny.png
    pack tiny.png -o a.img
    check "PNG: exact pixels" eval 'size_is a.img 0 3 2 && bootable a.img && pixels_are a.img raw'
    for name in 'photo (1) [2].png' 'žluťoučký kůň.png' 'what? 100%.png' 'part 1: end.png'; do
        cp tiny.png "$name"
        pack "$name" -o a.img
        check "file name: $name" pixels_are a.img raw
    done
    $im tiny.ppm -set comment 'made by hand' note.png
    pack note.png -o a.img
    check "picture with a comment inside" pixels_are a.img raw
    for type in jpg bmp gif tiff webp; do
        if $im orange.ppm p.$type 2> /dev/null; then
            pack p.$type -o a.img
            check "$type image" size_is a.img 0 64 64
        fi
    done
    printf '\200\200\200\0\0\0\377\377\377\0\0\377\0\377\0\377\0\0' > turned
    pack tiny.png --rotate 180 -o a.img
    check "--rotate 180" pixels_are a.img turned
    printf '\0\377\0\0\0\377' > cropped
    pack tiny.png --crop 2x1+1+0 --scale stretch --bars ff8800 -o a.img
    check "--crop, --scale and --bars" eval 'size_is a.img 0 2 1 && pixels_are a.img cropped && [ "$(field a.img 13)" = 2 ] && [ "$(field a.img 14)" = 16746496 ]'
    orange() { solid $1 'xyz' | LC_ALL=C tr xyz '\377\200\000'; }
    { printf 'P6\n40 40\n255\n'; orange 1200; solid 400 'xxy' | LC_ALL=C tr xy '\000\377'; } > blue.ppm
    pack blue.ppm --crop auto -o a.img
    check "--crop auto keeps blue edges" size_is a.img 0 40 40
    { printf 'P6\n40 40\n255\n'; solid 400 'xxx' | LC_ALL=C tr x '\000'; orange 1200; } > black.ppm
    pack black.ppm --crop auto -o a.img
    check "--crop auto cuts black edges" size_is a.img 0 40 30
    pack tiny.png
    check "default output name" bootable tiny.img
    check "missing output folder is an error" refuses tiny.png -o nope/x.img
    mkdir menu && cp tiny.png menu/
    (cd menu && printf '1\noops\n2\n1\nfrom menu\n4\n90\n\n' | "$app" --menu) > log 2>&1
    check "--menu" size_is "menu/from menu.img" 0 2 3
else
    skip "image tests" ImageMagick
fi

# ---- videos ----

if $ffmpeg; then
    ffmpeg -v error -y -f lavfi -i testsrc2=s=320x240:r=30:d=2 -f lavfi -i 'aevalsrc=random(0)-0.5|random(1)-0.5:s=48000:d=2' \
        -c:v mpeg4 -q:v 2 -c:a flac -sample_fmt s16 v.mkv < /dev/null
    ffmpeg -v error -y -i v.mkv -f s16le sound < /dev/null
    pack v.mkv -o v.img
    check "video" eval 'size_is v.img 60 320 240 && bootable v.img'
    at=$(field v.img 10)
    tail -c +$((1048577 + ${at:-0})) v.img | head -c 384000 | cmp -s - sound
    check "sound is bit for bit the same" [ $? = 0 ]
    pack v.mkv --crop 101x51+1+1 -o a.img
    check "odd crop size on a video" size_is a.img 60 101 51
    pack v.mkv --rotate 90 -o a.img
    check "rotated video" size_is a.img 60 240 320
    ffmpeg -v error -y -i v.mkv -vf pad=320:300:0:30 -c:v mpeg4 -q:v 2 -an bars.mkv < /dev/null
    pack bars.mkv --crop auto -o a.img
    check "--crop auto, and a video without sound" eval 'size_is a.img 60 320 240 && [ "$(field a.img 11)" = 0 ]'
    ffmpeg -v error -y -i v.mkv -t 1 -r 10 v.gif < /dev/null
    pack v.gif -o a.img
    check "animated GIF" size_is a.img 10 320 240
else
    skip "video tests" ffmpeg
fi

# ---- booting ----

if ! $qemu; then
    skip "boot tests" QEMU
else
    if $magick; then
        pack orange.ppm --scale stretch -o orange.img
        check "image boots and fills the screen" boot_shows orange.img "255 128 0"
        pack orange.ppm --bars 0000ff -o fit.img
        check "bars have the right colour" boot_shows fit.img "0 0 255"
    fi
    if $ffmpeg; then
        ffmpeg -v error -y -f lavfi -i color=0x20c040:s=320x180:r=30:d=2 -f lavfi -i sine=f=440:r=48000:d=2 \
            -c:v mpeg4 -q:v 2 -c:a flac green.mkv < /dev/null
        pack green.mkv --scale stretch -o green.img
        check "video boots and plays" boot_shows green.img "32 192 64" \
            -audiodev "wav,id=snd,path=$tmp/out.wav" -device intel-hda -device hda-output,audiodev=snd
        loud=$(LC_ALL=C tr -d '\000' < out.wav 2>> log | wc -c | tr -d ' ')
        echo "recorded $(wc -c < out.wav 2> /dev/null) bytes, $loud of them not silent" >> log
        check "the booted PC plays sound" [ "${loud:-0}" -gt 100000 ]
    fi
    if $magick && { $mac || [ -n "$DISPLAY$WAYLAND_DISPLAY" ]; } && [ -z "$NO_WINDOW" ]; then
        echo "        (a QEMU window opens for a few seconds now)"
        "$app" tiny.png --run -o 'part 1: run.img' > log 2>&1 < /dev/null &
        pid=$!
        sleep 8
        child=$(pgrep -P $pid -f qemu-system)
        check "--run opens QEMU" [ -n "$child" ]
        [ -n "$child" ] && kill $child
        wait $pid 2> /dev/null
    else
        echo "skipped --run (no screen to open a window on)"
        skipped=$((skipped + 1))
    fi
fi

echo
echo "$passed passed, $failed failed, $skipped skipped"
[ $failed = 0 ]
