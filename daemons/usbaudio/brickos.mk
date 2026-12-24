# BrickToDAP Daemon 1: usbaudio_daemon + libasound_module_pcm_usbeq.so

DAEMON_BIN := $(OUT_DIR)/bin/usbaudio_daemon
PLUGIN_SO  := $(OUT_DIR)/lib/libasound_module_pcm_usbeq.so
DIST_DIR   := $(OUT_DIR)/dist/daemons/usbaudio
MOD_DIR    := $(ROOT_DIR)/daemons/usbaudio

COMMON_INC := -I$(ROOT_DIR)/libs/brick_audio/include \
	-I$(ROOT_DIR)/libs/brick_ipc/include \
	-I$(MOD_DIR)/src

CFLAGS := $(BASE_CFLAGS) $(COMMON_INC)
SO_CFLAGS := $(BASE_CFLAGS) $(AUDIO_OPT) -fPIC -DPIC $(COMMON_INC)

DAEMON_SRCS := \
	$(MOD_DIR)/src/daemon.c \
	$(ROOT_DIR)/libs/brick_audio/src/eq_dsp.c

DAEMON_OBJS := \
	$(OBJ_DIR)/daemon.o \
	$(OBJ_DIR)/eq_dsp.o

PLUGIN_SRCS := \
	$(MOD_DIR)/src/pcm_usbeq.c \
	$(ROOT_DIR)/libs/brick_audio/src/eq_dsp.c \
	$(MOD_DIR)/src/cJSON.c

PLUGIN_OBJS := \
	$(OBJ_DIR)/pcm_usbeq.pic.o \
	$(OBJ_DIR)/eq_dsp.pic.o \
	$(OBJ_DIR)/cJSON.pic.o

.PHONY: all package clean

all: $(DAEMON_BIN) $(PLUGIN_SO) package

$(DAEMON_BIN): $(DAEMON_OBJS) $(OUT_DIR)/lib/libbrick_ipc.a
	@mkdir -p $(dir $@)
	$(CC) $(DAEMON_OBJS) $(OUT_DIR)/lib/libbrick_ipc.a -lasound -lm -lpthread -ldl -o $@
	$(STRIP) $@
	@echo "[ELF] Built $@"

$(PLUGIN_SO): $(PLUGIN_OBJS)
	@mkdir -p $(dir $@)
	$(CC) -shared -Wl,-soname,libasound_module_pcm_usbeq.so $(PLUGIN_OBJS) -lasound -lm -o $@
	$(STRIP) --strip-unneeded $@
	@echo "[SO] Built $@"

$(OBJ_DIR)/daemon.o: $(MOD_DIR)/src/daemon.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ_DIR)/eq_dsp.o: $(ROOT_DIR)/libs/brick_audio/src/eq_dsp.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ_DIR)/pcm_usbeq.pic.o: $(MOD_DIR)/src/pcm_usbeq.c
	@mkdir -p $(dir $@)
	$(CC) $(SO_CFLAGS) -c $< -o $@

$(OBJ_DIR)/eq_dsp.pic.o: $(ROOT_DIR)/libs/brick_audio/src/eq_dsp.c
	@mkdir -p $(dir $@)
	$(CC) $(SO_CFLAGS) -c $< -o $@

$(OBJ_DIR)/cJSON.pic.o: $(MOD_DIR)/src/cJSON.c
	@mkdir -p $(dir $@)
	$(CC) $(SO_CFLAGS) -c $< -o $@

package: $(DAEMON_BIN) $(PLUGIN_SO)
	@rm -rf $(DIST_DIR)
	@mkdir -p $(DIST_DIR)/bin $(DIST_DIR)/lib $(DIST_DIR)/scripts
	@cp $(DAEMON_BIN) $(DIST_DIR)/bin/usbaudio_daemon
	@cp $(PLUGIN_SO) $(DIST_DIR)/lib/libasound_module_pcm_usbeq.so
	@cp $(MOD_DIR)/pkg/scripts/daemon.sh $(DIST_DIR)/scripts/daemon.sh
	@chmod 0755 $(DIST_DIR)/bin/usbaudio_daemon $(DIST_DIR)/scripts/daemon.sh
	@chmod 0644 $(DIST_DIR)/lib/libasound_module_pcm_usbeq.so
	@echo "[PKG] Staged $(DIST_DIR)"

clean:
	rm -rf $(OBJ_DIR) $(DAEMON_BIN) $(PLUGIN_SO) $(DIST_DIR)
