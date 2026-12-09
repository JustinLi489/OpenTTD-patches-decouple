# R3R 第 569 轮：整体删除"回收无主位"（KI-786 修复）

日期：2026-12-09
状态：**已实现 + 已编译（增量）**（构建自证见 §5）

## §1 玩家拍板（原话）

> 我们把"回收无主位"整体删除怎么样，原生遇到无主位就是靠玩家手动拆除轨道再重建来清除的。

⇒ 口径：**回到原生语义** —— 订路时绝不修改别人的预留；残留的无主位由玩家手动拆轨重建清除。
保留控制台命令 `r3r_resv_purge`（第 238 轮）作为显式的手工清理手段。

## §2 删了什么（三个文件，未碰任何 `src/*.h`）

| 位置 | 原内容 | 现在 |
|---|---|---|
| `src/pathfinder/yapf/yapf_rail.cpp` `ReserveSingleTrack()` | `TryReserveRailTrackdir()` 失败 → `R3RReapOrphanReservationBits(tile)` → 重试一次 | 直接失败并回滚（与上游同形） |
| 同上文件 `:58` 附近 | 手写前向声明 `int R3RReapOrphanReservationBits(TileIndex);` | 已删，留一段说明 |
| `src/pbs.cpp` | `r3r_orphan_seen` 观察表 + `R3ROrphanSeenClear/Count/Get/Put` + `R3RReapOrphanReservationBits()` 实现 | 全部删除，原位留"已整体删除"的墓碑注释 |
| `src/train_cmd.cpp` | `extern` 声明两条、`R3RSessionStateReset()` 里的 `R3ROrphanSeenClear()`、存档写出的 kind 15 块、读档的 `case R3RDSK_ORPHAN_SEEN`、`_r3r_saved_kinds` 的 kind 15 位、`R3RUpdateStateChecksum()` 的整段、desync 摘要的 `orphan_seen=` 字段与逐行 dump | 全部移除 |

**存档/联机兼容（关键，不能重排枚举）**：
`R3RDesyncStateKind` 里 `15` 改为 **`R3RDSK_RETIRED_ORPHAN_SEEN = 15`**（`train_cmd.cpp:19350`），
编号保留不动 —— 改号会让 v1.0.7~v1.1.0 存档里的既有行被读成别的种类。
读侧走既有 `default:` 分支忽略（注释已补上 15）；写侧不再产生，故也不需要校验和/摘要。
这与第 304 轮删除 kind 1 时保留 `R3RDSK_RETIRED_ORPHAN_STAMP = 1` 的做法一致。

## §3 为什么不选"加固判据"（F2）

`R3RReapOrphanReservationBits()` 的四条判据全是**推断**（地图上不记预留主人）：
①plain rail；②沿预留走不到主人；③所有链头（只问 `tr->First()`）的可达范围都不覆盖；
④该轨没有车节压着。真实制动下预留长达几十格、终点是列车前方**尚未有车的未来安全位**，
②天然成立；③又只看链首 ⇒ 活车的长预留对回收器不可见。
加固只能降低概率，不能把"猜"变成"知道"。玩家选择整删，风险归零。

## §4 行为变化与已知代价

- 订不上 = 失败 → 上层回滚已订部分、`FreeTrainTrackReservation()`、必要时 `MarkTrainAsStuck()`。
  这与上游 `ChooseTrainTrack()` 的"we are probably lost"处置同形。
- **代价（有意接受）**：真正的无主位（存档带入 / 历史 bug 留下）不会自己消失，
  挡在前面时列车会像原生一样停住，直到玩家拆轨重建，或手动执行 `r3r_resv_purge`。
- 挂接侧：KI-690 当初引入回收是为了"无主位挡路导致挂接永久失败"。整删后该场景回到
  「挂在无主位前面等待」，需要玩家清一次位；不再有权宜性的自动清扫。

## §5 构建自证

- 入口：`R3R_fullbuild.cmd inc`（复用既有脚本，未新建任何 .cmd），未碰 `src/*.h` ⇒
  护栏判定 `incremental is safe`。
