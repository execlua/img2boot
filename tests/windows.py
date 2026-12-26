"""Runs img2boot.exe on real files and checks what it packed. Needs ffmpeg and QEMU."""
import os
import struct
import subprocess
import sys
import tempfile
import time

exe = os.path.abspath(sys.argv[1])
os.chdir(tempfile.mkdtemp())


def ffmpeg(*args):
    return subprocess.run(["ffmpeg", "-v", "error", "-y", *args], check=True, stdout=subprocess.PIPE).stdout


def pack(name, *options, **kw):
    subprocess.run([exe, name, "-o", "out put.img", *options], check=True, **kw)
    data = open("out put.img", "rb").read()
    assert data[510:512] == b"\x55\xaa" and len(data) % (1 << 20) == 0
    return struct.unpack("<13I", data[512:564]), data[1 << 20:]


failed = []


def header_end():
    """The scale mode and bar colour, the last two header fields."""
    return open("out put.img", "rb").read()[512 + 52:512 + 60]


def check(label, ok):
    print(("ok    " if ok else "FAIL  ") + label, flush=True)
    if not ok:
        failed.append(label)


picture = ["-f", "lavfi", "-i", "testsrc2=s=600x800", "-frames:v", "1"]
name = "žluťoučký kůň (1).png"
ffmpeg(*picture, "-pix_fmt", "rgb24", name)
want = ffmpeg("-i", name, "-f", "rawvideo", "-pix_fmt", "rgb24", "-")
no_tools = dict(os.environ, PATH=os.environ["SystemRoot"] + "\\System32")
hdr, data = pack(name, env=no_tools)
check("PNG with spaces and accents, without ffmpeg", hdr[1:3] == (600, 800) and data[:len(want)] == want)
for ext in ("jpg", "bmp", "gif", "tiff", "webp"):
    ffmpeg(*picture, "p." + ext)
    hdr, data = pack("p." + ext)
    worst = sum(abs(a - b) for a, b in zip(data[:len(want)], want)) / len(want)
    check(f"{ext}: mean difference {worst:.1f}", hdr[1:3] == (600, 800) and hdr[7] == 0 and worst < 25)

ffmpeg(*picture, "-pix_fmt", "rgb24", "rgb.tiff")
hdr, data = pack("rgb.tiff", env=no_tools)
check("RGB tiff, without ffmpeg", data[:len(want)] == want)

ffmpeg("-f", "lavfi", "-i", "testsrc2=s=640x360:r=30:d=4", "-f", "lavfi", "-i", "aevalsrc=random(0)-0.5|random(1)-0.5:s=48000:d=4",
       "-c:v", "libx264", "-pix_fmt", "yuv420p", "-c:a", "flac", "-sample_fmt", "s16", "v.mkv")
sound = ffmpeg("-i", "v.mkv", "-f", "s16le", "-")
hdr, data = pack("v.mkv")
frames, _, index, at, samples, rate = hdr[7:13]
offsets = struct.unpack(f"<{frames + 1}I", data[index:index + 4 * frames + 4])
check("video frames", frames == 120 and all(data[a:a + 2] == b"\xff\xd8" and data[b - 2:b] == b"\xff\xd9" for a, b in zip(offsets, offsets[1:])))
check("lossless sound", rate == 48000 and samples == 192000 and data[at:at + samples * 4] == sound)

hdr, data = pack(name, "--rotate", "180", "--crop", "100x50+20+30", "--scale", "stretch", "--bars", "ff8800", env=no_tools)
rows = [want[(799 - y) * 1800:(800 - y) * 1800] for y in range(30, 80)]
turned = b"".join(bytes(c for x in range(20, 120) for c in row[(599 - x) * 3:(600 - x) * 3]) for row in rows)
check("rotate, crop, scale and bars options", hdr[1:3] == (100, 50) and data[:15000] == turned and struct.unpack("<2I", header_end()) == (2, 0xFF8800))
ffmpeg("-i", "v.mkv", "-vf", "pad=640:480:0:60", "-c:a", "copy", "bars.mkv")
hdr, data = pack("bars.mkv", "--crop", "auto")
check("automatic crop of a video", hdr[1:3] == (640, 360))

os.mkdir("menu")
os.replace(name, "menu/" + name)
menu = subprocess.run([exe, "--menu"], input="1\noops\n2\n1\nfrom menu\n4\n90\n\n".encode(), stdout=subprocess.PIPE, cwd="menu", env=no_tools)
made = open("menu/from menu.img", "rb").read()
check("menu", menu.returncode == 0 and name in menu.stdout.decode() and b"Finished: " in menu.stdout
      and struct.unpack("<2I", made[516:524]) == (800, 600) and struct.unpack("<I", made[564:568]) == (1,))

check("missing file is an error", subprocess.run([exe, "nope.png"]).returncode == 1)
check("video without ffmpeg is an error", subprocess.run([exe, "v.mkv", "-o", "x.img"], env=no_tools).returncode == 1 and not os.path.exists("x.img"))

p = subprocess.Popen([exe, "v.mkv", "--run"])
time.sleep(20)
running = "qemu-system-x86_64.exe" in subprocess.run(["tasklist"], capture_output=True, text=True).stdout
check("--run starts QEMU and it keeps running", running and p.poll() is None)
subprocess.run(["taskkill", "/F", "/IM", "qemu-system-x86_64.exe"], stdout=subprocess.DEVNULL)
sys.exit(1 if failed else 0)
