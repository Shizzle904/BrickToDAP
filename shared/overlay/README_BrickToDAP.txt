BrickToDAP v0.2.0 - stock OS overlay for TrimUI Brick (TG3040)
================================================================

[简体中文]

安装
  1. 把压缩包里的全部内容（System、Apps 两个文件夹和本文件）解压到 TF 卡根目录，
     遇到同名文件夹选择“合并 / 覆盖”。
  2. 插卡开机，进入原厂界面的「应用」，运行「安装 BrickToDAP」。
     屏幕会显示安装步骤清单，并先备份校验原厂 MainUI。
     成功后约 2 秒自动重启进入 BrickToDAP；失败则留在原厂界面，原因写在 System/bricktodap/install.log。
  3. 进入桌面后先在「系统设置」里连接 Wi-Fi。
     Kikoeru / Jellyfin 需要服务器地址：把 Apps/Kikoeru 或 Apps/Jellyfin 里的
     config.ini.example 复制为 config.ini 并填写。

临时回到原厂界面：开机时按住 L2 + R2。
彻底恢复原厂界面：桌面「全部应用」→「恢复原厂桌面」（文件保留在卡上，可随时重新安装）。
升级：把新版覆盖包解压覆盖即可，桌面主题、桌面卡片和各应用配置保留。
      从 v0.1.6 或更早版本升级时，建议再运行一次「安装 BrickToDAP」（开机启动脚本有更新，含关机/重启前干净卸载 SD 卡保护）。
许可证与第三方声明：System/bricktodap/licenses/。

排错：「应用」里看不到安装入口、卡上其他内容也都不显示 = 卡没有被挂载。
  多见于写过系统镜像的旧卡（残留 GPT 分区表头）。电脑上用 diskpart 执行 clean、
  新建主分区后重新格式化为 FAT32；或参照项目 README「排错」一节用 SSH 清除。
SSH：固件 1.1.1 原厂自带（端口 22，root / tina，支持 SFTP），建议用 passwd 改密码。
     固件 1.1.0 需另装 BrickTools 开启。

[English]

Install
  1. Extract everything in this archive (the System and Apps folders and this file) to the
     root of the SD card. Merge folders when asked.
  2. Boot the stock UI, open Apps and run "Install BrickToDAP".
     The screen shows step-by-step progress and verifies the MainUI backup first.
     On success it reboots into BrickToDAP after ~2 s; on failure check System/bricktodap/install.log.
  3. On the BrickToDAP desktop, join Wi-Fi in System Settings first.
     Kikoeru / Jellyfin need a server: copy config.ini.example to config.ini in
     Apps/Kikoeru or Apps/Jellyfin and fill it in.

Stock UI for one boot: hold L2 + R2 while powering on.
Back to the stock UI for good: All Apps -> "Restore Stock UI" (files stay on the card).
Upgrade: extract the new overlay on top; the desktop theme, home cards and app settings are
kept. Coming from v0.1.6 or earlier, run "Install BrickToDAP" once more to update the boot
wrapper (clean shutdown & SD unmount guard). Licenses and third-party notices: System/bricktodap/licenses/.

Troubleshooting: no installer in Apps and nothing else from the card either = the card
  is not mounted. Usually an old card that once held a system image (stale GPT header).
  On a PC: diskpart -> clean -> create partition primary, then format FAT32; or clear
  it over SSH as described in the project README ("Troubleshooting").
SSH: built into firmware 1.1.1 (port 22, root / tina, SFTP enabled); change the password
     with passwd. Firmware 1.1.0 needs BrickTools.
