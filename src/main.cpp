// img2boot: turn any image or video into a bootable BIOS disk image.
#include <Magick++.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include <sys/wait.h>
#include <unistd.h>

#include "../boot/header.h"

namespace fs = std::filesystem;

// The boot sector and kernel are built first and baked into this program.
asm(".section .rodata\n"
    "boot_bin: .incbin \"build/boot.bin\"\n"
    "kernel_bin: .incbin \"build/kernel.bin\"\n"
    "kernel_bin_end: .byte 0\n"
    ".previous\n");
extern "C" const char boot_bin[], kernel_bin[], kernel_bin_end[];

constexpr uint32_t kSector = 512;
constexpr uint32_t kPixelLba = 2048;  // pixels start at 1 MiB
constexpr size_t kMaxSide = 32767;
constexpr size_t kMaxData = size_t(3) << 30;  // must fit in 32-bit memory

static void usage(FILE* f) {
    fputs("usage: img2boot IMAGE_OR_VIDEO [-o OUT.img] [--res WxH] [--run]\n\n"
          "  -o FILE     output file (default: input name with .img)\n"
          "  --res WxH   force a screen resolution instead of asking the monitor\n"
          "              (videos are also shrunk to fit it; without it, to 1920x1080)\n"
          "  --run       boot the result in QEMU (at 1920x1080 unless --res is given)\n", f);
}

// Runs a program without a shell and streams its output.
class Pipe {
public:
    explicit Pipe(std::vector<std::string> args) {
        int fd[2];
        if (pipe(fd)) throw std::runtime_error("pipe failed");
        pid = fork();
        if (pid < 0) throw std::runtime_error("fork failed");
        if (!pid) {
            dup2(fd[1], 1);
            close(fd[0]);
            close(fd[1]);
            std::vector<char*> argv;
            for (auto& a : args) argv.push_back(a.data());
            argv.push_back(nullptr);
            execvp(argv[0], argv.data());
            _exit(127);
        }
        close(fd[1]);
        file = fdopen(fd[0], "rb");
    }
    ~Pipe() { finish(); }
    Pipe(const Pipe&) = delete;
    size_t read(char* to, size_t n) { return fread(to, 1, n, file); }
    int finish() {            // exit status; stops the program if it is still writing
        if (file) {
            fclose(file);
            file = nullptr;
            int st;
            waitpid(pid, &st, 0);
            status = WIFEXITED(st) ? WEXITSTATUS(st) : 1;
        }
        return status;
    }
private:
    pid_t pid;
    FILE* file = nullptr;
    int status = 0;
};

struct VideoInfo { bool video = false; unsigned num = 25, den = 1; };

// Anything ffprobe finds at least two frames in counts as a video, GIFs included.
static VideoInfo probe(const std::string& in) {
    Pipe p({"ffprobe", "-v", "quiet", "-select_streams", "v:0", "-count_packets", "-read_intervals", "%+#2",
            "-show_entries", "stream=avg_frame_rate,nb_read_packets", "-of", "default=nw=1", "file:" + in});
    std::string text(4096, 0);
    text.resize(p.read(text.data(), text.size()));
    VideoInfo v;
    if (p.finish()) return v;
    auto field = [&](const char* key) {
        size_t at = text.find(key);
        return at == std::string::npos ? "" : text.c_str() + at + strlen(key);
    };
    v.video = atoi(field("nb_read_packets=")) >= 2;
    unsigned num, den;
    if (sscanf(field("avg_frame_rate="), "%u/%u", &num, &den) == 2 && num && den) v.num = num, v.den = den;
    if (double(v.num) / v.den > 60) v.num = 60, v.den = 1;
    if (double(v.num) / v.den < 5) v.num = 5, v.den = 1;
    return v;
}

// Length of the JPEG at the start of `d`, or 0 if it is not complete yet.
static size_t jpeg_size(const std::vector<char>& d) {
    auto u = [&](size_t i) { return (unsigned char)d[i]; };
    size_t i = 2;
    for (bool scan = false; !scan;) {
        if (i + 4 > d.size()) return 0;
        if (u(i) != 0xFF) throw std::runtime_error("unexpected data from ffmpeg");
        scan = u(i + 1) == 0xDA;
        i += 2 + (u(i + 2) << 8 | u(i + 3));
    }
    for (; i + 1 < d.size(); i++)
        if (u(i) == 0xFF && u(i + 1) == 0xD9) return i + 2;
    return 0;
}

