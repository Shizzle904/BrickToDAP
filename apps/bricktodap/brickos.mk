# BrickToDAP Desktop Shell + Boot Escape Checker (Phase 2)
# ZERO -lasound allowed in bricktodap or brick_boot_check!

SHELL_BIN := $(OUT_DIR)/bin/bricktodap
BOOT_BIN  := $(OUT_DIR)/bin/brick_boot_check
DIST_DIR  := $(OUT_DIR)/dist/BrickToDAP
MOD_DIR   := $(ROOT_DIR)/apps/bricktodap

CFLAGS := $(BASE_CFLAGS) \
	-I$(MOD_DIR)/src \
	-I$(ROOT_DIR)/libs/brick_platform/include \
	-I$(ROOT_DIR)/libs/brick_ui/include \
	-I$(ROOT_DIR)/libs/brick_ipc/include

UI_LIBS := $(OUT_DIR)/lib/libbrick_ui.a \
	$(OUT_DIR)/lib/libbrick_platform.a \
	$(OUT_DIR)/lib/libbrick_ipc.a \
	-lSDL2_ttf -lSDL2 -lm -lpthread

PLAT_LIBS := $(OUT_DIR)/lib/libbrick_platform.a -lpthread

SHELL_SRCS := \
	$(MOD_DIR)/src/main.c \
	$(MOD_DIR)/src/home_view.c \
	$(MOD_DIR)/src/home_cards.c \
	$(MOD_DIR)/src/app_registry.c

SHELL_OBJS := \
	$(OBJ_DIR)/main.o \
	$(OBJ_DIR)/home_view.o \
	$(OBJ_DIR)/home_cards.o \
	$(OBJ_DIR)/app_registry.o

BOOT_OBJ := $(OBJ_DIR)/boot_check.o

# Installer step list: framebuffer only, no libraries
INSTUI_BIN := $(OUT_DIR)/bin/brick_install_ui
INSTUI_OBJ := $(OBJ_DIR)/install_ui.o

.PHONY: all package clean

all: $(SHELL_BIN) $(BOOT_BIN) $(INSTUI_BIN) package

$(INSTUI_BIN): $(INSTUI_OBJ)
	@mkdir -p $(dir $@)
	$(CC) $(INSTUI_OBJ) -o $@
	$(STRIP) $@
	@echo "[ELF] Built $@"

$(SHELL_BIN): $(SHELL_OBJS) $(OUT_DIR)/lib/libbrick_ui.a $(OUT_DIR)/lib/libbrick_platform.a $(OUT_DIR)/lib/libbrick_ipc.a
	@mkdir -p $(dir $@)
	$(CC) $(SHELL_OBJS) $(UI_LIBS) -o $@
	$(STRIP) $@
	@echo "[ELF] Built $@"

$(BOOT_BIN): $(BOOT_OBJ) $(OUT_DIR)/lib/libbrick_platform.a
	@mkdir -p $(dir $@)
	$(CC) $(BOOT_OBJ) $(PLAT_LIBS) -o $@
	$(STRIP) $@
	@echo "[ELF] Built $@"

$(OBJ_DIR)/install_ui.o: $(MOD_DIR)/src/install_text.h

$(OBJ_DIR)/%.o: $(MOD_DIR)/src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

package: $(SHELL_BIN) $(BOOT_BIN) $(INSTUI_BIN)
	@rm -rf $(DIST_DIR)
	@mkdir -p $(DIST_DIR)/themes $(DIST_DIR)/fonts $(DIST_DIR)/scripts $(DIST_DIR)/certs
	@cp $(SHELL_BIN) $(DIST_DIR)/bricktodap
	@cp $(BOOT_BIN) $(DIST_DIR)/brick_boot_check
	@cp $(INSTUI_BIN) $(DIST_DIR)/brick_install_ui
	@chmod +x $(DIST_DIR)/brick_install_ui
	@cp $(MOD_DIR)/pkg/launch.sh $(DIST_DIR)/launch.sh
	@cp $(MOD_DIR)/pkg/config.json $(DIST_DIR)/config.json
	@cp -r $(ROOT_DIR)/shared/themes/* $(DIST_DIR)/themes/
	@cp $(ROOT_DIR)/shared/fonts/* $(DIST_DIR)/fonts/
	@cp $(ROOT_DIR)/shared/certs/cacert.pem $(DIST_DIR)/certs/cacert.pem
	@cp $(ROOT_DIR)/shared/scripts/*.sh $(DIST_DIR)/scripts/
	@chmod +x $(DIST_DIR)/bricktodap $(DIST_DIR)/brick_boot_check $(DIST_DIR)/launch.sh $(DIST_DIR)/scripts/*.sh
	@echo "[PKG] Staged $(DIST_DIR)"

clean:
	rm -f $(SHELL_OBJS) $(BOOT_OBJ) $(INSTUI_OBJ) $(SHELL_BIN) $(BOOT_BIN) $(INSTUI_BIN)
