// Video player: decodes baseline 4:2:0 JPEG frames from RAM, scales them
// and shows them on time, looping forever. Late frames are skipped.
#include "kernel.h"
#define _MM_MALLOC_H_INCLUDED 1    // would drag in the hosted <stdlib.h>
#include <emmintrin.h>

static void cpuid(u32 leaf, u32& a, u32& d) {
    u32 b, c;
    asm volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "0"(leaf), "2"(0));
}

void check_video_cpu() {
    u32 a, d;
    cpuid(1, a, d);
    if (!(d & 1 << 26)) die("video needs a CPU with SSE2");
    u32 cr;
    asm volatile("mov %%cr0,%0" : "=r"(cr));
    asm volatile("mov %0,%%cr0" : : "r"((cr & ~4u) | 2));       // no FPU emulation
    asm volatile("mov %%cr4,%0" : "=r"(cr));
    asm volatile("mov %0,%%cr4" : : "r"(cr | 0x600));           // allow SSE
}

// Identity-map memory with the framebuffer write-combined. Otherwise each pixel
// write goes to the graphics card alone, which is far too slow for video.
static void speed_up_framebuffer() {
    u32 a, d;
    cpuid(1, a, d);
    if (!(d & 1 << 3) || !(d & 1 << 16)) return;                // needs PSE and PAT
    u32* dir = (u32*)((((u32)alloc(8192)) + 4095) & ~4095u);
    u32 first = mi.fb >> 22, last = (mi.fb + mi.pitch * mi.h - 1) >> 22;
    for (u32 i = 0; i < 1024; i++)
        dir[i] = i << 22 | 0x83 | (i >= first && i <= last ? 8 : 0);
    asm volatile("wbinvd");
    asm volatile("wrmsr" : : "c"(0x277), "a"(0x00070106), "d"(0x00070406));  // PAT slot 1 = WC
    u32 cr;
    asm volatile("mov %%cr4,%0" : "=r"(cr));
    asm volatile("mov %0,%%cr4" : : "r"(cr | 0x10));
    asm volatile("mov %0,%%cr3" : : "r"(dir));
    asm volatile("mov %%cr0,%0" : "=r"(cr));
    asm volatile("mov %0,%%cr0; jmp 1f; 1:" : : "r"(cr | 0x80000000u));
    asm volatile("wbinvd");
}

// CPU timestamp ticks per millisecond, measured against the PC's timer chip.
u32 ticks_per_ms() {
    static u32 known;
    if (known) return known;
    constexpr u32 count = 59659;                                // 50 ms at 1.193182 MHz
    u8 port = inb(0x61) & ~3;
    outb(0x61, port);
    outb(0x43, 0xB0);
    outb(0x42, count & 0xFF);
    outb(0x42, count >> 8);
    outb(0x61, port | 1);
    u64 start = rdtsc();
    while (!(inb(0x61) & 0x20)) {}
    u32 ticks = rdtsc() - start;
    outb(0x61, port);
    return known = max(ticks / 50, 1);
}

// ---- JPEG -----------------------------------------------------------------

struct Huffman {
    u16 fast[512];            // length << 8 | symbol, for codes up to 9 bits
    u32 limit[18];            // first code (left-aligned to 16 bits) past each length
    int offset[17];
    u8 symbol[256];
};
struct Plane { u8* px; u32 stride, w, h; };

