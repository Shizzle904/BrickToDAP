#ifndef BT_CTRL_H
#define BT_CTRL_H

#include "bt_common.h"

void bt_ctrl_init(const char *appdir);
void bt_ctrl_ensure_started_async(void);

const BtSettings *bt_ctrl_settings(void);
BtSettings *bt_ctrl_settings_mut(void);

int  bt_ctrl_save_and_reload(void);
void bt_ctrl_poll_snapshot(BtSnapshot *out);

void bt_ctrl_start_daemon_async(void);
void bt_ctrl_stop_daemon_async(void);
void bt_ctrl_install_hook_async(void);
void bt_ctrl_uninstall_hook_async(void);
void bt_ctrl_restart_bluealsa_async(void);
void bt_ctrl_set_bt_power_async(int on);
void bt_ctrl_reconnect_last_async(void);
int  bt_ctrl_switch_codec(const char *codec);
int  bt_ctrl_switch_device(const char *mac);
int  bt_ctrl_disconnect_device(void);
int  bt_ctrl_avrcp_max(void);
int  bt_ctrl_preview_start(void);
int  bt_ctrl_preview_stop(void);

int  bt_ctrl_boot_enabled(void);
int  bt_ctrl_set_boot_enabled(int on);

int  bt_ctrl_read_logs(char lines[][160], int max_lines, int which_log);
void bt_ctrl_clear_logs(void);

#endif /* BT_CTRL_H */
