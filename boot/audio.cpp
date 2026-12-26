// Sound drivers. The whole track is uncompressed 16-bit stereo in RAM, and the
// sound card reads it from there by itself, looping at the end.
//   Intel HD Audio: almost every PC since about 2005, whatever the brand
//   AC'97:          the generation before it, and many virtual machines
#include "kernel.h"

static const u8* pcm;
static u32 total, rate;       // length in stereo samples, samples per second

static void wait_ms(u32 ms) {
    u64 end = rdtsc() + (u64)ticks_per_ms() * ms;
    while (rdtsc() < end) asm volatile("pause");
}
template <class F> static bool wait_for(u32 ms, F done) {
    u64 end = rdtsc() + (u64)ticks_per_ms() * ms;
    while (!done()) {
        if (rdtsc() > end) return false;
        asm volatile("pause");
    }
    return true;
}
static u8* alloc_aligned(u32 bytes, u32 align) {
    u8* p = (u8*)(((u32)alloc(bytes + align) + align - 1) & ~(align - 1));
    memset(p, 0, bytes);
    return p;
}

// Only for cards that cannot play 44.1 kHz.
static void resample_to_48k() {
    u32 n = muldiv(total, 48000, rate) & ~31u;
    s16* out = (s16*)alloc_aligned(n * 4, 128);
    const s16* in = (const s16*)pcm;
    for (u32 i = 0, at = 0, frac = 0; i < n; i++) {
        u32 next = at + 1 < total ? at + 1 : 0;
        for (int c = 0; c < 2; c++) {
            int a = in[at * 2 + c], b = in[next * 2 + c];
            out[i * 2 + c] = a + (b - a) * (int)(frac >> 2) / 12000;
        }
        for (frac += rate; frac >= 48000; frac -= 48000) at++;
        if (at >= total) at = total - 1;
    }
    pcm = (u8*)out;
    total = n;
    rate = 48000;
}

// ---- PCI ------------------------------------------------------------------

static inline void outl(u16 p, u32 v) { asm volatile("outl %0,%1" : : "a"(v), "Nd"(p)); }
static inline u32 inl(u16 p) { u32 v; asm volatile("inl %1,%0" : "=a"(v) : "Nd"(p)); return v; }
static inline void outw(u16 p, u16 v) { asm volatile("outw %0,%1" : : "a"(v), "Nd"(p)); }
static inline u16 inw(u16 p) { u16 v; asm volatile("inw %1,%0" : "=a"(v) : "Nd"(p)); return v; }

static u32 pci_read(u32 dev, u32 reg) {
    outl(0xCF8, 0x80000000 | dev | (reg & 0xFC));
    return inl(0xCFC);
}
static void pci_write(u32 dev, u32 reg, u32 v) {
    outl(0xCF8, 0x80000000 | dev | (reg & 0xFC));
    outl(0xCFC, v);
}
static void pci_byte(u32 dev, u32 reg, u8 keep, u8 set) {
    outl(0xCF8, 0x80000000 | dev | (reg & 0xFC));
    u16 port = 0xCFC + (reg & 3);
    outb(port, (inb(port) & keep) | set);
}
static void pci_enable(u32 dev) {
    if (pci_read(dev, 4) >> 16 & 0x10)                          // has capabilities
        for (u32 at = pci_read(dev, 0x34) & 0xFC, i = 0; at && i < 48; i++) {
            u32 cap = pci_read(dev, at);
            if ((cap & 0xFF) == 1 && pci_read(dev, at + 4) & 3) {  // asleep: wake it
                pci_write(dev, at + 4, pci_read(dev, at + 4) & 0xFFFF & ~3u);
                wait_ms(10);
            }
            at = cap >> 8 & 0xFC;
        }
    pci_write(dev, 4, (pci_read(dev, 4) & 0xFFFF) | 0x407);     // I/O, memory, DMA, no IRQ
}
// Calls try_card(dev, id) for each device of a class until one returns true.
template <class F> static bool pci_find(u32 wanted, F try_card) {
    for (u32 slot = 0; slot < 256 * 32; slot++)
        for (u32 fn = 0; fn < 8; fn++) {
            u32 dev = slot << 11 | fn << 8, id = pci_read(dev, 0);
            if ((id & 0xFFFF) == 0xFFFF) { if (!fn) break; continue; }
            if (pci_read(dev, 8) >> 16 == wanted && try_card(dev, id)) return true;
            if (!fn && !(pci_read(dev, 0x0C) & 0x800000)) break;  // single function
        }
    return false;
}

