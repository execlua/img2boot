// Stage 2 kernel: load the full image into RAM, pick the best screen mode,
// then draw it scaled the way the header asks for. Video is in video.cpp.
#include "kernel.h"

struct __attribute__((packed)) Regs {
    u32 edi, esi, ebp, esp, ebx, edx, ecx, eax;
    u16 es, ds;
    u32 eflags;
};
extern "C" void bios_call(int num, Regs* r);

extern "C" void* memcpy(void* d, const void* s, unsigned long n) {
    void* ret = d;
    u32 dwords = n / 4, tail = n % 4;
    asm volatile("rep movsl; mov %3, %%ecx; rep movsb"
                 : "+D"(d), "+S"(s), "+c"(dwords) : "r"(tail) : "memory");
    return ret;
}
extern "C" void* memset(void* d, int v, unsigned long n) {
    void* ret = d;
    asm volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(v) : "memory");
    return ret;
}

static Regs regs() {
    Regs r;
    memset(&r, 0, sizeof r);
    r.eflags = 0x202;
    return r;
}
static bool carry(const Regs& r) { return r.eflags & 1; }

static void print(const char* s) {
    for (; *s; s++) {
        Regs r = regs();
        r.eax = 0x0E00 | (u8)*s;
        r.ebx = 7;
        bios_call(0x10, &r);
    }
}
[[noreturn]] void die(const char* msg) {
    print("\r\nimg2boot: ");
    print(msg);
    for (;;) asm volatile("cli; hlt");
}

// ---- memory ---------------------------------------------------------------

static bool a20_on() {
    volatile u32* lo = (u32*)0x500;
    volatile u32* hi = (u32*)0x100500;
    u32 keep_hi = *hi;
    *lo = 0x11111111;
    *hi = 0x22222222;
    bool on = *lo == 0x11111111;
    if (on) *hi = keep_hi;
    return on;
}
static void enable_a20() {
    if (a20_on()) return;
    Regs r = regs();
    r.eax = 0x2401;
    bios_call(0x15, &r);
    if (a20_on()) return;
    outb(0x92, (inb(0x92) | 2) & ~1);
    for (int i = 0; i < 100000; i++) if (a20_on()) return;
    auto wait = [] { for (int i = 0; i < 100000 && (inb(0x64) & 2); i++) {} };
    wait(); outb(0x64, 0xD1);
    wait(); outb(0x60, 0xDF);
    wait();
    for (int i = 0; i < 100000; i++) if (a20_on()) return;
    die("could not enable the A20 line");
}

static u32 heap, heap_end;

// Use the largest free RAM region below 4 GiB for everything.
static void init_memory() {
    static struct __attribute__((packed)) { u32 lo, hi, len_lo, len_hi, type, ext; } e;
    u32 next = 0;
    for (int i = 0; i < 256; i++) {
        e.ext = 1;
        Regs r = regs();
        r.eax = 0xE820;
        r.ebx = next;
        r.ecx = 24;
        r.edx = 0x534D4150;
        r.edi = (u32)&e;
        bios_call(0x15, &r);
        if (carry(r) || r.eax != 0x534D4150) break;
        if (e.type == 1 && !e.hi) {
            u32 a = e.lo, b = e.lo + e.len_lo;
            if (e.len_hi || b < a) b = 0xFFFFF000;
            a = max(a, 0x100000);
            if (b > a && b - a > heap_end - heap) heap = a, heap_end = b;
        }
        next = r.ebx;
        if (!next) break;
    }
    if (!heap) die("no memory map from BIOS");
    heap = (heap + 4095) & ~4095u;
}
void* alloc(u32 bytes) {
    if (bytes > heap_end - heap || heap_end - heap - bytes < 16)
        die("not enough RAM for this file");
    void* p = (void*)heap;
    heap = (heap + bytes + 15) & ~15u;
    return p;
}

// ---- disk -----------------------------------------------------------------

static void load(u32 drive, u32 lba, u32 sectors, u8* dst) {
    constexpr u32 kChunk = 64;             // 32 KiB per BIOS read
    u8* const bounce = (u8*)0x10000;       // BIOS can only reach low memory
    static struct __attribute__((packed)) { u8 size, zero; u16 count, off, seg; u32 lba, lba_hi; } dap;
    u32 step = sectors / 32 + 1, dot = 0;
    for (u32 done = 0; done < sectors;) {
        u32 n = min(kChunk, sectors - done);
        for (int tries = 0;; tries++) {
            dap = {16, 0, (u16)n, 0, 0x1000, lba + done, 0};
            Regs r = regs();
            r.eax = 0x4200;
            r.edx = drive;
            r.esi = (u32)&dap;
            bios_call(0x13, &r);
            if (!carry(r)) break;
            if (tries == 4) die("disk read error");
            r = regs();
            r.edx = drive;
            bios_call(0x13, &r);
        }
        memcpy(dst + done * 512, bounce, n * 512);
        done += n;
        for (; dot < done / step; dot++) print(".");
    }
}

