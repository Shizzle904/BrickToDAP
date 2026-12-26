# Kikoeru / Jellyfin / Sonata 下载队列持久化与跨重启续传详细设计方案

- **目标模块**：`apps/kikoeru`、`apps/jellyfin`、`apps/sonata`、`libs/brick_ipc`（复用 `bi_file_commit` / `cJSON`）
- **基线版本**：Gitea `main`（`7222f11`，v0.1.5 之后；对应 [数据库审计报告.md](../数据库审计报告.md) 发现项 F-08）
- **硬件与存储约束**：TrimUI Brick（1 GB RAM、FAT32 SD 卡以 `sync` 挂载、断电敏感、`<= GLIBC_2.27`）
- **安全红线**：队列持久化文件绝不保存任何密码、JWT、Jellyfin AccessToken 或会话密钥。

---

## 1. 背景与现状盘点

当前三个影音应用的下载队列全部存放在**纯内存静态数组**中，离线库本身虽能从目录与 `meta.json` 扫描重建，但一旦应用退出、切回桌面被回收、进入深度休眠或意外断电，**所有未完成与排队中的下载任务会直接丢失**：

| 应用 | 源码位置 | 现有内存队列 | 现有 `.part` / 续传底座 | 当前重启行为 |
| :--- | :--- | :--- | :--- | :--- |
| **Kikoeru** | `apps/kikoeru/src/download.c:70` | `g_jobs[64]` | `http_download_file()` 已支持基于 `stat` 大小发 `Range` / 处理 `206` 与 `416`（`http.c:1510-1582`） | `dl_init()` 调用 `clean_stale_parts_in_work()`（`download.c:638-673`）**删掉了全部残留 `.part`**，任务丢失且重下需从 0 开始 |
| **Jellyfin** | `apps/jellyfin/src/download.c:54` | `g_jobs[256]` | Direct 模式保留 `video.mp4.part` 并走 `http_download_file_ex(..., resume_off, keep_partial)`；Transcode 模式写 `.tpart` 并在 `dl_init()` 清理（`download.c:399-400, 579`） | 任务清单丢失，虽然直连 `.part` 留在卡上，用户必须手动重新找到剧集并逐集点下载才能触发续传 |
| **Sonata** | `apps/sonata/src/dl/dl.c:408` | `jobs[]` | 调用 `yt-dlp` 下载至 `Downloads/`；仅支持手动导入 `Downloads/links.txt` | 任务队列丢失，已失败或排队链接需重新输入/导入 |

**本方案目标**：
1. 为三款应用建立统一规范的原子落盘队列 `queue.json`（含 `schema_version` 与损坏隔离 `.bad`）；
2. 重启后自动恢复未完成与排队任务，配合现有 Range/206 或 `yt-dlp --continue` 实现**真跨重启断点续传**；
3. 严控写盘频率与 FAT32 写入原子性，保护 SD 卡寿命，杜绝断电截断与凭据泄漏。

---

## 2. 统一持久化规范

### 2.1 存储路径与命名

| 应用 | 持久化路径 | 损坏隔离路径 |
| :--- | :--- | :--- |
| **Kikoeru** | `<download_dir>/queue.json`（默认 `Apps/Kikoeru/downloads/queue.json`） | `<download_dir>/queue.json.bad` |
| **Jellyfin** | `<download_dir>/queue.json`（默认 `Apps/Jellyfin/downloads/queue.json`） | `<download_dir>/queue.json.bad` |
| **Sonata** | `<out_dir>/queue.json`（默认 `Apps/SonataBrick/Downloads/queue.json`） | `<out_dir>/queue.json.bad` |

### 2.2 原子写、格式与损坏隔离规则

1. **统一原子提交**：全部使用 `libs/brick_ipc` 已有的 `bi_write_file_atomic()` / `bi_file_commit()`（无 BOM UTF-8 + Unix LF，写临时文件并校验 `fflush/ferror/fsync` 后原子 `rename`），绝不原地截断覆写。
2. **文件结构与版本头**：
   ```json
   {
     "schema_version": 1,
     "saved_at": 1798250000,
     "jobs": [ ... ]
   }
   ```
3. **容错与损坏隔离**：
   - 文件不存在：视为正常空队列；
   - 文件超限（`> 512 KB`）、JSON 解析失败、或 `schema_version` 不支持：将其 `rename` 为 `queue.json.bad`（记录日志，不静默清空用户历史排障线索），随后以空队列启动；
   - 单条任务缺必填字段或 `work_id/item_id` 校验失败（防路径穿越）：仅跳过该坏条目，其余条目正常恢复。
4. **写入节流（护 SD 卡闪存）**：
   - **允许落盘的时机**：入队（`dl_enqueue_*`）、任务状态变化（`QUEUED → RUNNING → DONE / FAILED / CANCELLED`）、重试（`dl_retry_job`）、取消（`dl_cancel_job`）、清理已完成（`dl_clear_finished_jobs`）、优雅退出（`dl_shutdown`）；
   - **禁止落盘的时机**：下载进度字节回调（`cur_bytes` / `speed_bps` 每秒刷新）**绝不触发写盘**；断点字节数直接由磁盘 `.part` 的真实 `stat().st_size` 决定，天然零同步漂移。