// ---- Intel HD Audio -------------------------------------------------------

static volatile u8* hda;      // controller registers
static u32 hda_stream;        // offset of the output stream's registers
static volatile u32 *corb, *rirb;
static u32 corb_size, rirb_size, rirb_at, codec;
static bool immediate;        // use the simple command registers instead of the rings

static volatile u8& r8(u32 o) { return hda[o]; }
static volatile u16& r16(u32 o) { return *(volatile u16*)(hda + o); }
static volatile u32& r32(u32 o) { return *(volatile u32*)(hda + o); }

static u32 verb(u32 node, u32 payload) {
    u32 cmd = codec << 28 | node << 20 | payload;
    if (!immediate) {
        u32 wp = ((r16(0x48) & 0xFF) + 1) % corb_size;
        corb[wp] = cmd;
        asm volatile("lock; addl $0,(%%esp)" : : : "memory", "cc");
        r16(0x48) = wp;
        bool ok = wait_for(30, [] { return (r16(0x58) & 0xFF) != rirb_at; });
        if (ok) {
            rirb_at = (rirb_at + 1) % rirb_size;
            u32 answer = rirb[rirb_at * 2];
            r8(0x5D) = 5;
            return answer;
        }
        immediate = true;
    }
    wait_for(5, [] { return !(r16(0x68) & 1); });
    r16(0x68) = 2;
    r32(0x60) = cmd;
    r16(0x68) = 3;
    if (!wait_for(5, [] { return (r16(0x68) & 3) == 2; })) return 0;
    return r32(0x64);
}
static u32 param(u32 node, u32 id) { return verb(node, 0xF0000 | id); }

enum { kDac = 0, kMixer = 2, kSelector = 3, kPin = 4 };
struct Widget { u32 caps; u8 inputs; u8 input[32]; };
static Widget* widget;       // 256 of them, indexed by node
static u32 group;             // the codec's audio function group
static u32 type_of(u32 n) { return widget[n].caps >> 20 & 15; }

static void read_widget(u32 n) {
    Widget& w = widget[n];
    w.caps = param(n, 9);
    w.inputs = 0;
    if (!(w.caps & 0x100)) return;
    u32 len = param(n, 0x0E), wide = len >> 7 & 1, prev = 0;
    len &= 0x7F;
    for (u32 i = 0; i < len; i++) {
        u32 four = verb(n, 0xF0200 | (i & (wide ? ~1u : ~3u)));
        u32 e = wide ? four >> (i & 1) * 16 & 0xFFFF : four >> (i & 3) * 8 & 0xFF;
        u32 range = wide ? 0x8000 : 0x80, id = e & (range - 1) & 0xFF;
        if (e & range) while (++prev < id && w.inputs < 32) w.input[w.inputs++] = prev;
        if (w.inputs < 32) w.input[w.inputs++] = id;
        prev = id;
    }
}

