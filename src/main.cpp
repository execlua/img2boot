// img2boot: turn any image or video into a bootable BIOS disk image.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "../boot/header.h"
#include "platform.h"

namespace fs = std::filesystem;

// The boot sector and kernel are built first and baked into this program.
#ifdef _WIN32
#define RODATA ".section .rdata,\"dr\"\n"
#else
#define RODATA ".section .rodata\n"
#endif
asm(RODATA
    ".globl boot_bin\nboot_bin: .incbin \"build/boot.bin\"\n"
    ".globl kernel_bin\nkernel_bin: .incbin \"build/kernel.bin\"\n"
    ".globl kernel_bin_end\nkernel_bin_end: .byte 0\n"
    ".text\n");
extern "C" const char boot_bin[], kernel_bin[], kernel_bin_end[];

constexpr uint32_t kSector = 512;
constexpr uint32_t kPixelLba = 2048;  // pixels start at 1 MiB
constexpr size_t kMaxSide = 32767;
constexpr size_t kMaxData = size_t(3) << 30;  // must fit in 32-bit memory

static void usage(FILE* f) {
    fputs("usage: img2boot IMAGE_OR_VIDEO [options]\n\n"
          "  -o FILE        output file (default: input name with .img)\n"
          "  --run          boot the result in QEMU (at 1920x1080 unless --res is given)\n"
          "  --res WxH      force a screen resolution instead of asking the monitor\n"
          "                 (videos are also shrunk to suit it; without it, 1920x1080)\n\n"
          "  --scale MODE   how to use the screen:\n"
          "                   fit      show everything, with bars where needed (default)\n"
          "                   fill     no bars, cut off what sticks out\n"
          "                   stretch  no bars, show everything, distort the shape\n"
          "                   center   original size, no scaling\n"
          "  --rotate DEG   turn clockwise by 90, 180 or 270 first\n"
          "  --crop auto    cut off black bars that are part of the picture\n"
          "  --crop WxH     keep a WxH area from the middle\n"
          "  --crop WxH+X+Y keep a WxH area starting X from the left, Y from the top\n"
          "  --bars RRGGBB  colour of the bars (default: 000000)\n", f);
}

// Changes made to the picture itself before it is packed: rotate, then crop.
struct Edit {
    unsigned rotate = 0;      // degrees clockwise
    bool auto_crop = false;
    unsigned w = 0, h = 0;    // crop size, 0 = keep everything
    int x = -1, y = -1;       // -1 = centred
};

static std::vector<char> rotate(const std::vector<char>& in, uint32_t& w, uint32_t& h, unsigned degrees) {
    if (!degrees) return in;
    std::vector<char> out(in.size());
    uint32_t nw = degrees == 180 ? w : h;
    for (size_t y = 0; y < h; y++)
        for (size_t x = 0; x < w; x++) {
            size_t dx = degrees == 90 ? h - 1 - y : degrees == 180 ? w - 1 - x : y;
            size_t dy = degrees == 90 ? x : degrees == 180 ? h - 1 - y : w - 1 - x;
            memcpy(&out[(dy * nw + dx) * 3], &in[(y * w + x) * 3], 3);
        }
    h = degrees == 180 ? h : w;
    w = nw;
    return out;
}

static std::vector<char> crop(const std::vector<char>& in, uint32_t& w, uint32_t& h, const Edit& e) {
    if (!e.w) return in;
    size_t x = e.x < 0 ? (w - std::min(w, e.w)) / 2 : e.x, y = e.y < 0 ? (h - std::min(h, e.h)) / 2 : e.y;
    if (x + e.w > w || y + e.h > h)
        throw std::runtime_error("the crop area is bigger than the picture (" + std::to_string(w) + "x" + std::to_string(h) + ")");
    std::vector<char> out(size_t(e.w) * e.h * 3);
    for (size_t row = 0; row < e.h; row++)
        memcpy(&out[row * e.w * 3], &in[((y + row) * w + x) * 3], size_t(e.w) * 3);
    w = e.w;
    h = e.h;
    return out;
}

