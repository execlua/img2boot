// Shared between the kernel's still-image and video code.
#pragma once
#include "header.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef int16_t s16;
typedef uint32_t u32;
typedef uint64_t u64;

struct __attribute__((packed)) ModeInfo {
    u16 attr; u8 win[14]; u16 pitch, w, h; u8 cw, ch, planes, bpp, banks, model, bank_kb, pages, res;
    u8 rs, rp, gs, gp, bs, bp, xs, xp, dc;
    u32 fb, off; u16 offsz;
    u16 lin_pitch; u8 lin_bpages, lin_ipages, lrs, lrp, lgs, lgp, lbs, lbp, lxs, lxp;
    u8 rest[194];
};
extern ModeInfo mi;   // the active screen mode

// Input pixels covered by one output pixel, with weights summing to kOne.
struct Span { u32 start, count; u16* weight; };
constexpr u32 kOne = 1 << 14;
Span* make_spans(u32 src, u32 dst, u32& most);

struct Rect { u32 x, y, w, h; };
struct View { Rect src, dst; };      // which part of the picture goes where on screen
View place(u32 iw, u32 ih, ScaleMode mode);
void draw_bars(const Rect& r, u32 rgb);   // everything on screen except r

// Colour in the screen's own pixel format.
static inline u32 pixel(u32 r, u32 g, u32 b) {
    return (r >> (8 - mi.rs)) << mi.rp | (g >> (8 - mi.gs)) << mi.gp | (b >> (8 - mi.bs)) << mi.bp;
}
static inline u8* put(u8* out, u32 px, u32 bytes) {
    for (u32 i = 0; i < bytes; i++) *out++ = px >> (8 * i);
    return out;
}

extern "C" void* memcpy(void* d, const void* s, unsigned long n);
extern "C" void* memset(void* d, int v, unsigned long n);
void* alloc(u32 bytes);            // 16-byte aligned, never freed
[[noreturn]] void die(const char* msg);

static inline void outb(u16 p, u8 v) { asm volatile("outb %0,%1" : : "a"(v), "Nd"(p)); }
static inline u8 inb(u16 p) { u8 v; asm volatile("inb %1,%0" : "=a"(v) : "Nd"(p)); return v; }
// a*b/c with a 64-bit intermediate
static inline u32 muldiv(u32 a, u32 b, u32 c) {
    u32 q, hi;
    asm("mull %3; divl %4" : "=&a"(q), "=&d"(hi) : "0"(a), "r"(b), "r"(c) : "cc");
    return q;
}
static inline u32 min(u32 a, u32 b) { return a < b ? a : b; }
static inline u32 max(u32 a, u32 b) { return a > b ? a : b; }

static inline u64 rdtsc() { u64 t; asm volatile("rdtsc" : "=A"(t)); return t; }
u32 ticks_per_ms();                // rdtsc speed

// Sound. Positions and lengths are in stereo samples; playback loops.
bool sound_start(const u8* pcm, u32 samples, u32 hz);
u32 sound_position();
u32 sound_length();

void check_video_cpu();
[[noreturn]] void play(const ImageHeader& hdr, const u8* data);