// ---- video ----------------------------------------------------------------

struct __attribute__((packed)) VbeInfo {
    char sig[4]; u16 version; u32 oem, caps; u16 modes_off, modes_seg; u16 mem64k; u8 rest[492];
};
static_assert(sizeof(VbeInfo) == 512 && sizeof(ModeInfo) == 256);

static VbeInfo vbe;
ModeInfo mi;
static u8 edid[128];

static bool vbe_call(Regs& r) {
    bios_call(0x10, &r);
    return (r.eax & 0xFFFF) == 0x004F;
}
static bool get_mode(u16 mode) {
    memset(&mi, 0, sizeof mi);
    Regs r = regs();
    r.eax = 0x4F01;
    r.ecx = mode;
    r.edi = (u32)&mi;
    // supported + graphics + linear framebuffer, direct colour
    return vbe_call(r) && (mi.attr & 0x91) == 0x91 && mi.model == 6 && mi.bpp >= 15 && mi.fb;
}
static bool native_resolution(u32& w, u32& h) {
    Regs r = regs();
    r.eax = 0x4F15;
    r.ebx = 1;
    r.edi = (u32)edid;
    if (!vbe_call(r)) return false;
    if (edid[0] || edid[1] != 0xFF || edid[6] != 0xFF || edid[7]) return false;
    if (!edid[54] && !edid[55]) return false;
    w = edid[56] | (edid[58] & 0xF0) << 4;
    h = edid[59] | (edid[61] & 0xF0) << 4;
    return w && h;
}
static bool same_shape(u32 w, u32 h, u32 w2, u32 h2) {
    u32 a = w * h2, b = w2 * h;
    return (a > b ? a - b : b - a) < b / 50;
}

// Leaves the chosen mode in `mi` and switches to it.
static void set_best_mode(u32 want_w, u32 want_h) {
    memcpy(vbe.sig, "VBE2", 4);
    Regs r = regs();
    r.eax = 0x4F00;
    r.edi = (u32)&vbe;
    if (!vbe_call(r) || vbe.version < 0x200) die("no VESA 2.0+ graphics in this BIOS");

    if (!want_w && !native_resolution(want_w, want_h)) want_w = 1920, want_h = 1080;

    static u16 modes[512];
    u32 count = 0;
    const u16* list = (u16*)(vbe.modes_seg * 16 + vbe.modes_off);
    while (count < 512 && list[count] != 0xFFFF) modes[count] = list[count], count++;

    // Priority: fits the monitor, then same shape as it, then most pixels, then depth.
    u32 best_class = 0, best_area = 0, best_bpp = 0, best = 0xFFFF;
    for (u32 i = 0; i < count; i++) {
        if (!get_mode(modes[i])) continue;
        u32 area = mi.w * mi.h;
        bool fits = mi.w <= want_w && mi.h <= want_h;
        bool shape = same_shape(mi.w, mi.h, want_w, want_h) && area >= want_w * want_h / 4;
        u32 cls = 1 + fits * 2 + shape;
        // Nothing fits: take the smallest mode instead of the biggest.
        u32 key = fits ? area : 0xFFFFFFFF - area;
        if (cls > best_class || (cls == best_class && (key > best_area ||
            (key == best_area && mi.bpp > best_bpp))))
            best_class = cls, best_area = key, best_bpp = mi.bpp, best = modes[i];
    }
    if (best == 0xFFFF || !get_mode(best)) die("no usable graphics mode");
    r = regs();
    r.eax = 0x4F02;
    r.ebx = best | 0x4000;
    if (!vbe_call(r)) die("could not set graphics mode");
    if (vbe.version >= 0x300 && mi.lin_pitch) {
        mi.pitch = mi.lin_pitch;
        if (mi.lrs) mi.rs = mi.lrs, mi.rp = mi.lrp, mi.gs = mi.lgs, mi.gp = mi.lgp, mi.bs = mi.lbs, mi.bp = mi.lbp;
    }
}

// ---- scaling --------------------------------------------------------------

// For each output pixel, the input pixels it covers and their weights (sum = kOne).
// Triangle filter: exact copy at 1:1, bilinear when enlarging, and area-averaged
// when shrinking so no detail is skipped.
Span* make_spans(u32 src, u32 dst, u32& most) {
    Span* spans = (Span*)alloc(dst * sizeof(Span));
    int step = 2 * dst, support = 2 * max(src, dst);
    most = 0;
    for (u32 x = 0; x < dst; x++) {
        int centre = (int)((2 * x + 1) * src) - (int)dst;
        int first = centre - support < 0 ? 0 : (centre - support) / step + 1;
        int last = min((centre + support - 1) / step, src - 1);
        auto tri = [&](int i) -> u32 {
            int d = centre - i * step;
            if (d < 0) d = -d;
            return d < support ? support - d : 0;
        };
        while (first < last && !tri(first)) first++;
        while (last > first && !tri(last)) last--;
        u32 n = last - first + 1, sum = 0, run = 0, prev = 0;
        for (u32 i = 0; i < n; i++) sum += tri(first + i);
        u16* w = (u16*)alloc(n * 2);
        for (u32 i = 0; i < n; i++) {
            run += tri(first + i);
            u32 now = muldiv(run, kOne, sum);
            w[i] = now - prev;
            prev = now;
        }
        spans[x] = {(u32)first, n, w};
        most = max(most, n);
    }
    return spans;
}

