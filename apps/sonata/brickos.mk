# BrickToDAP App: SonataBrick Hi-Res DAP Player (Phase 4)

APP_BIN  := $(OUT_DIR)/bin/vibe
DIST_DIR := $(OUT_DIR)/dist/Apps/SonataBrick
MOD_DIR  := $(ROOT_DIR)/apps/sonata

CROSS_INC := $(filter -I%,$(BASE_CFLAGS)) $(filter -DBRICK_%,$(BASE_CFLAGS))

CFLAGS := -O2 -pthread -D_REENTRANT \
	-Wall -Wno-unused-parameter -Wno-unused-result -Werror=format-security \
	-D_FORTIFY_SOURCE=2 -fstack-protector-strong \
	-ffunction-sections -fdata-sections \
	-I$(MOD_DIR)/src \
	-I$(ROOT_DIR)/libs/brick_audio \
	-I$(ROOT_DIR)/libs/brick_audio/include \
	-I$(ROOT_DIR)/libs/brick_platform/include \
	-I$(ROOT_DIR)/libs/brick_ui/include \
	-I$(ROOT_DIR)/libs/brick_ipc/include \
	-I$(DEPS)/include \
	$(CROSS_INC)

SRCS := $(sort $(wildcard \
	$(MOD_DIR)/src/*.c \
	$(MOD_DIR)/src/app/*.c \
	$(MOD_DIR)/src/browse/*.c \
	$(MOD_DIR)/src/dl/*.c \
	$(MOD_DIR)/src/engine/*.c \
	$(MOD_DIR)/src/library/*.c \
	$(MOD_DIR)/src/screens/*.c \
	$(MOD_DIR)/src/ui/*.c \
	$(MOD_DIR)/src/usbaudio/*.c))
OBJS := $(patsubst $(MOD_DIR)/src/%.c,$(OBJ_DIR)/%.o,$(SRCS))

LDFLAGS := -L$(DEPS)/lib -Wl,--gc-sections -Wl,--wrap=fcntl64 -static-libstdc++ -static-libgcc
LIBS := $(OUT_DIR)/lib/libbrick_audio.a \
	$(OUT_DIR)/lib/libbrick_ui.a \
	$(OUT_DIR)/lib/libbrick_platform.a \
	$(OUT_DIR)/lib/libbrick_ipc.a \
	-lavformat -lavcodec -lswscale -lswresample -lavutil -lsoxr -lr8brain -lz \
	-lSDL2_ttf -lSDL2 -lm -lpthread -ldl

.PHONY: all package clean

all: $(APP_BIN) package

$(APP_BIN): $(OBJS) $(OUT_DIR)/lib/libbrick_audio.a $(OUT_DIR)/lib/libbrick_ui.a $(OUT_DIR)/lib/libbrick_platform.a $(OUT_DIR)/lib/libbrick_ipc.a
	@mkdir -p $(dir $@)
	$(CXX) $(OBJS) -o $@ $(LDFLAGS) $(LIBS)
	$(STRIP) $@
	@echo "[ELF] Built $@"

# Tube H2 runs per sample in the decoder thread: -O3 + A53 scheduling measured ~18% faster
# on the Brick (no fast-math, so the arithmetic is unchanged).
$(OBJ_DIR)/engine/tube_h2.o: CFLAGS += -O3 -mcpu=cortex-a53

$(OBJ_DIR)/%.o: $(MOD_DIR)/src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

package: $(APP_BIN)
	@rm -rf $(DIST_DIR)
	@mkdir -p $(DIST_DIR)
	@cp $(APP_BIN) $(DIST_DIR)/vibe
	@cp $(MOD_DIR)/pkg/launch.sh $(DIST_DIR)/launch.sh
	@cp $(MOD_DIR)/pkg/ctl.sh $(DIST_DIR)/ctl.sh
	@cp $(MOD_DIR)/pkg/config.json $(DIST_DIR)/config.json
	@cp $(MOD_DIR)/pkg/buttons.ini $(DIST_DIR)/buttons.ini.dist
	@cp $(MOD_DIR)/pkg/icon.png $(DIST_DIR)/icon.png
	@cp $(MOD_DIR)/pkg/themes.ini $(DIST_DIR)/themes.ini.dist
	@cp $(ROOT_DIR)/shared/scripts/usbmusic.sh $(DIST_DIR)/usbmusic.sh
	@chmod 0755 $(DIST_DIR)/vibe $(DIST_DIR)/launch.sh $(DIST_DIR)/ctl.sh $(DIST_DIR)/usbmusic.sh
	@echo "[PKG] Staged $(DIST_DIR)"
