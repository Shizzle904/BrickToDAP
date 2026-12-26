# Sonata 整轨 CUE 分轨支持详细设计方案

- **目标模块**：`apps/sonata`（曲库扫描、缓存、解码引擎、歌单/续播、歌词、封面、标签页）
- **基线版本**：Gitea `main`（`7222f11`，v0.1.5 之后）
- **硬件与 ABI 约束**：Allwinner A133P（4× A53 @ 1.8 GHz）、1 GB RAM、FAT32 SD 卡、`aarch64` Linux `<= GLIBC_2.27`
- **范围说明**：本方案只设计 Sonata 整轨 `.cue` 分轨支持；不涉及嵌入式 CUESHEET 元数据块写入，也不改写任何用户音频文件。

---

## 1. 背景与目标

当前 Sonata (`apps/sonata/src/library/library_scan.c:99-105`) 仅扫描单轨音频文件（`mp3 / flac / opus / ogg / oga / m4a / wav`），不支持 `.cue` 分轨表。对于无损音乐收藏中常见的「整轨镜像 + `.cue`」专辑（如 `CDImage.flac + CDImage.cue`、`Album.wav + Album.cue`），目前会出现以下痛点：

1. 整张专辑只能作为一个 40–70 分钟的超长单曲出现，无法按曲目浏览、切歌、搜索、收藏或加入歌单；
2. 无法显示各单轨的曲名、演唱者与单轨时长，也无法精准匹配单轨 `.lrc` 歌词；
3. 手动拖动进度条定位曲目体验极差。

**本方案目标**：
- 在保持 1 GB RAM 轻量内存预算与 FAT32 断电安全的前提下，原生支持外挂 `.cue`（单文件整轨与多 `FILE` 混合 CUE）；
- 支持同文件相邻分轨的**零重新打开无缝切轨（Zero-Reopen Gapless）**，避免切轨时重开 FFmpeg/ALSA 导致爆音或断流；
- 兼容现有歌单、收藏、断点续播、搜索、排序、封面与歌词系统，且不对旧版曲库缓存造成破坏。

---

## 2. 需求与支持边界

### 2.1 支持的 CUE 语法与格式

| 语法元素 | 支持级别 | 语义与处理规则 |
| :--- | :--- | :--- |
| `FILE "<name>" WAVE/MP3/FLAC/BINARY/...` | 必须 | 解析音频文件名；按 `.cue` 所在目录拼接路径（兼容 Windows `\` 与大小写不敏感匹配，适配 FAT32） |
| `TITLE` / `PERFORMER`（顶层） | 必须 | 映射为专辑名 `album`、专辑艺人 `albumartist`（作为单轨 `artist` 兜底） |
| `TRACK NN AUDIO` | 必须 | 仅收集 `AUDIO` 类型轨道；跳过 `MODE1/2352` 等数据轨 |
| `TITLE` / `PERFORMER`（轨内） | 必须 | 映射为单轨 `title`、`artist`（缺省回退顶层 `PERFORMER`） |
| `INDEX 01 MM:SS:FF` | 必须 | 单轨正式起始时间；按红皮书 CD 帧率 `75 fps` 换算：`ms = ((MM * 60 + SS) * 75 + FF) * 1000 / 75`（内部精确到毫秒或帧 `1/75 s`） |
| `INDEX 00 MM:SS:FF` | 必须 | 间隙（Pregap）起点；**上一轨的结束点取本轨 `INDEX 00`（若存在）或 `INDEX 01`**，避免把隐藏静音/间隙算入下一轨开头（可配置是否包含间隙，默认按 `INDEX 01` 切分、上一轨在下一轨 `INDEX 00` 或 `INDEX 01` 结束，首轨从 `INDEX 01` 起播） |
| `REM DATE` / `REM GENRE` / `REM DISCNUMBER` / `REM REPLAYGAIN_*` | 建议 | 解析年份、流派与 ReplayGain（若有 `REM REPLAYGAIN_TRACK_GAIN` / `ALBUM_GAIN` 供 DSP 复用） |
| `PREGAP` / `POSTGAP` | 容错忽略 | 不中断解析 |
| 多 `FILE` 段落 | 必须 | 支持同一个 `.cue` 引用多个物理音频文件，每个 `FILE` 段内的最后一轨结束点为该文件 EOF |

### 2.2 编码与容错策略

- **编码自动识别**：
  1. 跳过 UTF-8 BOM（`EF BB BF`）；若整文件合法 UTF-8，直接按 UTF-8 解析；
  2. 否则可选走轻量内置转换（或首期提供安全降级：保留 ASCII + 标记非 UTF-8 回退，二期接入纯 C 查表 GBK/Shift-JIS → UTF-8，**不引入 `libiconv` 外部动态库依赖**以严守 `<= GLIBC_2.27`）。
- **缺文件 / 损坏 CUE 降级**：
  - 若 `.cue` 中 `FILE` 指向的音频文件不存在，尝试在同目录按「与 `.cue` 同主文件名 + 常见无损后缀（`.flac/.wav/.ape/.wv/.m4a/.mp3`）」兜底一次（解决常见重命名或 `.wav` 转 `.flac` 后未改 `.cue` 内 `FILE` 行的痛点）；
  - 兜底仍失败或无有效 `TRACK NN AUDIO` 时，跳过该 `.cue`，**不隐藏**目录内任何音频文件，保证曲库不会丢歌。
- **隐藏已索引的整轨镜像**：
  - 凡被**有效** `.cue` 成功展开出 ≥1 条分轨的物理音频文件，扫描阶段将其加入“已展开镜像集合”，**不再作为单独整轨 `Song` 条目重复入库**。

---

## 3. 核心数据结构与内存预算

### 3.1 `Song` 结构扩展（`apps/sonata/src/library.h`）

当前 `Song` 结构（约 1032 字节/首）：
```c
typedef struct {
    char path[512];
    char title[128];
    char artist[128];
    char album[128];
    char albumartist[128];
    long long added;
} Song;
```

**扩展方案（极小内存增量，不增加第二条 512 字节路径）**：
```c
#define SONG_FLAG_CUE (1u << 0)

