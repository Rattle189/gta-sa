CC ?= gcc
CXX ?= g++
DXVK = third_party/dxvk-native-3.1.1/usr
PKG_DEPS = sdl3 freetype2 fontconfig
LIBS ?= -lSDL3 -lvorbisfile $(shell pkg-config --libs freetype2 fontconfig)
CFLAGS = $(shell pkg-config --cflags $(PKG_DEPS)) -O2 -g -march=x86-64 -mtune=generic -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -fno-stack-protector -pthread
OBJ = build/main.o build/lowmem.o build/module.o build/winx.o build/bass.o build/ucrt.o build/net.o build/gdi.o build/compat.o build/gl9.o build/steam.o build/win32.o build/sync.o build/user.o build/com.o build/dx.o build/dsound.o build/vorbis.o build/dx9.o build/thunk.o

all: sa-loader gta_sa_x86_64 gta_sa

gta_sa_x86_64: src/launcher.c
	$(CC) -O2 -Wall -march=x86-64 -mtune=generic -o $@ $<
	-objcopy --remove-section=.note.gnu.property $@

# One file to carry around: the loader with the three DXVK libraries and their licence notices inside.
gta_sa: $(OBJ) build/bundle.o
	$(CXX) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) build/bundle.o $(LIBS) -ldl -lm
	-objcopy --remove-section=.note.gnu.property $@
build/notices.txt: tools/NOTICES.txt
	@mkdir -p build
	cat tools/NOTICES.txt third_party/dxvk-native-3.1.1/usr/include/dxvk/README.md third_party/dxvk-native-3.1.1/usr/include/dxvk/COPYING.MinGW-w64.txt > $@
build/bundle.o: src/bundle.S build/notices.txt
	$(CC) -c -o $@ $<

sa-loader: $(OBJ)
	$(CXX) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(LIBS) -ldl -lm
	@# Some distributions (CachyOS's v3/v4 editions) stamp every program they link with "needs a recent
	@# processor", although this code uses nothing beyond plain x86-64. Drop the stamp so the program
	@# is not refused on older processors because of where it was built.
	-objcopy --remove-section=.note.gnu.property $@
build/%.o: src/%.c src/loader.h
	@mkdir -p build
	$(CC) $(CFLAGS) -c -o $@ $<
build/d3d9_table.inc: tools/gen_d3d9.py
	@mkdir -p build
	python3 tools/gen_d3d9.py $(DXVK)/include/dxvk/d3d9.h > $@
build/gl9_stubs.inc: tools/gen_gl9_stubs.py
	@mkdir -p build
	python3 tools/gen_gl9_stubs.py $(DXVK)/include/dxvk/d3d9.h $@
build/gl9.o: src/gl9.cpp src/loader.h build/gl9_stubs.inc src/gl9_shader.h
	$(CXX) $(CFLAGS) -std=c++17 -Wno-attributes -Ibuild -I$(DXVK)/include/dxvk -c -o $@ $<
build/dx9.o: src/dx9.cpp src/loader.h build/d3d9_table.inc
	$(CXX) $(CFLAGS) -std=c++17 -Wno-attributes -Ibuild -I$(DXVK)/include/dxvk -c -o $@ $<
build/%.o: src/%.S
	@mkdir -p build
	$(CC) -c -o $@ $<
clean:
	rm -rf build sa-loader gta_sa_x86_64

.PHONY: all clean
