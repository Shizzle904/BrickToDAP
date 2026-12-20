# BrickToDAP Daemon 4: Tailscale Headless Mesh + State Publisher
# Zero SDL2, zero libasound.

PUB_BIN  := $(OUT_DIR)/bin/tailscale_state_pub
DIST_DIR := $(OUT_DIR)/dist/daemons/tailscale
MOD_DIR  := $(ROOT_DIR)/daemons/tailscale

CFLAGS := $(BASE_CFLAGS) \
	-I$(ROOT_DIR)/libs/brick_ipc/include \
	-I$(MOD_DIR)/src

SRCS := $(MOD_DIR)/src/ts_daemon_state.c
OBJS := $(OBJ_DIR)/ts_daemon_state.o

.PHONY: all package clean

all: $(PUB_BIN) package

$(PUB_BIN): $(OBJS) $(OUT_DIR)/lib/libbrick_ipc.a
	@mkdir -p $(dir $@)
	$(CC) $(OBJS) $(OUT_DIR)/lib/libbrick_ipc.a -lpthread -o $@
	$(STRIP) $@
	@echo "[ELF] Built $@"

$(OBJ_DIR)/%.o: $(MOD_DIR)/src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

package: $(PUB_BIN)
	@rm -rf $(DIST_DIR)
	@mkdir -p $(DIST_DIR)/bin $(DIST_DIR)/certs $(DIST_DIR)/scripts
	@cp $(PUB_BIN) $(DIST_DIR)/bin/tailscale_state_pub
	@if [ -d "$(MOD_DIR)/pkg/bin" ]; then cp -f $(MOD_DIR)/pkg/bin/* $(DIST_DIR)/bin/ 2>/dev/null || true; fi
	@if [ -d "$(MOD_DIR)/pkg/certs" ]; then cp -f $(MOD_DIR)/pkg/certs/* $(DIST_DIR)/certs/ 2>/dev/null || true; fi
	@cp $(MOD_DIR)/pkg/scripts/daemon.sh $(DIST_DIR)/scripts/daemon.sh
	@if [ -f "$(MOD_DIR)/pkg/config.ini.example" ]; then cp $(MOD_DIR)/pkg/config.ini.example $(DIST_DIR)/config.ini.example; fi
	@chmod 0755 $(DIST_DIR)/bin/* $(DIST_DIR)/scripts/daemon.sh 2>/dev/null || true
	@echo "[PKG] Staged $(DIST_DIR)"

clean:
	rm -rf $(OBJ_DIR) $(PUB_BIN) $(DIST_DIR)