// Frame size from the JPEG header; also checks it is the kind the kernel decodes.
static void jpeg_dimensions(const std::vector<char>& d, uint32_t& w, uint32_t& h) {
    auto u = [&](size_t i) { return (unsigned char)d[i]; };
    for (size_t i = 2; i + 20 < d.size(); i += 2 + (u(i + 2) << 8 | u(i + 3)))
        if (u(i + 1) == 0xC0 && u(i + 9) == 3 && u(i + 11) == 0x22 && u(i + 14) == 0x11 && u(i + 17) == 0x11) {
            h = u(i + 5) << 8 | u(i + 6);
            w = u(i + 7) << 8 | u(i + 8);
            return;
        }
    throw std::runtime_error("ffmpeg produced an unsupported JPEG type");
}

// Re-encodes a video as JPEG frames, writes them to `f`, and fills in the header.
static size_t write_video(const std::string& in, const VideoInfo& v, std::ofstream& f, ImageHeader& hdr) {
    std::string w = std::to_string(hdr.res_w ? hdr.res_w : 1920), h = std::to_string(hdr.res_h ? hdr.res_h : 1080);
    std::string filter = "scale=iw*sar:ih,scale='min(iw," + w + ")':'min(ih," + h + ")'"
        ":force_original_aspect_ratio=decrease:flags=bicubic:out_color_matrix=bt601:out_range=full,setsar=1";
    Pipe p({"ffmpeg", "-nostdin", "-v", "error", "-stats", "-i", "file:" + in, "-map", "0:v:0",
            "-r", std::to_string(v.num) + "/" + std::to_string(v.den), "-vf", filter,
            "-pix_fmt", "yuvj420p", "-c:v", "mjpeg", "-q:v", "4", "-f", "mjpeg", "pipe:1"});
    std::vector<char> buf, chunk(1 << 20);
    std::vector<uint32_t> index{0};
    size_t written = 0;
    while (size_t n = p.read(chunk.data(), chunk.size())) {
        buf.insert(buf.end(), chunk.begin(), chunk.begin() + n);
        while (size_t len = jpeg_size(buf)) {
            if (index.size() == 1) jpeg_dimensions(buf, hdr.width, hdr.height);
            f.write(buf.data(), len);
            written += len;
            if (written > kMaxData)
                throw std::runtime_error("video is over 3 GiB once packed; trim it or use a lower --res");
            index.push_back(written);
            buf.erase(buf.begin(), buf.begin() + len);
        }
    }
    if (p.finish()) throw std::runtime_error("ffmpeg could not convert the video");
    hdr.frames = index.size() - 1;
    if (!hdr.frames) throw std::runtime_error("no frames in the video");
    hdr.period_ns = uint32_t(1e9 * v.den / v.num);
    static const char zeros[4] = {};
    f.write(zeros, -written & 3);
    hdr.index = written += -written & 3;
    f.write((const char*)index.data(), index.size() * 4);
    return written + index.size() * 4;
}

// Decodes a still image. Transparency becomes black.
static std::vector<char> read_image(const std::string& in, uint32_t& width, uint32_t& height) {
    std::vector<Magick::Image> frames;
    Magick::readImages(&frames, in);
    if (frames.empty()) throw std::runtime_error("no image in " + in);
    Magick::Image img = frames.front();
    img.autoOrient();
    img.colorSpace(Magick::sRGBColorspace);
    img.backgroundColor("black");
    img.alphaChannel(Magick::RemoveAlphaChannel);
    size_t w = img.columns(), h = img.rows();
    if (w > kMaxSide || h > kMaxSide) throw std::runtime_error("image sides can be at most 32767 pixels");

    size_t bytes = w * h * 3;
    if (bytes > kMaxData) throw std::runtime_error("image is too big to fit in 32-bit memory");
    std::vector<char> pixels(bytes);
    img.write(0, 0, w, h, "RGB", Magick::CharPixel, pixels.data());
    width = w;
    height = h;
    return pixels;
}

