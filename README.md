# img2boot

Turn any image or video into a bootable disk image. No operating system: the PC boots straight into your picture.

![A video booting and playing in QEMU](docs/video.gif)

- Fits the screen without stretching, or fills, stretches or centers if you prefer
- Rotates, crops, and removes black bars that are part of the video
- Uses the monitor's native resolution when the graphics BIOS offers it, up to 4K
- Plays videos and GIFs in a loop, with uncompressed sound
- 512-byte boot sector in NASM, plus a small freestanding C++ kernel

A 1200x1600 image on a 1280x720 screen:

![A portrait image with black bars left and right](docs/image.jpg)

## Download

Get the zip for Linux, macOS or Windows (64-bit) from the [releases page](https://github.com/execlua/img2boot/releases) and unpack it. There is nothing to install for the app itself, but it uses these:

| | Images | Videos | `--run` |
| --- | --- | --- | --- |
| **Linux** | ImageMagick | ffmpeg | QEMU |
| **macOS 11+** | ImageMagick | ffmpeg | QEMU |
| **Windows 10/11** | built in | ffmpeg | QEMU |

Arch Linux:

```bash
sudo pacman -S --needed imagemagick ffmpeg qemu-desktop
```

macOS, with [Homebrew](https://brew.sh). Works on Apple silicon and Intel:

```bash
brew install imagemagick ffmpeg qemu
```

**If macOS says it can't open img2boot:** the app isn't signed by Apple, so macOS puts downloaded copies in quarantine. Go to the unpacked folder:

```bash
cd ~/Downloads/img2boot-macos-universal
```

Take it out of quarantine:

```bash
xattr -dr com.apple.quarantine .
```

Then it runs normally:

```bash
./img2boot --help
```

You only need to do this once per download. Without the terminal: try to run it once, then go to System Settings > Privacy & Security and click Open Anyway.

Windows, then open a new terminal:

```powershell
winget install Gyan.FFmpeg
winget install SoftwareFreedomConservancy.QEMU
```

## Usage

```bash
./img2boot --menu                       # ask for everything step by step
./img2boot photo.png --run              # make photo.img and boot it in QEMU
./img2boot photo.png -o out.img         # choose the output name
./img2boot video.mp4 --res 1366x768     # pick the screen resolution
./img2boot video.mp4 --scale fill       # no bars, cut off what sticks out
./img2boot video.mp4 --crop auto        # remove black bars from the video itself
```

On Windows, open a terminal in the unpacked folder and use `.\img2boot.exe` instead of `./img2boot`.

| Option | Meaning |
| --- | --- |
| `--menu` | Lists the images and videos in the current folder, then asks for the scaling and other settings |
| `-o FILE` | Output file. Default: the input name with `.img`, in the current folder |
| `--res WxH` | Aim for this screen resolution instead of asking the monitor. Videos are also shrunk to suit it (default: 1920x1080) |
| `--run` | Boot the result in QEMU |
| `--scale fit` | Show the whole picture, with bars where needed (default) |
| `--scale fill` | No bars. Cuts off what sticks out |
| `--scale stretch` | No bars, whole picture, but the shape is distorted |
| `--scale center` | Original size, no scaling |
| `--rotate DEG` | Turn clockwise by 90, 180 or 270. Happens before cropping |
| `--crop auto` | Cut off black bars that are part of the picture |
| `--crop WxH` | Keep an area of this size from the middle |
| `--crop WxH+X+Y` | Keep an area starting X pixels from the left and Y from the top |
| `--bars RRGGBB` | Colour of the bars, for example `ff8800` (default: black) |

Tested with PNG, JPG, BMP, WebP, GIF, AVIF, HEIC, SVG, TIFF, MP4 and MKV. Most other formats ImageMagick or ffmpeg can read should work too.

## Boot it on a real PC

**This erases everything on the USB stick, so make sure you pick the right one.**

### Linux

Find your USB stick:

```bash
lsblk -o NAME,SIZE,MODEL,TRAN
```

Write the image to the whole stick (`sdX`, not `sdX1`):

```bash
sudo dd if=photo.img of=/dev/sdX bs=4M conv=fsync status=progress
```

### macOS

Find your USB stick:

```bash
diskutil list external physical
```

Unmount it, then write the image to it (`diskN` is the stick, `rdiskN` is a faster way to the same one):

```bash
diskutil unmountDisk /dev/diskN
```

```bash
sudo dd if=photo.img of=/dev/rdiskN bs=4m
```

macOS then says it can't read the disk. That's normal: choose Eject.

### Windows

Open the `.img` in [Rufus](https://rufus.ie) and write it in DD mode if it asks. Windows may offer to format the stick afterwards: say no.

### Then

Boot from the stick in legacy BIOS (CSM) mode with Secure Boot off.

Tested on an ASUS X54C: images, video and sound all worked.

## Limits

- Legacy BIOS only. PCs that only have UEFI can't boot it.
- The graphics BIOS decides which resolutions exist. If the automatic choice looks wrong, try `--res`.
- Sound needs an Intel HD Audio (most PCs since about 2005) or AC'97 sound card, through the speakers, headphones or line out. USB, Bluetooth and HDMI sound are not supported, and neither are laptops whose speakers need their own firmware or driver.
- Sound is stored as 16-bit stereo at 44.1 or 48 kHz. Tracks already in that format are played bit for bit; others are converted. It takes about 11 MB per minute.
- The whole image or video is loaded into RAM first, so keep videos short (3 GiB at most once packed).
- Videos need a CPU with SSE2. Frames are skipped if the CPU can't keep up.

## How it works

| Part | Job |
| --- | --- |
| [`boot/boot.asm`](boot/boot.asm) | The 512-byte boot sector. Loads the kernel |
| [`boot/entry.asm`](boot/entry.asm) | Switches to 32-bit mode, and back to real mode for BIOS calls |
| [`boot/kernel.cpp`](boot/kernel.cpp) | Loads the data into RAM, picks a VESA mode, scales and draws the image |
| [`boot/video.cpp`](boot/video.cpp) | Decodes JPEG frames and plays them on time |
| [`boot/audio.cpp`](boot/audio.cpp) | Intel HD Audio and AC'97 sound drivers |
| [`src/main.cpp`](src/main.cpp) | The app itself, for Linux, macOS and Windows. Converts the input and writes the `.img` |

`make` builds the kernel first, then the boot sector, and embeds both in the app. Images are stored as raw pixels at full resolution, and videos as a series of JPEG frames followed by the uncompressed sound. The picture follows the sound card's position, so the two stay in sync.

## Build it yourself

On Arch Linux. The Windows version is cross-compiled from Linux too.

```bash
sudo pacman -S --needed base-devel nasm
make
```

```bash
sudo pacman -S --needed mingw-w64-gcc
make img2boot.exe
```

On macOS:

```bash
brew install nasm x86_64-elf-gcc
make
```

To test everything on Linux or macOS:

```bash
tests/test.sh
```

## License

[MIT](LICENSE)