static Huffman* huff;         // DC0, DC1, AC0, AC1
static u16 quant[4][64];
static Plane plane[3];
static Plane shown[3];        // the part of each plane that is on screen
static const u8 kZigzag[64] = {
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

static void build(Huffman& h, const u8* counts, const u8* symbols, u32 total) {
    memset(h.fast, 0, sizeof h.fast);
    memcpy(h.symbol, symbols, total);
    u32 code = 0, k = 0;
    for (u32 len = 1; len <= 16; len++) {
        h.offset[len] = (int)k - (int)code;
        for (u32 i = 0; i < counts[len - 1] && k < total; i++, code++, k++)
            if (len <= 9)
                for (u32 j = 0; j < 1u << (9 - len); j++)
                    h.fast[((code << (9 - len)) + j) & 511] = len << 8 | symbols[k];
        h.limit[len] = code << (16 - len);
        code <<= 1;
    }
    h.limit[17] = 0xFFFFFFFF;
}

struct Bits {
    const u8 *p, *end;
    u32 buf = 0;              // left-aligned
    int have = 0;

    void fill() {             // guarantees 25 bits; zeros after the end of the data
        while (have <= 24) {
            u32 b = 0;
            if (p < end) {
                b = *p;
                if (b != 0xFF) p++;
                else if (p + 1 < end && !p[1]) p += 2;
                else b = 0;   // a marker: stay on it
            }
            buf |= b << (24 - have);
            have += 8;
        }
    }
    void drop(u32 n) { buf <<= n; have -= n; }
    u32 code(const Huffman& h) {
        u32 f = h.fast[buf >> 23];
        if (f) { drop(f >> 8); return f & 0xFF; }
        u32 top = buf >> 16, len = 10;
        while (top >= h.limit[len]) len++;
        if (len > 16) { drop(16); return 0; }
        u32 sym = h.symbol[((top >> (16 - len)) + h.offset[len]) & 0xFF];
        drop(len);
        return sym;
    }
    int value(u32 n) {        // signed n-bit JPEG value
        if (!n) return 0;
        int v = buf >> (32 - n);
        if (!(buf >> 31)) v -= (1 << n) - 1;
        drop(n);
        return v;
    }
    void restart() {
        buf = 0; have = 0;
        while (p + 1 < end && !(p[0] == 0xFF && p[1] >= 0xD0 && p[1] <= 0xD7)) p++;
        p += 2;
    }
};

static constexpr int fx(double v) { return (int)(v * 4096 + (v < 0 ? -0.5 : 0.5)); }
struct Wide { __m128i lo, hi; };
static inline Wide operator+(Wide a, Wide b) { return {_mm_add_epi32(a.lo, b.lo), _mm_add_epi32(a.hi, b.hi)}; }
static inline Wide operator-(Wide a, Wide b) { return {_mm_sub_epi32(a.lo, b.lo), _mm_sub_epi32(a.hi, b.hi)}; }
static inline Wide rot(__m128i a, __m128i b, int ca, int cb) {   // a*ca + b*cb
    __m128i c = _mm_set1_epi32((cb << 16) | (ca & 0xFFFF));
    return {_mm_madd_epi16(_mm_unpacklo_epi16(a, b), c), _mm_madd_epi16(_mm_unpackhi_epi16(a, b), c)};
}
static inline Wide widen(__m128i a) {                            // a * 4096
    __m128i z = _mm_setzero_si128();
    return {_mm_srai_epi32(_mm_unpacklo_epi16(z, a), 4), _mm_srai_epi32(_mm_unpackhi_epi16(z, a), 4)};
}
template <int kShift>
static inline __m128i narrow(Wide a) { return _mm_packs_epi32(_mm_srai_epi32(a.lo, kShift), _mm_srai_epi32(a.hi, kShift)); }

// One dimension of the 8x8 inverse DCT on eight columns at once.
template <int kShift>
static inline void idct_pass(__m128i* r, int bias) {
    __m128i b = _mm_set1_epi32(bias);
    Wide t2 = rot(r[2], r[6], fx(0.541196100), fx(0.541196100 - 1.847759065));
    Wide t3 = rot(r[2], r[6], fx(0.541196100 + 0.765366865), fx(0.541196100));
    Wide t0 = widen(_mm_add_epi16(r[0], r[4])) + Wide{b, b};
    Wide t1 = widen(_mm_sub_epi16(r[0], r[4])) + Wide{b, b};
    Wide x0 = t0 + t3, x3 = t0 - t3, x1 = t1 + t2, x2 = t1 - t2;

    Wide y0 = rot(r[7], r[3], fx(0.298631336 - 1.961570560), fx(-1.961570560));
    Wide y2 = rot(r[7], r[3], fx(-1.961570560), fx(3.072711026 - 1.961570560));
    Wide y1 = rot(r[5], r[1], fx(2.053119869 - 0.390180644), fx(-0.390180644));
    Wide y3 = rot(r[5], r[1], fx(-0.390180644), fx(1.501321110 - 0.390180644));
    __m128i s17 = _mm_add_epi16(r[1], r[7]), s35 = _mm_add_epi16(r[3], r[5]);
    Wide y4 = rot(s17, s35, fx(1.175875602 - 0.899976223), fx(1.175875602));
    Wide y5 = rot(s17, s35, fx(1.175875602), fx(1.175875602 - 2.562915447));
    Wide x4 = y0 + y4, x5 = y1 + y5, x6 = y2 + y5, x7 = y3 + y4;

    r[0] = narrow<kShift>(x0 + x7); r[7] = narrow<kShift>(x0 - x7);
    r[1] = narrow<kShift>(x1 + x6); r[6] = narrow<kShift>(x1 - x6);
    r[2] = narrow<kShift>(x2 + x5); r[5] = narrow<kShift>(x2 - x5);
    r[3] = narrow<kShift>(x3 + x4); r[4] = narrow<kShift>(x3 - x4);
}
static inline void transpose(__m128i* r) {
    __m128i a[8], b[8];
    for (int i = 0; i < 4; i++) a[2 * i] = _mm_unpacklo_epi16(r[i], r[i + 4]), a[2 * i + 1] = _mm_unpackhi_epi16(r[i], r[i + 4]);
    for (int i = 0; i < 4; i++) b[2 * i] = _mm_unpacklo_epi16(a[i], a[i + 4]), b[2 * i + 1] = _mm_unpackhi_epi16(a[i], a[i + 4]);
    for (int i = 0; i < 4; i++) r[2 * i] = _mm_unpacklo_epi16(b[i], b[i + 4]), r[2 * i + 1] = _mm_unpackhi_epi16(b[i], b[i + 4]);
}

static inline void block(Bits& in, const Huffman& dc, const Huffman& ac, const u16* q, int& pred, u8* out, u32 stride) {
    alignas(16) s16 c[64];
    __m128i* v = (__m128i*)c;
    for (int i = 0; i < 8; i++) v[i] = _mm_setzero_si128();
    in.fill();
    u32 n = in.code(dc) & 15;
    in.fill();
    pred += in.value(n);
    c[0] = pred * q[0];
    bool flat = true;
    for (u32 k = 1; k < 64; k++) {
        in.fill();
        u32 rs = in.code(ac);
        n = rs & 15;
        if (!n) {
            if (rs != 0xF0) break;
            k += 15;
            continue;
        }
        k += rs >> 4;
        if (k > 63) break;
        if (in.have < (int)n) in.fill();
        c[kZigzag[k]] = in.value(n) * q[k];
        flat = false;
    }
    if (flat) {
        int level = (c[0] + 1028) >> 3;
        __m128i p = _mm_set1_epi8(level < 0 ? 0 : level > 255 ? 255 : level);
        for (int i = 0; i < 8; i++) _mm_storel_epi64((__m128i*)(out + i * stride), p);
        return;
    }
    idct_pass<10>(v, 512);
    transpose(v);
    idct_pass<17>(v, 65536 + (128 << 17));
    transpose(v);
    for (int i = 0; i < 8; i++) _mm_storel_epi64((__m128i*)(out + i * stride), _mm_packus_epi16(v[i], v[i]));
}

static void decode(const u8* p, const u8* end) {
    u32 interval = 0;
    u8 tq[3] = {}, td[3] = {}, ta[3] = {};
    for (p += 2; p + 4 <= end;) {
        u8 marker = p[1];
        u32 len = p[2] << 8 | p[3];
        const u8 *s = p + 4, *next = p + 2 + len;
        if (p[0] != 0xFF || next > end) return;
        if (marker == 0xDB) {
            while (s + 65 <= next) {
                u16* q = quant[*s++ & 3];
                for (int i = 0; i < 64; i++) q[i] = *s++;
            }
        } else if (marker == 0xC4) {
            while (s + 17 <= next) {
                u32 id = (*s >> 4 & 1) * 2 + (*s & 1), total = 0;
                for (int i = 1; i <= 16; i++) total += s[i];
                if (total > 256 || s + 17 + total > next) return;
                build(huff[id], s + 1, s + 17, total);
                s += 17 + total;
            }
        } else if (marker == 0xC0) {
            for (int i = 0; i < 3; i++) tq[i] = s[8 + i * 3] & 3;
        } else if (marker == 0xDD) {
            interval = s[0] << 8 | s[1];
        } else if (marker == 0xDA) {
            for (int i = 0; i < 3; i++) td[i] = s[2 + i * 2] >> 4 & 1, ta[i] = s[2 + i * 2] & 1;
            p = next;
            break;
        }
        p = next;
    }
    Bits in{p, end};
    int pred[3] = {};
    u32 across = plane[1].stride / 8, down = (plane[0].h + 15) / 16, left = interval;
    for (u32 my = 0; my < down; my++)
        for (u32 mx = 0; mx < across; mx++) {
            if (interval && !left--) {
                in.restart();
                pred[0] = pred[1] = pred[2] = 0;
                left = interval - 1;
            }
            u8* y = plane[0].px + my * 16 * plane[0].stride + mx * 16;
            for (int i = 0; i < 4; i++)
                block(in, huff[td[0]], huff[2 + ta[0]], quant[tq[0]], pred[0],
                      y + (i >> 1) * 8 * plane[0].stride + (i & 1) * 8, plane[0].stride);
            for (int i = 1; i < 3; i++)
                block(in, huff[td[i]], huff[2 + ta[i]], quant[tq[i]], pred[i],
                      plane[i].px + my * 8 * plane[i].stride + mx * 8, plane[i].stride);
        }
}

// ---- scaling and display --------------------------------------------------

// Scales one colour plane to screen size, a row at a time.
struct Scaler {
    const Plane* src;
    Span *sx, *sy;
    u32 width, ring_rows, pitch;
    s16 *ring, *zero;
    const s16** taps;         // rows feeding the current output row
    u32* tag;
    u8* out;

    void init(const Plane* p, u32 dw, u32 dh) {
        u32 most_x;
        src = p;
        width = dw;
        sx = make_spans(p->w, dw, most_x);
        sy = make_spans(p->h, dh, ring_rows);
        pitch = (dw + 15) & ~15u;
        ring = (s16*)alloc(pitch * ring_rows * 2);
        zero = (s16*)alloc(pitch * 2);
        memset(zero, 0, pitch * 2);
        tag = (u32*)alloc(ring_rows * 4);
        taps = (const s16**)alloc((ring_rows + 1) * sizeof(*taps));
        out = (u8*)alloc(pitch);
    }
    void new_frame() { memset(tag, 0xFF, ring_rows * 4); }

    const s16* row(u32 y) {
        u32 slot = y % ring_rows;
        s16* to = ring + slot * pitch;
        if (tag[slot] == y) return to;
        tag[slot] = y;
        const u8* in = src->px + y * src->stride;
        if (src->w == width) {
            __m128i z = _mm_setzero_si128();
            for (u32 x = 0; x < width; x += 8)
                _mm_store_si128((__m128i*)(to + x), _mm_slli_epi16(_mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i*)(in + x)), z), 7));
            return to;
        }
        for (u32 x = 0; x < width; x++) {
            const Span& s = sx[x];
            const u8* p = in + s.start;
            u32 v = 64 + s.weight[0] * p[0];
            for (u32 i = 1; i < s.count; i++) v += s.weight[i] * p[i];
            to[x] = v >> 7;
        }
        return to;
    }
    void line(u32 y) {
        const Span& s = sy[y];
        for (u32 k = 0; k < s.count; k++) taps[k] = row(s.start + k);
        taps[s.count] = zero;
        for (u32 x = 0; x < width; x += 8) {
            __m128i lo = _mm_set1_epi32(1 << 20), hi = lo;
            for (u32 k = 0; k < s.count; k += 2) {
                __m128i w = _mm_set1_epi32(s.weight[k] | (k + 1 < s.count ? s.weight[k + 1] << 16 : 0));
                __m128i va = _mm_load_si128((const __m128i*)(taps[k] + x));
                __m128i vb = _mm_load_si128((const __m128i*)(taps[k + 1] + x));
                lo = _mm_add_epi32(lo, _mm_madd_epi16(_mm_unpacklo_epi16(va, vb), w));
                hi = _mm_add_epi32(hi, _mm_madd_epi16(_mm_unpackhi_epi16(va, vb), w));
            }
            __m128i v = _mm_packs_epi32(_mm_srai_epi32(lo, 21), _mm_srai_epi32(hi, 21));
            _mm_storel_epi64((__m128i*)(out + x), _mm_packus_epi16(v, v));
        }
    }
};