int main(int argc, char** argv) try {
    std::string in, out;
    unsigned res_w = 0, res_h = 0;
    bool run = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto value = [&] {
            if (++i >= argc) throw std::runtime_error(a + " needs a value");
            return argv[i];
        };
        if (a == "-h" || a == "--help") return usage(stdout), 0;
        else if (a == "-o") out = value();
        else if (a == "--run") run = true;
        else if (a == "--res") {
            char extra;
            if (sscanf(value(), "%ux%u%c", &res_w, &res_h, &extra) != 2 ||
                !res_w || !res_h || res_w > 16384 || res_h > 16384)
                throw std::runtime_error("--res wants something like 1920x1080");
        }
        else if (a.size() > 1 && a[0] == '-') throw std::runtime_error("unknown option " + a);
        else if (in.empty()) in = a;
        else throw std::runtime_error("only one image at a time");
    }
    if (in.empty()) return usage(stderr), 2;
    if (!fs::is_regular_file(in)) throw std::runtime_error("no such file: " + in);
    if (out.empty()) out = fs::path(in).stem().string() + ".img";
    if (fs::exists(out)) {
        if (!fs::is_regular_file(out)) throw std::runtime_error(out + " is not a regular file; write a .img, then use dd");
        if (fs::equivalent(in, out)) throw std::runtime_error("output would overwrite the input");
    }

    ImageHeader hdr{};
    hdr.magic = kMagic;
    hdr.lba = kPixelLba;
    hdr.res_w = res_w;
    hdr.res_h = res_h;

    // Disk layout: boot sector | header | kernel | ... | image or video at 1 MiB
    // Built next to the output and renamed, so a failure never leaves a broken .img.
    std::string part = out + ".part";
    struct Cleanup {
        std::string path;
        ~Cleanup() { std::error_code e; fs::remove(path, e); }
    } cleanup{part};
    std::ofstream f(part, std::ios::binary | std::ios::trunc);
    f.seekp(kPixelLba * kSector);
    size_t bytes;
    if (VideoInfo v = probe(in); v.video) {
        bytes = write_video(in, v, f, hdr);
    } else {
        Magick::InitializeMagick(argv[0]);
        std::vector<char> pixels = read_image(in, hdr.width, hdr.height);
        bytes = pixels.size();
        f.write(pixels.data(), bytes);
    }
    hdr.sectors = (bytes + kSector - 1) / kSector;

    size_t total = (kPixelLba * size_t(kSector) + bytes + 0xFFFFF) & ~size_t(0xFFFFF);
    std::vector<char> head(kPixelLba * kSector);
    memcpy(&head[0], boot_bin, kSector);
    uint32_t disk_sectors = total / kSector - 1;
    memcpy(&head[446 + 12], &disk_sectors, 4);
    memcpy(&head[kSector], &hdr, sizeof hdr);
    memcpy(&head[2 * kSector], kernel_bin, kernel_bin_end - kernel_bin);
    f.seekp(0);
    f.write(head.data(), head.size());
    f.close();
    if (!f) throw std::runtime_error("could not write " + out);
    fs::resize_file(part, total);
    fs::rename(part, out);
    printf("%s: %ux%u, ", out.c_str(), hdr.width, hdr.height);
    if (hdr.frames) printf("%u frames at %.4g fps, ", hdr.frames, 1e9 / hdr.period_ns);
    printf("%zu MiB\n", total >> 20);

    if (run) {
        fflush(stdout);
        std::string drive = "if=virtio,format=raw,snapshot=on,file=";
        for (char c : out) drive += c == ',' ? ",," : std::string(1, c);
        // 30 Hz: at higher rates QEMU's fake 4K monitor leaves its size out of the EDID.
        std::string vga = "VGA,vgamem_mb=64,refresh_rate=30000,xres=" + std::to_string(res_w ? res_w : 1920) +
                          ",yres=" + std::to_string(res_h ? res_h : 1080);
        std::string mem = std::to_string(std::min<size_t>(3072, 256 + (bytes >> 20) * 5 / 4)) + "M";
        const char* kvm = access("/dev/kvm", R_OK | W_OK) == 0 ? "kvm" : "tcg";
        execlp("qemu-system-x86_64", "qemu-system-x86_64", "-accel", kvm, "-m", mem.c_str(),
               "-vga", "none", "-device", vga.c_str(), "-drive", drive.c_str(), (char*)nullptr);
        throw std::runtime_error("could not start qemu-system-x86_64 (pacman -S qemu-desktop)");
    }
    return 0;
} catch (const std::exception& e) {
    fprintf(stderr, "img2boot: %s\n", e.what());
    return 1;
}