// Unmutes an amplifier at 0 dB, so samples are neither boosted nor reduced.
static void open_amp(u32 n, bool output, u32 index) {
    if (!(widget[n].caps & (output ? 4 : 2))) return;
    u32 amp = param(widget[n].caps & 8 ? n : group, output ? 0x12 : 0x0D);
    verb(n, 0x30000 | (output ? 0x8000 : 0x4000) | 0x3000 | index << 8 | (amp & 0x7F));
}
// Finds the way from a pin back to a DAC, then switches on everything along it.
static u32 connect(u32 n, u32 depth) {
    if (type_of(n) == kDac) return widget[n].caps & 0x200 ? 0 : n;   // not digital ones
    if (!depth) return 0;
    for (u32 i = 0; i < widget[n].inputs; i++) {
        u32 from = widget[n].input[i], t = type_of(from);
        if (t != kDac && t != kMixer && t != kSelector) continue;
        u32 dac = connect(from, depth - 1);
        if (!dac) continue;
        verb(n, 0x70500);
        if (type_of(n) != kMixer && widget[n].inputs > 1) verb(n, 0x70100 | i);
        if (type_of(n) != kPin) open_amp(n, false, i);
        open_amp(n, true, 0);
        return dac;
    }
    return 0;
}

static bool hda_codec_start() {
    u32 groups = param(0, 4);
    group = 0;
    for (u32 g = groups >> 16 & 0xFF, i = 0; i < (groups & 0xFF) && i < 16; i++)
        if ((param(g + i, 5) & 0x7F) == 1) { group = g + i; break; }
    if (!group) return false;
    verb(group, 0x70500);     // full power
    wait_ms(20);
    u32 nodes = param(group, 4), first = nodes >> 16 & 0xFF, count = nodes & 0xFF;
    u32 last = min(first + count, 256);
    if (!widget) widget = (Widget*)alloc(256 * sizeof(Widget));
    memset(widget, 0xFF, 256 * sizeof(Widget));
    for (u32 n = first; n < last; n++) read_widget(n);

    // Which pins really lead to a speaker, headphone or line-out socket?
    static u8 pins[256];
    u32 found = 0;
    bool headphones = false;
    for (u32 n = first; n < last; n++) {
        if (type_of(n) != kPin || widget[n].caps & 0x200) continue;
        u32 can = param(n, 0x0C), cfg = verb(n, 0xF1C00), device = cfg >> 20 & 15;
        if (!(can & 0x10) || cfg >> 30 == 1 || device > 2) continue;
        pins[found++] = n;
        // Bit 8 of the config means the socket cannot detect plugs.
        if (device == 2 && can & 4 && !(cfg & 0x100)) {
            if (can & 2) verb(n, 0x70900), wait_ms(10);
            if (verb(n, 0xF0900) >> 31) headphones = true;
        }
    }
    static u8 dacs[256];
    u32 used = 0;
    for (u32 i = 0; i < found; i++) {
        u32 n = pins[i], can = param(n, 0x0C), device = verb(n, 0xF1C00) >> 20 & 15;
        if (headphones && device == 1) { verb(n, 0x70700); continue; }
        u32 dac = 0;
        for (u32 depth = 1; depth <= 5 && !dac; depth++) dac = connect(n, depth);
        if (!dac) continue;
        verb(n, 0x70700 | 0x40 | (device == 2 && can & 8 ? 0x80 : 0));
        if (can & 0x10000) verb(n, 0x70C02);                    // external amplifier on
        dacs[used++] = dac;
    }
    if (!used) return false;

    u32 rates = param(dacs[0], 0x0A);
    if (!rates) rates = param(group, 0x0A);
    if (rate == 44100 && !(rates & 1 << 5)) resample_to_48k();
    for (u32 i = 0; i < used; i++) {
        verb(dacs[i], 0x70500);
        open_amp(dacs[i], true, 0);
        verb(dacs[i], 0x20000 | (rate == 44100 ? 0x4011 : 0x0011));
        verb(dacs[i], 0x70610);                                 // stream 1, channel 0
    }
    return true;
}

static u32 ring_size(u32 reg) {
    u8 can = r8(reg);
    u32 pick = can & 0x40 ? 2 : can & 0x20 ? 1 : can & 0x10 ? 0 : can & 3;
    if (can & 0x70) r8(reg) = pick;
    return pick == 2 ? 256 : pick == 1 ? 16 : 2;
}

