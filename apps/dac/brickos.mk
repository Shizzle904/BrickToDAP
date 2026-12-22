# DAC mode: USB sound card for a computer, played through libbrick_audio

APP_BIN  := $(OUT_DIR)/bin/brick_dac
DIST_DIR := $(OUT_DIR)/dist/Apps/BrickDAC
MOD_DIR  := $(ROOT_DIR)/apps/dac

CFLAGS := $(BASE_CFLAGS) \
	-I$(MOD_DIR)/src \
	-I$(ROOT_DIR)/apps/kikoeru/src \
	-I$(ROOT_DIR)/libs/brick_audio/include \
	-I$(ROOT_DIR)/libs/brick_audio/oversample \
	-I$(ROOT_DIR)/libs/brick_platform/include \
	-I$(ROOT_DIR)/libs/brick_ui/include \
	-I$(ROOT_DIR)/libs/brick_ipc/include

LIB_FILES := $(addprefix $(OUT_DIR)/lib/lib,brick_audio.a brick_ui.a brick_platform.a brick_ipc.a)
OBJS := $(addprefix $(OBJ_DIR)/,main.o panel.o engine.o remote.o asrc.o btsink.o btparse.o snd_ovr.o)

.PHONY: all package

all: package

$(APP_BIN): $(OBJS) $(LIB_FILES)
	@mkdir -p $(dir $@)
	$(CXX) $(OBJS) -o $@ -L$(DEPS)/lib -Wl,--gc-sections -static-libstdc++ -static-libgcc $(LIB_FILES) \
		-lsoxr -lr8brain -lasound -lSDL2_ttf -lSDL2 -lm -lpthread -ldl
	$(STRIP) $@
	@echo "[ELF] Built $@"

$(OBJ_DIR)/asrc.o: CFLAGS += -O3 -ffast-math -mcpu=cortex-a53
$(OBJ_DIR)/%.o: $(MOD_DIR)/src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@
$(OBJ_DIR)/snd_ovr.o: $(ROOT_DIR)/apps/kikoeru/src/snd_ovr.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

package: $(APP_BIN)
	@rm -rf $(DIST_DIR)
	@mkdir -p $(DIST_DIR)
	@cp $(APP_BIN) $(MOD_DIR)/pkg/launch.sh $(MOD_DIR)/pkg/dac.sh $(MOD_DIR)/pkg/config.json \
		$(MOD_DIR)/pkg/icon.png $(MOD_DIR)/pkg/usb_f_uac2.ko $(MOD_DIR)/pkg/usb_f_brick_keys.ko $(DIST_DIR)/
	@chmod 0755 $(DIST_DIR)/brick_dac $(DIST_DIR)/launch.sh $(DIST_DIR)/dac.sh
	@echo "[PKG] Staged $(DIST_DIR)"
