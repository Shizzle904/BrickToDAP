# 上机测试清单（b504d6c + 自适应降频 7ac4791）

脚本在 `tools/devtest/`，电脑端自检：`python tests/test_devtest.py`。
连接设置与 `scripts/brickdbg.py` 相同。报告写到 `local/devtest/`，不入库。

## 这一版装什么

统一版本的二进制从提交 `2dd9fef` 编译（NAS 交叉编译、GLIBC 核对和电脑端测试通过），
放在工作区的 `local/stage-2dd9fef/`，共 101 个文件；之后的提交只改测试脚本和本清单。

- `System/bricktodap/`：桌面、启动检查、脚本、主题、字体、证书
- `System/bricktodap/daemons/`：powertuner（守护进程、brick_osd、brick_idle）、usbaudio、btaudio、tailscale
- `Apps/`：SonataBrick、Kikoeru、Jellyfin、BrickDAC、BrickBT、SettingsUI
- `/usr/lib/alsa-lib/libasound_module_pcm_usbeq.so`（掌机上已有时一起换）

守护进程、各应用和设置必须一起更新。只有内容不同的文件会被备份和覆盖，实际清单以 `plan` 的输出为准。
`stage-342a2d0` 是旧版本，不要再装。

## 执行顺序

1. `devtest.py snapshot`：把设置文件和播放状态存到掌机卡上（含登录信息，不下载到电脑）。
2. `devtest.py plan <stage>`：看看会改哪些文件（只读）。
3. `devtest.py install <stage>`：逐个备份并核对 sha256，全部一致才写入；上传失败自动回退。
4. 重启掌机让新程序生效（需用户同意），然后 `run post --stage <stage>`。
5. 依次跑下表的项目。
6. `devtest.py restore <snapshot>`；需要退回旧版本时 `devtest.py rollback <backup>`。

用户自己的主题、按键和应用配置（`active_theme.conf`、`buttons.ini`、`themes.ini`、`config.ini`、`session.ini`）只在缺失时安装。

## 脚本自动判定

| 项目 | 命令 | 需要用户做什么 | 约耗时 |
|---|---|---|---|
| 装机文件、动态库、守护进程、崩溃日志 | `run post` | 无 | 2 分钟 |
| 护电三档、充电位、重启守护进程后保持、停止后恢复充电 (#6) | `run charge` | 插电，电量 85% 以上 | 3 分钟 |
| 息屏降频与亮屏恢复、掌机保存的旧省电档 (#10) | `run screen-off` | 停在亮屏桌面 | 2 分钟 |
| 蓝牙接收：切角色、连接、编码、出声、A/左右键、强杀与正常退出后恢复 (#9) | `run bt` | 打开应用两次，手机连接放歌 | 10 分钟 |
| DAC 连续播放无停顿、无欠载 | `run dac --minutes 10` | 接电脑，两端选 384 kHz 播放 | 10 分钟 |
| Sonata 切到后台继续播放 | `run background` | 放歌后按 START | 2 分钟 |
| 深睡中断屏蔽与恢复、进入 S3、唤醒来源 (#11) | `run sleep-before` / `run sleep-after` | 手动选深度休眠、按键唤醒 | 30 分钟以上（无人值守） |

长时间采样（温度、电量、充电位、频率）：`run soak --minutes N`。
用于护电长时间停充（建议 60 分钟），以及息屏发热对比（省电档关 / 均衡各 10 分钟）。

## 自适应降频

跑之前确认各应用里没有手动选 CPU 模式（手动选的优先，自适应不接管）。
每个 `run ad-*` 结束时把 `power.conf` 写回原样并重启守护进程。

| 项目与通过标准 | 命令 | 需要用户做什么 | 约耗时 |
|---|---|---|---|
| 原始 / PCM / DSD64 / 128 / 256 建议档各 10 分钟，断音数不增加；低一档只记录 | `run ad-load --minutes 10` | 按提示在音效面板换 5 次组合 | 105 分钟（大多无人值守） |
| 切歌、跳进度、131K/65K 长滤波，44.1k / 96k / 192k / DSD 无断音 | `run ad-tracks --minutes 10` | 备好队列，跳进度、换滤波 | 10 分钟 |
| 亮屏不低于 600 MHz，暗屏熄屏到 408 MHz，升频立即、降频约 5 秒后 | `run ad-screen` | 停在桌面，让它进一次暗屏 | 5 分钟 |
| 杀掉播放器、切到游戏后回到原预设 | `run ad-release` | 放歌，再开一个游戏 | 5 分钟 |
| 改选预设并重启守护进程后保持关闭 | `run ad-off` | 无 | 1 分钟 |
| Jellyfin 播放与熄屏为 1608 MHz × 4 核 | `run ad-jellyfin` | 放视频、按电源键 | 5 分钟 |

手动确认：

- 小尾巴、3.5mm、蓝牙在自适应开启时的听感。
- 600 MHz 下桌面动画、曲库扫描、下载是否流畅。
- 后台放歌玩游戏是否掉帧。
- 拔电，同样用 1 小时对比开和关的掉电与温度（`run soak --minutes 60` 各一次）。
- Jellyfin 是否卡顿（它不上报断音次数）。

## 只能手动确认

`devtest.py shot <名字>` 可截图辅助。

- 过渡动画：其余四套主题在真机上的样子和流畅度。
- 蓝牙接收：图标与界面观感、歌曲信息是否与手机一致、音质、走开再回来能否重连、iPhone 与安卓各一次、3.5mm 与顶口小尾巴输出。
- 回归：切回发射模式后，LDAC / aptX HD 蓝牙耳机照常连接和播放。
- 护电：设置页与 MENU+SELECT 面板的「充电上限」显示；拔插电源；整机重启后保持；长时间停充时掌机发热。
- DAC：384 kHz 有没有破音；实体按键（L2/R2 快退快进在网页里已知无效）。
- #10：手感上发热是否减轻；Jellyfin 息屏播放是否卡顿。
- #11：休眠期间有没有自己亮屏，充着电和拔着电各一次。
- Sonata：四个列表按 Y 排序与 L2/R2 分组跳转；自动封面在 CD、磁带、杂志、花瓣主题下的样子。
- Kikoeru：MENU+START 音效面板，单项只对 Kikoeru 生效、可还原。

## 待补

- 自适应降频的低一档用 `app_tune` 锁频，核心数沿用建议值；超出实测表的高采样率文件只能靠 `ad-tracks` 发现问题。

## 注意

- 护电的默认参数还没经用户确认；`run charge` 会临时打开，结束时关回原值。
- 按键注入前会检查前台应用和暗屏状态，不符合就跳过，不会盲按。
- DAC 应用打开时 adb 不可用；脚本走 SSH，实际是否受影响以上机为准。
- `brickdbg` 的 L2/R2 是按钮码，对模拟轴无效，相关项目靠手动。
