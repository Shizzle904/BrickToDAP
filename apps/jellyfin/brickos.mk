# BrickToDAP App: Jellyfin Client (Phase 4 / Milestone M3)

APP_BIN  := $(OUT_DIR)/bin/jellyfin
DIST_DIR := $(OUT_DIR)/dist/Apps/Jellyfin
MOD_DIR  := $(ROOT_DIR)/apps/jellyfin

CROSS_INC := $(filter -I%,$(BASE_CFLAGS)) $(filter -DBRICK_%,$(BASE_CFLAGS))

CFLAGS := -O2 -pthread -D_REENTRANT \
	-Wall -Wno-unused-parameter -Wno-unused-result -Werror=format-security \
	-D_FORTIFY_SOURCE=2 -fstack-protector-strong \
	-ffunction-sections -fdata-sections \
	-I$(MOD_DIR)/src \
	-I$(ROOT_DIR)/libs/brick_http \
	-I$(ROOT_DIR)/libs/brick_audio \
	-I$(ROOT_DIR)/libs/brick_audio/include \
	-I$(ROOT_DIR)/libs/brick_audio/oversample \
	-I$(ROOT_DIR)/libs/brick_platform/include \
	-I$(ROOT_DIR)/libs/brick_ui/include \
	-I$(ROOT_DIR)/libs/brick_ipc/include \
	-I$(DEPS)/include \
	$(CROSS_INC)

SRCS := $(filter-out $(MOD_DIR)/src/test_api.c,$(sort $(wildcard $(MOD_DIR)/src/*.c)))
OBJS := $(patsubst $(MOD_DIR)/src/%.c,$(OBJ_DIR)/%.o,$(SRCS)) $(OBJ_DIR)/http.o

LDFLAGS := -L$(DEPS)/lib -Wl,--gc-sections -Wl,--wrap=fcntl64
LIBS := $(OUT_DIR)/lib/libbrick_audio.a \
	$(OUT_DIR)/lib/libbrick_ui.a \
	$(OUT_DIR)/lib/libbrick_platform.a \
	$(OUT_DIR)/lib/libbrick_ipc.a \
	-lSDL2_ttf -lSDL2 -lGLESv2 -lz -lm -lpthread -ldl

.PHONY: all package clean

all: $(APP_BIN) package

$(APP_BIN): $(OBJS) \
		$(OUT_DIR)/lib/libbrick_audio.a \
		$(OUT_DIR)/lib/libbrick_ui.a \
		$(OUT_DIR)/lib/libbrick_platform.a \
		$(OUT_DIR)/lib/libbrick_ipc.a
	@mkdir -p $(dir $@)
	$(CC) $(OBJS) -o $@ $(LDFLAGS) $(LIBS)
	$(STRIP) $@
	@echo "[ELF] Built $@"

$(OBJ_DIR)/%.o: $(MOD_DIR)/src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ_DIR)/http.o: $(ROOT_DIR)/libs/brick_http/http.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

package: $(APP_BIN)
	@rm -rf $(DIST_DIR)
	@mkdir -p $(DIST_DIR)
	@cp $(APP_BIN) $(DIST_DIR)/jellyfin
	@cp $(MOD_DIR)/pkg/launch.sh $(DIST_DIR)/launch.sh
	@cp $(MOD_DIR)/pkg/config.json $(DIST_DIR)/config.json
	@cp $(MOD_DIR)/pkg/buttons.ini $(DIST_DIR)/buttons.ini
	@cp $(MOD_DIR)/pkg/config.ini.example $(DIST_DIR)/config.ini.example
	@cp $(MOD_DIR)/pkg/icon.png $(DIST_DIR)/icon.png
	@cp -R $(MOD_DIR)/pkg/shaders $(DIST_DIR)/shaders
	@chmod 0755 $(DIST_DIR)/jellyfin $(DIST_DIR)/launch.sh
	@echo "[PKG] Staged $(DIST_DIR)"

clean:
	@rm -rf $(OBJ_DIR) $(APP_BIN) $(DIST_DIR)