5. **凭据零落盘**：
   - `queue.json` 不得包含任何 `token`、`Authorization`、`password`、`api_key` 或带 `?token=` 的完整媒体流 URL；恢复执行时统一从内存中的当前会话（`g_dl_cli.token` / `g_sess.token`）动态拼装请求。

---

## 3. 各应用精细数据模型与恢复状态机

### 3.1 Kikoeru（`apps/kikoeru/src/download.c`）

#### 持久化字段（每条 `DlJob`）
```json
{
  "scope": 0,
  "state": 0,
  "work_id": 123456,
  "work_title": "示例作品标题",
  "scope_label": "CD1",
  "target_node_idx": -1,
  "target_rel_path": "CD1/01_track.flac",
  "total_tracks": 12,
  "done_tracks": 4,
  "failed_tracks": 0,
  "error": ""
}
```
- **稳定目标定位**：除 `target_node_idx` 外额外保存 `target_rel_path`（文件夹或音轨在作品树中的规范相对路径）；重启重新拉取作品树后，优先按 `target_rel_path` 匹配目标节点，避免服务端目录树微调导致 `target_node_idx` 错位。
- **核心改动 —— 保护恢复中任务的 `.part`**：
  - 改造 `dl_init()` 顺序：**先加载 `queue.json` 恢复待续传任务集 → 再执行 `dl_rescan()` 扫描离线库**；
  - 改造 `clean_stale_parts_in_work(int work_id)`：检查 `work_id` 是否在已恢复的 `QUEUED` 任务集合内；
    - 若**在待续传队列中**：**保留**该作品目录下的 `.part` 文件，交由下载线程直接走 `http.c` 的 `Range: bytes=<offset>-` 续传（若服务端返回 `416` 自动回退从 0 重下）；
    - 若**不在待续传队列中**（例如用户曾取消或已被移除的孤儿任务）：保持现有行为删除陈旧 `.part`，避免 SD 卡空间泄漏。
- **断点一致性加固（可选二期）**：记录音轨 `expected_size`（来自作品树或首包 `Content-Length`），续传前若 `.part` 大小 `> expected_size` 则直接截断重下。

### 3.2 Jellyfin（`apps/jellyfin/src/download.c`）

#### 持久化字段（每条 `DlJob`）
```json
{
  "item_id": "a1b2c3d4e5f6",
  "name": "第 01 集",
  "series_name": "示例剧集",
  "season_num": 1,
  "ep_num": 1,
  "media_type": 2,
  "audio_idx": 1,
  "sub_idx": 2,
  "quality": 2,
  "dl_mode": 0,
  "state": 0,
  "etag": "\"abc123\"",
  "expected_bytes": 1048576000,
  "error": ""
}
```
- **Direct vs Transcode 差异化恢复**：
  - **Direct 模式（`dl_mode == DL_MODE_DIRECT`）**：`video.mp4.part` 在磁盘保留；恢复任务进入 `QUEUED` 后，工作线程检测到非空 `.part` 直接以 `resume_off = st.st_size` 发起 `http_download_file_ex()` 续传；同时可选发 `If-Range` / 核对 `Content-Range` 总长度与 `expected_bytes`，若服务端片源被替换则自动从 0 重下。
  - **Transcode 模式（`dl_mode == DL_MODE_TRANSCODE`）**：服务端实时转码流不支持字节续传，保留现有 `dl_init()` 清理 `.tpart` 逻辑，重启后队列中的转码任务直接以 `QUEUED` 状态重新发起完整下载。
- **整季批量下载优化**：`dl_enqueue_season()` 一次性入队多集时，在全部追加完毕后**合并触发一次 `queue_save_locked()`**，避免 24 集触发 24 次 FAT32 写入。
- **鉴权等待机制**：若应用冷启动时用户尚未完成登录或会话过期（`!g_sess.token[0]`），已恢复的任务先保持 `QUEUED` 挂起，直到 `dl_update_session()` 注入有效会话后自动 `pthread_cond_broadcast(&cv_jobs)` 唤醒工作线程。

### 3.3 Sonata（`apps/sonata/src/dl/dl.c`）

#### 持久化字段（每条 `DlJob`）
```json
{
  "url": "https://example.com/watch?v=...",
  "label": "示例曲目",
  "playlist": false,
  "state": 0,
  "error": ""
}
```
- **与 `Downloads/links.txt` 协同**：
  - 启动时先加载 `Downloads/queue.json`，还原上次未完成的 `QUEUED` / `RUNNING`（重置为 `QUEUED`）以及最近 `FAILED` 记录（供用户在 UI 中一键重试）；
  - 手动触发 `dl_import_links()` 时，自动跳过已在持久化队列中存在相同 `url` 的条目，防止重复入队；
  - 调用 `yt-dlp` 时显式传入 `--continue`（保留未下完的 `.part` 续传），任务完成并清理后自动淘汰过旧的 `DONE` 记录（上限保留最近 32 条）。

