// img2boot --menu: asks for everything step by step.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <stdexcept>

#include "options.h"
#include "platform.h"

namespace fs = std::filesystem;

namespace {

struct Quit {};

std::string ask(const char* prompt) {
    printf("%s", prompt);
    fflush(stdout);
    std::string line;
    if (!read_line(line)) { puts(""); throw Quit{}; }
    size_t from = line.find_first_not_of(" \t\r\n"), to = line.find_last_not_of(" \t\r\n");
    line = from == std::string::npos ? "" : line.substr(from, to - from + 1);
    if (line == "q" || line == "Q") throw Quit{};
    return line;
}
// 1..count, or 0 if the text is not one of those numbers.
size_t number(const std::string& s, size_t count) {
    if (s.empty() || s.size() > 6 || s.find_first_not_of("0123456789") != std::string::npos) return 0;
    size_t n = std::stoul(s);
    return n <= count ? n : 0;
}

const char* media_type(const fs::path& p) {
    static const char* const images[] = {".png", ".jpg", ".jpeg", ".bmp", ".webp", ".avif", ".heic", ".heif", ".svg",
                                         ".tif", ".tiff", ".tga", ".psd", ".ico", ".jxl", ".ppm"};
    static const char* const videos[] = {".mp4", ".mkv", ".webm", ".mov", ".avi", ".m4v", ".gif", ".wmv", ".flv",
                                         ".mpg", ".mpeg", ".ts", ".3gp", ".ogv"};
    std::string ext = p.extension().string();
    for (char& c : ext) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    for (auto e : images) if (ext == e) return "image";
    for (auto e : videos) if (ext == e) return "video";
    return nullptr;
}

struct Media { fs::path path; fs::file_time_type time; uintmax_t size; };

std::vector<Media> find_media(const fs::path& folder) {
    std::vector<Media> found;
    std::error_code e;
    for (fs::directory_iterator it(folder, fs::directory_options::skip_permission_denied, e), end; !e && it != end; it.increment(e)) {
        std::error_code bad;
        if (!media_type(it->path()) || !it->is_regular_file(bad)) continue;
        Media m{it->path(), it->last_write_time(bad), it->file_size(bad)};
        if (!bad) found.push_back(m);
    }
    std::sort(found.begin(), found.end(), [](auto& a, auto& b) {
        return a.time != b.time ? a.time > b.time : a.path < b.path;            // newest first
    });
    return found;
}

// Undoes what terminals do to a path when a file is dragged into them.
fs::path typed_path(std::string s) {
    if (s.size() > 1 && s[0] == '"' && s.back() == '"') s = s.substr(1, s.size() - 2);
    const char* home = getenv("HOME");
    if (home && (s == "~" || s.rfind("~/", 0) == 0)) s = home + s.substr(1);
    std::error_code e;
    if (fs::exists(s, e)) return s;
    std::string plain;                                              // read it like a shell would
    bool quoted = false;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\'') { quoted = !quoted; continue; }
        if (s[i] == '\\' && !quoted && i + 1 < s.size()) i++;
        plain += s[i];
    }
    return fs::exists(plain, e) ? plain : s;
}

void choose_media(Options& o) {
    fs::path folder = ".";
    for (;;) {
        std::vector<Media> found = find_media(folder);
        printf("\nChoose the media\n\n");
        if (found.empty()) printf("  No images or videos in %s\n", fs::absolute(folder).lexically_normal().string().c_str());
        for (size_t i = 0; i < found.size(); i++)
            printf("  %2zu) %-5s  %8.1f MB  %s\n", i + 1, media_type(found[i].path), found[i].size / 1e6,
                   found[i].path.filename().string().c_str());
        printf("\n  Or type the path of a file or folder. q quits.\n");
        for (;;) {
            std::string answer = ask("> ");
            if (answer.empty()) continue;
            std::error_code e;
            if (size_t n = number(answer, found.size())) { o.in = found[n - 1].path.string(); return; }
            fs::path p = typed_path(answer);
            if (fs::is_directory(p, e)) { folder = p; break; }
            if (fs::is_regular_file(p, e)) { o.in = p.string(); return; }
            puts("  There is no such number, file or folder.");
        }
    }
}

void choose_scaling(Options& o) {
    static const char* const about[4] = {"show everything, with bars where needed", "no bars, cut off what sticks out",
                                         "no bars, show everything, distort the shape", "original size, no scaling"};
    printf("\nChoose the scaling\n\n");
    for (int i = 0; i < 4; i++) printf("  %d) %-8s %s\n", i + 1, kScaleNames[i], about[i]);
    printf("\n  Enter keeps %s.\n", kScaleNames[o.scale]);
    for (;;) {
        std::string answer = ask("> ");
        if (answer.empty()) return;
        if (size_t n = number(answer, 4)) { o.scale = ScaleMode(n - 1); return; }
        try { return set_option(o, "--scale", answer); }
        catch (const std::runtime_error&) { puts("  Type a number from 1 to 4."); }
    }
}

std::string crop_text(const Edit& e) {
    if (e.auto_crop) return "auto (remove black bars)";
    if (!e.w) return "none";
    std::string s = std::to_string(e.w) + "x" + std::to_string(e.h);
    return e.x < 0 ? s + " from the middle" : s + "+" + std::to_string(e.x) + "+" + std::to_string(e.y);
}

void choose_extras(Options& o) {
    struct { const char *option, *prompt; } const settings[] = {
        {"-o", "File name: "},
        {"--res", "Resolution like 1366x768, or auto: "},
        {"--crop", "auto, none, WxH or WxH+X+Y: "},
        {"--rotate", "0, 90, 180 or 270: "},
        {"--bars", "Colour like ff8800: "},
    };
    for (;;) {
        std::error_code e;
        std::string out = output_name(o);
        std::string res = o.res_w ? std::to_string(o.res_w) + "x" + std::to_string(o.res_h) : "auto";
        printf("\nAdditionals\n\n");
        printf("  1) Output name   %s%s\n", out.c_str(), fs::exists(out, e) ? "  (exists, will be replaced)" : "");
        printf("  2) Resolution    %s\n", res.c_str());
        printf("  3) Crop          %s\n", crop_text(o.edit).c_str());
        printf("  4) Rotate        %u\n", o.edit.rotate);
        printf("  5) Bar colour    %06x\n", o.bars);
        printf("  6) Run in QEMU   %s\n", o.run ? "yes" : "no");
        printf("\n  Type a number to change it. Enter starts.\n");
        std::string answer = ask("> ");
        size_t n = number(answer, 6);
        if (answer.empty()) {
            try { return check_files(o); }
            catch (const std::exception& bad) { printf("  %s\n", bad.what()); }
        } else if (n == 6) {
            o.run = !o.run;
        } else if (n) {
            for (;;) {
                std::string value = ask(settings[n - 1].prompt);
                if (value.empty()) break;                           // keep it as it was
                if (n == 1 && fs::path(value).extension() != ".img") value += ".img";
                try { set_option(o, settings[n - 1].option, value); break; }
                catch (const std::runtime_error& bad) {
                    std::string why = bad.what();                   // "--res wants ..."
                    printf("  Needs%s\n", why.substr(why.find(" wants") + 6).c_str());
                }
            }
        } else {
            puts("  Type a number from 1 to 6, or just press Enter.");
        }
    }
}

}  // namespace

bool ask_everything(Options& o) try {
    if (o.in.empty()) choose_media(o);
    choose_scaling(o);
    choose_extras(o);
    puts("");
    return true;
} catch (Quit) {
    return false;
}