// Finds black bars from the summed brightness of each pixel over `frames` pictures.
// Averaging whole rows and columns over time ignores the noise compression leaves.
static void find_bars(const std::vector<uint32_t>& sum, uint32_t w, uint32_t h, unsigned frames, Edit& e) {
    // Length of the dark run at the start of a brightness profile.
    auto dark = [](const std::vector<double>& level) {
        size_t n = 0;
        while (n < level.size() && level[0] < 32 && level[n] < level[0] + 8) n++;
        return n;
    };
    auto edges = [&](std::vector<double> level, uint32_t& from, uint32_t& to) {
        from = dark(level);
        std::reverse(level.begin(), level.end());
        to = level.size() - dark(level);
        if (from >= to) from = 0, to = level.size();            // all dark: leave it alone
        from = (from + 1) & ~1u;                                // videos need even positions
        to = to == level.size() ? to : to & ~1u;
        if (from >= to) from = 0, to = level.size();
    };
    uint32_t top, bottom, left, right;
    std::vector<double> rows(h), columns(w);
    for (size_t y = 0; y < h; y++) {
        for (size_t x = 0; x < w; x++) rows[y] += sum[y * w + x];
        rows[y] /= double(w) * frames;
    }
    edges(rows, top, bottom);
    for (size_t y = top; y < bottom; y++)
        for (size_t x = 0; x < w; x++) columns[x] += sum[y * w + x] / (double(bottom - top) * frames);
    edges(columns, left, right);
    e.w = right - left;
    e.h = bottom - top;
    e.x = left;
    e.y = top;
    if (e.w == w && e.h == h) puts("no black bars found");
    else printf("cropped black bars: --crop %ux%u+%d+%d\n", e.w, e.h, e.x, e.y);
}

struct VideoInfo { bool video = false; unsigned num = 25, den = 1, audio_rate = 0; bool mono = false; };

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
    if (!v.video) return v;

    Pipe a({"ffprobe", "-v", "quiet", "-select_streams", "a:0", "-show_entries", "stream=sample_rate,channels",
            "-of", "csv=p=0", "file:" + in});
    std::string hz(64, 0);
    hz.resize(a.read(hz.data(), hz.size()));
    // Sound cards all handle these two; anything else becomes the closest relative.
    int r = 0, channels = 0;
    if (sscanf(hz.c_str(), "%d,%d", &r, &channels) >= 1 && r) v.audio_rate = r % 44100 == 0 ? 44100 : 48000;
    v.mono = channels == 1;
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

// Reads one binary PPM image that a converter program prints.
static bool read_ppm(Pipe& p, std::vector<char>& rgb, uint32_t& w, uint32_t& h) {
    auto number = [&] {
        unsigned v = 0;
        char c;
        while (p.read(&c, 1) == 1 && c >= '0' && c <= '9') v = v * 10 + (c - '0');
        return v;
    };
    char magic[3];
    if (p.read(magic, 3) != 3 || memcmp(magic, "P6\n", 3)) return false;
    w = number();
    h = number();
    if (number() != 255 || !w || !h) return false;
    if (w > kMaxSide || h > kMaxSide || size_t(w) * h * 3 > kMaxData) return true;   // reported by the caller
    rgb.resize(size_t(w) * h * 3);
    return p.read(rgb.data(), rgb.size()) == rgb.size();
}
static bool read_ppm(std::vector<std::string> command, std::vector<char>& rgb, uint32_t& w, uint32_t& h) {
    Pipe p(std::move(command));
    if (!read_ppm(p, rgb, w, h)) return false;
    return rgb.empty() || !p.finish();
}

static void add_brightness(std::vector<uint32_t>& sum, const std::vector<char>& rgb) {
    sum.resize(rgb.size() / 3);
    for (size_t i = 0; i < sum.size(); i++) {
        auto c = [&](int k) { return (unsigned char)rgb[i * 3 + k]; };
        sum[i] += (c(0) * 77 + c(1) * 150 + c(2) * 29) >> 8;
    }
}

// Square pixels, then the rotation. Everything after this sees the final shape.
static std::string upright(const Edit& e) {
    std::string f = "scale=iw*sar:ih,setsar=1";
    if (e.rotate == 90) f += ",transpose=clock";
    if (e.rotate == 180) f += ",hflip,vflip";
    if (e.rotate == 270) f += ",transpose=cclock";
    return f;
}

// Looks at two pictures a second from the first two minutes.
static void find_video_bars(const std::string& in, Edit& e) {
    Pipe p({"ffmpeg", "-nostdin", "-v", "error", "-t", "120", "-i", "file:" + in, "-map", "0:v:0", "-vf",
            upright(e) + ",fps=2", "-c:v", "ppm", "-f", "image2pipe", "pipe:1"});
    std::vector<char> rgb;
    std::vector<uint32_t> sum;
    uint32_t w = 0, h = 0;
    unsigned frames = 0;
    while (read_ppm(p, rgb, w, h) && !rgb.empty()) add_brightness(sum, rgb), frames++;
    if (p.finish() || !frames) throw std::runtime_error("ffmpeg could not read the video");
    find_bars(sum, w, h, frames, e);
}

