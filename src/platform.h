// What differs between Linux and Windows.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Runs a program without a shell and streams its output.
class Pipe {
public:
    explicit Pipe(std::vector<std::string> args);
    ~Pipe() { finish(); }
    Pipe(const Pipe&) = delete;
    size_t read(char* to, size_t n);
    int finish();             // exit status, 127 if it could not start; stops it if still writing
private:
    struct Impl;
    Impl* impl;
    int status = 0;
};

// Reads an image with the system's own decoder into packed R,G,B, transparency
// on black. Returns false if there is none or it does not know the format.
bool system_image(const std::string& file, std::vector<char>& rgb, uint32_t& w, uint32_t& h);

// Command line that starts ImageMagick, by order of preference.
std::vector<std::string> magick_names();
bool prefer_ffmpeg();         // try ffmpeg before ImageMagick for still images?

void setup_console();
bool read_line(std::string& line);   // from the keyboard; false at the end of input

std::string qemu_program();
std::string qemu_accel();
std::string qemu_audio();     // sound backend, or "none"
int run_program(std::vector<std::string> args);   // in the foreground; 127 if it could not start
extern const char* const kInstallHint;