typedef struct {
    char      path[512];        /* 物理音频文件路径（普通单轨与 CUE 分轨统一指向真实音频文件） */
    char      title[128];
    char      artist[128];
    char      album[128];
    char      albumartist[128];
    long long added;
    uint32_t  cue_start_ms;     /* 分轨起始偏移（ms）；普通单轨为 0 */
    uint32_t  cue_end_ms;       /* 分轨结束偏移（ms）；0 表示播到物理文件 EOF */
    uint16_t  cue_track;        /* 1..99；0 表示普通单轨 */
    uint16_t  flags;            /* SONG_FLAG_CUE 等标志位 */
} Song;
```

- **内存增量评估**：每首 `Song` 仅增加 **12 字节**（对齐后 16 字节）。以 5,000 首曲库计，总增量仅 **80 KB**，对 1 GB RAM 掌机完全无感。
- **为何不存 `cue_path[512]`**：
  - 解码、封面提取、文件存在性检查全部只需要物理音频 `path` + `(cue_start_ms, cue_end_ms)`；
  - 歌单/续播只需唯一稳定键（见 §6.1），用 `path` + `#T%02u` 即可唯一标识，不依赖 `.cue` 文件名。

---

## 4. 曲库扫描与 TSV 缓存升级（`apps/sonata/src/library/library_scan.c`）

### 4.1 扫描流程改造

1. **目录级两阶段收集**（或先遍历记录全部 `.cue` 与音频文件）：
   - 扫描目录树时，同时收集常规音频文件（扩展 `ext_ok()` 可按需确认 FFmpeg 已编译解复用器，如 `flac/wav/mp3/m4a/opus/ogg/oga`，若 FFmpeg 支持 `ape`/`wv` 可同步核验）与 `.cue` 文件；
   - 对每个 `.cue` 文件，先查缓存：若 `.cue` 的 `(mtime, size)` 与对应物理音频的 `(mtime, size)` 均未变化，则直接复用缓存中的分轨记录，**零磁盘重读解析**；
   - 缓存未命中时，调用新模块 `apps/sonata/src/library/cue_parser.c` 解析 `.cue`，并通过 `avformat_open_input` 仅一次获取整轨物理时长 `total_ms`（用于校验最后一轨与越界 `INDEX`），生成 `N` 条 `Song` 记录，并把该物理音频路径记入 `expanded_images` 哈希表；
   - 合并常规音频列表时，过滤掉命中 `expanded_images` 的整轨镜像文件；
   - **排序规则**：同物理音频的 CUE 分轨在 `cmp_nat` 中按 `path` 相同后二次比较 `cue_track` 升序，确保专辑内轨号顺序严格为 `01, 02, ..., 99`（不依赖字母序）。

### 4.2 TSV 缓存格式向后兼容

当前缓存每行 7 列：
`path \t mtime \t size \t title \t artist \t album \t albumartist [\t added]`

