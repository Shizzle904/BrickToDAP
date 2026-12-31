# Unified Settings UI (Tailscale / Equalizer / Bluetooth / Power)
# ZERO -lasound allowed! Audio control & preview stay in backend daemons/IPC.

SET_BIN  := $(OUT_DIR)/bin/settings_ui
DIST_DIR := $(OUT_DIR)/dist/Apps/SettingsUI
MOD_DIR  := $(ROOT_DIR)/apps/settings_ui

CFLAGS := $(BASE_CFLAGS) \
	-I$(MOD_DIR)/src \
	-I$(MOD_DIR)/src/pages/system \
	-I$(MOD_DIR)/src/pages/tailscale \
	-I$(MOD_DIR)/src/pages/equalizer \
	-I$(MOD_DIR)/src/pages/bluetooth \
	-I$(MOD_DIR)/src/pages/power \
	-I$(MOD_DIR)/src/pages/maint \
	-I$(ROOT_DIR)/daemons/btaudio/src \
	-I$(ROOT_DIR)/libs/brick_platform/include \
	-I$(ROOT_DIR)/libs/brick_ui/include \
	-I$(ROOT_DIR)/libs/brick_audio/include \
	-I$(ROOT_DIR)/libs/brick_ipc/include

UI_LIBS := $(OUT_DIR)/lib/libbrick_ui.a \
	$(OUT_DIR)/lib/libbrick_platform.a \
	$(OUT_DIR)/lib/libbrick_ipc.a \
	-lSDL2_ttf -lSDL2 -lm -lpthread

SRCS := \
	$(MOD_DIR)/src/main.c \
	$(MOD_DIR)/src/storage.c \
	$(MOD_DIR)/src/diag.c \
	$(MOD_DIR)/src/nav.c \
	$(MOD_DIR)/src/bootboost_ctl.c \
	$(MOD_DIR)/src/pages/maint/page_maint.c \
	$(MOD_DIR)/src/pages/system/page_system.c \
	$(MOD_DIR)/src/pages/system/wifi_mgr.c \
	$(MOD_DIR)/src/pages/tailscale/page_tailscale.c \
	$(MOD_DIR)/src/pages/tailscale/ts_ctrl.c \
	$(MOD_DIR)/src/pages/tailscale/qrcode.c \
	$(MOD_DIR)/src/pages/equalizer/page_equalizer.c \
	$(MOD_DIR)/src/pages/equalizer/audio_ctrl.c \
	$(MOD_DIR)/src/pages/bluetooth/page_bluetooth.c \
	$(MOD_DIR)/src/pages/bluetooth/bt_ctrl.c \
	$(MOD_DIR)/src/pages/bluetooth/bt_scan.c \
	$(MOD_DIR)/src/pages/power/page_power.c \
	$(MOD_DIR)/src/pages/power/power_ctrl.c

OBJS := $(patsubst $(MOD_DIR)/src/%.c,$(OBJ_DIR)/%.o,$(SRCS)) $(OBJ_DIR)/eq_dsp.o $(OBJ_DIR)/bt_common.o

.PHONY: all package clean

all: $(SET_BIN) package

$(SET_BIN): $(OBJS) $(OUT_DIR)/lib/libbrick_ui.a $(OUT_DIR)/lib/libbrick_platform.a $(OUT_DIR)/lib/libbrick_ipc.a
	@mkdir -p $(dir $@)
	$(CC) $(OBJS) $(UI_LIBS) -o $@
	$(STRIP) $@
	@echo "[ELF] Built $@"

$(OBJ_DIR)/eq_dsp.o: $(ROOT_DIR)/libs/brick_audio/src/eq_dsp.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ_DIR)/bt_common.o: $(ROOT_DIR)/daemons/btaudio/src/bt_common.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ_DIR)/%.o: $(MOD_DIR)/src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

package: $(SET_BIN)
	@rm -rf $(DIST_DIR)
	@mkdir -p $(DIST_DIR)
	@cp $(SET_BIN) $(DIST_DIR)/settings_ui
	@cp $(MOD_DIR)/pkg/launch.sh $(DIST_DIR)/launch.sh
	@cp $(MOD_DIR)/pkg/config.json $(DIST_DIR)/config.json
	@cp $(MOD_DIR)/pkg/icon.png $(DIST_DIR)/icon.png
	@cp $(MOD_DIR)/pkg/bootboost.sh $(DIST_DIR)/bootboost.sh
	@chmod +x $(DIST_DIR)/settings_ui $(DIST_DIR)/launch.sh $(DIST_DIR)/bootboost.sh
	@echo "[PKG] Staged $(DIST_DIR)"

clean:
	rm -f $(OBJS) $(SET_BIN)
