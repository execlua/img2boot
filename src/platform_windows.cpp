// Text is UTF-8 everywhere: windows.manifest makes the ANSI functions use it.
#include "platform.h"

#include <filesystem>
#include <fstream>
#include <stdexcept>

#include <windows.h>
#include <mmsystem.h>
#include <wincodec.h>

const char* const kInstallHint = "videos need ffmpeg (winget install Gyan.FFmpeg, then open a new terminal); "
                                 "unusual image formats need ImageMagick";

// Quotes one argument the way Windows programs split their command line.
static std::string quoted(const std::string& a) {
    if (!a.empty() && a.find_first_of(" \t\"") == std::string::npos) return a;
    std::string out = "\"";
    size_t slashes = 0;
    for (char c : a) {
        if (c == '\\') { slashes++; continue; }
        out.append(c == '"' ? slashes * 2 + 1 : slashes, '\\');
        slashes = 0;
        out += c;
    }
    out.append(slashes * 2, '\\');
    return out + '"';
}
// Starts a program; `out` replaces its standard output if given. Null if that failed.
static HANDLE start(const std::vector<std::string>& args, HANDLE out) {
    std::string line;
    for (auto& a : args) line += (line.empty() ? "" : " ") + quoted(a);
    STARTUPINFOA si{};
    si.cb = sizeof si;
    if (out) {
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = out;
        si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    }
    PROCESS_INFORMATION pi{};
    if (!CreateProcessA(nullptr, line.data(), nullptr, nullptr, out != nullptr, 0, nullptr, nullptr, &si, &pi)) return nullptr;
    CloseHandle(pi.hThread);
    return pi.hProcess;
}
static int wait_exit(HANDLE process) {
    if (!process) return 127;
    WaitForSingleObject(process, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(process, &code);
    CloseHandle(process);
    return int(code);
}

struct Pipe::Impl { HANDLE process, from; };

Pipe::Pipe(std::vector<std::string> args) {
    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    HANDLE from, to;
    if (!CreatePipe(&from, &to, &inherit, 1 << 20)) throw std::runtime_error("CreatePipe failed");
    SetHandleInformation(from, HANDLE_FLAG_INHERIT, 0);
    HANDLE process = start(args, to);
    CloseHandle(to);
    impl = new Impl{process, from};
}
size_t Pipe::read(char* to, size_t n) {
    size_t have = 0;
    DWORD got;
    while (have < n && ReadFile(impl->from, to + have, DWORD(n - have), &got, nullptr) && got) have += got;
    return have;
}
int Pipe::finish() {
    if (impl) {
        CloseHandle(impl->from);
        status = wait_exit(impl->process);
        delete impl;
        impl = nullptr;
    }
    return status;
}

int run_program(std::vector<std::string> args) { return wait_exit(start(args, nullptr)); }

template <class T> struct Com {
    T* p = nullptr;
    ~Com() { if (p) p->Release(); }
    T* operator->() { return p; }
};

// Windows gets the colours of YCbCr TIFFs wrong, without an error, unless they are
// JPEG-compressed. Its metadata reader does not reveal them, so look in the file.
static bool misread_tiff(const std::string& file) {
    std::ifstream f(std::filesystem::path(file), std::ios::binary);
    unsigned char b[12] = {};
    f.read((char*)b, 8);
    bool little = b[0] == 'I' && b[1] == 'I' && b[2] == 42, big = b[0] == 'M' && b[1] == 'M' && b[3] == 42;
    if (!f || (!little && !big)) return false;
    auto u16 = [&](int i) { return unsigned(little ? b[i] | b[i + 1] << 8 : b[i] << 8 | b[i + 1]); };
    uint32_t directory = little ? u16(4) | u16(6) << 16 : u16(4) << 16 | u16(6);
    f.seekg(directory);
    f.read((char*)b, 2);
    unsigned compression = 1, colours = 0;
    for (unsigned n = f ? u16(0) : 0; n && f.read((char*)b, 12); n--) {
        if (u16(0) == 259) compression = u16(8);
        if (u16(0) == 262) colours = u16(8);
    }
    return colours == 6 && compression != 7;
}

// Windows Imaging Component: PNG, JPEG, BMP, GIF, TIFF, ICO and installed extras.
bool system_image(const std::string& file, std::vector<char>& rgb, uint32_t& w, uint32_t& h) {
    if (misread_tiff(file)) return false;
    static HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    (void)com;
    Com<IWICImagingFactory> wic;
    Com<IWICBitmapDecoder> decoder;
    Com<IWICBitmapFrameDecode> frame;
    Com<IWICFormatConverter> pixels;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory, (void**)&wic.p)) ||
        FAILED(wic->CreateDecoderFromFilename(std::filesystem::path(file).c_str(), nullptr, GENERIC_READ,
                                              WICDecodeMetadataCacheOnDemand, &decoder.p)) ||
        FAILED(decoder->GetFrame(0, &frame.p)) || FAILED(wic->CreateFormatConverter(&pixels.p)))
        return false;
    // Premultiplied alpha is the same as blending onto black.
    if (FAILED(pixels->Initialize(frame.p, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                  WICBitmapPaletteTypeCustom)))
        return false;

    // Photos may be stored sideways with a note saying which way is up.
    Com<IWICMetadataQueryReader> meta;
    if (FAILED(frame->GetMetadataQueryReader(&meta.p))) meta.p = nullptr;
    auto tag = [&](const wchar_t* key) {
        PROPVARIANT v;
        PropVariantInit(&v);
        unsigned value = 0;
        if (meta.p && SUCCEEDED(meta->GetMetadataByName(key, &v)) && v.vt == VT_UI2) value = v.uiVal;
        PropVariantClear(&v);
        return value;
    };
    unsigned turn = tag(L"/app1/ifd/{ushort=274}");
    if (!turn) turn = tag(L"/ifd/{ushort=274}");
    static const int kTurns[] = {0, 8, 2, 16, 8 | 3, 1, 8 | 1, 3};   // rotate 90° steps | 8 mirror | 16 flip
    int how = turn >= 1 && turn <= 8 ? kTurns[turn - 1] : 0;

    UINT sw, sh;
    if (FAILED(pixels->GetSize(&sw, &sh)) || !sw || !sh || sw > 32767 || sh > 32767) return false;
    std::vector<BYTE> in(size_t(sw) * sh * 4);
    // Row by row, because one call cannot return more than 4 GiB.
    for (UINT y = 0; y < sh; y++) {
        WICRect row{0, INT(y), INT(sw), 1};
        if (FAILED(pixels->CopyPixels(&row, sw * 4, sw * 4, &in[size_t(y) * sw * 4]))) return false;
    }
    bool sideways = how & 1;
    w = sideways ? sh : sw;
    h = sideways ? sw : sh;
    rgb.resize(size_t(w) * h * 3);
    for (UINT y = 0; y < sh; y++)
        for (UINT x = 0; x < sw; x++) {
            UINT px = how & 8 ? sw - 1 - x : x, py = how & 16 ? sh - 1 - y : y, dx = px, dy = py;
            switch (how & 3) {
                case 1: dx = sh - 1 - py; dy = px; break;            // clockwise
                case 2: dx = sw - 1 - px; dy = sh - 1 - py; break;
                case 3: dx = py; dy = sw - 1 - px; break;
            }
            const BYTE* s = &in[(size_t(y) * sw + x) * 4];
            char* d = &rgb[(size_t(dy) * w + dx) * 3];
            d[0] = s[2]; d[1] = s[1]; d[2] = s[0];
        }
    return true;
}
std::vector<std::string> magick_names() { return {"magick"}; }   // "convert" is a disk tool here

std::string qemu_program() {
    char found[MAX_PATH];
    if (SearchPathA(nullptr, "qemu-system-x86_64.exe", nullptr, MAX_PATH, found, nullptr)) return found;
    return "C:\\Program Files\\qemu\\qemu-system-x86_64.exe";
}
std::string qemu_accel() { return "tcg"; }
// QEMU refuses to start with "dsound" on a PC without a sound device.
std::string qemu_audio() { return waveOutGetNumDevs() ? "dsound" : "none"; }
