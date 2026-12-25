# BrickToDAP Daemon 2: btaudio_daemon + BlueALSA-HD runtime staging

DAEMON_BIN := $(OUT_DIR)/bin/btaudio_daemon
DIST_DIR   := $(OUT_DIR)/dist/daemons/btaudio
MOD_DIR    := $(ROOT_DIR)/daemons/btaudio

CFLAGS := $(BASE_CFLAGS) \
	-I$(ROOT_DIR)/libs/brick_ipc/include \
	-I$(MOD_DIR)/src

SRCS := \
	$(MOD_DIR)/src/daemon.c \
	$(MOD_DIR)/src/bt_common.c \
	$(MOD_DIR)/src/bt_vol.c

OBJS := \
	$(OBJ_DIR)/daemon.o \
	$(OBJ_DIR)/bt_common.o \
	$(OBJ_DIR)/bt_vol.o

.PHONY: all package clean

all: $(DAEMON_BIN) package

$(DAEMON_BIN): $(OBJS) $(OUT_DIR)/lib/libbrick_ipc.a
	@mkdir -p $(dir $@)
	$(CC) $(OBJS) $(OUT_DIR)/lib/libbrick_ipc.a -lm -lpthread -ldl -o $@
	$(STRIP) $@
	@echo "[ELF] Built $@"

$(OBJ_DIR)/%.o: $(MOD_DIR)/src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

package: $(DAEMON_BIN)
	@rm -rf $(DIST_DIR)
	@mkdir -p $(DIST_DIR)/bin $(DIST_DIR)/lib $(DIST_DIR)/etc $(DIST_DIR)/scripts
	@cp $(DAEMON_BIN) $(DIST_DIR)/bin/btaudio_daemon
	@if [ -d "$(MOD_DIR)/pkg/bin" ]; then cp -f $(MOD_DIR)/pkg/bin/* $(DIST_DIR)/bin/ 2>/dev/null || true; fi
	@if [ -d "$(MOD_DIR)/pkg/lib" ]; then cp -f $(MOD_DIR)/pkg/lib/* $(DIST_DIR)/lib/ 2>/dev/null || true; fi
	@if [ -d "$(MOD_DIR)/pkg/etc" ]; then cp -f $(MOD_DIR)/pkg/etc/* $(DIST_DIR)/etc/ 2>/dev/null || true; fi
	@cp $(MOD_DIR)/pkg/scripts/daemon.sh $(DIST_DIR)/scripts/daemon.sh
	@chmod 0755 $(DIST_DIR)/bin/* $(DIST_DIR)/scripts/daemon.sh 2>/dev/null || true
	@echo "[PKG] Staged $(DIST_DIR)"

clean:
	rm -rf $(OBJ_DIR) $(DAEMON_BIN) $(DIST_DIR)