升级为带头部版本标识或 12 列格式：
- 文件首行写入 `#SONATA_CACHE_V2`；
- 普通单轨保留兼容列并在末尾补 `0\t0\t0\t0`（`cue_track`, `cue_start_ms`, `cue_end_ms`, `cue_mtime`）；
- CUE 分轨写入：`audio_path \t audio_mtime \t audio_size \t title \t artist \t album \t albumartist \t added \t cue_track \t cue_start_ms \t cue_end_ms \t cue_sig`（`cue_sig` 为 `.cue` 的 `mtime:size` 组合指纹）；
- **向后兼容**：`cache_load()` 读到无 `#SONATA_CACHE_V2` 的旧缓存时自动回退为全量重扫，完成后通过现有 `bi_file_commit` 原子替换写入新缓存，升级零人工干预。

---

## 5. 解码引擎、精确切分与无缝切轨（`audio_decoder.c` & `engine.c`）

### 5.1 虚拟分轨时间坐标系

在解码器与 UI 之间保持清晰的两套坐标：
- **物理文件时间** `phys_s`：FFmpeg 流内真实 PTS（秒）；
- **分轨逻辑时间** `track_s = phys_s - start_s`，`track_dur = (end_s > start_s ? end_s : file_dur) - start_s`；
- `Snap.elapsed` 与 `Snap.dur` 对上层 UI 全部暴露**分轨逻辑时间**，因此播放页进度条、歌词同步、断点续播时间点（`resume.cfg`）、睡眠定时均自动生效，无需散落特殊分支。

### 5.2 起始定位与精确裁切

- 打开 `decode_track(gen, pos, seek, exact, ...)` 时：
  - 目标物理位置 `phys_seek = start_s + seek`；
  - 若 `phys_seek > 0.0`（包括从分轨 0 秒起播但 `cue_start_ms > 0`），调用 `av_seek_frame(..., AVSEEK_FLAG_BACKWARD)` 定位到前一个关键帧，并复用现有 `SeekTrim`（`audio_decoder.c:407-436`）精确丢弃 `pts < phys_seek` 的多余样点，确保切入点采样级准确、无上一轨尾音渗入。
- 结束边界判定：
  - 当 `cue_end_ms > 0` 且当前解码帧覆盖到 `end_s` 时，按采样点精确截断最后一帧多余尾部样本，立即跳出解码循环进入下一轨逻辑（不继续解码整个大文件剩余部分）。

### 5.3 同文件相邻分轨零重新打开（Zero-Reopen Gapless）

这是 CUE 播放体验的核心亮点：
1. 当前分轨解码达到 `cue_end_ms` 时，在锁内检查 `next_pos = engine_next_pos_locked(pos)`；
2. 若满足以下全部条件：
   - 未触发 `repeat == 2`（单曲循环）且未收到睡眠停止；
   - `g_songs[next_song]` 与当前曲目具有**完全相同的物理 `path`**；
   - `|next.cue_start_ms - cur.cue_end_ms| <= 20`（相邻分轨，且中间无需要跳过的长间隙）；
3. **快速路径**：不关闭 `AVFormatContext` / `AVCodecContext` / `SwrContext` / `OsContext` / `TubeTrack` / `IrFx`，直接将当前帧剩余样点无缝延续到下一轨，原子更新播放队列位置 `cur_pos = next_pos`、重置逻辑时长基准 `track_start_s = next.cue_start_ms / 1000.0`，并在 Ring Buffer 对应边界插入轻量曲目切换标记（复用现有 Gapless 边界机制更新 `Snap.song` 与 `cover_export` / `lyrics_sync`）；
4. **回退路径**（例如开启随机播放、跳轨、或 `INDEX 00` 与 `INDEX 01` 之间存在长静音间隙）：走常规精确 seek 或重开解码。

### 5.4 `engine_seek()` 边界保护

- 在 `engine.c:engine_seek(double delta)` 中，目标 `target = cur_track_elapsed + delta` 钳位在 `[0.0, track_dur - 0.5]`；
- 底层传递物理时间 `start_s + target` 给解码线程，绝不允许拖拽越界进入前后其他分轨。

---

## 6. 外围模块兼容矩阵