static bool hda_start(u32 dev, u32 id) {
    u32 bar = pci_read(dev, 0x10);
    if (bar & 1 || ((bar & 6) == 4 && pci_read(dev, 0x14)) || !(bar & ~15u)) return false;
    pci_enable(dev);
    u32 vendor = id & 0xFFFF;                                   // make DMA see CPU caches
    if (vendor == 0x8086) pci_byte(dev, 0x44, 0xF8, 0);
    if (vendor == 0x1002 || vendor == 0x1022) pci_byte(dev, 0x42, 0xF8, 2);
    if (vendor == 0x10DE) pci_byte(dev, 0x4E, 0xF0, 0x0F);
    hda = (volatile u8*)(bar & ~15u);

    r32(0x08) &= ~1u;
    if (!wait_for(100, [] { return !(r32(0x08) & 1); })) return false;
    wait_ms(1);
    r32(0x08) |= 1;
    if (!wait_for(100, [] { return r32(0x08) & 1; })) return false;
    wait_ms(5);
    r32(0x20) = 0;
    u32 caps = r16(0x00), present = r16(0x0E);
    if (!(caps >> 12)) return false;                            // no output streams
    hda_stream = 0x80 + (caps >> 8 & 15) * 0x20;

    r8(0x4C) = 0;
    r8(0x5C) = 0;
    wait_ms(1);
    static u8* rings;
    if (!rings) rings = alloc_aligned(4096, 4096);
    corb = (u32*)rings;
    rirb = (u32*)(rings + 2048);
    corb_size = ring_size(0x4E);
    rirb_size = ring_size(0x5E);
    r32(0x40) = (u32)corb; r32(0x44) = 0;
    r32(0x50) = (u32)rirb; r32(0x54) = 0;
    r16(0x48) = 0;
    r16(0x4A) = 0x8000;
    wait_for(5, [] { return r16(0x4A) & 0x8000; });
    r16(0x4A) = 0;
    wait_for(5, [] { return !(r16(0x4A) & 0x8000); });
    r16(0x58) = 0x8000;
    r16(0x5A) = 1;
    rirb_at = 0;
    immediate = false;
    r8(0x5C) = 3;
    r8(0x4C) = 2;

    bool ready = false;
    for (codec = 0; codec < 15 && !ready; codec++)
        if (present >> codec & 1) ready = hda_codec_start();
    if (!ready) return false;

    // The buffer list points straight at the track: two halves, looping forever.
    static volatile u32* list;
    if (!list) list = (u32*)alloc_aligned(128, 128);
    u32 bytes = total * 4, half = (bytes / 2 + 127) & ~127u;
    list[0] = (u32)pcm;        list[1] = 0; list[2] = half;         list[3] = 0;
    list[4] = (u32)pcm + half; list[5] = 0; list[6] = bytes - half; list[7] = 0;
    u32 s = hda_stream;
    r8(s) = 0;
    wait_for(5, [&] { return !(r8(s) & 2); });
    r8(s) = 1;
    wait_for(5, [&] { return r8(s) & 1; });
    r8(s) = 0;
    wait_for(5, [&] { return !(r8(s) & 1); });
    r32(s + 0x08) = bytes;
    r16(s + 0x0C) = 1;
    r16(s + 0x12) = rate == 44100 ? 0x4011 : 0x0011;
    r32(s + 0x18) = (u32)list;
    r32(s + 0x1C) = 0;
    r8(s + 2) = 0x10;                                           // stream 1
    r8(s + 3) = 0x1C;
    asm volatile("wbinvd");
    r8(s) = 2;                                                  // go
    return true;
}

// ---- AC'97 ----------------------------------------------------------------

static u16 mixer_io, bus_io;
struct Buffer { u32 addr; u16 samples, flags; };
static volatile Buffer* ac_list;
static u32 ac_start[32], ac_len[32], ac_fill, ac_next;

