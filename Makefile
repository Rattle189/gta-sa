CC ?= gcc
CXX ?= g++
DXVK = third_party/dxvk-native-3.1.1/usr
PKG_DEPS = sdl3 freetype2 fontconfig
LIBS ?= -lSDL3 -lvorbisfile $(shell pkg-config --libs freetype2 fontconfig)
CFLAGS = $(shell pkg-config --cflags $(PKG_DEPS)) -O2 -g -march=x86-64 -mtune=generic -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -fno-stack-protector -pthread
OBJ = build/main.o build/dirs.o build/lowmem.o build/module.o build/winx.o build/bass.o build/ucrt.o build/net.o build/curl.o build/gdi.o build/compat.o build/gl9.o build/steam.o build/win32.o build/sync.o build/user.o build/com.o build/dx.o build/dsound.o build/vorbis.o build/dx9.o build/thunk.o

# BUNDLE=0 leaves the DXVK libraries out of the program; it then looks for them in third_party beside itself.
BUNDLE ?= 1
ifeq ($(BUNDLE),1)
BUNDLE_OBJ = build/bundle.o
endif

# A d3dx9_43.dll built by Wine (LGPL) that lies in third_party/dx9 is packed in as well, for mods with their own
# shaders. D3DX=/path/to/d3dx9_43.dll names one elsewhere, D3DX=none leaves it out. Without it gta_sa looks for
# the file at run time (beside the mod, SA_D3DX_LIB, Wine's folders).
D3DX ?= $(wildcard third_party/dx9/d3dx9_43.dll)
ifeq ($(D3DX),none)
override D3DX =
endif
ifneq ($(D3DX),)
D3DX_OBJ = build/d3dx.o
# Wine's HLSL compiler from the same folder goes in with it, for mods that compile shaders at start-up.
D3DC := $(wildcard $(dir $(D3DX))d3dcompiler_43.dll)
WINED3D := $(wildcard $(dir $(D3DX))wined3d.dll)
ifneq ($(D3DC),)
ifneq ($(WINED3D),)
D3DC_FLAGS = -DD3DC_FILE='"$(D3DC)"' -DWINED3D_FILE='"$(WINED3D)"'
D3DC_FILES = $(D3DC) $(WINED3D)
endif
endif
endif

all: gta_sa

# One file: the loader, by default with the three DXVK libraries and their licence notices inside.
gta_sa: $(OBJ) $(BUNDLE_OBJ) $(D3DX_OBJ) build/bundle-$(BUNDLE)-$(if $(D3DX),d,n).stamp
	$(CXX) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(BUNDLE_OBJ) $(D3DX_OBJ) $(LIBS) -ldl -lm
	@# Some distributions (CachyOS's v3/v4 editions) stamp every program they link with "needs a recent
	@# processor", although this code uses nothing beyond plain x86-64. Drop the stamp so the program
	@# is not refused on older processors because of where it was built.
	-objcopy --remove-section=.note.gnu.property $@
build/bundle-$(BUNDLE)-$(if $(D3DX),d,n).stamp:
	@mkdir -p build
	@rm -f build/bundle-*.stamp
	@touch $@
build/notices.txt: tools/NOTICES.txt
	@mkdir -p build
	cat tools/NOTICES.txt third_party/dxvk-native-3.1.1/usr/include/dxvk/README.md third_party/dxvk-native-3.1.1/usr/include/dxvk/COPYING.MinGW-w64.txt > $@
build/d3dx.o: src/d3dx.S tools/d3dx-notice.sh $(D3DX) $(D3DC_FILES)
	@mkdir -p build
	tools/d3dx-notice.sh "$(D3DX)" $(D3DC_FILES) > build/d3dx-notice.txt
	$(CC) -c -DD3DX_FILE='"$(D3DX)"' $(D3DC_FLAGS) -o $@ src/d3dx.S
build/bundle.o: src/bundle.S build/notices.txt
	$(CC) -c -o $@ $<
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
	rm -rf build gta_sa sa-loader gta_sa_x86_64

.PHONY: all clean