// Re-encodes a video as JPEG frames, writes them to `f`, and fills in the header.
static size_t write_video(const std::string& in, const VideoInfo& v, Edit e, std::ofstream& f, ImageHeader& hdr) {
    if (e.auto_crop) find_video_bars(in, e);
    std::string filter = upright(e);
    if (e.w) {
        filter += ",crop=" + std::to_string(e.w) + ":" + std::to_string(e.h);
        if (e.x >= 0) filter += ":" + std::to_string(e.x) + ":" + std::to_string(e.y);
    }
    // Drop pixels the screen could not show anyway, but never enlarge here.
    std::string w = std::to_string(hdr.res_w ? hdr.res_w : 1920), h = std::to_string(hdr.res_h ? hdr.res_h : 1080);
    std::string rx = "min(1," + w + "/iw)", ry = "min(1," + h + "/ih)";
    if (hdr.scale == kFit) rx = ry = "min(" + rx + "," + ry + ")";
    if (hdr.scale == kFill) rx = ry = "max(" + rx + "," + ry + ")";
    if (hdr.scale == kCenter) rx = ry = "1";
    filter += ",scale='max(1,round(iw*" + rx + "))':'max(1,round(ih*" + ry + "))'"
              ":flags=bicubic:out_color_matrix=bt601:out_range=full,setsar=1";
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

// Appends the sound as uncompressed 16-bit stereo, exactly as long as the video.
static size_t write_audio(const std::string& in, const VideoInfo& v, std::ofstream& f, ImageHeader& hdr, size_t written) {
    size_t at = (written + 127) & ~size_t(127);
    std::vector<char> chunk(1 << 20);
    f.write(chunk.data(), at - written);
    // A multiple of 32 samples: sound cards want 128-byte steps.
    size_t samples = size_t(double(hdr.frames) * v.den / v.num * v.audio_rate + 16) / 32 * 32;
    size_t left = samples * 4;
    if (at + left > kMaxData) throw std::runtime_error("video is over 3 GiB once packed; trim it or use a lower --res");
    std::string filter = "aresample=async=1:first_pts=0";
    if (v.mono) filter += ",pan=stereo|c0=c0|c1=c0";            // -ac 2 would make it quieter
    Pipe p({"ffmpeg", "-nostdin", "-v", "error", "-i", "file:" + in, "-map", "0:a:0", "-af", filter,
            "-ac", "2", "-ar", std::to_string(v.audio_rate), "-t", std::to_string(double(samples) / v.audio_rate + 1),
            "-f", "s16le", "pipe:1"});
    while (size_t n = left ? p.read(chunk.data(), std::min(left, chunk.size())) : 0) {
        f.write(chunk.data(), n);
        left -= n;
    }
    while (p.read(chunk.data(), chunk.size())) {}
    if (p.finish()) throw std::runtime_error("ffmpeg could not convert the sound");
    std::fill(chunk.begin(), chunk.end(), 0);
    for (size_t n; left; left -= n) f.write(chunk.data(), n = std::min(left, chunk.size()));
    hdr.audio = at;
    hdr.audio_samples = samples;
    hdr.audio_rate = v.audio_rate;
    return at + samples * 4;
}

// Decodes a still image to packed R,G,B. Transparency becomes black.
static std::vector<char> read_image(const std::string& in, uint32_t& w, uint32_t& h) {
    std::vector<char> rgb;
    std::string full = fs::absolute(in).string();       // cannot be mistaken for an option
    bool ok = system_image(full, rgb, w, h);
    auto ffmpeg = [&] {
        ok = ok || read_ppm({"ffmpeg", "-nostdin", "-v", "error", "-i", "file:" + in, "-frames:v", "1", "-vf",
                             "format=gbrap,premultiply=inplace=1,format=rgb24", "-c:v", "ppm", "-f", "image2pipe", "pipe:1"}, rgb, w, h);
    };
    if (prefer_ffmpeg()) ffmpeg();
    for (auto& magick : magick_names())
        ok = ok || read_ppm({magick, full + "[0]", "-auto-orient", "-colorspace", "sRGB", "-background", "black",
                             "-alpha", "remove", "-alpha", "off", "-depth", "8", "ppm:-"}, rgb, w, h);
    ffmpeg();
    if (!ok) throw std::runtime_error("could not read " + in + "\n  " + kInstallHint);
    if (w > kMaxSide || h > kMaxSide) throw std::runtime_error("image sides can be at most 32767 pixels");
    if (size_t(w) * h * 3 > kMaxData) throw std::runtime_error("image is too big to fit in 32-bit memory");
    return rgb;
}

int main(int argc, char** argv) try {
    std::string in, out;
    unsigned res_w = 0, res_h = 0;
    bool run = false;
    ScaleMode scale = kFit;
    unsigned bars = 0;
    Edit edit;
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
        else if (a == "--scale") {
            static const char* const names[] = {"fit", "fill", "stretch", "center"};
            auto it = std::find(std::begin(names), std::end(names), std::string(value()));
            if (it == std::end(names)) throw std::runtime_error("--scale wants fit, fill, stretch or center");
            scale = ScaleMode(it - names);
        }
        else if (a == "--rotate") {
            std::string d = value();
            if (d != "0" && d != "90" && d != "180" && d != "270") throw std::runtime_error("--rotate wants 90, 180 or 270");
            edit.rotate = std::stoi(d);
        }
        else if (a == "--crop") {
            std::string area = value();
            Edit e;
            char extra;
            int n = sscanf(area.c_str(), "%5ux%5u+%5d+%5d%c", &e.w, &e.h, &e.x, &e.y, &extra);
            bool plain = area.find_first_not_of("0123456789x+") == std::string::npos;
            bool centred = n == 2 && area.find('+') == std::string::npos;
            e.auto_crop = area == "auto";
            if (!e.auto_crop && !(plain && e.w && e.h && (centred || n == 4)))
                throw std::runtime_error("--crop wants auto, WxH or WxH+X+Y");
            e.rotate = edit.rotate;
            edit = e;
        }
        else if (a == "--bars") {
            std::string c = value();
            if (!c.empty() && c[0] == '#') c.erase(0, 1);
            if (c.size() != 6 || c.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
                throw std::runtime_error("--bars wants a colour like ff8800");
            bars = std::stoul(c, nullptr, 16);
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
    hdr.scale = scale;
    hdr.bars = bars;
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
        bytes = write_video(in, v, edit, f, hdr);
        if (v.audio_rate) bytes = write_audio(in, v, f, hdr, bytes);
    } else {
        std::vector<char> pixels = rotate(read_image(in, hdr.width, hdr.height), hdr.width, hdr.height, edit.rotate);
        if (edit.auto_crop) {
            std::vector<uint32_t> sum;
            add_brightness(sum, pixels);
            find_bars(sum, hdr.width, hdr.height, 1, edit);
        }
        pixels = crop(pixels, hdr.width, hdr.height, edit);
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
    if (hdr.audio_samples) printf("%.4g kHz sound, ", hdr.audio_rate / 1e3);
    printf("%zu MiB\n", total >> 20);

    if (run) {
        fflush(stdout);
        std::string drive = "if=virtio,format=raw,snapshot=on,file=";
        for (char c : out) drive += c == ',' ? ",," : std::string(1, c);
        // 30 Hz: at higher rates QEMU's fake 4K monitor leaves its size out of the EDID.
        std::string vga = "VGA,vgamem_mb=64,refresh_rate=30000,xres=" + std::to_string(res_w ? res_w : 1920) +
                          ",yres=" + std::to_string(res_h ? res_h : 1080);
        std::string mem = std::to_string(std::min<size_t>(3072, 256 + (bytes >> 20) * 5 / 4)) + "M";
        std::vector<std::string> cmd{qemu_program(), "-accel", qemu_accel(), "-m", mem, "-vga", "none",
                                     "-device", vga, "-drive", drive};
        if (hdr.audio_samples)
            for (std::string a : {std::string("-audiodev"), qemu_audio() + ",id=snd", std::string("-device"),
                                  std::string("intel-hda"), std::string("-device"), std::string("hda-output,audiodev=snd")})
                cmd.push_back(a);
        int status = run_program(cmd);
        if (status == 127) throw std::runtime_error("could not start qemu-system-x86_64; is QEMU installed?");
        return status;
    }
    return 0;
} catch (const std::exception& e) {
    fprintf(stderr, "img2boot: %s\n", e.what());
    return 1;
}