- **第一次失败（环境，不是代码）**：脚本 `inc` 模式跑 ninja 时在
  `generated/rev.cpp` 上 `fatal error C1083: 无法打开包括文件: "crtdbg.h"`。
  原因 = 沙箱内 `vcvars64.bat` 找不到 Windows SDK（`reg.exe` 被拦 ⇒ 只有 MSVC 的
  include/lib，没有 UCRT/UM）。`build\R3R_incbuild.done` 当时写 `EXIT_CODE=1`，
  **构建没有产出新 exe**（exe 仍是 01:23:57 那一版）。
- **绕过方式**：不靠在脚本里改环境，直接在 shell 里手工给全 `INCLUDE` / `LIB`
  （MSVC 14.51.36231 + Windows Kits 10.0.26100.0 的 ucrt/um/shared/winrt 与
  ucrt/um 的 x64 lib），再执行同一份 `ninja -C build -j 2 openttd`。
  命令（在 `d:\sourcecode of JGRPP` 下，bash）：
  ```sh
  export INCLUDE="D:\\VISUAL STUDIO\\MAIN PACK\\VC\\Tools\\MSVC\\14.51.36231\\include;C:\\Program Files (x86)\\Windows Kits\\10\\Include\\10.0.26100.0\\ucrt;C:\\Program Files (x86)\\Windows Kits\\10\\Include\\10.0.26100.0\\um;C:\\Program Files (x86)\\Windows Kits\\10\\Include\\10.0.26100.0\\shared;C:\\Program Files (x86)\\Windows Kits\\10\\Include\\10.0.26100.0\\winrt"
  export LIB="D:\\VISUAL STUDIO\\MAIN PACK\\VC\\Tools\\MSVC\\14.51.36231\\lib\\x64;C:\\Program Files (x86)\\Windows Kits\\10\\Lib\\10.0.26100.0\\ucrt\\x64;C:\\Program Files (x86)\\Windows Kits\\10\\Lib\\10.0.26100.0\\um\\x64"
  "/d/gcc new/mingw64/bin/ninja.exe" -C build -j 2 openttd
  ```
- **结果（成功）**：`[3/7]` rev.cpp → `[4/7]` pbs.cpp → `[5/7]` yapf_rail.cpp →
  `[6/7]` train_cmd.cpp → `[7/7] Linking CXX executable openttd.exe`，`ninja exit=0`。
  - `src/pbs.cpp` 08:28:49 → obj 08:37:16
  - `src/pathfinder/yapf/yapf_rail.cpp` 08:28:17 → obj 08:37:17
  - `src/train_cmd.cpp` 08:29:32 → obj 08:37:35
  - `build\openttd.exe` **2026-12-09 08:41:18，53 411 840 B**
- 版本串：`R3R-v1.1.0-2-gfde1d35f6-m`（= v1.1.0 之后 2 个提交的工作树）。
- `build\R3R_incbuild.done` 已按实况写 `EXIT_CODE=0` 并附 `NOTE=`
  说明"vcvars64 在沙箱里丢了 SDK、ninja 是手工补环境跑的"，避免后续误以为脚本原样成功。
- exe 字面量核对：`orphan_seen` 命中 **0**；`r3r_resv_purge` 命中 **1**（手工命令仍在）。
- `read_lints`：三个文件 0 诊断。


## §6 复测判据

1. **主判据（回归消失）**：两列车路径中段相交时，后车的预留**停在**安全位/信号前，
   绝不出现"预留伸进对方独占路径"，对方预留也不消失。
2. 真实制动下长预留完整（终点仍在安全位，中途无洞）；不再出现双方预留互相清空后
   一起 `Stuck` 抖动。
3. **挂接不回退**：`CPL-*` 场景能正常挂上；若卡在无主位前，`r3r_resv_purge` 后能继续。
4. 旧档可进：v1.0.7~v1.1.0 存档里的 kind 15 行被忽略、不报错、不升 SLV；
   联机两端 R3R 摘要逐字相同。
5. 校验和无假失步（kind 15 已不在 `_r3r_saved_kinds` 与 checksum 中，两侧一致）。

## §7 未做

- 未编发布树（`build-release`）；按本树口径只在玩家明确要求发布时才编。
- `TrainReservationPassesThroughTile()`（`pbs.cpp:2560`）保留：它仍被 trace-restrict 的
  条件判定使用（`tracerestrict.cpp:924`），不是回收器专用。