View place(u32 iw, u32 ih, ScaleMode mode) {
    u32 sw = mi.w, sh = mi.h;
    Rect src{0, 0, iw, ih}, dst{0, 0, sw, sh};
    bool wide = iw * sh >= ih * sw;                                 // wider than the screen?
    if (mode == kFit) {
        if (wide) dst.h = max((ih * sw + iw / 2) / iw, 1);          // bars top/bottom
        else      dst.w = max((iw * sh + ih / 2) / ih, 1);          // bars left/right
    } else if (mode == kFill) {
        if (wide) src.w = max((ih * sw + sh / 2) / sh, 1);          // cut left/right
        else      src.h = max((iw * sh + sw / 2) / sw, 1);          // cut top/bottom
    } else if (mode == kCenter) {
        src.w = dst.w = min(iw, sw);
        src.h = dst.h = min(ih, sh);
    }
    src.x = (iw - src.w) / 2;
    src.y = (ih - src.h) / 2;
    dst.x = (sw - dst.w) / 2;
    dst.y = (sh - dst.h) / 2;
    return {src, dst};
}
void draw_bars(const Rect& r, u32 rgb) {
    u32 bytes = (mi.bpp + 7) / 8, px = pixel(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255);
    for (u32 y = 0; y < mi.h; y++) {
        u8* row = (u8*)mi.fb + y * mi.pitch;
        bool beside = y >= r.y && y < r.y + r.h;
        for (u32 x = 0; x < mi.w; x++) {
            if (beside && x == r.x) x += r.w;
            if (x < mi.w) put(row + x * bytes, px, bytes);
        }
    }
}

static void draw(const ImageHeader& hdr, const u8* img) {
    const auto [src, dst] = place(hdr.width, hdr.height, hdr.scale);
    u32 dw = dst.w, dh = dst.h, stride = hdr.width * 3;
    img += src.y * stride + src.x * 3;

    u32 bytes = (mi.bpp + 7) / 8, most_x, most_y;
    Span* sx = make_spans(src.w, dw, most_x);
    Span* sy = make_spans(src.h, dh, most_y);
    // Ring of horizontally scaled rows, enough for one output row.
    u32 row_len = dw * 3;
    u16* ring = (u16*)alloc(most_y * row_len * 2);
    u32* tag = (u32*)alloc(most_y * 4);
    memset(tag, 0xFF, most_y * 4);
    u32* acc = (u32*)alloc(row_len * 4);
    u8* line = (u8*)alloc(dw * bytes);

    u8* fb = (u8*)mi.fb;
    draw_bars(dst, hdr.bars);

    for (u32 y = 0; y < dh; y++) {
        const Span& v = sy[y];
        for (u32 i = 0; i < row_len; i++) acc[i] = 1 << 21;
        for (u32 k = 0; k < v.count; k++) {
            u32 src_y = v.start + k, slot = src_y % most_y;
            u16* row = ring + slot * row_len;
            if (tag[slot] != src_y) {
                tag[slot] = src_y;
                const u8* in = img + src_y * stride;
                for (u32 x = 0; x < dw; x++) {
                    const Span& h = sx[x];
                    const u8* p = in + h.start * 3;
                    u32 r = 32, g = 32, b = 32;
                    for (u32 i = 0; i < h.count; i++, p += 3) {
                        u32 w = h.weight[i];
                        r += w * p[0]; g += w * p[1]; b += w * p[2];
                    }
                    row[x * 3] = r >> 6; row[x * 3 + 1] = g >> 6; row[x * 3 + 2] = b >> 6;
                }
            }
            u32 w = v.weight[k];
            for (u32 i = 0; i < row_len; i++) acc[i] += w * row[i];
        }
        u8* out = line;
        for (u32 x = 0; x < dw; x++)
            out = put(out, pixel(acc[x * 3] >> 22, acc[x * 3 + 1] >> 22, acc[x * 3 + 2] >> 22), bytes);
        memcpy(fb + (dst.y + y) * mi.pitch + dst.x * bytes, line, dw * bytes);
    }
}

extern "C" void kmain(u32 drive) {
    const ImageHeader hdr = *(const ImageHeader*)0x7E00;
    if (hdr.magic != kMagic) die("bad image header");
    if (hdr.frames) check_video_cpu();
    print(hdr.frames ? "Loading video" : "Loading image");
    enable_a20();
    init_memory();
    u8* img = (u8*)alloc(hdr.sectors * 512);
    load(drive, hdr.lba, hdr.sectors, img);
    set_best_mode(hdr.res_w, hdr.res_h);
    if (hdr.frames) play(hdr, img);
    draw(hdr, img);
}