---

## 4. 统一状态恢复策略与 UI 交互

### 4.1 重启后的状态映射表

| 上次落盘状态 | 重启后加载状态 | 说明 |
| :--- | :--- | :--- |
| `DL_ST_RUNNING` | `DL_ST_QUEUED` | 异常中断/关闭时正在下载，自动回到队首准备续传 |
| `DL_ST_QUEUED` | `DL_ST_QUEUED` | 保持原排队顺序 |
| `DL_ST_FAILED` | `DL_ST_FAILED` | 保留失败条目与错误原因，方便用户手动按「重试」 |
| `DL_ST_DONE` | 不恢复（或仅保留最近 16 条） | 已在离线库中可见，避免重启后队列冗余膨胀 |
| `DL_ST_CANCELLED` | 丢弃 | 用户主动取消的任务不再恢复，同步允许清理对应 `.part` |

### 4.2 自动续传与网络就绪保护

- **防止无网秒失败**：冷启动后 Wi-Fi 可能仍在协商（DHCP 需要 2–5 秒）。工作线程首次拉起恢复任务前，若检测到网络未就绪或首包连接失败（`ENETUNREACH` / DNS 失败），执行**有限指数退避重试**（`2s → 5s → 10s`，最多 3 次），避免开机尚未连上 Wi-Fi 就把整个恢复队列瞬间全部标为 `FAILED`。
- **防误耗流量 / 电量控制**：
  - 优雅退出（`dl_shutdown()`）：仅设置退出标志、等待当前 HTTP 读取块安全中断并保留 `.part`，把当前 `RUNNING` 记为 `QUEUED` 落盘，**不把 `RUNNING` 误标为 `CANCELLED`**；
  - 保持现有「下载中阻止自动休眠」机制，任务恢复执行后自动重新激活 `bp_keep_awake`。

---

## 5. 共享代码抽离与实施分期

为避免三处各写一套重复 JSON 读写逻辑，可在 `libs/brick_ipc`（或新增极简工具头 `bi_dl_queue.h`）统一封装通用外壳：
- `bi_json_file_load_checked(path, max_bytes, &root)`：带大小上限检查 + 损坏自动 `rename` 为 `.bad`；
- `bi_json_file_save_atomic(path, root)`：基于 `cJSON_PrintUnformatted` + `bi_write_file_atomic` 单步原子提交。

**建议分 3 期落地（每期独立 PR）**：
1. **一期（基础设施 + Kikoeru）**：补齐 `bi_json_file_*` 辅助函数；Kikoeru 接入 `queue.json` 持久化并修复 `clean_stale_parts_in_work()` 保留待续传 `.part`；新增 `apps/kikoeru/src/test_api.c` 队列持久化与 `.part` 保留用例。
2. **二期（Jellyfin）**：接入 `queue.json`、整季合并写盘、会话就绪唤醒与 Direct/Transcode 差异化恢复；补充 `apps/jellyfin/src/test_api.c` 单元测试。
3. **三期（Sonata）**：接入 `Downloads/queue.json`、`links.txt` 去重与 `yt-dlp --continue` 续传；补充宿主机单测。

---

## 6. 宿主机测试与真机验收清单

### 6.1 宿主机自动化单元测试
- **序列化往返**：满队列（64 / 256 条）、中文/日文/特殊符号标题、不同 `scope` / `dl_mode` 写盘后重读逐字段一致；
- **状态迁移**：模拟进程崩溃（`RUNNING` 落盘）→ 重新 `dl_init()` 恢复为 `QUEUED`；`CANCELLED` 不恢复；
- **Kikoeru `.part` 保护**：在队列中的 `RJxxxx/*.part` 在 `dl_init()` 后存活，不在队列中的孤儿 `RJyyyy/*.part` 被清理；
- **损坏与边界防护**：截断/乱码 `queue.json` 自动隔离为 `queue.json.bad` 而不崩溃；含 `../` 非法 `item_id` 的条目被拒绝；
- **凭据扫描断言**：生成的 `queue.json` 文本中不包含 `token`、`password`、`Authorization` 或测试密钥字样；
- **批量写节流验证**：整季 24 集入队仅触发 1 次落盘，进度回调 100 次触发 0 次落盘。

### 6.2 真机验收清单（后续上机阶段执行）
- Kikoeru 下载多轨作品至第 3 轨 50% 时退出应用再重进：自动从第 3 轨断点继续，已下完的第 1–2 轨直接跳过；
- Jellyfin 整季直连下载中途重启掌机：开机 Wi-Fi 就绪后自动续传 `.part`，无重复下载与损坏；
- Jellyfin 转码下载中途强退再重进：旧 `.tpart` 被清理且任务自动重下至完成；
- 队列全部完成后验证 `queue.json` 体积回落、SD 卡无残留 `.part` / `.tmp`。
