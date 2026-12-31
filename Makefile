# BrickToDAP Unified Cross-Compilation Makefile (TG3040 / Allwinner A133P)
# Target ABI: aarch64 Linux (<= GLIBC_2.27)

CROSS_COMPILE ?= $(shell ls /opt/*/bin/*-gcc 2>/dev/null | head -n1 | sed 's/gcc$$//')
CC      := $(CROSS_COMPILE)gcc
CXX     := $(CROSS_COMPILE)g++
AR      := $(CROSS_COMPILE)ar
STRIP   := $(CROSS_COMPILE)strip
READELF := $(CROSS_COMPILE)readelf
HOST_CC ?= gcc
HOST_CXX ?= g++

SYSROOT ?= $(shell $(CC) -print-sysroot 2>/dev/null)
DEPS      ?= build/deps/install
HOST_DEPS ?= build/deps/host_install

OUT_DIR := out
OBJ_DIR := obj
LIB_DIR := $(OUT_DIR)/lib
BIN_DIR := $(OUT_DIR)/bin

EXTRA_CFLAGS ?=
AUDIO_OPT ?= -O3 -mcpu=cortex-a53
STANDALONE_CFLAGS :=
ifeq ($(BRICK_STANDALONE_STOCK),1)
STANDALONE_CFLAGS := -DBRICK_STANDALONE_STOCK=1
endif

WARN_CFLAGS := -Wall -Wextra -Wno-unused-parameter -Werror=format-security
SEC_CFLAGS  := -D_FORTIFY_SOURCE=2 -fstack-protector-strong
BASE_CFLAGS := -std=c99 -O2 -pthread -D_REENTRANT $(WARN_CFLAGS) $(SEC_CFLAGS) $(STANDALONE_CFLAGS) $(EXTRA_CFLAGS)
BASE_CXXFLAGS := $(AUDIO_OPT) -DNDEBUG -DR8B_PFFFT_DOUBLE=1 -fno-exceptions -fno-rtti -Wall -Wextra -Wno-unused-parameter $(STANDALONE_CFLAGS)
HOST_CFLAGS := -std=c99 -O2 -Wall -Wextra -Wno-unused-parameter -pthread -D_REENTRANT

ifneq ($(SYSROOT),)
CROSS_INC := -I$(SYSROOT)/usr/include/SDL2
endif

LIB_NAMES := brick_platform brick_ui brick_audio brick_ipc
APP_NAMES := bricktodap sonata settings_ui jellyfin kikoeru dac gamepad
DAEMON_NAMES := usbaudio btaudio powertuner tailscale

.PHONY: testbanner all libs app apps daemon daemons host-tests check-headers verify-glibc package-bundle package-standalone clean $(addprefix lib-,$(LIB_NAMES))

all: libs
ifneq ($(strip $(app)),)
	@$(MAKE) app app=$(app)
endif
ifneq ($(strip $(daemon)),)
	@$(MAKE) daemon daemon=$(daemon)
endif

$(addprefix lib-,$(LIB_NAMES)): lib-%:
	@mkdir -p $(LIB_DIR) $(OBJ_DIR)/libs/$*
	@c_srcs="$$(find libs/$*/src libs/$*/oversample -maxdepth 3 -name '*.c' 2>/dev/null | sort)"; \
	cpp_srcs="$$(find libs/$*/src libs/$*/oversample -maxdepth 3 -name '*.cpp' 2>/dev/null | sort)"; \
	if [ -z "$$c_srcs" ] && [ -z "$$cpp_srcs" ]; then \
		echo "[libs] $*: skeleton (no sources yet)"; \
	else \
		objs=""; \
		for s in $$c_srcs; do \
			o="$(OBJ_DIR)/libs/$*/$$(basename $$s .c).o"; \
			echo "[CC] $$s -> $$o"; \
			if [ "$*" = "brick_audio" ]; then \
				opt="$(AUDIO_OPT)"; \
				$(CC) -std=c99 $$opt -fPIC -pthread -D_REENTRANT -Wall -Wno-unused-parameter -Wno-unused-result $(SEC_CFLAGS) -Werror=format-security \
					-Ilibs/brick_audio/include -Ilibs/brick_audio/oversample -Ilibs/brick_ipc/include \
					-I$(DEPS)/include -I$(DEPS)/include/r8brain -c "$$s" -o "$$o" || exit 1; \
			else \
				$(CC) $(BASE_CFLAGS) $(CROSS_INC) -Ilibs/$*/include -Ilibs/brick_platform/include -Ilibs/brick_ui/include -Ilibs/brick_audio/include -Ilibs/brick_ipc/include -c "$$s" -o "$$o" || exit 1; \
			fi; \
			objs="$$objs $$o"; \
		done; \
		for s in $$cpp_srcs; do \
			o="$(OBJ_DIR)/libs/$*/$$(basename $$s .cpp).o"; \
			echo "[CXX] $$s -> $$o"; \
			$(CXX) $(BASE_CXXFLAGS) -fPIC -Ilibs/brick_audio/include -Ilibs/brick_audio/oversample -I$(DEPS)/include -I$(DEPS)/include/r8brain -c "$$s" -o "$$o" || exit 1; \
			objs="$$objs $$o"; \
		done; \
		echo "[AR] $(LIB_DIR)/lib$*.a"; \
		$(AR) rcs "$(LIB_DIR)/lib$*.a" $$objs || exit 1; \
	fi

libs: $(addprefix lib-,$(LIB_NAMES))

app:
ifeq ($(strip $(app)),)
	@echo "Usage: make app=<name> (e.g., make app=bricktodap)"
	@exit 1
endif
	@if [ ! -d "apps/$(app)" ]; then \
		echo "ERROR: apps/$(app) does not exist"; \
		exit 1; \
	fi
	@mkdir -p $(BIN_DIR) $(OBJ_DIR)/apps/$(app)
	@if [ -f "apps/$(app)/brickos.mk" ]; then \
		$(MAKE) -f "apps/$(app)/brickos.mk" ROOT_DIR="$$(pwd)" OUT_DIR="$$(pwd)/$(OUT_DIR)" OBJ_DIR="$$(pwd)/$(OBJ_DIR)/apps/$(app)" CC="$(CC)" CXX="$(CXX)" STRIP="$(STRIP)" DEPS="$$(pwd)/$(DEPS)" BASE_CFLAGS="$(BASE_CFLAGS) $(CROSS_INC)" AUDIO_OPT="$(AUDIO_OPT)"; \
	else \
		echo "[app] apps/$(app): skeleton / legacy repo (brickos.mk not wired yet)"; \
	fi

