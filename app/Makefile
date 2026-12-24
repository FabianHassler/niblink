# niblink desktop program: libniblink + CLI. Plain cc, C99, libc only; all output in build/.
CC     ?= cc
CFLAGS ?= -O2
override CFLAGS += -std=c99 -Wall -Wextra -Ilibniblink -I$(B) -I../srv/obj   # (srv/obj/nldbg.h: generated there)
# Linux: -std=c99 hides the POSIX parts of libc (ptys, clock_gettime, realpath ...) without this
ifeq ($(shell uname -s),Linux)
override CFLAGS += -D_DEFAULT_SOURCE -D_XOPEN_SOURCE=700   # (glibc: posix_openpt & co. need X/Open)
override CFLAGS += -Wno-format-truncation   # (status texts cut on purpose)
GUILIBS = -lm   # (glibc: the math functions Nuklear uses are in libm)
endif
B      = build
-include local.mk     # own settings (not in git), e.g. SDL3_STATIC = /path/to/slim/sdl3
# the code objects; NAME.sx.hex / NAME.49.hex only for the models in MODELS
HEX    = $(filter-out $(foreach m,$(filter-out $(MODELS),sx 49),%.$(m).hex),$(wildcard ../srv/obj/*.hex))
LIBSRC = libniblink/nl_util.c libniblink/nl_f3.c libniblink/nl_hp.c libniblink/nl_zip.c libniblink/nl_sat.c libniblink/nl_cyc.c libniblink/nl_dbg.c libniblink/nl_sym.c libniblink/nl_kermit.c libniblink/nl_model.c libniblink/nl_port_posix.c
# Windows (native MinGW, or a MinGW cross compiler in CC): the Win32 serial port, .exe names
ifneq ($(or $(filter Windows_NT,$(OS)),$(findstring mingw,$(CC))),)
EXE     = .exe
LIBSRC := $(patsubst libniblink/nl_port_posix.c,libniblink/nl_port_win.c,$(LIBSRC))
ifneq ($(findstring mingw,$(CC)),)
AR      = $(patsubst %gcc,%ar,$(CC))
endif
override CFLAGS += -Wno-format-truncation   # (status texts cut on purpose)
GUILIBS = -lshell32
endif
LIBOBJ = $(LIBSRC:libniblink/%.c=$(B)/%.o)

all: $(B)/niblink$(EXE)

gui: $(B)/niblink-gui$(EXE) $(B)/entries.txt

# the debugger's names next to the binary (it looks there and one directory up): build/dbg too
$(B)/entries.txt: entries.txt | $(B)
	cp $< $@

$(B):
	mkdir -p $(B)

# the HP models after the GX, as file suffixes (srv/obj/NAME.sx.hex, srv/niblink.sx.lib): in
# libniblink/nl_model.c's order (its col 1, 2, ..; the GX = col 0)
MODELS = sx 49
LIBS   = ../srv/niblink.lib $(MODELS:%=../srv/niblink.%.lib) ../srv/niblink.gxl.lib   # then GX light (-m gxl)

# the PC code objects of srv/obj as C strings (read only: srv/ is not touched); NL_OBJS: per
# object its name and one string per model (NULL: none for that model)
$(B)/nl_obj.h: $(HEX) Makefile | $(B)
	( for f in $(HEX); do n=$$(basename $$f .hex | tr . _); \
	  printf 'static const char nl_hex_%s[] = "' $$n; tr -d ' \r\n' < $$f; printf '";\n'; done; \
	  printf '#define NL_OBJS'; for f in $(filter-out $(foreach m,$(MODELS),%.$(m).hex),$(HEX)); do n=$$(basename $$f .hex); \
	  printf ' { "%s", { nl_hex_%s' $$n $$n; for m in $(MODELS); do \
	  if [ -f $${f%.hex}.$$m.hex ]; then printf ', nl_hex_%s_%s' $$n $$m; else printf ', NULL'; fi; done; \
	  printf ' } },'; done; printf '\n#define NL_NMODELS %d\n' $(words x $(MODELS)) ) > $@
# the NIBLINK library files (HPHP48-), installed over the HP's Kermit server; NL_LIBS: per model
$(B)/nl_lib.h: $(LIBS) Makefile | $(B)
	( for f in $(LIBS); do n=$$(basename $$f .lib | tr . _); \
	  printf 'static const unsigned char nl_%s[] = {' $$n; od -An -v -tu1 $$f | tr -s ' \n' ',,' | sed 's/^,//;s/,$$//'; \
	  printf '};\n'; done; printf '#define NL_LIBS'; \
	  for f in $(LIBS); do n=$$(basename $$f .lib | tr . _); printf ' { nl_%s, sizeof nl_%s },' $$n $$n; done; \
	  printf '\n' ) > $@
# the icon for the About window: 256 x 256 PNG (icon/mkicon.py averages its 1024 down), as C bytes
$(B)/nl_icon.h: icon/mkicon.py | $(B)
	python3 -B icon/mkicon.py $(B)/icon256.png 256
	( printf 'static const unsigned char nl_icon_png[] = {'; od -An -v -tu1 $(B)/icon256.png | tr -s ' \n' ',,' | sed 's/^,//;s/,$$//'; \
	  printf '};\n' ) > $@
$(B)/nl_model.o: libniblink/nl_model.c libniblink/niblink.h $(B)/nl_lib.h | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/nl_hp.o: libniblink/nl_hp.c libniblink/niblink.h $(B)/nl_obj.h | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<
$(B)/nl_dbg.o: libniblink/nl_dbg.c libniblink/niblink.h ../srv/obj/nldbg.h | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<
$(B)/%.o: libniblink/%.c libniblink/niblink.h | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/libniblink.a: $(LIBOBJ)
	$(AR) rcs $@ $(LIBOBJ)

$(B)/niblink$(EXE): cli/niblink.c $(B)/libniblink.a
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $< $(B)/libniblink.a
# GUI: SDL3 + Nuklear (Nuklear and its renderer in one -w unit; headers in third_party/)
# SDL3 (3.4 or later): pkg-config, or SDL3_DIR = its folder with include/ and lib/ (e.g. the MinGW package)
ifneq ($(SDL3_DIR),)
SDLFLAGS = -I$(SDL3_DIR)/include
SDLLIBS  = -L$(SDL3_DIR)/lib -lSDL3
else
SDLFLAGS = $(shell pkg-config --cflags sdl3)
SDLLIBS  = $(shell pkg-config --libs sdl3)
endif
GUISRC   = gui/gui.c gui/dbgtext.c gui/worker.c gui/hpdir.c gui/hpchar.c $(B)/help.c gui/objview.c gui/restore.c gui/bstore.c gui/theme.c

# the in-program help: generated from the manual (its "help:" sections)
$(B)/help.c: ../docs/manual.md gui/mkhelp.py gui/help.h | $(B)
	python3 -B gui/mkhelp.py ../docs/manual.md $@

$(B)/nk_impl.o: gui/nk_impl.c gui/nkcfg.h | $(B)
	$(CC) -O2 $(filter -m% -f% -O%,$(CFLAGS)) $(ARCHFLAGS) -w -std=c99 -Igui -Ithird_party $(SDLFLAGS) -c -o $@ $<
$(B)/niblink-gui$(EXE): $(GUISRC) gui/dbgtext.h gui/worker.h gui/hpdir.h gui/hpchar.h gui/objview.h gui/restore.h gui/bstore.h gui/theme.h gui/nkcfg.h $(B)/nl_icon.h $(B)/nk_impl.o $(B)/libniblink.a
	$(CC) $(CFLAGS) $(LDFLAGS) -Igui -Ithird_party $(SDLFLAGS) -o $@ $(GUISRC) $(B)/nk_impl.o $(B)/libniblink.a $(SDLLIBS) $(GUILIBS)

# macOS app bundle: SDL3 linked statically from SDL3_STATIC when that exists, else the
# pkg-config SDL3 (then the app needs it installed). SDL3_STATIC = a slim SDL3 for niblink only
# (no audio/power/joystick/GPU/GL; dialogs on for Choose folder; dynamic API off via -D__RESHARPER__, the one switch
# SDL_dynapi.h takes without editing it, so -dead_strip works: binary 1.97 -> 1.06 MB):
#   cmake -S SDL3-3.4.20 -B build-niblink -DCMAKE_BUILD_TYPE=MinSizeRel \
#     -DCMAKE_INSTALL_PREFIX=$$HOME/Documents/hp48/sdl3/niblink -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0 \
#     "-DCMAKE_C_FLAGS=-ffunction-sections -fdata-sections -D__RESHARPER__" \
#     "-DCMAKE_OBJC_FLAGS=-ffunction-sections -fdata-sections -D__RESHARPER__" \
#     -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_TEST_LIBRARY=OFF -DSDL_GPU=OFF -DSDL_CAMERA=OFF \
#     -DSDL_JOYSTICK=OFF -DSDL_HAPTIC=OFF -DSDL_HIDAPI=OFF -DSDL_SENSOR=OFF -DSDL_TRAY=OFF \
#     -DSDL_VULKAN=OFF -DSDL_OPENGL=OFF -DSDL_OPENGLES=OFF -DSDL_AUDIO=OFF -DSDL_DIALOG=ON \
#     -DSDL_POWER=OFF -DSDL_OFFSCREEN=OFF -DSDL_DUMMYVIDEO=ON
#   cmake --build build-niblink && cmake --install build-niblink
# (dummy video stays in for the headless tests: 864 bytes)
APPNAME     ?= NibLink
VERSION     ?= 1.0
SDL3_STATIC ?=
APPSDL      = $(if $(wildcard $(SDL3_STATIC)/lib/libSDL3.a),PKG_CONFIG_PATH=$(SDL3_STATIC)/lib/pkgconfig PKG_CONFIG_LIBDIR=$(SDL3_STATIC)/lib/pkgconfig,)
APP         = $(B)/$(APPNAME).app
ARCHFLAGS   ?=     # e.g. -arch arm64 -arch x86_64: a universal app (the SDL3 must be one too)
MACFLAGS    = -mmacosx-version-min=11.0 -Os -ffunction-sections -fdata-sections -flto

$(B)/niblink.icns: icon/mkicon.py | $(B)
	python3 -B icon/mkicon.py $(B)/niblink.png
	rm -rf $(B)/niblink.iconset && mkdir $(B)/niblink.iconset
	for s in 16 32 128 256 512; do \
	  sips -z $$s $$s $(B)/niblink.png --out $(B)/niblink.iconset/icon_$${s}x$${s}.png >/dev/null; \
	  sips -z $$((2*s)) $$((2*s)) $(B)/niblink.png --out $(B)/niblink.iconset/icon_$${s}x$${s}@2x.png >/dev/null; \
	done
	iconutil -c icns -o $@ $(B)/niblink.iconset

app: $(B)/niblink.icns
	rm -rf $(B)/app-obj && mkdir -p $(B)/app-obj
	$(MAKE) B=$(B)/app-obj CFLAGS="$(MACFLAGS) $(ARCHFLAGS)" LDFLAGS="-Wl,-dead_strip,-x,-S" \
	  SDLFLAGS="$$($(APPSDL) pkg-config --cflags sdl3)" SDLLIBS="$$($(APPSDL) pkg-config --libs sdl3)" \
	  $(B)/app-obj/niblink-gui
	rm -rf $(APP) && mkdir -p $(APP)/Contents/MacOS $(APP)/Contents/Resources
	cp $(B)/app-obj/niblink-gui $(APP)/Contents/MacOS/$(APPNAME)
	strip -x $(APP)/Contents/MacOS/$(APPNAME)
	cp $(B)/niblink.icns $(APP)/Contents/Resources/
	cp entries.txt $(APP)/Contents/Resources/    # debugger names
	printf '%s\n' '<?xml version="1.0" encoding="UTF-8"?>' \
	  '<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">' \
	  '<plist version="1.0"><dict>' \
	  '<key>CFBundleName</key><string>$(APPNAME)</string>' \
	  '<key>CFBundleDisplayName</key><string>$(APPNAME)</string>' \
	  '<key>CFBundleExecutable</key><string>$(APPNAME)</string>' \
	  '<key>CFBundleIdentifier</key><string>niblink</string>' \
	  '<key>CFBundleIconFile</key><string>niblink.icns</string>' \
	  '<key>CFBundlePackageType</key><string>APPL</string>' \
	  '<key>CFBundleShortVersionString</key><string>$(VERSION)</string>' \
	  '<key>CFBundleVersion</key><string>$(VERSION)</string>' \
	  '<key>LSMinimumSystemVersion</key><string>11.0</string>' \
	  '<key>NSHighResolutionCapable</key><true/>' \
	  '</dict></plist>' > $(APP)/Contents/Info.plist
	codesign -s - --force $(APP) 2>/dev/null || true
	@otool -L $(APP)/Contents/MacOS/$(APPNAME) | grep -i sdl || echo "SDL3: static"
	@du -sh $(APP)

clean:
	rm -rf $(B)

.PHONY: all gui app clean

-include test/test.mk