static void ac97_fill() {     // queue the next piece of the track
    u32 n = min(total - ac_next, 32752);
    ac_start[ac_fill] = ac_next;
    ac_len[ac_fill] = n;
    ac_list[ac_fill].addr = (u32)pcm + ac_next * 4;
    ac_list[ac_fill].samples = n * 2;
    ac_list[ac_fill].flags = 0;
    ac_next = ac_next + n < total ? ac_next + n : 0;
    ac_fill = (ac_fill + 1) % 32;
}

static bool ac97_start(u32 dev, u32 id) {
    // Cards sharing Intel's register layout.
    static const u32 known[] = {
        0x24158086, 0x24258086, 0x24458086, 0x24858086, 0x24C58086, 0x24D58086, 0x25A68086, 0x266E8086,
        0x26988086, 0x27DE8086, 0x71958086, 0x01B110DE, 0x003A10DE, 0x006A10DE, 0x005910DE, 0x008A10DE,
        0x00DA10DE, 0x00EA10DE, 0x026B10DE, 0x746D1022, 0x74451022};
    bool ok = false;
    for (u32 k : known) ok |= k == id;
    if (!ok) return false;
    if ((id & 0xFFFF) == 0x8086) pci_byte(dev, 0x41, 0xFF, 1);  // keep the I/O ports enabled
    pci_enable(dev);
    u32 a = pci_read(dev, 0x10), b = pci_read(dev, 0x14);
    if (!(a & 1) || !(b & 1)) return false;
    mixer_io = a & 0xFFFC;
    bus_io = b & 0xFFFC;
    if (!mixer_io || !bus_io) return false;

    outl(bus_io + 0x2C, 2);
    if (!wait_for(1000, [] { return inl(bus_io + 0x30) & 0x100; })) return false;
    outw(mixer_io + 0x00, 0);
    wait_ms(10);
    outw(mixer_io + 0x26, 0);                                   // everything powered
    outw(mixer_io + 0x02, 0);                                   // master, headphone: 0 dB
    outw(mixer_io + 0x04, 0);
    outw(mixer_io + 0x18, 0x0808);                              // PCM: 0 dB
    if (rate != 48000) {
        bool variable = inw(mixer_io + 0x28) & 1;
        if (variable) {
            outw(mixer_io + 0x2A, inw(mixer_io + 0x2A) | 1);
            outw(mixer_io + 0x2C, rate);
            variable = inw(mixer_io + 0x2C) == rate;
        }
        if (!variable) resample_to_48k();
    }

    outb(bus_io + 0x1B, 2);
    wait_for(10, [] { return !(inb(bus_io + 0x1B) & 2); });
    ac_list = (volatile Buffer*)alloc_aligned(32 * sizeof(Buffer), 128);
    ac_fill = ac_next = 0;
    for (int i = 0; i < 32; i++) ac97_fill();
    outl(bus_io + 0x10, (u32)ac_list);
    outb(bus_io + 0x15, 31);
    asm volatile("wbinvd");
    outb(bus_io + 0x1B, 1);
    return true;
}
static u32 ac97_position() {
    u32 now = inb(bus_io + 0x14) & 31;
    while (ac_fill != now) {
        u32 slot = ac_fill;
        ac97_fill();
        outb(bus_io + 0x15, slot);
    }
    for (;;) {
        u32 slot = inb(bus_io + 0x14) & 31, left = inw(bus_io + 0x18) / 2;
        if ((inb(bus_io + 0x14) & 31) == slot) return ac_start[slot] + ac_len[slot] - min(left, ac_len[slot]);
    }
}

// ---- interface ------------------------------------------------------------

static enum { kNone, kHda, kAc97 } card;

bool sound_start(const u8* data, u32 samples, u32 hz) {
    pcm = data;
    total = samples;
    rate = hz;
    if (pci_find(0x0403, hda_start)) card = kHda;
    else if (pci_find(0x0401, ac97_start)) card = kAc97;
    return card != kNone;
}
u32 sound_position() { return card == kHda ? r32(hda_stream + 4) / 4 : ac97_position(); }
u32 sound_length() { return total; }
