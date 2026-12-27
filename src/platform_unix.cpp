// Linux and macOS.
#include "platform.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>

#ifdef __APPLE__
#include <sys/sysctl.h>
#endif
#include <sys/wait.h>
#include <unistd.h>

#ifdef __APPLE__
const char* const kInstallHint = "images need imagemagick, videos need ffmpeg (brew install imagemagick ffmpeg)";
#else
const char* const kInstallHint = "images need imagemagick, videos need ffmpeg (sudo pacman -S imagemagick ffmpeg)";
#endif

[[noreturn]] static void exec(std::vector<std::string>& args) {
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    execvp(argv[0], argv.data());
    _exit(127);
}
static int wait_exit(pid_t pid) {
    int st;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
}

struct Pipe::Impl { pid_t pid; FILE* file; };

Pipe::Pipe(std::vector<std::string> args) {
    int fd[2];
    if (pipe(fd)) throw std::runtime_error("pipe failed");
    pid_t pid = fork();
    if (pid < 0) throw std::runtime_error("fork failed");
    if (!pid) {
        dup2(fd[1], 1);
        close(fd[0]);
        close(fd[1]);
        exec(args);
    }
    close(fd[1]);
    impl = new Impl{pid, fdopen(fd[0], "rb")};
}
size_t Pipe::read(char* to, size_t n) { return fread(to, 1, n, impl->file); }
int Pipe::finish() {
    if (impl) {
        fclose(impl->file);
        status = wait_exit(impl->pid);
        delete impl;
        impl = nullptr;
    }
    return status;
}

int run_program(std::vector<std::string> args) {
    pid_t pid = fork();
    if (pid < 0) throw std::runtime_error("fork failed");
    if (!pid) exec(args);
    return wait_exit(pid);
}

bool system_image(const std::string&, std::vector<char>&, uint32_t&, uint32_t&) { return false; }
std::vector<std::string> magick_names() { return {"magick", "convert"}; }
bool prefer_ffmpeg() { return false; }

void setup_console() {}
bool read_line(std::string& line) { return bool(std::getline(std::cin, line)); }

std::string qemu_program() { return "qemu-system-x86_64"; }
#ifdef __APPLE__
// Only Intel Macs can run PC code directly; Apple silicon has to emulate it.
std::string qemu_accel() {
#ifdef __x86_64__
    int on = 0;
    size_t size = sizeof on;
    if (!sysctlbyname("kern.hv_support", &on, &size, nullptr, 0) && on) return "hvf";
#endif
    return "tcg";
}
#else
std::string qemu_accel() { return access("/dev/kvm", R_OK | W_OK) == 0 ? "kvm" : "tcg"; }
#endif

// Whichever sound system is running here and QEMU supports.
std::string qemu_audio() {
    Pipe p({qemu_program(), "-audiodev", "help"});
    std::string known(4096, 0);
    known.resize(p.read(known.data(), known.size()));
    const char* dir = getenv("XDG_RUNTIME_DIR");
    std::string run = dir ? dir : "/nonexistent";
    auto usable = [&](const char* name, const std::string& path) {
        return known.find("\n" + std::string(name) + "\n") != std::string::npos && std::filesystem::exists(path);
    };
    if (usable("coreaudio", "/")) return "coreaudio";
    if (usable("pipewire", run + "/pipewire-0")) return "pipewire";
    if (usable("pa", run + "/pulse/native")) return "pa";
    if (usable("alsa", "/dev/snd")) return "alsa";
    return "none";
}
