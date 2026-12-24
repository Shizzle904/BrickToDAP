# BrickGamepad — 蓝牙手柄模式（独立应用）

基于 BrickToDAP 的蓝牙接收器（`BrickBT` / `btaudio` 角色切换与无痕恢复机制）及 DAC 模式键盘控制方案（`BrickDAC` / `remote.c` 媒体与键盘布局）设计的纯用户态蓝牙 HID 独立软件。

## 核心特性

1. **零内核模块 · 纯用户态 Classic Bluetooth HIDP**：
   - 利用 BlueZ 5.54 原生 `org.bluez.ProfileManager1` 注册标准 HID 1.1 SDP 记录，使用原生 Linux `AF_BLUETOOTH / BTPROTO_L2CAP` Socket 监听 `PSM 0x0011`（控制）与 `PSM 0x0013`（中断），无需任何 `.ko` 模块或 `libbluetooth`/`libdbus` 编译头依赖（运行时 `dlopen("libdbus-1.so.3")`）。
   - 支持 **Windows / Android / Linux / macOS / Steam / 模拟器**免驱即插即用。
2. **三合一复合 HID（无需重配对即可热切模式）**：
   - **Report ID 1 — 标准游戏手柄**：16 键位图 + 8 向 Hat Switch + 4 虚拟摇杆轴 + 2 模拟扳机轴（L2/R2）；支持 **Xbox / 任天堂**键位互换，并针对无摇杆掌机提供「十字键 / 模拟左摇杆 / FN 拨杆即时切换」。
   - **Report ID 2 — 6 键无冲无线键盘**：沿用 DAC 键盘布局并升级为真 6KRO + `F1=Ctrl` / `F2=Alt` 组合键。
   - **Report ID 3 — 无线媒体遥控**：完整继承 DAC 媒体键位（音量、播放/暂停、上下曲、快进快退、全屏、浏览器前进/后退）。
3. **低延迟原始输入与防误触**：
   - 直读 `/dev/input/js0` 维护实时按键位图，支持真正的多键并发按住与松开；透传态下短按 `MENU` 发送 Home/Guide，**长按 `MENU` (0.8s)** 或 **`MENU + START`** 呼出本机设置菜单。
   - 短按电源键走 `/dev/disp` 安全息屏，进入 0 FPS 无线手柄省电模式。
4. **蓝牙角色切换与无痕恢复（`btpad.sh`）**：
   - 临时 `mount --bind` 注入 `bluetoothd -P input`（释放 PSM 17/19）与 `Class = 0x002508`，暂避 `btaudio` 防止 A2DP 争抢带宽；正常退出或异常崩溃由 `launch.sh` 兜底恢复原有 Stock OS 或 BrickToDAP 蓝牙耳机环境。

## 构建与主机模拟测试

```sh
# 交叉编译（需 tg5040-toolchain）
make libs app app=gamepad verify-glibc

# 主机侧 C99 单元测试
make host-tests

# 跨平台代码模拟与 btpad.sh/launch.sh 端到端脚本验证
python tests/sim_gamepad_verify.py
```
