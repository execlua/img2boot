# Order: kernel -> 512-byte boot sector (needs the kernel size) -> img2boot
CXX    ?= g++
# macOS has no tools for PC boot code, so there the kernel needs Homebrew's cross-compiler.
ifeq ($(shell uname),Darwin)
KCXX   ?= x86_64-elf-g++
CROSS  ?= x86_64-elf-
APPLE  := -arch arm64 -arch x86_64 -mmacosx-version-min=11.0
# The linker only signs the arm64 half. This needs no Apple account.
SIGN    = codesign --force --sign - $@
else
KCXX   ?= $(CXX)
endif
KFLAGS := -m32 -march=i686 -O2 -std=c++20 -Wall -Wextra -ffreestanding -fno-pic -fno-pie \
          -fno-stack-protector -fno-exceptions -fno-rtti -fno-asynchronous-unwind-tables \
          -fno-threadsafe-statics -fcf-protection=none  --param=min-pagesize=0
SRC    := src/main.cpp src/options.cpp src/menu.cpp
APP    := $(SRC) src/options.h src/platform.h boot/header.h build/boot.bin build/kernel.bin
AFLAGS := -O2 -std=c++20 -Wall -Wextra
MINGW  ?= x86_64-w64-mingw32-

img2boot: $(APP) src/platform_unix.cpp
	$(CXX) $(AFLAGS) $(APPLE) $(SRC) src/platform_unix.cpp -o $@ $(LDFLAGS)
	$(SIGN)

# Cross-compiled: needs mingw-w64-gcc. The result has no DLLs to ship.
img2boot.exe: $(APP) src/platform_windows.cpp src/windows.rc src/windows.manifest
	$(MINGW)windres src/windows.rc build/windows.o
	$(MINGW)g++ $(AFLAGS) $(SRC) src/platform_windows.cpp build/windows.o -o $@ -static -s -lole32 -loleaut32 -lwindowscodecs -luuid -lwinmm

build/boot.bin: boot/boot.asm build/kernel.bin
	nasm -f bin -DKERNEL_SECTORS=$$(( ($$(wc -c < build/kernel.bin) + 511) / 512 )) $< -o $@

build/kernel.bin: build/kernel.elf
	$(CROSS)objcopy -O binary $< $@

build/kernel.elf: boot/kernel.ld build/entry.o build/kernel.o build/video.o build/audio.o
	$(CROSS)ld -m elf_i386 -nostdlib -z noexecstack --no-warn-rwx-segments -T $^ -o $@

build/entry.o: boot/entry.asm | build
	nasm -f elf32 $< -o $@

build/kernel.o: boot/kernel.cpp boot/kernel.h boot/header.h | build
	$(KCXX) $(KFLAGS) -c $< -o $@

build/audio.o: boot/audio.cpp boot/kernel.h boot/header.h | build
	$(KCXX) $(KFLAGS) -c $< -o $@

# Only the video player needs SSE2; still images boot on any 686.
build/video.o: boot/video.cpp boot/kernel.h boot/header.h | build
	$(KCXX) $(KFLAGS) -O3 -msse2 -mincoming-stack-boundary=2 -c $< -o $@

build:
	mkdir -p $@

clean:
	rm -rf build img2boot img2boot.exe
.PHONY: clean
