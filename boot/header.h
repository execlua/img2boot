// Sector 1 of the disk image: tells the kernel what to draw.
#pragma once
#include <stdint.h>

constexpr uint32_t kMagic = 0x42474D49;  // "IMGB"

enum ScaleMode : uint32_t {
    kFit,       // whole picture visible, bars where needed
    kFill,      // no bars, edges cut off where needed
    kStretch,   // no bars, whole picture, shape distorted
    kCenter,    // original size
};

struct ImageHeader {
    uint32_t magic;
    uint32_t width, height;
    uint32_t lba, sectors;    // where the data lives on disk
    uint32_t res_w, res_h;    // screen resolution to aim for; 0 = ask the monitor
    // Still image (frames == 0): the data is packed 8-bit R,G,B pixels.
    // Video: the data is baseline 4:2:0 JPEGs, then frames+1 uint32 byte offsets.
    uint32_t frames;
    uint32_t period_ns;       // time per frame
    uint32_t index;           // byte position of the offset table
    uint32_t audio;           // byte position of 16-bit stereo sound, 128-byte aligned
    uint32_t audio_samples;   // as long as the video; 0 = silent
    uint32_t audio_rate;      // 44100 or 48000
    ScaleMode scale;
    uint32_t bars;            // colour around the picture, 0xRRGGBB
};
