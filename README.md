# img2boot

Turn any image or video into a bootable disk image. No operating system: the PC boots straight into your picture.

![A video booting and playing in QEMU](docs/video.gif)

- Scales to fit the screen without stretching, with black bars where needed
- Uses the monitor's native resolution when the graphics BIOS offers it, up to 4K
- Plays videos and GIFs in a loop
- 512-byte boot sector in NASM, plus a small freestanding C++ kernel

A 1200x1600 image on a 1280x720 screen:

![A portrait image with black bars left and right](docs/image.jpg)

## Build

On Arch Linux:

```bash
sudo pacman -S --needed base-devel nasm imagemagick ffmpeg qemu-desktop
make
```

QEMU is only needed for `--run`, and ffmpeg only for videos.

## Usage

```bash
./img2boot photo.png --run              # make photo.img and boot it in QEMU
./img2boot photo.png -o out.img         # choose the output name
./img2boot video.mp4 --res 1366x768     # pick the screen resolution
```

| Option | Meaning |
| --- | --- |
| `-o FILE` | Output file. Default: the input name with `.img`, in the current folder |
| `--res WxH` | Aim for this screen resolution instead of asking the monitor. Videos are also shrunk to fit it (default: 1920x1080) |
| `--run` | Boot the result in QEMU |

Tested with PNG, JPG, BMP, WebP, GIF, AVIF, HEIC, SVG, TIFF, MP4 and MKV. Most other formats ImageMagick or ffmpeg can read should work too.

## Boot it on a real PC

Find your USB stick:

```bash
lsblk -o NAME,SIZE,MODEL,TRAN
```

Write the image to the whole stick (`sdX`, not `sdX1`). **This erases everything on it, so check the name twice.**

```bash
sudo dd if=photo.img of=/dev/sdX bs=4M conv=fsync status=progress
```

Then boot from the stick in legacy BIOS (CSM) mode with Secure Boot off.

## Limits

- Legacy BIOS only. PCs that only have UEFI can't boot it.
- The graphics BIOS decides which resolutions exist. If the automatic choice looks wrong, try `--res`.
- Videos have no sound.
- The whole image or video is loaded into RAM first, so keep videos short (3 GiB at most once packed).
- Videos need a CPU with SSE2. Frames are skipped if the CPU can't keep up.

## How it works

| Part | Job |
| --- | --- |
| [`boot/boot.asm`](boot/boot.asm) | The 512-byte boot sector. Loads the kernel |
| [`boot/entry.asm`](boot/entry.asm) | Switches to 32-bit mode, and back to real mode for BIOS calls |
| [`boot/kernel.cpp`](boot/kernel.cpp) | Loads the data into RAM, picks a VESA mode, scales and draws the image |
| [`boot/video.cpp`](boot/video.cpp) | Decodes JPEG frames and plays them on time |
| [`src/main.cpp`](src/main.cpp) | The Linux app. Converts the input and writes the `.img` |

`make` builds the kernel first, then the boot sector, and embeds both in the app. Images are stored as raw pixels at full resolution, and videos as a series of JPEG frames.

## License

[MIT](LICENSE)
