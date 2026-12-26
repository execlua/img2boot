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


def pack(name, **kw):
    subprocess.run([exe, name, "-o", "out put.img"], check=True, **kw)
    data = open("out put.img", "rb").read()
    assert data[510:512] == b"\x55\xaa" and len(data) % (1 << 20) == 0
    return struct.unpack("<13I", data[512:564]), data[1 << 20:]


failed = []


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

check("missing file is an error", subprocess.run([exe, "nope.png"]).returncode == 1)
check("video without ffmpeg is an error", subprocess.run([exe, "v.mkv", "-o", "x.img"], env=no_tools).returncode == 1 and not os.path.exists("x.img"))

p = subprocess.Popen([exe, "v.mkv", "--run"])
time.sleep(20)
running = "qemu-system-x86_64.exe" in subprocess.run(["tasklist"], capture_output=True, text=True).stdout
check("--run starts QEMU and it keeps running", running and p.poll() is None)
subprocess.run(["taskkill", "/F", "/IM", "qemu-system-x86_64.exe"], stdout=subprocess.DEVNULL)
sys.exit(1 if failed else 0)
