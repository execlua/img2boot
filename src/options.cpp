#include "options.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <stdexcept>

namespace fs = std::filesystem;

const char* const kScaleNames[4] = {"fit", "fill", "stretch", "center"};

static Edit parse_crop(const std::string& area) {
    Edit e;
    if (area == "none") return e;
    if (area == "auto") { e.auto_crop = true; return e; }
    char extra;
    bool plain = area.find_first_not_of("0123456789x+") == std::string::npos;
    bool good = sscanf(area.c_str(), "%5ux%5u%c", &e.w, &e.h, &extra) == 2 ||
                sscanf(area.c_str(), "%5ux%5u+%5d+%5d%c", &e.w, &e.h, &e.x, &e.y, &extra) == 4;
    if (!plain || !good || !e.w || !e.h) throw std::runtime_error("--crop wants auto, WxH or WxH+X+Y");
    return e;
}

void set_option(Options& o, const std::string& name, const std::string& value) {
    if (name == "-o") {
        o.out = value;
    } else if (name == "--res") {
        unsigned w = 0, h = 0;
        char extra;
        if (value != "auto" && (sscanf(value.c_str(), "%ux%u%c", &w, &h, &extra) != 2 || !w || !h || w > 16384 || h > 16384))
            throw std::runtime_error("--res wants something like 1920x1080");
        o.res_w = w;
        o.res_h = h;
    } else if (name == "--scale") {
        auto it = std::find(std::begin(kScaleNames), std::end(kScaleNames), value);
        if (it == std::end(kScaleNames)) throw std::runtime_error("--scale wants fit, fill, stretch or center");
        o.scale = ScaleMode(it - kScaleNames);
    } else if (name == "--rotate") {
        if (value != "0" && value != "90" && value != "180" && value != "270")
            throw std::runtime_error("--rotate wants 90, 180 or 270");
        o.edit.rotate = std::stoi(value);
    } else if (name == "--crop") {
        Edit e = parse_crop(value);
        e.rotate = o.edit.rotate;
        o.edit = e;
    } else if (name == "--bars") {
        std::string c = value.substr(!value.empty() && value[0] == '#');
        if (c.size() != 6 || c.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
            throw std::runtime_error("--bars wants a colour like ff8800");
        o.bars = std::stoul(c, nullptr, 16);
    } else {
        throw std::runtime_error("unknown option " + name);
    }
}

Options parse(const std::vector<std::string>& args) {
    Options o;
    for (size_t i = 0; i < args.size(); i++) {
        const std::string& a = args[i];
        if (a == "-h" || a == "--help") o.help = true;
        else if (a == "--menu") o.menu = true;
        else if (a == "--run") o.run = true;
        else if (a == "-o" || a == "--res" || a == "--scale" || a == "--rotate" || a == "--crop" || a == "--bars") {
            if (i + 1 == args.size()) throw std::runtime_error(a + " needs a value");
            set_option(o, a, args[++i]);
        }
        else if (a.size() > 1 && a[0] == '-') throw std::runtime_error("unknown option " + a);
        else if (o.in.empty()) o.in = a;
        else throw std::runtime_error("only one image at a time");
    }
    return o;
}

std::string output_name(const Options& o) { return o.out.empty() ? fs::path(o.in).stem().string() + ".img" : o.out; }

void check_files(const Options& o) {
    std::string out = output_name(o);
    if (!fs::is_regular_file(o.in)) throw std::runtime_error("no such file: " + o.in);
    if (fs::exists(out)) {
        if (!fs::is_regular_file(out)) throw std::runtime_error(out + " is not a regular file; write a .img, then use dd");
        if (fs::equivalent(o.in, out)) throw std::runtime_error("output would overwrite the input");
    }
}
