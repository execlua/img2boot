// What the user asked for, from the command line or the menu.
#pragma once
#include <string>
#include <vector>

#include "../boot/header.h"

// Changes made to the picture itself before it is packed: rotate, then crop.
struct Edit {
    unsigned rotate = 0;      // degrees clockwise
    bool auto_crop = false;
    unsigned w = 0, h = 0;    // crop size, 0 = keep everything
    int x = -1, y = -1;       // -1 = centred
};

struct Options {
    std::string in, out;      // empty `out` = named after the input
    unsigned res_w = 0, res_h = 0;
    bool run = false, menu = false, help = false;
    ScaleMode scale = kFit;
    unsigned bars = 0;
    Edit edit;
};

extern const char* const kScaleNames[4];     // indexed by ScaleMode

// Each throws std::runtime_error with a readable message for bad input.
void set_option(Options& o, const std::string& name, const std::string& value);
Options parse(const std::vector<std::string>& args);
std::string output_name(const Options& o);
void check_files(const Options& o);          // input exists, output may be written

bool ask_everything(Options& o);             // the menu; false if the user quit