| 模块 | 文件 | 改动与兼容策略 |
| :--- | :--- | :--- |
| **歌单 & 收藏** | `apps/sonata/src/app/playlist.c` | 引入 `song_stable_key(const Song *s, char *out, size_t n)`：普通单轨返回 `s->path`；CUE 分轨返回 `<s->path>#T%02u`（如 `/mnt/SDCARD/Music/CD.flac#T03`）。`playlists.cfg` 与 `fav_rebuild_flags` 按稳定键匹配，重扫后不丢歌单/收藏。 |
| **断点续播** | `apps/sonata/src/app/config.c` | `resume.cfg` 的 `song=` 字段同样写入 `song_stable_key()`，保存逻辑相对秒数 `pos`，启动恢复时准确回到对应 CUE 分轨与秒数。 |
| **封面提取** | `apps/sonata/src/ui/art_loader.c` | CUE 分轨的 `path` 即物理音频路径，直接复用现有内嵌封面 + 同目录 `cover/folder/front` + `auto_cover`；缩略图磁盘缓存键继续基于物理路径+mtime+size，同专辑所有分轨自动共享同一份缩略图缓存，**零重复解码与磁盘冗余**。 |
| **歌词匹配** | `apps/sonata/src/lyrics.c` | CUE 分轨查找 `.lrc` 优先级：① `<dir>/<NN> - <title>.lrc` → ② `<dir>/<title>.lrc` → ③ `<dir>/<audio_stem> - <NN>.lrc`（避免把整轨同名 `.lrc` 错配到每首分轨）。 |
| **标签编辑** | `apps/sonata/src/screens/scr_tags.c` | 检测到 `SONG_FLAG_CUE` 时，展示只读标签信息并提示「CUE 分轨不支持直接改写整轨音频标签」，避免 `tag_editor.c` 误重写整轨镜像破坏其他分轨。 |
| **搜索 & 排序** | `apps/sonata/src/screens/scr_search.c`、`browse_index.c` | 直接索引 `g_songs[]`，天然支持按分轨标题/艺人/专辑搜索与排序；仅需在 `browse_index.c` 同专辑排序时加入 `cue_track` 作为首选轨号键。 |
| **专辑页显示** | `apps/sonata/src/screens/scr_browse.c` | 专辑内曲目列表正常展示分轨标题与轨号；可选在格式徽标旁显示轻量 `CUE` 标记。 |

---

## 7. 模块拆分与实现步骤

建议按以下 4 个可独立评审、测试的阶段实施：

1. **阶段 1：纯 C99 CUE 解析器（零外部依赖）**
   - 新增 `apps/sonata/src/library/cue_parser.h` / `cue_parser.c`；
   - 提供 `cue_parse_buffer()` / `cue_parse_file()`，输出结构化 `CueSheet`（专辑元数据 + 最多 99 条 `CueTrack`）；
   - 新增宿主机单测 `tests/test_cue.c` 并接入 `Makefile` 的 `host-tests`。
2. **阶段 2：曲库扫描、镜像去重与 V2 缓存**
   - 扩展 `Song`、`library_scan.c`、`browse_index.c`；
   - 在 `tests/test_sort.c` 与 `tests/test_cue.c` 中验证：缓存往返、增量更新、缺文件兜底、整轨镜像隐藏、轨号排序。
3. **阶段 3：解码器区间裁切与同文件 Gapless 切轨**
   - 改造 `audio_decoder.c` 与 `engine.c`；
   - 补充逻辑时长/边界钳位/同文件连续切轨判定单测。
4. **阶段 4：歌单、续播、歌词与标签页只读保护**
   - 更新 `playlist.c`、`config.c`、`lyrics.c`、`scr_tags.c`；
   - 补充 `tests/test_storage.c` 对 CUE 稳定键歌单/续播持久化的覆盖。

---

## 8. 宿主机测试与真机验收清单

### 8.1 宿主机自动化单元测试（`tests/test_cue.c`）
- 标准单文件多轨 CUE（含 `INDEX 00` 与 `INDEX 01`）解析与 `75 fps` 毫秒换算精度（误差 ≤1 ms）；
- 多 `FILE` 混合 CUE 与 Windows 反斜杠路径规范化；
- UTF-8 BOM、引号内空格、缺失 `PERFORMER`、非法时间码、越界 `INDEX`、空文件与超大文件（>256 KB 拦截）容错；
- `.wav` 重命名为 `.flac` 的同名后缀兜底匹配；
- 整轨镜像隐藏规则（有效 CUE 隐藏原镜像，损坏 CUE 保留原镜像）；
- 同文件相邻分轨零重开 Gapless 条件判定与 `engine_seek` 边界钳位。

### 8.2 真机验收清单（后续上机阶段执行）
- 整轨 FLAC + `.cue`、整轨 WAV + `.cue` 扫描入库，确认无重复整轨条目、专辑内轨号顺序正确；
- 连续播放 1→2→3 轨验证零爆音无缝衔接，手动拖拽至分轨末 3 秒自动平滑进下一轨；
- 单曲循环、随机播放、切歌、歌词匹配、封面共享、收藏/歌单与关机断点续播全链路正常；
- 600 MHz 息屏省电档与 USB DAC 超采样/DSD 输出下播放 30 分钟无 XRUN、内存增量可控。