static Scaler scale[3];
static u32* bgrx;             // one finished row

static void convert(u32 w) {
    const __m128i z = _mm_setzero_si128(), mid = _mm_set1_epi16(128), half = _mm_set1_epi16(8);
    auto load = [&](const u8* p) { return _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i*)p), z); };
    auto mul = [](__m128i a, double k) { return _mm_mulhi_epi16(a, _mm_set1_epi16(fx(k))); };
    for (u32 x = 0; x < w; x += 8) {
        __m128i y = _mm_add_epi16(_mm_slli_epi16(load(scale[0].out + x), 4), half);
        __m128i cb = _mm_slli_epi16(_mm_sub_epi16(load(scale[1].out + x), mid), 8);
        __m128i cr = _mm_slli_epi16(_mm_sub_epi16(load(scale[2].out + x), mid), 8);
        __m128i r = _mm_srai_epi16(_mm_add_epi16(y, mul(cr, 1.402)), 4);
        __m128i g = _mm_srai_epi16(_mm_add_epi16(y, _mm_add_epi16(mul(cb, -0.344136), mul(cr, -0.714136))), 4);
        __m128i b = _mm_srai_epi16(_mm_add_epi16(y, mul(cb, 1.772)), 4);
        __m128i bg = _mm_unpacklo_epi8(_mm_packus_epi16(b, b), _mm_packus_epi16(g, g));
        __m128i rx = _mm_unpacklo_epi8(_mm_packus_epi16(r, r), z);
        _mm_store_si128((__m128i*)(bgrx + x), _mm_unpacklo_epi16(bg, rx));
        _mm_store_si128((__m128i*)(bgrx + x + 4), _mm_unpackhi_epi16(bg, rx));
    }
}

