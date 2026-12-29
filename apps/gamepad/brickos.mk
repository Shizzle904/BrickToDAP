# Bluetooth Gamepad: standalone Classic BT HID Gamepad, Media Remote & 6KRO Keyboard.
# ZERO -lasound, ZERO external libbluetooth/libdbus dev headers (uses kernel L2CAP ABI + dlopen).

APP_BIN  := $(OUT_DIR)/bin/brick_gamepad
DIST_DIR := $(OUT_DIR)/dist/Apps/BrickGamepad
MOD_DIR  := $(ROOT_DIR)/apps/gamepad

CFLAGS := $(BASE_CFLAGS) \
	-I$(MOD_DIR)/src \
	-I$(ROOT_DIR)/libs/brick_platform/include \
	-I$(ROOT_DIR)/libs/brick_ui/include \
	-I$(ROOT_DIR)/libs/brick_ipc/include

LIB_FILES := $(addprefix $(OUT_DIR)/lib/lib,brick_ui.a brick_platform.a brick_ipc.a)
OBJS := $(addprefix $(OBJ_DIR)/,main.o hid_desc.o pad_mapper.o pad_input.o bt_hid.o bt_rssi.o cfg.o ui_view.o)

.PHONY: all package clean

all: package

$(APP_BIN): $(OBJS) $(LIB_FILES)
	@mkdir -p $(dir $@)
	$(CC) $(OBJS) -o $@ -Wl,--gc-sections $(LIB_FILES) \
		-lSDL2_ttf -lSDL2 -lm -lpthread -ldl
	$(STRIP) $@
	@echo "[ELF] Built $@"

$(OBJ_DIR)/%.o: $(MOD_DIR)/src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

package: $(APP_BIN)
	@rm -rf $(DIST_DIR)
	@mkdir -p $(DIST_DIR)
	@cp $(APP_BIN) $(MOD_DIR)/pkg/launch.sh $(MOD_DIR)/pkg/btpad.sh \
		$(MOD_DIR)/pkg/config.json $(MOD_DIR)/pkg/icon.png $(DIST_DIR)/
	@chmod 0755 $(DIST_DIR)/brick_gamepad $(DIST_DIR)/launch.sh $(DIST_DIR)/btpad.sh
	@echo "[PKG] Staged $(DIST_DIR)"

clean:
	rm -f $(OBJS) $(APP_BIN)
