# BrickBootBoost: standalone themed UI for reversible stock OS boot optimizations.
# ZERO -lasound.

APP_BIN  := $(OUT_DIR)/bin/brick_bootboost
DIST_DIR := $(OUT_DIR)/dist/Apps/BrickBootBoost
MOD_DIR  := $(ROOT_DIR)/apps/bootboost

CFLAGS := $(BASE_CFLAGS) \
	-I$(MOD_DIR)/src \
	-I$(ROOT_DIR)/libs/brick_platform/include \
	-I$(ROOT_DIR)/libs/brick_ui/include \
	-I$(ROOT_DIR)/libs/brick_ipc/include

LIB_FILES := $(addprefix $(OUT_DIR)/lib/lib,brick_ui.a brick_platform.a brick_ipc.a)
OBJS := $(addprefix $(OBJ_DIR)/,main.o bootboost_ctl.o)

.PHONY: all package clean

all: package

$(APP_BIN): $(OBJS) $(LIB_FILES)
	@mkdir -p $(dir $@)
	$(CC) $(OBJS) -o $@ -Wl,--gc-sections $(LIB_FILES) \
		-lSDL2_ttf -lSDL2 -lm -lpthread
	$(STRIP) $@
	@echo "[ELF] Built $@"

$(OBJ_DIR)/%.o: $(MOD_DIR)/src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

package: $(APP_BIN)
	@rm -rf $(DIST_DIR)
	@mkdir -p $(DIST_DIR)
	@cp $(APP_BIN) $(MOD_DIR)/pkg/launch.sh $(MOD_DIR)/pkg/bootboost.sh \
		$(MOD_DIR)/pkg/config.json $(MOD_DIR)/pkg/icon.png $(DIST_DIR)/
	@chmod 0755 $(DIST_DIR)/brick_bootboost $(DIST_DIR)/launch.sh $(DIST_DIR)/bootboost.sh
	@echo "[PKG] Staged $(DIST_DIR)"

clean:
	rm -f $(OBJS) $(APP_BIN)
