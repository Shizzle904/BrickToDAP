# Kikoeru LAN Audio Player (BrickOS / Trimui Brick)
# Links shared libbrick_audio, libbrick_ui, libbrick_platform, libbrick_ipc

APP_BIN  := $(OUT_DIR)/bin/kikoeru
DIST_DIR := $(OUT_DIR)/dist/Apps/Kikoeru
MOD_DIR  := $(ROOT_DIR)/apps/kikoeru

CFLAGS := $(BASE_CFLAGS) \
	-I$(MOD_DIR)/src \
	-I$(ROOT_DIR)/libs/brick_http \
	-I$(ROOT_DIR)/libs/brick_platform/include \
	-I$(ROOT_DIR)/libs/brick_ui/include \
	-I$(ROOT_DIR)/libs/brick_audio/include \
	-I$(ROOT_DIR)/libs/brick_audio/oversample \
	-I$(ROOT_DIR)/libs/brick_ipc/include \
	-I$(DEPS)/include

APP_LIBS := \
	$(OUT_DIR)/lib/libbrick_audio.a \
	$(OUT_DIR)/lib/libbrick_ui.a \
	$(OUT_DIR)/lib/libbrick_platform.a \
	$(OUT_DIR)/lib/libbrick_ipc.a \
	-L$(DEPS)/lib -lsoxr -lr8brain -lSDL2_ttf -lSDL2 -lz -lm -lpthread -ldl \
	-Wl,--wrap=fcntl64 -static-libstdc++ -static-libgcc

SRCS := \
	$(MOD_DIR)/src/main.c \
	$(MOD_DIR)/src/platform_brick.c \
	$(MOD_DIR)/src/ui_bridge.c \
	$(MOD_DIR)/src/ui_opt_popup.c \
	$(MOD_DIR)/src/scr_hw.c \
	$(MOD_DIR)/src/scr_sound.c \
	$(MOD_DIR)/src/sound.c \
	$(MOD_DIR)/src/snd_ovr.c \
	$(MOD_DIR)/src/audio_ipc.c \
	$(MOD_DIR)/src/kikoeru.c \
	$(MOD_DIR)/src/engine.c \
	$(MOD_DIR)/src/download.c

OBJS := $(patsubst $(MOD_DIR)/src/%.c,$(OBJ_DIR)/%.o,$(SRCS)) $(OBJ_DIR)/http.o

LIB_DEPS := \
	$(OUT_DIR)/lib/libbrick_audio.a \
	$(OUT_DIR)/lib/libbrick_ui.a \
	$(OUT_DIR)/lib/libbrick_platform.a \
	$(OUT_DIR)/lib/libbrick_ipc.a

.PHONY: all package clean

all: $(APP_BIN) package

$(APP_BIN): $(OBJS) $(LIB_DEPS)
	@mkdir -p $(dir $@)
	$(CXX) $(OBJS) $(APP_LIBS) -o $@
	$(STRIP) $@
	@echo "[ELF] Built $@"

$(OBJ_DIR)/%.o: $(MOD_DIR)/src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ_DIR)/http.o: $(ROOT_DIR)/libs/brick_http/http.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

package: $(APP_BIN)
	@mkdir -p $(DIST_DIR)
	@cp $(APP_BIN) $(DIST_DIR)/kikoeru
	@cp $(MOD_DIR)/pkg/launch.sh $(DIST_DIR)/launch.sh
	@cp $(MOD_DIR)/pkg/config.json $(DIST_DIR)/config.json
	@cp $(MOD_DIR)/pkg/config.ini.example $(DIST_DIR)/config.ini.example
	@cp $(MOD_DIR)/pkg/buttons.ini $(DIST_DIR)/buttons.ini
	@cp $(MOD_DIR)/pkg/icon.png $(DIST_DIR)/icon.png
	@chmod +x $(DIST_DIR)/kikoeru $(DIST_DIR)/launch.sh
	@echo "[PKG] Staged $(DIST_DIR) (preserved config.ini, kikoeru.cfg, resume.json, downloads/, cache/, bin/ffmpeg)"

clean:
	rm -f $(OBJS) $(APP_BIN)