daemon:
ifeq ($(strip $(daemon)),)
	@echo "Usage: make daemon=<name> (e.g., make daemon=btaudio)"
	@exit 1
endif
	@if [ ! -d "daemons/$(daemon)" ]; then \
		echo "ERROR: daemons/$(daemon) does not exist"; \
		exit 1; \
	fi
	@mkdir -p $(BIN_DIR) $(OBJ_DIR)/daemons/$(daemon)
	@if [ -f "daemons/$(daemon)/brickos.mk" ]; then \
		$(MAKE) -f "daemons/$(daemon)/brickos.mk" ROOT_DIR="$$(pwd)" OUT_DIR="$$(pwd)/$(OUT_DIR)" OBJ_DIR="$$(pwd)/$(OBJ_DIR)/daemons/$(daemon)" CC="$(CC)" CXX="$(CXX)" STRIP="$(STRIP)" DEPS="$$(pwd)/$(DEPS)" BASE_CFLAGS="$(BASE_CFLAGS) $(CROSS_INC)" AUDIO_OPT="$(AUDIO_OPT)"; \
	else \
		echo "[daemon] daemons/$(daemon): skeleton / legacy repo (brickos.mk not wired yet)"; \
	fi

host-tests:
	@mkdir -p $(OUT_DIR)/tests $(OBJ_DIR)/host_audio
	@echo "[HOST_CC] tests/test_ipc.c -> $(OUT_DIR)/tests/test_ipc"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Ilibs/brick_ipc/include \
		tests/test_ipc.c libs/brick_ipc/src/*.c \
		-o $(OUT_DIR)/tests/test_ipc -lm -lpthread
	@$(OUT_DIR)/tests/test_ipc
	@echo "[HOST_CC] tests/test_chain.c -> $(OUT_DIR)/tests/test_chain"
	@$(HOST_CC) $(HOST_CFLAGS) -Ilibs/brick_ui/include \
		tests/test_chain.c libs/brick_ui/src/bu_chain.c \
		-o $(OUT_DIR)/tests/test_chain
	@$(OUT_DIR)/tests/test_chain
	@echo "[HOST_CC] tests/test_text_subst.c -> $(OUT_DIR)/tests/test_text_subst"
	@$(HOST_CC) $(HOST_CFLAGS) -Ilibs/brick_ui/include \
		tests/test_text_subst.c libs/brick_ui/src/bu_text_subst.c \
		-o $(OUT_DIR)/tests/test_text_subst
	@$(OUT_DIR)/tests/test_text_subst
	@echo "[HOST_CC] tests/test_snd_ovr.c -> $(OUT_DIR)/tests/test_snd_ovr"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Iapps/kikoeru/src -Ilibs/brick_ipc/include \
		tests/test_snd_ovr.c apps/kikoeru/src/snd_ovr.c libs/brick_ipc/src/*.c \
		-o $(OUT_DIR)/tests/test_snd_ovr -lm -lpthread
	@$(OUT_DIR)/tests/test_snd_ovr
	@echo "[HOST_CC] tests/test_dac.c -> $(OUT_DIR)/tests/test_dac"
	@$(HOST_CC) $(HOST_CFLAGS) -O3 -ffast-math -Iapps/dac/src tests/test_dac.c apps/dac/src/asrc.c -o $(OUT_DIR)/tests/test_dac -lm
	@$(OUT_DIR)/tests/test_dac
	@echo "[HOST_CC] tests/test_hp_balance.c -> $(OUT_DIR)/tests/test_hp_balance"
	@$(HOST_CC) $(HOST_CFLAGS) -Ilibs/brick_audio/include tests/test_hp_balance.c -o $(OUT_DIR)/tests/test_hp_balance -lm
	@cd $(OUT_DIR)/tests && ./test_hp_balance
	@echo "[HOST_CC] tests/test_dac_remote.c -> $(OUT_DIR)/tests/test_dac_remote"
	@$(HOST_CC) $(HOST_CFLAGS) -Iapps/dac/src -Ilibs/brick_platform/include '-DREMOTE_DEV="/tmp/test_dac_remote.fifo"' tests/test_dac_remote.c apps/dac/src/remote.c -o $(OUT_DIR)/tests/test_dac_remote
	@$(OUT_DIR)/tests/test_dac_remote
	@echo "[HOST_CC] tests/test_gamepad.c -> $(OUT_DIR)/tests/test_gamepad"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-DBRICK_GAMEPAD_NO_HW_INPUT -DBRICK_GAMEPAD_MOCK_BT \
		-Iapps/gamepad/src -Ilibs/brick_platform/include \
		tests/test_gamepad.c apps/gamepad/src/hid_desc.c apps/gamepad/src/pad_mapper.c \
		apps/gamepad/src/pad_input.c apps/gamepad/src/bt_hid.c apps/gamepad/src/cfg.c \
		-o $(OUT_DIR)/tests/test_gamepad
	@$(OUT_DIR)/tests/test_gamepad
	@echo "[HOST_CC] tests/test_gamepad_app.c -> $(OUT_DIR)/tests/test_gamepad_app"
	@$(HOST_CC) -std=c99 -O1 -pthread -D_GNU_SOURCE -w -ffunction-sections -fdata-sections \
		-DBRICK_GAMEPAD_NO_HW_INPUT -DBRICK_GAMEPAD_MOCK_BT \
		-Itests -Itests/stubs/sdl -Iapps/gamepad/src \
		-Ilibs/brick_platform/include -Ilibs/brick_ui/include -Ilibs/brick_ipc/include \
		tests/test_gamepad_app.c apps/gamepad/src/hid_desc.c apps/gamepad/src/pad_mapper.c \
		apps/gamepad/src/pad_input.c apps/gamepad/src/bt_hid.c apps/gamepad/src/cfg.c \
		apps/gamepad/src/ui_view.c libs/brick_ipc/src/*.c \
		-no-pie -Wl,--gc-sections,--unresolved-symbols=ignore-all -lm -lpthread \
		-o $(OUT_DIR)/tests/test_gamepad_app
	@UI_DUMP=$(OUT_DIR)/tests $(OUT_DIR)/tests/test_gamepad_app
	@echo "[HOST_CC] tests/test_eq_override.c -> $(OUT_DIR)/tests/test_eq_override"
	@$(HOST_CC) $(HOST_CFLAGS) -Idaemons/usbaudio/src -Ilibs/brick_audio/include -Ilibs/brick_ipc/include \
		tests/test_eq_override.c libs/brick_ipc/src/*.c \
		-o $(OUT_DIR)/tests/test_eq_override -lm -lpthread
	@$(OUT_DIR)/tests/test_eq_override
	@echo "[HOST_CC] tests/test_dim.c -> $(OUT_DIR)/tests/test_dim"
	@$(HOST_CC) -std=c11 -O1 -Wall -Wextra -D_GNU_SOURCE -DBRICK_UI_NO_SDL \
		-Ilibs/brick_ui/include -Ilibs/brick_platform/include -Ilibs/brick_ipc/include \
		tests/test_dim.c libs/brick_ui/src/bu_dim.c libs/brick_ui/src/bu_theme.c libs/brick_ipc/src/*.c libs/brick_platform/src/*.c \
		-o $(OUT_DIR)/tests/test_dim -lm -lpthread
	@BU_DIM_DUMP=$(OUT_DIR)/tests $(OUT_DIR)/tests/test_dim
	@echo "[HOST_CC] tests/test_skin.c -> $(OUT_DIR)/tests/test_skin"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security -DBRICK_UI_NO_SDL \
		-Ilibs/brick_ui/include -Ilibs/brick_platform/include -Ilibs/brick_ipc/include \
		tests/test_skin.c libs/brick_ui/src/bu_theme.c libs/brick_ipc/src/*.c libs/brick_platform/src/*.c \
		-o $(OUT_DIR)/tests/test_skin -lm -lpthread
	@$(OUT_DIR)/tests/test_skin
	@echo "[HOST_CC] tests/test_eq.c -> $(OUT_DIR)/tests/test_eq"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Ilibs/brick_audio/include -Ilibs/brick_audio/oversample -Ilibs/brick_ipc/include \
		tests/test_eq.c libs/brick_audio/src/eq_dsp.c libs/brick_audio/src/ba_probe.c libs/brick_ipc/src/cJSON.c \
		-o $(OUT_DIR)/tests/test_eq -lm
	@$(OUT_DIR)/tests/test_eq
	@echo "[HOST_CC] tests/test_usb_dsd.c -> $(OUT_DIR)/tests/test_usb_dsd"
	@$(HOST_CC) $(HOST_CFLAGS) -Ilibs/brick_audio/oversample \
		tests/test_usb_dsd.c libs/brick_audio/oversample/os_usb_dsd.c \
		-o $(OUT_DIR)/tests/test_usb_dsd -lm -lpthread
	@$(OUT_DIR)/tests/test_usb_dsd
	@echo "[HOST_CC] tests/test_ts.c -> $(OUT_DIR)/tests/test_ts"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Iapps/settings_ui/src/pages/tailscale -Ilibs/brick_ipc/include \
		-DTS_BOOT_FILE='"/tmp/test_ts_boot.sh"' -DTS_BOOT_DIR='"/tmp"' -DTS_AUTOSTART_MARK='"/tmp/test_ts_autostart"' \
		tests/test_ts.c \
		apps/settings_ui/src/pages/tailscale/ts_ctrl.c \
		apps/settings_ui/src/pages/tailscale/qrcode.c \
		libs/brick_ipc/src/cJSON.c \
		-o $(OUT_DIR)/tests/test_ts -lm -lpthread
	@$(OUT_DIR)/tests/test_ts
	@echo "[HOST_CC] tests/test_bt.c -> $(OUT_DIR)/tests/test_bt"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Idaemons/btaudio/src -Ilibs/brick_ipc/include \
		tests/test_bt.c \
		daemons/btaudio/src/bt_common.c \
		daemons/btaudio/src/bt_vol.c \
		libs/brick_ipc/src/cJSON.c \
		-o $(OUT_DIR)/tests/test_bt -lm -lpthread
	@$(OUT_DIR)/tests/test_bt
	@echo "[HOST_CC] tests/test_crossfeed.c -> $(OUT_DIR)/tests/test_crossfeed"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Ilibs/brick_audio/include \
		tests/test_crossfeed.c libs/brick_audio/src/crossfeed.c \
		-o $(OUT_DIR)/tests/test_crossfeed -lm
	@$(OUT_DIR)/tests/test_crossfeed
	@echo "[HOST_CC] tests/test_style.c -> $(OUT_DIR)/tests/test_style"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Ilibs/brick_audio/include \
		tests/test_style.c libs/brick_audio/src/style_fx.c \
		-o $(OUT_DIR)/tests/test_style -lm
	@$(OUT_DIR)/tests/test_style
	@echo "[HOST_CC] tests/test_fade.c -> $(OUT_DIR)/tests/test_fade"
	@$(HOST_CC) $(HOST_CFLAGS) -Ilibs/brick_audio/include tests/test_fade.c -o $(OUT_DIR)/tests/test_fade -lm
	@$(OUT_DIR)/tests/test_fade
	@echo "[HOST_CC] tests/test_tube.c -> $(OUT_DIR)/tests/test_tube"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Ilibs/brick_audio/include \
		tests/test_tube.c libs/brick_audio/src/tube_h2.c \
		-o $(OUT_DIR)/tests/test_tube -lm
	@$(OUT_DIR)/tests/test_tube
	@echo "[HOST_CC] tests/test_vis.c -> $(OUT_DIR)/tests/test_vis"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Iapps/sonata/src/ui -Iapps/sonata/src/engine \
		tests/test_vis.c apps/sonata/src/ui/vis_math.c \
		-o $(OUT_DIR)/tests/test_vis -lm
	@$(OUT_DIR)/tests/test_vis
	@echo "[HOST_CC] tests/test_lyric_layout.c -> $(OUT_DIR)/tests/test_lyric_layout"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Iapps/sonata/src/ui \
		tests/test_lyric_layout.c apps/sonata/src/ui/lyric_layout.c \
		-o $(OUT_DIR)/tests/test_lyric_layout
	@$(OUT_DIR)/tests/test_lyric_layout
	@echo "[HOST_CC] tests/test_lyrics.c -> $(OUT_DIR)/tests/test_lyrics"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Itests/stubs -Iapps/sonata/src -Iapps/sonata/src/library \
		tests/test_lyrics.c apps/sonata/src/lyrics.c \
		-o $(OUT_DIR)/tests/test_lyrics -lm -lpthread
	@$(OUT_DIR)/tests/test_lyrics
	@echo "[HOST_CC] tests/test_auto_cover.c -> $(OUT_DIR)/tests/test_auto_cover"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Iapps/sonata/src/ui \
		tests/test_auto_cover.c apps/sonata/src/ui/auto_cover.c \
		-o $(OUT_DIR)/tests/test_auto_cover -lm
	@AUTO_COVER_DUMP=$(OUT_DIR)/tests $(OUT_DIR)/tests/test_auto_cover
	@echo "[HOST_CC] tests/test_osd_toast.c -> $(OUT_DIR)/tests/test_osd_toast"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Idaemons/powertuner/src -Ilibs/brick_ipc/include \
		tests/test_osd_toast.c daemons/powertuner/src/osd_toast.c libs/brick_ipc/src/cJSON.c \
		-o $(OUT_DIR)/tests/test_osd_toast -lm
	@$(OUT_DIR)/tests/test_osd_toast
	@echo "[HOST_CC] tests/test_osd_splash.c -> $(OUT_DIR)/tests/test_osd_splash"
	@$(HOST_CC) $(HOST_CFLAGS) -D_GNU_SOURCE -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Idaemons/powertuner/src -Ilibs/brick_ipc/include \
		tests/test_osd_splash.c daemons/powertuner/src/osd_splash.c libs/brick_ipc/src/*.c \
		-o $(OUT_DIR)/tests/test_osd_splash -lm -lpthread
	@SPLASH_DUMP=$(OUT_DIR)/tests $(OUT_DIR)/tests/test_osd_splash
	@echo "[HOST_CC] tests/test_idle_policy.c -> $(OUT_DIR)/tests/test_idle_policy"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Idaemons/powertuner/src -Ilibs/brick_platform/include \
		tests/test_idle_policy.c daemons/powertuner/src/idle_policy.c daemons/powertuner/src/keymon_health.c libs/brick_platform/src/bp_idle_conf.c \
		-o $(OUT_DIR)/tests/test_idle_policy
	@$(OUT_DIR)/tests/test_idle_policy
	@echo "[HOST_CC] tests/test_adaptive_daemon.c -> $(OUT_DIR)/tests/test_adaptive_daemon"
	@$(HOST_CC) -std=c99 -O1 -pthread -D_GNU_SOURCE -w -ffunction-sections -fdata-sections -DPOWERTUNER_HEADLESS_DAEMON=1 -Itests/stubs/sdl \
		-Idaemons/powertuner/src -Ilibs/brick_platform/include -Ilibs/brick_ui/include -Ilibs/brick_ipc/include \
		tests/test_adaptive_daemon.c daemons/powertuner/src/adaptive.c daemons/powertuner/src/charge_limit.c libs/brick_ipc/src/*.c \
		-no-pie -Wl,--gc-sections,--unresolved-symbols=ignore-all -lm -lpthread -o $(OUT_DIR)/tests/test_adaptive_daemon
	@$(OUT_DIR)/tests/test_adaptive_daemon
	@echo "[HOST_CC] tests/test_font_cache.c -> $(OUT_DIR)/tests/test_font_cache"
	@$(HOST_CC) -std=c99 -O1 -D_GNU_SOURCE -w -ffunction-sections -fdata-sections -Itests/stubs/sdl \
		-Ilibs/brick_ui/include -Ilibs/brick_ui/src -Ilibs/brick_ipc/include -Ilibs/brick_platform/include \
		tests/test_font_cache.c -no-pie -Wl,--gc-sections,--unresolved-symbols=ignore-all -o $(OUT_DIR)/tests/test_font_cache
	@$(OUT_DIR)/tests/test_font_cache
	@echo "[HOST_CC] tests/test_charge_limit.c -> $(OUT_DIR)/tests/test_charge_limit"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Idaemons/powertuner/src \
		tests/test_charge_limit.c daemons/powertuner/src/charge_limit.c \
		-o $(OUT_DIR)/tests/test_charge_limit
	@$(OUT_DIR)/tests/test_charge_limit
	@echo "[HOST_CC] tests/test_settings_charge.c, tests/test_bt_app.c (pages with drawing recorded)"
	@$(HOST_CC) -std=c99 -O1 -pthread -D_GNU_SOURCE -w -ffunction-sections -fdata-sections -Itests -Itests/stubs/sdl \
		-Iapps/settings_ui/src -Iapps/settings_ui/src/pages/system -Iapps/settings_ui/src/pages/power -Idaemons/btaudio/src \
		-Ilibs/brick_platform/include -Ilibs/brick_ui/include -Ilibs/brick_ipc/include \
		tests/test_settings_charge.c apps/settings_ui/src/pages/power/power_ctrl.c libs/brick_ipc/src/*.c \
		-no-pie -Wl,--gc-sections,--unresolved-symbols=ignore-all -lm -lpthread -o $(OUT_DIR)/tests/test_settings_charge
	@$(HOST_CC) -std=c99 -O1 -pthread -D_GNU_SOURCE -w -ffunction-sections -fdata-sections -Itests -Itests/stubs/sdl \
		-Iapps/dac/src -Ilibs/brick_audio/include -Ilibs/brick_audio/oversample -Ilibs/brick_platform/include -Ilibs/brick_ui/include -Ilibs/brick_ipc/include \
		tests/test_bt_app.c libs/brick_ipc/src/*.c \
		-no-pie -Wl,--gc-sections,--unresolved-symbols=ignore-all -lm -lpthread -o $(OUT_DIR)/tests/test_bt_app
	@UI_DUMP=$(OUT_DIR)/tests $(OUT_DIR)/tests/test_settings_charge
	@UI_DUMP=$(OUT_DIR)/tests $(OUT_DIR)/tests/test_bt_app
	@echo "[HOST_CC] tests/test_settings_wifi.c -> $(OUT_DIR)/tests/test_settings_wifi"
	@$(HOST_CC) -std=c99 -O1 -pthread -D_GNU_SOURCE -w -ffunction-sections -fdata-sections -Itests -Itests/stubs/sdl \
		-Iapps/settings_ui/src -Iapps/settings_ui/src/pages/system -Iapps/settings_ui/src/pages/power -Idaemons/btaudio/src \
		-Ilibs/brick_platform/include -Ilibs/brick_ui/include -Ilibs/brick_ipc/include \
		tests/test_settings_wifi.c apps/settings_ui/src/pages/power/power_ctrl.c libs/brick_ipc/src/*.c \
		-no-pie -Wl,--gc-sections,--unresolved-symbols=ignore-all -lm -lpthread -o $(OUT_DIR)/tests/test_settings_wifi
	@UI_DUMP=$(OUT_DIR)/tests $(OUT_DIR)/tests/test_settings_wifi
	@echo "[HOST_CC] tests/test_wifi_mgr.c -> $(OUT_DIR)/tests/test_wifi_mgr"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-DBT_WIFI_MOCK_SYS=1 -DBT_WIFI_CTRL_DIR='"/tmp/test_btd_wifi_ctrl"' -DBT_WIFI_IFACE='"wlan0"' \
		-Iapps/settings_ui/src/pages/system \
		tests/test_wifi_mgr.c apps/settings_ui/src/pages/system/wifi_mgr.c \
		-o $(OUT_DIR)/tests/test_wifi_mgr -lpthread
	@$(OUT_DIR)/tests/test_wifi_mgr
	@echo "[HOST_CC] tests/test_bootboost.c -> $(OUT_DIR)/tests/test_bootboost"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Iapps/settings_ui/src \
		tests/test_bootboost.c apps/settings_ui/src/bootboost_ctl.c \
		-o $(OUT_DIR)/tests/test_bootboost
	@$(OUT_DIR)/tests/test_bootboost
	@echo "[HOST_CC] tests/test_btparse.c -> $(OUT_DIR)/tests/test_btparse"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Iapps/dac/src \
		tests/test_btparse.c apps/dac/src/btparse.c \
		-o $(OUT_DIR)/tests/test_btparse
	@$(OUT_DIR)/tests/test_btparse
	@echo "[HOST_CC] tests/test_storage.c -> $(OUT_DIR)/tests/test_storage"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Iapps/sonata/src/library -Ilibs/brick_ipc/include \
		tests/test_storage.c apps/sonata/src/library/orphan.c \
		-o $(OUT_DIR)/tests/test_storage
	@$(OUT_DIR)/tests/test_storage
	@echo "[HOST_CC] tests/test_sort.c -> $(OUT_DIR)/tests/test_sort"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Itests/stubs -Iapps/sonata/src -Iapps/sonata/src/library -Ilibs/brick_ipc/include \
		tests/test_sort.c apps/sonata/src/browse/browse_index.c apps/sonata/src/browse/artist_credits.c \
		apps/sonata/src/library/library_scan.c apps/sonata/src/library/cue_parser.c apps/sonata/src/library/orphan.c \
		-o $(OUT_DIR)/tests/test_sort
	@$(OUT_DIR)/tests/test_sort
	@echo "[HOST_CC] tests/test_cue.c -> $(OUT_DIR)/tests/test_cue"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Itests/stubs -Iapps/sonata/src -Iapps/sonata/src/library -Ilibs/brick_ipc/include \
		tests/test_cue.c apps/sonata/src/browse/browse_index.c apps/sonata/src/browse/artist_credits.c \
		apps/sonata/src/library/library_scan.c apps/sonata/src/library/cue_parser.c apps/sonata/src/library/orphan.c \
		-o $(OUT_DIR)/tests/test_cue
	@$(OUT_DIR)/tests/test_cue
	@echo "[HOST_CC] tests/test_play_stats.c -> $(OUT_DIR)/tests/test_play_stats"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Iapps/sonata/src -Iapps/sonata/src/library -Ilibs/brick_ipc/include \
		tests/test_play_stats.c apps/sonata/src/library/play_stats.c \
		-o $(OUT_DIR)/tests/test_play_stats
	@$(OUT_DIR)/tests/test_play_stats
	@echo "[HOST_CC] tests/test_storage_scan.c -> $(OUT_DIR)/tests/test_storage_scan"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Iapps/settings_ui/src tests/test_storage_scan.c apps/settings_ui/src/storage.c \
		-o $(OUT_DIR)/tests/test_storage_scan
	@$(OUT_DIR)/tests/test_storage_scan
	@echo "[HOST_CC] tests/test_diag.c -> $(OUT_DIR)/tests/test_diag"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Iapps/settings_ui/src tests/test_diag.c apps/settings_ui/src/diag.c \
		-o $(OUT_DIR)/tests/test_diag
	@$(OUT_DIR)/tests/test_diag
	@echo "[HOST_CC] tests/test_led_zones.c -> $(OUT_DIR)/tests/test_led_zones"
	@$(HOST_CC) $(HOST_CFLAGS) -Ilibs/brick_platform/include -Ilibs/brick_platform/src -Ilibs/brick_ipc/include \
		tests/test_led_zones.c libs/brick_platform/src/*.c libs/brick_ipc/src/*.c \
		-o $(OUT_DIR)/tests/test_led_zones -lm -lpthread
	@$(OUT_DIR)/tests/test_led_zones
	@echo "[HOST_CC] tests/test_settings_nav.c -> $(OUT_DIR)/tests/test_settings_nav"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Iapps/settings_ui/src tests/test_settings_nav.c apps/settings_ui/src/nav.c \
		-o $(OUT_DIR)/tests/test_settings_nav
	@$(OUT_DIR)/tests/test_settings_nav
	@echo "[HOST_CC] tests/test_brick_ui_extras.c -> $(OUT_DIR)/tests/test_brick_ui_extras"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security -DBRICK_UI_NO_SDL \
		-Ilibs/brick_ui/include -Ilibs/brick_ui/src -Ilibs/brick_platform/include -Ilibs/brick_ipc/include -I$(HOST_DEPS)/include \
		tests/test_brick_ui_extras.c libs/brick_ui/src/bu_kbd_core.c libs/brick_ui/src/bu_image.c \
		-L$(HOST_DEPS)/lib -o $(OUT_DIR)/tests/test_brick_ui_extras -lz -lm
	@$(OUT_DIR)/tests/test_brick_ui_extras
	@echo "[HOST_CC] apps/jellyfin/src/test_api.c -> $(OUT_DIR)/tests/test_jellyfin_api"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Iapps/jellyfin/src -Ilibs/brick_http -Ilibs/brick_ipc/include -I$(HOST_DEPS)/include \
		apps/jellyfin/src/test_api.c \
		libs/brick_http/http.c \
		apps/jellyfin/src/jellyfin.c \
		apps/jellyfin/src/cedar_dec.c \
		libs/brick_ipc/src/*.c \
		-L$(HOST_DEPS)/lib -o $(OUT_DIR)/tests/test_jellyfin_api -lz -lm -lpthread -ldl
	@$(OUT_DIR)/tests/test_jellyfin_api
	@echo "[HOST_CC] apps/kikoeru/src/test_api.c -> $(OUT_DIR)/tests/test_kikoeru_api"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Iapps/kikoeru/src -Ilibs/brick_http -Ilibs/brick_ipc/include -I$(HOST_DEPS)/include \
		apps/kikoeru/src/test_api.c \
		libs/brick_http/http.c \
		apps/kikoeru/src/kikoeru.c \
		apps/kikoeru/src/download.c \
		libs/brick_ipc/src/*.c \
		-L$(HOST_DEPS)/lib -o $(OUT_DIR)/tests/test_kikoeru_api -lz -lm -lpthread
	@$(OUT_DIR)/tests/test_kikoeru_api
	@echo "[HOST_CC] tests/test_dl_queue.c -> $(OUT_DIR)/tests/test_dl_queue"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Iapps/jellyfin/src -Ilibs/brick_http -Ilibs/brick_platform/include -Ilibs/brick_ipc/include -I$(HOST_DEPS)/include \
		tests/test_dl_queue.c \
		apps/jellyfin/src/download.c \
		libs/brick_http/http.c \
		apps/jellyfin/src/jellyfin.c \
		libs/brick_ipc/src/*.c \
		-L$(HOST_DEPS)/lib -o $(OUT_DIR)/tests/test_dl_queue -lz -lm -lpthread
	@$(OUT_DIR)/tests/test_dl_queue
	@echo "[HOST_CC] tests/test_http.c -> $(OUT_DIR)/tests/test_http"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Ilibs/brick_http -Ilibs/brick_ipc/include -I$(HOST_DEPS)/include \
		tests/test_http.c \
		libs/brick_http/http.c \
		libs/brick_ipc/src/*.c \
		-L$(HOST_DEPS)/lib -o $(OUT_DIR)/tests/test_http -lz -lm -lpthread
	@$(OUT_DIR)/tests/test_http
	@echo "[HOST_CC] tests/test_daemon_logic.c -> $(OUT_DIR)/tests/test_daemon_logic"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Idaemons/usbaudio/src -Ilibs/brick_ipc/include \
		tests/test_daemon_logic.c \
		-o $(OUT_DIR)/tests/test_daemon_logic
	@$(OUT_DIR)/tests/test_daemon_logic
	@echo "[HOST_CC] tests/test_art_cache.c -> $(OUT_DIR)/tests/test_art_cache"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Iapps/sonata/src/ui -I$(HOST_DEPS)/include \
		tests/test_art_cache.c apps/sonata/src/ui/art_cache.c \
		-L$(HOST_DEPS)/lib -o $(OUT_DIR)/tests/test_art_cache -lz
	@$(OUT_DIR)/tests/test_art_cache
	@echo "[HOST_CC] tests/test_vplayer_logic.c -> $(OUT_DIR)/tests/test_vplayer_logic"
	@$(HOST_CC) $(HOST_CFLAGS) -D_FORTIFY_SOURCE=2 -Werror=format-security \
		-Iapps/jellyfin/src \
		tests/test_vplayer_logic.c apps/jellyfin/src/cedar_dec.c \
		-o $(OUT_DIR)/tests/test_vplayer_logic -lm -ldl
	@$(OUT_DIR)/tests/test_vplayer_logic
	@if [ -f "$(HOST_DEPS)/lib/libsoxr.a" ]; then \
		echo "[HOST_CC] tests/test_oversample.c -> $(OUT_DIR)/tests/test_oversample"; \
		if command -v $(HOST_CXX) >/dev/null 2>&1 && [ -f "$(HOST_DEPS)/lib/libr8brain.a" ]; then \
			$(HOST_CXX) -O2 -DNDEBUG -DR8B_PFFFT_DOUBLE=1 -fno-exceptions -fno-rtti -Wall -Wextra \
				-Ilibs/brick_audio/oversample -I$(HOST_DEPS)/include -I$(HOST_DEPS)/include/r8brain \
				-c libs/brick_audio/oversample/os_r8brain.cpp -o $(OBJ_DIR)/host_audio/os_r8brain.o; \
			$(HOST_CC) $(HOST_CFLAGS) -Wno-unused-result \
				-Ilibs/brick_audio/oversample -I$(HOST_DEPS)/include \
				tests/test_oversample.c \
				libs/brick_audio/oversample/os_engine.c \
				libs/brick_audio/oversample/os_char_filters.c \
				libs/brick_audio/oversample/os_dsd.c \
				libs/brick_audio/oversample/os_fdl.c \
				libs/brick_audio/oversample/os_pffft.c \
				libs/brick_audio/oversample/os_fft_core.c \
				libs/brick_audio/oversample/os_fir.c \
				libs/brick_audio/oversample/os_limiter.c \
				libs/brick_audio/oversample/os_soxr.c \
				$(OBJ_DIR)/host_audio/os_r8brain.o \
				-L$(HOST_DEPS)/lib -lsoxr -lr8brain -lstdc++ -lm -lpthread -ldl \
				-o $(OUT_DIR)/tests/test_oversample; \
		else \
			echo "[HOST_CC] (no host g++; using tests/os_r8b_host_stub.c)"; \
			$(HOST_CC) $(HOST_CFLAGS) -DBRICK_HOST_NO_CXX=1 -Wno-unused-result \
				-Ilibs/brick_audio/oversample -I$(HOST_DEPS)/include \
				tests/test_oversample.c \
				tests/os_r8b_host_stub.c \
				libs/brick_audio/oversample/os_engine.c \
				libs/brick_audio/oversample/os_char_filters.c \
				libs/brick_audio/oversample/os_dsd.c \
				libs/brick_audio/oversample/os_fdl.c \
				libs/brick_audio/oversample/os_pffft.c \
				libs/brick_audio/oversample/os_fft_core.c \
				libs/brick_audio/oversample/os_fir.c \
				libs/brick_audio/oversample/os_limiter.c \
				libs/brick_audio/oversample/os_soxr.c \
				-L$(HOST_DEPS)/lib -lsoxr -lpffftd -lm -lpthread -ldl \
				-o $(OUT_DIR)/tests/test_oversample; \
		fi; \
		$(OUT_DIR)/tests/test_oversample 2 || exit 1; \
		echo "[HOST_CC] tests/test_dac_engine.c -> $(OUT_DIR)/tests/test_dac_engine"; \
		$(HOST_CC) $(HOST_CFLAGS) -DDAC_NOW_FILE='"c_now"' -DDAC_LINK_FILE='"link"' -Itests/stubs -Iapps/dac/src -Ilibs/brick_audio/include -Ilibs/brick_audio/oversample \
			-Ilibs/brick_ipc/include -I$(HOST_DEPS)/include -I$(HOST_DEPS)/include/r8brain tests/test_dac_engine.c tests/os_r8b_host_stub.c \
			apps/dac/src/engine.c apps/dac/src/asrc.c apps/dac/src/btsink.c apps/dac/src/btparse.c libs/brick_audio/src/tube_h2.c libs/brick_audio/src/crossfeed.c \
			libs/brick_audio/src/ir_fx.c libs/brick_audio/src/ir_wav.c libs/brick_audio/src/style_fx.c \
			libs/brick_ipc/src/*.c libs/brick_audio/oversample/*.c \
			-L$(HOST_DEPS)/lib -lsoxr -lpffftd -lm -lpthread -ldl -o $(OUT_DIR)/tests/test_dac_engine || exit 1; \
		(cd $(OUT_DIR)/tests && echo 'exit 0' > dac.sh && ./test_dac_engine) || exit 1; \
		echo "[HOST_CC] tests/test_adaptive.c -> $(OUT_DIR)/tests/test_adaptive"; \
		$(HOST_CC) $(HOST_CFLAGS) -DBRICK_HOST_NO_CXX=1 -Wno-unused-result -Idaemons/powertuner/src -Ilibs/brick_audio/oversample \
			-I$(HOST_DEPS)/include tests/test_adaptive.c daemons/powertuner/src/adaptive.c tests/os_r8b_host_stub.c \
			libs/brick_audio/oversample/*.c -L$(HOST_DEPS)/lib -lsoxr -lpffftd -lm -lpthread -ldl -o $(OUT_DIR)/tests/test_adaptive || exit 1; \
		$(OUT_DIR)/tests/test_adaptive || exit 1; \
		echo "[HOST_CC] tests/test_dsd_pipe.c -> $(OUT_DIR)/tests/test_dsd_pipe"; \
		$(HOST_CC) $(HOST_CFLAGS) -DBRICK_HOST_NO_CXX=1 -Wno-unused-result -Ilibs/brick_audio/oversample -I$(HOST_DEPS)/include \
			tests/test_dsd_pipe.c tests/os_r8b_host_stub.c libs/brick_audio/oversample/*.c \
			-L$(HOST_DEPS)/lib -lsoxr -lpffftd -lm -lpthread -ldl -o $(OUT_DIR)/tests/test_dsd_pipe || exit 1; \
		$(OUT_DIR)/tests/test_dsd_pipe || exit 1; \
		echo "[HOST_CC] tests/test_ir.c -> $(OUT_DIR)/tests/test_ir"; \
		$(HOST_CC) $(HOST_CFLAGS) -Ilibs/brick_audio/include -Ilibs/brick_audio/oversample -I$(HOST_DEPS)/include -I$(HOST_DEPS)/include/r8brain \
			tests/test_ir.c libs/brick_audio/src/ir_fx.c libs/brick_audio/src/ir_wav.c \
			libs/brick_audio/oversample/os_limiter.c libs/brick_audio/oversample/os_pffft.c -L$(HOST_DEPS)/lib -lsoxr -lm -lpthread -o $(OUT_DIR)/tests/test_ir || exit 1; \
		$(OUT_DIR)/tests/test_ir $(OUT_DIR)/tests || exit 1; \
	else \
		echo "ERROR: Missing x86_64 libsoxr.a in $(HOST_DEPS)/lib"; exit 1; \
	fi

.PHONY: apps
apps: libs
	@for a in $(APP_NAMES); do \
		$(MAKE) app app=$$a || exit 1; \
	done

.PHONY: daemons
daemons: libs
	@for d in $(DAEMON_NAMES); do \
		$(MAKE) daemon daemon=$$d || exit 1; \
	done

.PHONY: test_oversample_arm
test_oversample_arm: lib-brick_audio
	@mkdir -p $(OUT_DIR)/bin $(OBJ_DIR)/host_audio
	@echo "[CXX] tests/test_oversample.c -> $(OUT_DIR)/bin/test_oversample_arm"
	@$(CC) $(BASE_CFLAGS) -Ilibs/brick_audio/oversample -c tests/test_oversample.c -o $(OBJ_DIR)/host_audio/test_oversample_arm.o
	@$(CXX) $(OBJ_DIR)/host_audio/test_oversample_arm.o $(OUT_DIR)/lib/libbrick_audio.a \
		-L$(DEPS)/lib -lsoxr -lr8brain -lm -lpthread -ldl -o $(OUT_DIR)/bin/test_oversample_arm

check-headers:
	@echo "[check-headers] Syntax-checking public C99 headers..."
	@if [ -f libs/brick_platform/include/brick_platform.h ]; then \
		echo "  [CHECK] brick_platform.h (zero-SDL mode)"; \
		$(CC) $(BASE_CFLAGS) -Ilibs/brick_platform/include -x c -fsyntax-only libs/brick_platform/include/brick_platform.h || exit 1; \
	fi
	@if [ -f libs/brick_ipc/include/brick_ipc.h ]; then \
		echo "  [CHECK] brick_ipc.h (zero-SDL mode)"; \
		$(CC) $(BASE_CFLAGS) -Ilibs/brick_ipc/include -x c -fsyntax-only libs/brick_ipc/include/brick_ipc.h || exit 1; \
	fi
	@if [ -f libs/brick_audio/include/brick_audio.h ]; then \
		echo "  [CHECK] brick_audio.h (zero-SDL mode)"; \
		$(CC) $(BASE_CFLAGS) -Ilibs/brick_audio/include -Ilibs/brick_audio/oversample -x c -fsyntax-only libs/brick_audio/include/brick_audio.h || exit 1; \
	fi
	@if [ -f libs/brick_ui/include/brick_ui.h ]; then \
		echo "  [CHECK] brick_ui.h (with SDL2 headers)"; \
		$(CC) $(BASE_CFLAGS) $(CROSS_INC) -Ilibs/brick_platform/include -Ilibs/brick_ui/include -x c -fsyntax-only libs/brick_ui/include/brick_ui.h || exit 1; \
		echo "  [CHECK] brick_ui.h (BRICK_UI_NO_SDL headless mode)"; \
		$(CC) $(BASE_CFLAGS) -DBRICK_UI_NO_SDL -Ilibs/brick_platform/include -Ilibs/brick_ui/include -x c -fsyntax-only libs/brick_ui/include/brick_ui.h || exit 1; \
	fi

verify-glibc:
	@echo "[verify-glibc] Scanning target ELF binaries under $(OUT_DIR)/{bin,lib,dist} (max allowed: GLIBC_2.27)..."
	@failed=0; found=0; \
	for f in $$(find $(OUT_DIR)/bin $(OUT_DIR)/lib $(OUT_DIR)/dist -type f 2>/dev/null); do \
		if file "$$f" 2>/dev/null | grep -q "ELF "; then \
			found=1; \
			vers="$$($(READELF) -V "$$f" 2>/dev/null | grep -oE 'GLIBC_[0-9]+\.[0-9]+' | sort -Vu || true)"; \
			echo "  ELF: $$f -> $$(echo $$vers | tr '\n' ' ')"; \
			bad="$$(echo "$$vers" | awk -F'[_.]' 'NF>=3 { if ($$2 > 2 || ($$2 == 2 && $$3 > 27)) print $$0 }')"; \
			if [ -n "$$bad" ]; then \
				echo "ERROR: $$f requires unsupported GLIBC > 2.27: $$bad"; \
				failed=1; \
			fi; \
		fi; \
	done; \
	if [ "$$found" -eq 0 ]; then \
		echo "[verify-glibc] No target ELF binaries in $(OUT_DIR)/{bin,lib,dist} yet (skeleton OK)"; \
	fi; \
	for no_alsa in $(OUT_DIR)/bin/bricktodap $(OUT_DIR)/bin/brick_install_ui $(OUT_DIR)/bin/powertuner_daemon $(OUT_DIR)/bin/brick_osd $(OUT_DIR)/bin/brick_idle $(OUT_DIR)/bin/btaudio_daemon $(OUT_DIR)/bin/tailscale_state_pub $(OUT_DIR)/bin/settings_ui $(OUT_DIR)/bin/brick_gamepad; do \
		if [ -f "$$no_alsa" ]; then \
			echo "[verify-deps] Checking $$no_alsa (ZERO libasound)..."; \
			$(READELF) -d "$$no_alsa" | grep NEEDED || true; \
			if $(READELF) -d "$$no_alsa" | grep -q "libasound"; then \
				echo "ERROR: $$no_alsa must NOT depend on libasound!"; \
				failed=1; \
			fi; \
		fi; \
	done; \
	exit $$failed

package-bundle:
	@CROSS_COMPILE="$(CROSS_COMPILE)" SYSROOT="$(SYSROOT)" EXTRA_CFLAGS="$(EXTRA_CFLAGS)" \
		bash build/build_bundle.sh --skip-build $(if $(BUNDLE_VERSION),--version "$(BUNDLE_VERSION)",)

package-standalone:
	@if [ -z "$(STANDALONE_APP)" ]; then echo "Usage: make package-standalone STANDALONE_APP=sonata"; exit 1; fi
	@CROSS_COMPILE="$(CROSS_COMPILE)" SYSROOT="$(SYSROOT)" EXTRA_CFLAGS="$(EXTRA_CFLAGS)" \
		bash build/build_standalone.sh "$(STANDALONE_APP)" --version "$(or $(BUNDLE_VERSION),v1.0.0)"

clean:
	rm -rf $(OUT_DIR) $(OBJ_DIR)

# test tool for scripts/brickdbg.py banner, not part of any package
testbanner:
	@mkdir -p $(BIN_DIR)
	$(CC) -std=c99 -O2 -Wall -Wextra -Idaemons/powertuner/src scripts/testbanner/testbanner.c -o $(BIN_DIR)/testbanner
