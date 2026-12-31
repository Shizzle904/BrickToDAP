# 更新日志 / Changelog

本文件汇总 BrickToDAP 整合覆盖包的顶层变更记录；各子组件的详细历史改动请参阅对应目录下的 `CHANGELOG.md`（[`apps/sonata/CHANGELOG.md`](apps/sonata/CHANGELOG.md)、[`apps/kikoeru/CHANGELOG.md`](apps/kikoeru/CHANGELOG.md)、[`apps/jellyfin/CHANGELOG.md`](apps/jellyfin/CHANGELOG.md)、[`daemons/powertuner/CHANGELOG.md`](daemons/powertuner/CHANGELOG.md)、[`daemons/usbaudio/CHANGELOG.md`](daemons/usbaudio/CHANGELOG.md)、[`daemons/btaudio/`](daemons/btaudio/)、[`daemons/tailscale/CHANGELOG.md`](daemons/tailscale/CHANGELOG.md)）。

## v0.2.0 (2026-12-31)

### 核心新增

- **Jellyfin 全志 Cedar 硬件解码**：采用混合硬解管线（动态加载系统 `/usr/lib/libvdecoder.so` 与 `libMemAdapter.so`），支持 H.264 / HEVC 8-bit 4:2:0 硬解与 VE 硬件降采样（1080p 实测 CPU 占用较软解降低约 9.7×–13.3×），不支持格式或初始化失败自动无缝回退软解。接入 `aarch64` NEON 4K 2× 降采样、`SDL_RENDERER_PRESENTVSYNC` + 单调平滑 A/V 时钟 PLL（60 Hz 稳帧）、Seek/断点续播与蓝牙延迟音画同步、原画直连非默认音轨相对映射，以及无硬解格式或码率超限提示。
- **系统设置重整与运维工具**：设置页重整为 5 个标签，并入可逆的「开机加速」（SHA256 备份校验、一键复原）；新增「存储与恢复」缓存清理页与一键脱敏诊断报告导出；安装器升级为帧缓冲步骤清单进度界面（原厂 `MainUI` 备份提前并校验）。
- **三区 RGB LED 灯效与状态灯语**：顶部、肩键、F 键三区独立灯效、充电/低电等状态灯语与息屏策略；应用内灯效跟随全局亮度、手柄按键响应与顶部光条亮度拉齐。
- **Sonata**：新增本地播放统计与「智能」动态歌单（最近常听 / 久未重温 / 新导入）、秒开后台扫描与 CUE 缓存、中文拼音首字母检索与播放队列、异步多编码长歌词滚动、睡眠定时到期前 30 秒平滑渐弱与三种到时动作（暂停熄屏 / 深度休眠 / 保存关机）。
- **Kikoeru**：睡眠定时到期前 30 秒渐弱与深度休眠、弱网精准时间戳续播与下载队列修复、搜索与双语字幕增强、护卡主封面缓存。
- **蓝牙与音频**：新增蓝牙多设备一键快切、意外断连有限次退避重连（`5s → 15s → 30s → 60s`）、BlueZ GATT / HFP 耳机电量探测；暂停/切歌/拖动/换设备平滑淡入淡出、耳机衰减与左右平衡、避开 352.8 kHz 开关、DAC 风格与 IR 卷积、蓝牙手柄 DirectInput 预设与断连自动回连。
- **桌面、Wi-Fi 与通用 UI**：异步 `wpa_ctrl` Wi-Fi 配网与主题 Wi-Fi/外设插拔 OSD、全应用长按连发统一、软键盘 `L1/R1` UTF-8 光标移动、图片级联降采样与 SDF 抗锯齿圆角优化、全部应用固定提供 USB 传歌。

### 性能与可靠性修复

- 消除守护进程与手柄待连接轮询风暴；修复退出子应用后残留输入事件导致循环重开的问题；关机/重启前优雅停进程并干净卸载 SD 卡（需重跑一次安装以更新启动包装脚本）；`brick_idle` 增加 `keymon` 看门狗自动保活；Native DSD 播放中拔出 USB DAC 可正确检测。
- 完成两轮全库可靠性审计修复：音频路由仲裁改为单调时钟与行缓冲重构、ALSA mixer 句柄缓存与非阻塞 PCM worker、命令 FIFO 权限收紧至 `0600`、Kikoeru 墙钟跳变保护、Jellyfin 登录全异步化与统一 HTTP 栈（支持 `SIGTERM` 中断检查点）、息屏 LED 律动 `200 ms` 节流对齐；大幅扩充宿主机 C99 单元测试。

### 已知遗留与说明

- 音频独占抢占同步阶梯在极端失败路径（如 DSD + 暂停失败）下最坏约 `1.66 s`/对端（保留 `EBUSY` 独占语义的架构决策）。
- Kikoeru / Jellyfin / Tailscale 凭据以明文存于 FAT32 TF 卡，请仅在可信局域网或隧道内使用，转让设备前请删除。
- `bluetoothd` AVRCP 绝对音量补丁按特征字节匹配（实测 1.1.1 固件 ELF 不含 GNU Build-ID）。
- 极简模式、音频链路统一解耦与按输出设备自动切换信号链预设留作后续版本规划。

---

## 历史版本摘要（v0.1.0 – v0.1.6）

- **v0.1.6**（2026-12-26）：Sonata 整轨 CUE 分轨、下载队列重启续传、DAC 断连提示与 `F1`/`F2` 控制支持、自适应降频调优、USB 传歌异步提速至约 13 MB/s。
- **v0.1.5**（2026-12-25）：音效面板风格页、IR 卷积、Crossfeed、DAC 模式、蓝牙接收/手柄、启动/退出过渡动画、充电上限、自适应降频、蓝牙分设备音量记忆。
- **v0.1.4**（2026-12-21）：磁带透明水晶壳主题与 CD 盒透视翻盖重构、同步焦点动画与界面细节修复。
- **v0.1.3**（2026-12-20）：原子写入防丢数据、升级保留主题与配置、Tailscale/EQ 修复、随包附带许可证文本。
- **v0.1.2**（2026-12-20）：闲置暗屏与深度休眠接管、主题 OSD、启用 `F1`/`F2`、胆味（H2）与 CD 立体声频谱。
- **v0.1.1**（2026-12-19）：Kikoeru 续播与忙时空转修复、毛玻璃设置弹窗。
- **v0.1.0**（2026-12-19）：首个整合覆盖包版本，5 套布局 × 8 套配色、自定义卡片与一键安装/恢复。
