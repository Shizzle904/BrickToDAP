# BrickToDAP Daemon 3: Headless powertuner_daemon (DE2 Overlay + PMIC/DVFS/RGB)
# ZERO -lasound allowed!

DAEMON_BIN := $(OUT_DIR)/bin/powertuner_daemon
OSD_BIN    := $(OUT_DIR)/bin/brick_osd
IDLE_BIN   := $(OUT_DIR)/bin/brick_idle
DIST_DIR   := $(OUT_DIR)/dist/daemons/powertuner
MOD_DIR    := $(ROOT_DIR)/daemons/powertuner

CFLAGS := $(BASE_CFLAGS) \
	-DPOWERTUNER_HEADLESS_DAEMON=1 \
	-I$(ROOT_DIR)/libs/brick_platform/include \
	-I$(ROOT_DIR)/libs/brick_ui/include \
	-I$(ROOT_DIR)/libs/brick_ipc/include \
	-I$(MOD_DIR)/src

SRCS := \
	$(MOD_DIR)/src/daemon_main.c \
	$(MOD_DIR)/src/osd_render.c \
	$(MOD_DIR)/src/charge_limit.c \
	$(MOD_DIR)/src/adaptive.c

OBJS := \
	$(OBJ_DIR)/daemon_main.o \
	$(OBJ_DIR)/osd_render.o \
	$(OBJ_DIR)/charge_limit.o \
	$(OBJ_DIR)/adaptive.o

OSD_OBJS := \
	$(OBJ_DIR)/brick_osd.o \
	$(OBJ_DIR)/osd_splash.o \
	$(OBJ_DIR)/osd_splash_ctl.o \
	$(OBJ_DIR)/osd_toast.o

IDLE_OBJS := \
	$(OBJ_DIR)/brick_idle.o \
	$(OBJ_DIR)/idle_policy.o \
	$(OBJ_DIR)/keymon_health.o

IDLE_LIBS := $(OUT_DIR)/lib/libbrick_platform.a $(OUT_DIR)/lib/libbrick_ipc.a

LIBS := $(OUT_DIR)/lib/libbrick_ui.a \
	$(OUT_DIR)/lib/libbrick_platform.a \
	$(OUT_DIR)/lib/libbrick_ipc.a \
	-lSDL2_ttf -lSDL2 -lz -lm -lpthread

.PHONY: all package clean

all: $(DAEMON_BIN) $(OSD_BIN) $(IDLE_BIN) package

$(DAEMON_BIN): $(OBJS) $(OUT_DIR)/lib/libbrick_ui.a $(OUT_DIR)/lib/libbrick_platform.a $(OUT_DIR)/lib/libbrick_ipc.a
	@mkdir -p $(dir $@)
	$(CC) $(OBJS) $(LIBS) -o $@
	$(STRIP) $@
	@echo "[ELF] Built $@"

$(OSD_BIN): $(OSD_OBJS) $(OUT_DIR)/lib/libbrick_ui.a $(OUT_DIR)/lib/libbrick_platform.a $(OUT_DIR)/lib/libbrick_ipc.a
	@mkdir -p $(dir $@)
	$(CC) $(OSD_OBJS) $(LIBS) -o $@
	$(STRIP) $@
	@echo "[ELF] Built $@"

$(IDLE_BIN): $(IDLE_OBJS) $(IDLE_LIBS)
	@mkdir -p $(dir $@)
	$(CC) $(IDLE_OBJS) $(IDLE_LIBS) -lm -lpthread -o $@
	$(STRIP) $@
	@echo "[ELF] Built $@"

$(OBJ_DIR)/%.o: $(MOD_DIR)/src/%.c $(wildcard $(MOD_DIR)/src/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

package: $(DAEMON_BIN) $(OSD_BIN) $(IDLE_BIN)
	@rm -rf $(DIST_DIR)
	@mkdir -p $(DIST_DIR)/bin $(DIST_DIR)/scripts
	@cp $(DAEMON_BIN) $(DIST_DIR)/bin/powertuner_daemon
	@cp $(OSD_BIN) $(DIST_DIR)/bin/brick_osd
	@cp $(IDLE_BIN) $(DIST_DIR)/bin/brick_idle
	@cp $(MOD_DIR)/pkg/scripts/daemon.sh $(MOD_DIR)/pkg/scripts/osd.sh $(MOD_DIR)/pkg/scripts/idle.sh $(DIST_DIR)/scripts/
	@chmod 0755 $(DIST_DIR)/bin/powertuner_daemon $(DIST_DIR)/bin/brick_osd $(DIST_DIR)/bin/brick_idle $(DIST_DIR)/scripts/daemon.sh $(DIST_DIR)/scripts/osd.sh $(DIST_DIR)/scripts/idle.sh
	@echo "[PKG] Staged $(DIST_DIR)"

clean:
	rm -rf $(OBJ_DIR) $(DAEMON_BIN) $(OSD_BIN) $(IDLE_BIN) $(DIST_DIR)