static void show(const Rect& r) {
    u32 bytes = (mi.bpp + 7) / 8;
    bool direct = bytes == 4 && mi.rp == 16 && mi.gp == 8 && mi.bp == 0 && mi.rs == 8 && mi.gs == 8 && mi.bs == 8;
    for (Scaler& s : scale) s.new_frame();
    for (u32 y = 0; y < r.h; y++) {
        for (Scaler& s : scale) s.line(y);
        convert(r.w);
        if (!direct) {        // repack in place; pixels only ever get smaller
            u8* out = (u8*)bgrx;
            for (u32 x = 0; x < r.w; x++) {
                u32 c = bgrx[x], red = c >> 16 & 255, green = c >> 8 & 255, blue = c & 255;
                out = put(out, pixel(red, green, blue), bytes);
            }
        }
        memcpy((u8*)mi.fb + (r.y + y) * mi.pitch + r.x * bytes, bgrx, r.w * bytes);
    }
}

// Which frame should be on screen now? Follows the sound card when there is one,
// so sound and picture cannot drift apart, and the CPU's clock otherwise.
struct Clock {
    u32 frames, period, frame = 0;
    bool sound;
    u32 last_pos = 0;
    u64 due, moved;

    u32 now() {
        u64 t = rdtsc();
        if (sound) {
            u32 pos = sound_position();
            if (pos != last_pos) last_pos = pos, moved = t;
            if (t - moved < (u64)ticks_per_ms() * 300) {
                due = t + period;
                return frame = min(muldiv(pos, frames, sound_length()), frames - 1);
            }
            sound = false;    // the card got stuck: carry on without it
        }
        for (; t >= due; due += period) frame = (frame + 1) % frames;
        return frame;
    }
};

