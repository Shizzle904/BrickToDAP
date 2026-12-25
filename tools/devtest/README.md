# 掌机测试工具

连接设置与 `scripts/brickdbg.py` 相同。

## 一次手动测试

```powershell
python tools/devtest/testkit.py enter --minutes 60
python tools/devtest/testkit.py player 6 11      # 可选：隔离的 Sonata 放低音量测试音
python tools/devtest/testkit.py exit
```

`enter` 会确认没有在播放、备份设置和音量、保持唤醒、挂提示画面并静音。
还原由掌机上的看门狗完成：执行 `exit`、到时间、或在提示画面上长按 SELECT + START 都会触发。
掌机重启或掉电后，再执行一次 `exit`，按卡上的备份还原。

- `--no-grab`：测试需要注入按键时用。
- `--no-cover` 时实体按键不拦截。桌面被暂停期间按下的键会排队，不要碰掌机。
- 提示画面来自 `brickdbg banner`（需要先 `make testbanner`）。

## 长测

```powershell
python tools/devtest/testkit.py soak direct:6:11:10 soxr:6:5:90
python tools/devtest/testkit.py watch
```

阶段写法是 `名称:os_out:os_filter:分钟`。记录直接写在卡上的 `bricktodap_bak/<时间>-session/`。
低电量、电量下降过多或过热时自动停止。`watch` 把记录拉回 `local/test-records/`，
遇到异常、阶段结束或满 30 分钟时返回。

## 排查与日常

```powershell
python scripts/brickdbg.py state                 # 谁在播放、音量、电量、会不会睡眠
python scripts/brickdbg.py script test.sh        # 执行本地脚本，不用处理引号；加 -d 放后台
python scripts/brickdbg.py collect               # 出问题后打包日志和状态
python scripts/brickdbg.py key a --expect vibe   # 屏幕暗、桌面暂停、前台不对时拒绝按键
python tools/devtest/devtest.py install <stage>  # 装机统一走这里（带校验备份和回退）
python tools/hosttests.py                        # 电脑端测试一键跑
```