void play(const ImageHeader& hdr, const u8* data) {
    u32 mcu_w = (hdr.width + 15) / 16, mcu_h = (hdr.height + 15) / 16;
    huff = (Huffman*)alloc(4 * sizeof(Huffman));
    memset(huff, 0, 4 * sizeof(Huffman));
    auto [src, r] = place(hdr.width, hdr.height, hdr.scale);
    src.x &= ~1u;             // colour is stored at half resolution
    src.y &= ~1u;
    for (int i = 0; i < 3; i++) {
        u32 size = i ? 8 : 16, halve = i ? 1 : 0;
        plane[i] = {(u8*)alloc(mcu_w * mcu_h * size * size), mcu_w * size,
                    (hdr.width + halve) >> halve, (hdr.height + halve) >> halve};
        shown[i] = {plane[i].px + (src.y >> halve) * plane[i].stride + (src.x >> halve), plane[i].stride,
                    (src.w + halve) >> halve, (src.h + halve) >> halve};
        scale[i].init(&shown[i], r.w, r.h);
    }
    bgrx = (u32*)alloc((r.w + 8) * 4);
    speed_up_framebuffer();
    draw_bars(r, hdr.bars);

    const u32* index = (const u32*)(data + hdr.index);
    u32 period = muldiv(ticks_per_ms(), hdr.period_ns, 1000000);
    bool sound = hdr.audio_samples && sound_start(data + hdr.audio, hdr.audio_samples, hdr.audio_rate);
    u64 t = rdtsc();
    Clock clock{hdr.frames, period, 0, sound, 0, t + period, t};
    for (u32 n = 0;;) {
        decode(data + index[n], data + index[n + 1]);
        u32 late;             // frames past n; the upper half means n is still to come
        while ((late = (clock.now() + hdr.frames - n) % hdr.frames) >= (hdr.frames + 1) / 2) _mm_pause();
        show(r);
        late = (clock.now() + hdr.frames - n) % hdr.frames;
        n = (n + (late && late < (hdr.frames + 1) / 2 ? late : 1)) % hdr.frames;
    }
}
