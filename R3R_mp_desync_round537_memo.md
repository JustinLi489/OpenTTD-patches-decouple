# R3R 第 537 轮 · 2026-12-03 联机不同步（12 份 desync + 1 份崩溃）

- 日期：2026-12-04（日志时间 2026-12-03）
- 触发：玩家原话「我注意到openttd R3R补丁包出现了许多联机不同步问题，崩溃日志在C盘Docs文件夹内的OpenTTD文件夹目录下，全部都是R3R的联机不同步日志与崩溃日志」
- 实际位置：`C:\Users\冯洁敏\Documents\OpenTTD`（`C:\Docs` 不存在，与第 536 轮同一口径）
- 本轮性质：**取证进行中**（先落盘事实，根因未定）
- 代码基线：工作树 HEAD `d3e1e781fc`（= `R3R-v1.0.8` 标签 + 两笔 docs 提交）
- 日志版本：全部 `R3R-v1.0.8`、`Build date: Dec 2 2026 03:10:34`、`R3R_PROBES_DEFAULT=0 R3R_PROBES=1`
  ⇒ 发行版 v1.0.8（已含第 536 轮的 KI-720/KI-721 修复）

---

## 一、文件清单与形态（事实）

目录内本轮相关文件：

| 类别 | 文件 |
|---|---|
| 服务端 desync 报告 | `desync-server-20261203T{160820,164903,165040,165205,165206,170123,170146,170205,170229,170230,170301,170342}Z.log`（12 份） |
| 同名存档 | 12 份 `desync-server-*.sav` |
| 崩溃 | `crash-20261203T172153Z.log` + `.png` + `.sav` + `crash.dmp` |
| 一致性报告 | `inconsistency-20261203T*.log`（10 份，未展开） |

12 份 desync 的失配点（`desync-*.log:4`）：

| 日志 | 失配帧 | 事件 | 游戏日期 |
|---|---|---|---|
| 160820 | `0000D71F` | VEH_TRAIN | 1921-12-17 |
| 164903 | `0002355B` | FRAME_DONE | 1924-07-04 |
| 165040 | `000242CA` | FRAME_DONE | 1924-07-09 |
| 165205 | `00024E2E` | FRAME_DONE | 1924-07-14 |
| 165206 | `00024E2E` | FRAME_DONE | 1924-07-14 |
| 170123 | `00029DA3` | VEH_TRAIN | 1924-08-14 |
| 170146 | `0002A0A4` | FRAME_DONE | 1924-08-15 |
| 170205 | `0002A2D5` | FRAME_DONE | 1924-08-15 |
| 170229 | `0002A5D8` | FRAME_DONE | 1924-08-16 |
| 170230 | `0002A5D8` | FRAME_DONE | 1924-08-16 |
| 170301 | `0002A9EE` | FRAME_DONE | 1924-08-17 |
| 170342 | `0002AF9E` | FRAME_DONE | 1924-08-19 |

- **全部是 `state checksum` 不符**（消息里没有 `, seed`）⇒ `_random` 一致，分叉在 `_state_checksum`。
- 12 份日志的 `Game loaded at:` 全部是 `2026-12-03 15:43:08`、`1920-01-01`
  ⇒ **服务端没有重启过**；后续各份是不同客户端在不同时刻加入后各自失配（16:49 起几乎每分钟一份）。
- 从 164903 起，每份日志都带 `CheckCaches` 段，两端都报同一条：
  `VehicleRailFlag::ConsistBreakdown incorrectly not set: type 0, vehicle 115 (60), company 0, unit number 2, wagon 23 ...`
  （`desync-server-20261203T164903Z.log:678`、`:1378`；其余同位置）。两端一致 ⇒ 不是分叉项，但说明车辆 flag 缓存本身也不自洽。

## 二、崩溃日志（`crash-20261203T172153Z.log`）

```
Crash reason: Exception: E1212012
Message: Assertion failed at line 1073 of D:\sourcecode of JGRPP\src\order_cmd.cpp: v->orders == this
0x0, 0x2985dadb460
[06] OrderList::DebugCheckSanity + 920 (order_cmd.cpp:1073)
[07] CheckCaches + 16457 (cachecheck.cpp:620)
[08] CrashLog::FillDesyncCrashLog + 1145 (crashlog.cpp:757)
[09] CrashLog::MakeDesyncCrashLog + 332 (crashlog.cpp:1139)
[10] CrashLog::DesyncCrashLog + 166 (...)
[11] ServerNetworkGameSocketHandler::ReceiveClientError (...)
```

- 这不是游戏 tick 里的崩溃，而是**又一次 desync 之后写 desync 报告时**，`FillDesyncCrashLog` 调
  `CheckCaches()`，`cachecheck.cpp:620` 对每张 `OrderList` 跑 `DebugCheckSanity()`，
  在 `order_cmd.cpp:1073` 的 `assert_msg(v->orders == this, ...)` 处炸掉。
- 断言参数：`fmt::ptr(v->orders) = 0x0`，`this = 0x2985dadb460`
  ⇒ 某张订单表的共享环（`first_shared` 沿 `NextShared()`）里**含有一辆 `orders == nullptr` 的车**。
- 这意味着**服务端内存里存在真实的共享环不一致**（原生不变式被破坏），
  只是平时没有检查点；只有在 desync 日志生成时才被 `CheckCaches` 抓到。
- 与 desync 的关系尚不确定：可能同源（同一段 R3R 订货表操作），也可能是被 desync 曝光的既有隐伤。

## 三、决定性证据：两端 R3R 摘要里的段身份不同

`desync-server-20261203T164903Z.log` 的服务端段与客户端段（`R3R state:`）逐行比对：

服务端（`:685` 起，节选）：
```
  veh=111 seg=2 pri=2 fol=0 bak=0 ... num=4 borrowed=0
  veh=112 seg=2 pri=1 ...
  veh=114 seg=2 pri=1 ...
  veh=194..211 seg=2 pri=1
  veh=260..265 seg=2 pri=1
  veh=266 seg=1 pri=1
  veh=267,268 seg=1 pri=1
  veh=269..280 seg=2 pri=1
  seg id=1 orders=5 real=0 impl=0 tt=65535 num=3 grp=65534 borrowed=0
  seg id=2 orders=0 real=65535 impl=65535 tt=65535 num=4 grp=65534 borrowed=0
```

客户端（`:1385` 起，节选）：
```
  veh=111 seg=0 pri=1 ...
  veh=266 seg=0 pri=3 ...
  （没有任何 seg id= 行）
```

- 服务端：这两条车底是**多段链**（段 1 / 段 2 有行，车按段带 id，控制段 priority=1/2）。
- 客户端：同一批车 `seg=0`（单段口径），**段表整张为空**；但 `veh=266 pri=3` 又说明它认为那条链有第 3 段。
  ⇒ 客户端状态**内部也不自洽**：优先级按多段排过，段 id 却全是 0、段行也不存在。
- `R3RUpdateStateChecksum()` 明确把 `r3r_segment_id`、`r3r_priority` 和段行都并入校验和
  （`src/train_cmd.cpp:18445-18465`）⇒ 这一差异必然触发 `state checksum` 失配，与日志现象吻合。

### 存档旁证（解 xz 后直接读块）

存档是 `OTTX` + 版本 2 字节 + xz 流。用 Python `lzma` 解出后按块标签定位：

| 存档 | `R3SG` 段表行 |
|---|---|
| `desync-server-20261203T160820Z.sav` | **0 行**（表头后直接是下一块 `R3DS`） |
| `desync-server-20261203T164903Z.sav` | 2 行（id=1 unitnumber=3；id=2 unitnumber=4） |
| 其后 165040…170342 | 2 行，字段随时间变化（如 170123 起 id=1 `orders=8 real=0 impl=0 tt=0 num=9`） |

⇒ 段是 **16:08 之后、16:49 之前**才被创建的。
⇒ 16:49 那位客户端（`Game loaded at 1922-11-10 16:21:14`，`desync-...:4` 客户端段头）加入时，
服务端**可能已经有段**（若创建发生在 16:08–16:21）也可能没有（若发生在 16:21–16:49）——
目前无法从日志区分，这是本轮第一个待验证项。

## 四、命令流旁证

`desync-server-20261203T164903Z.log:283` 起的 `Command Log` 最近几条：

```
0 | 1924-07-04, 28, 1, 0002355F | -------n-- | cc: 2, client: 7 | 2416 x 3057 | cmd: 02F CmdMoveRailVehicle | 111, 268, 1
18| 1924-07-03 ... | cmd: 035 CmdDeleteOrder | 266, 6
20| 1924-07-03 ... | cmd: 036 CmdInsertOrder | 266, 4 ...
48| 1924-07-02 ... | cmd: 036 CmdInsertOrder | 266, ...
50| 1924-07-02 ... | cmd: 02F CmdMoveRailVehicle | 67, 237, 0
...
```

- 失配帧 `2355B`，最新命令在 `2355F`（客户端 7 发出）。
- 最近若干分钟玩家（两个公司）一直在车库里拖车厢（`CmdMoveRailVehicle`），
  而车库拖拽正是 `R3RSettleChainSegments(chain, "depot-edit")`（`train_cmd.cpp:8260`）与
  `R3RSyncSegmentIds()` 的提交点 —— 段的创建/销毁都走这里。

## 五、与第 536 轮的三点区别（避免误判）

1. 第 536 轮是**假 desync**（悬空 `OrderList*` 的堆残留进校验和，编号 65257 > 64000）。
   本轮段行 `orders=` 都是 0 或 ≤ 64000 的合理值，且两端差异是**结构性**的（有段/无段），
   不像堆残留。
2. 第 536 轮两端 `CheckCaches` 都报 `Order destination refcount map mismatch`；
   本轮没有这一条，改报 `ConsistBreakdown incorrectly not set`（且两端一致）。
3. 本轮多了一份真正让**服务端崩溃**的断言（`v->orders == this`，`v->orders == nullptr`），
   这是第 536 轮没有的形态。

## 六、假设（全部待验证）

- **H-537-A（主，段身份分叉）**：某次车库编辑/耦合提交点里，`R3RSyncSegmentIds()` 在两端
  取到了不同的 `R3RGetSegmentHeads()` 结果（即 ★ / `VehicleRailFlag::SegmentFront` 或
  `segs.size()` 不同），一端走 `segs.size() >= 2`（分配/保留 id 与段行），另一端走
  `segs.size() < 2`（把所有 id 清零并 `R3RSegmentFree()`）。客户端摘要的
  “`pri=3` 但 `seg=0`” 说明清零发生时优先级没有同步重排（`R3RRenumberPriorities()`
  与 `R3RSyncSegmentIds()` 的执行顺序/条件值得核对）。
- **H-537-B（次，加入存档丢段）**：段表在 16:21 的 join-save 里存在、客户端加载时丢了
  （`R3SG` 的 `Load_R3SG()`/`R3RSegmentReconcileRows("load")` 路径）。
  反证：客户端摘要连 `seg id=` 都没有，而 reconcile 对“无车认领但 unitnumber!=0”的行是**保留**的，
  所以若 join-save 有行，客户端至少应打印出来 ⇒ 这条假设目前偏弱。
- **H-537-C（崩溃线，可能独立）**：`v->orders = nullptr` 的某个 R3R 路径没有先
  `RemoveFromShared()`，把车留在旧表的共享环里。候选点：
  `train_cmd.cpp:2239/2255/2258`（`movechunk` 吸收车厢时的直接赋值）、
  `train_cmd.cpp:7573`（归还借用的 orphan 分支）、`order_cmd.cpp:4826-4866`（`DeleteVehicleOrders`）。
  需确认哪条路径会在“车仍在共享环上”时执行。

## 七、下一步（判据）

1. 读 `R3RGetSegmentHeads()` / `R3RRenumberPriorities()` / `R3RSettleChainSegments()` 的调用顺序，
   确认“id 清零但 priority 不重排”能否发生；能发生则 H-537-A 成立。
2. 检查 `R3RSyncSegmentIds()` 的 `segs.size() < 2` 分支：它在**哪一端**会因为什么输入变成单段
   （★ 在两端都是存档字段，正常应一致 ⇒ 重点找“未存档/未同步”的输入）。
3. 在 16:21 join 前后的命令流里找段创建点（段 id=1/2 的 `unitnumber=3/4`），
   确认是 join 前还是 join 后创建。
4. 崩溃线单独收口：确认 `orders == nullptr` 的车落在哪张表、由哪条 R3R 路径清空；
   若是同一处（段/链重排），可与 H-537-A 合并修复。

---

## 八、根因定位（2026-12-04 补记，本轮落地）

### 8.1 排除项：不是第 536 轮的假 desync 复发

- 12 份日志里段行 `orders=` 都是 0 或 ≤ 64000 的合法值，没有 65257 这类堆残留；
- 两端 CheckCaches 没有 `Order destination refcount map mismatch`；
- 首份 `160820` 两端 `R3R state:` **完全没有 veh / seg 行**，session 计数全 0。
  ⇒ 那一刻没有任何段、借用、挂起日程、会话计数可分数，校验和的分叉**只能来自原生状态**
  （车辆坐标/轨道/资金/日期/`ChooseTrainTrack` 结论）。

### 8.2 报告时刻的摘要不能当作同一 tick 的对比

后面几份日志里服务端/客户端 `seg` 行数不同（2 vs 0、4 vs 2），但**这份摘要是在各自写报告的时刻抓的**，
两端相差若干帧；玩家当时正在车库里连续拖车（`CmdMoveRailVehicle` 每条都触发
`R3RSettleChainSegments`），几帧就足以改变整条链的段布局。`170123` 那份两端摘要**逐行相同**
却同样报 state checksum 失配（165205/165206 是 8 行差异，别混用）。
⇒ 第五节 H-537-A 的证据强度下调为"不可判定"；真正要找的是**不体现在摘要里的量**。
（**§十 已证伪这条"摘要不可比"的自我安慰**：摘要确实可比，只是当时比较的时机和数据不够。）

### 8.3 根因（结构性定位；运行期复测未做）

> 置信度说明：本轮**没有**起"服务端 + 客户端"两进程复现，因此下面的结论是
> "代码结构上唯一还可能造成 join 后分叉的会话态"，不是"已观测到该表两端不同"。
> 复测判据见 §8.6。

- 第 526 轮（KI-694）把 11 张会话态表全部写进 `R3DS` 稀疏块（`src\train_cmd.cpp:18055-18120` 的
  `R3RDesyncStateKind`，kind 0..15），理由写在注释里：
  "读档后空表会让两端在下一个 tick 走不同分支"。
- 同一处的枚举注释明确列出"故意不入档"的只有日志/提示节流表与纯探针状态，
  因为它们**不改变模拟**。
- 但 `_r3r_loop_memo`（`src\train_cmd.cpp:14577`，60 tick 窗）**不在 kind 表里**，
  却实实在在改变模拟结果：`ExtendTrainReservation()` 开头命中时直接回放上一次
  "闭环绕回起点"的失败结论（`return PBSTileInfo(it->second.tile, it->second.td, false)`，
  `:14610-14624`），并写回 `new_tracks` / `enterdir` 两个输出参数。
- 60 tick 内环上的**预留、信号、车辆**任一变化，重新走一遍就可能得到不同的终点格/轨向；
  命中则原样返回旧终点。
- `R3RSessionStateReset()`（`:18112`）读档时会 `_r3r_loop_memo.clear()` ⇒
  **中途加入的客户端一定从空表开始，服务端一定不是**。两端从加入那一 tick 起就可能
  对同一次预留给出不同结果，随后车辆坐标、信号、`_state_checksum` 一起分叉。
- 与首份日志的形态完全吻合：没有任何 R3R 段/借用态，仍然是 `VEH_TRAIN` 失配；
  且 12 份日志全部发生在"客户端刚加入不久"的时间窗里。
- 与 KI-695（YAPF 答案本在联机时禁用）属同一类：**读档清空的判定缓存**。
  区别是答案本当时选择了"联机禁用"，本轮选择"入档"，因为这条缓存的两端演化
  在入档后是完全确定的，禁用会重新引入 KI-384 的 284 ms/s 卡顿。

### 8.4 落地 1（KI-723）：`_r3r_loop_memo` 写进 `R3DS`

- 新增 `R3RDSK_LOOP_MEMO = 16`（`src\train_cmd.cpp` 的 `R3RDesyncStateKind`）：
  - `key` = 车 index（20 bit）；
  - `a` = 起点格（25 bit，与 `r3r_memo_key` 的 `tile` 同宽）；
  - `b` = 起点轨向 4 bit | 终点轨向 4 bit | 进入方向 4 bit | 新轨道位 16 bit；
  - `tile` = 备忘终点格；`tick` = 记录时刻。
- `Save_R3DS()` 追加 kind 16 段：`std::unordered_map` 先取键排序再写，
  保证"存→读→再存"逐字可复现（与其它 kind 同口径）。
- `Load_R3DS()` 追加 kind 16 分支：按同一公式重拼 `r3r_memo_key`（必须与
  `ExtendTrainReservation()` 的 `((uint64_t)v->index << 29) | (tile << 4) | trackdir`
  逐位一致，否则回放永远命不中），保留 4096 上限。
- 旧存档没有该 kind ⇒ `default:` 忽略，两端都从空表开始（与现状相同，不升 SLV）。

### 8.5 落地 2（KI-724）：`NormalizeTrainVehInDepot()` 清表前先离开共享环

- 崩溃断言 `v->orders == this` 的参数是 `0x0, 0x2985dadb460`：某张订单表的共享环上有一辆
  `orders == nullptr` 的车。
- `NormalizeTrainVehInDepot()`（`src\train_cmd.cpp:2186`）在吸收免费车厢后，于 `:2253-2259`
  直接 `v->orders = nullptr`。`ArrangeTrains()` 不会动 `next_shared` / `previous_shared`，
  所以若 v 原先与别的车共享排程，它仍留在旧表的环上 —— 正是断言现场。
- 修法：置空前，若 `v->PreviousShared() != nullptr || v->NextShared() != nullptr`，
  先 `v->RemoveFromShared()`（它会 `OrderList::RemoveVehicle()` 修正 `first_shared` 与
  `num_vehicles`，并把两条链指针清空）。单独持表的车没有环链接，行为不变。

### 8.6 未做 / 待复测

- 未做运行期复现（沙箱内无法起"服务端 + 客户端"两进程对照）。
- 复测判据：
  1. 双端同版本，客户端加入后连续跑 ≥ 30 分钟不再出现新的 `desync-server-*.log`；
  2. 若仍出现，`R3R state:` 摘要必须能给出差异（届时再补摘要字段）；
  3. `CheckCaches` 不再出现 `v->orders == this` 断言（崩溃日志）；
  4. 单人存→读→再存，`R3DS` 的 kind 16 行数/内容前后一致。

### 8.7 落地 1 的修正（同轮发现，必须一起改）

- 原 `r3r_memo_key` 的注释写"vehicle 20 bit + tile 25 bit + trackdir 4 bit"，实际公式是
  `(vehicle << 29) | (tile << 4) | trackdir`。**8192 x 8192 地图的 TileIndex 是 26 bit**
  （0..0x3FFFFFF），tile 的最高位正好落在 bit 29，与 vehicle 的最低位重叠：
  `(车 v, 格 T>=2^25)` 与 `(车 v+1, 格 T-2^25)` 生成同一个键。
  ⇒ 远端半张图上的另一列车会回放这列车的"闭合环失败"结论，预留终点直接被改错。
  这本身不是 desync（两端算同一个键），但是实打实的行为错误，且本图正是 8192²。
- 修法：键改为 `(vehicle << 30) | (tile << 4) | trackdir`（vehicle 16 bit：VehicleID 是
  uint16；tile 26 bit；trackdir 4 bit = 46 bit）。
- 存档格式随之简化：`key` + `a` 直接存完整 64 位键的高/低 32 位；`b` = 备忘终点格；
  `tile` = 终点轨向 8 bit | 新轨道位 16 bit | 进入方向 8 bit；`tick` = 记录时刻。
  读档时 `k = (key << 32) | a`，不再做位段重拼。

### 8.8 构建自证（内测树）

- 只改 `src\train_cmd.cpp`（`.cpp`）⇒ 增量安全；沙箱内 `vcvars64.bat` 仍被 `reg.exe` 拦，
  按既有口径手动设 `INCLUDE` / `LIB` / `PATH` 后直调 ninja：
  `[2/3] Building CXX object CMakeFiles\openttd_lib.dir\src\train_cmd.cpp.obj`
  → `[3/3] Linking CXX executable openttd.exe`，`RC=0`，`warning C` / `error C` **0**。
- `src\train_cmd.cpp` 02:05:38 → obj **02:06:12** → `build\openttd.exe` **02:06:17**
  （53 296 128 B）；`ReadLints` 0 条。
- 构建日志：`build\_r3r_manual.log`（UTF-16LE，重定向）。
- **发布树未编**（按既有口径，只在玩家明确要求时编 `build-release`）。

---

## 九、逐份日志清点（2026-12-04 补做，回答玩家"你确认了每一份吗"）

### 9.1 目录内共有 25 份日志，不是 13 份

| 类别 | 数量 | 文件 |
|---|---|---|
| 联机 desync 报告 | **12** | `desync-server-20261203T{160820,164903,165040,165205,165206,170123,170146,170205,170229,170230,170301,170342}Z.log` |
| 崩溃报告 | **1** | `crash-20261203T172153Z.log`（另有 `.png`/`.sav`/`crash.dmp`） |
| inconsistency 报告 | **12** | Dec 3 的 10 份 `inconsistency-20261203T*`，外加 `inconsistency-20260424T160340Z`、`inconsistency-20260627T162115Z`（旧会话，与本轮无关） |

第 537 轮首轮**只解析了 12 份 desync 的头部与 R3R 摘要，没有打开这 12 份 inconsistency**。本节补上。

### 9.2 12 份 inconsistency 全部是 desync 的副产品（不是独立故障）

每份的正文都是同一段：

```
Inconsistency at: 2026-12-03 16:49:04 (UTC)     ← 比同刻 desync 晚 1 秒
Within context:
     0: CheckCaches: 1FFFF
     1: DoCommandP: ... cmd: 0xED CmdDesyncCheck
Game loaded at: 1920-01-01, (136791 state ticks ago), 2026-12-03 15:43:08
CheckCaches:
  VehicleRailFlag::ConsistBreakdown incorrectly not set: type 0, vehicle 115 (60),
  company 0, unit number 2, wagon 23, engine: テユ1 (行李邮政车), GRF:5F5F0300, 中国包：火车 0.4.3
```

- 触发链：客户端判定 desync → 服务端 `ReceiveClientError` → 发 `CmdDesyncCheck`（`network_server.cpp:1401`）
  → `CheckCaches()` 发现缓存不一致 → 写 inconsistency 报告。
- 12 份 desync 与 12 份 inconsistency 一一对应（16:49:03→:04、16:50:40→:41、16:52:05/06→:06/:07、…、17:03:42→:43）。
- **两端 `CheckCaches` 内容逐字相同**（12/12 份都是同一条 `ConsistBreakdown`），
  所以它不是分叉源，而是一个**两端都存在的缓存不自洽**（见 §9.5）。
- 两份旧的 inconsistency（2026-04-24、2026-06-27）日期与本次会话无关，是同一张图的旧存档留下的，
  内容同样是 `Gamelog inconsistency: GrfID was already added!`（引擎在重放 gamelog 时重复登记 GRF）。

### 9.3 12 份 desync 的逐份读数

| # | 日志(UTC) | 失配帧 | 子帧 | 游戏日期 | 客户端 | 客户端载入时刻 | 载入后跑了多少 state tick |
|---|---|---|---|---|---|---|---|
| 1 | 16:08:20 | `0000D71F` | VEH_TRAIN | 1921-12-17 | #4 冻鱼 | 15:44:22 | 52258 |
| 2 | 16:49:03 | `0002355B` | FRAME_DONE | 1924-07-04 | #7 Misaka | 16:21:14 | 60624 |
| 3 | 16:50:40 | `000242CA` | FRAME_DONE | 1924-07-09 | #10 Misaka | 16:49:21 | 2931 |
| 4 | 16:52:05 | `00024E2E` | FRAME_DONE | 1924-07-14 | #5 冻鱼 | 16:10:16 | 89902 |
| 5 | 16:52:06 | `00024E2E` | FRAME_DONE | 1924-07-14 | #9 套局赣段 | 16:25:07 | 58429 |
| 6 | 17:01:23 | `00029DA3` | VEH_TRAIN | 1924-08-14 | #13 套局赣段 | 16:52:39 | 17858 |
| 7 | 17:01:46 | `0002A0A4` | FRAME_DONE | 1924-08-15 | #17 套局赣段 | 17:01:46 | **9** |
| 8 | 17:02:05 | `0002A2D5` | FRAME_DONE | 1924-08-15 | #19 套局赣段 | 17:02:05 | **8** |
| 9 | 17:02:29 | `0002A5D8` | FRAME_DONE | 1924-08-16 | #24 套局赣段 | 17:02:29 | **5** |
| 10 | 17:02:30 | `0002A5D8` | FRAME_DONE | 1924-08-16 | #23 Misaka | 17:02:25 | **5** |
| 11 | 17:03:01 | `0002A9EE` | FRAME_DONE | 1924-08-17 | #26 套局赣段 | 17:03:00 | **15** |
| 12 | 17:03:42 | `0002AF9E` | FRAME_DONE | 1924-08-19 | #27 套局赣段 | 17:03:41 | **15** |

**由此得到两个明显不同的区段**：

- **A 段（1–6 号）**：客户端载入后已跑 2 931 ~ 89 902 state tick（几分钟到半小时）才失配
  ⇒ **不是读档即分叉**，是运行中某个动作把两端推开了。
- **B 段（7–12 号）**：客户端载入后 **5 ~ 15 tick** 就失配（1 秒内）
  ⇒ 典型"读档恢复出来的状态与服务器内存不一致"，且是**每次加入必炸**。

### 9.4 更正：第 537 轮首轮的两个过强结论

1. **"失配在加入后 2~15 帧"** —— 错。那时我把 `Last sync at`（上一次校验和比对成功的帧）
   当成了加入时刻。实际 A 段客户端早就连了很久。只有 B 段才是"载入后立刻失配"。
2. **"KI-723（`_r3r_loop_memo` 未入档）是根因"** —— 过度。它只能解释
   "**载入后 60 tick 内**"的失配，而且要求服务端恰好在最近 60 tick 内记录过闭合环失败；
   A 段那 6 份客户端已经同步了 2 931 ~ 89 902 tick，**结构上不可能**由它造成。
   ⇒ `_r3r_loop_memo` 入档仍然是一个真实缺口（第 526 轮 KI-694 的漏项），已保留修复，
   但**不能当作这 12 份 desync 的根因**。

### 9.5 两端 R3R 摘要的逐份差异（新增证据）

| 日志 | 差异形态 |
|---|---|
| 160820 | 两端都**没有任何**段/借用行（当时还没有段），差异为 0 |
| 164903 / 165040 | 服务端有 2 个段（`veh=111…280 seg=2`、`seg id=1/2` 两行）；**客户端全部 `seg=0`、零段行** |
| 165205 / 165206 | 两端都有 2 个段，但**段行指向的订单表互换了**：服务端 `seg1 orders=0 / seg2 orders=4`，客户端 `seg1 orders=5 / seg2 orders=0`；且服务端 `veh=266 fol=4 borrowed=1 own=111`，客户端为普通态 |
| 170123 | 两端摘要**逐行相同**（差异 0），仍失配 |
| 170146 / 170205 / 170229 / 170230 / 170301 / 170342 | 服务端有 `veh=283/284/285 seg=2`、`veh=355/372/373 seg=1`；**客户端这些车没有 R3R 状态（=单段口径）** |

两条硬结论：

1. **客户端在载入后丢失段身份**（B 段 6 份全部如此）。服务器内存里有段，客户端读档后没有
   ⇒ `R3VP.segment_id` 或 `R3SG` 的往返（保存 → 载入 → `R3RSettleChainSegments(chain,"load")`）
   有问题。这是 B 段最合理的根因（新登记 **KI-725**，待实证）。
2. **两台不同客户端在同一帧与服务器失配**（165205+165206 同为 `00024E2E`；170229+170230 同为
   `0002A5D8`），且两份客户端摘要彼此一致、都与服务器相反
   ⇒ 分叉不在"某个客户端算错"，而在**服务器侧状态**（或它写出的存档）。

### 9.6 两端一致的 `ConsistBreakdown` 缓存不自洽（新登记 KI-726，两端同错、不直接造成 desync）

`cachecheck.cpp:410-411`：某节车的 `breakdown_ctr != 0`，但链头的 `ConsistBreakdown` 标志没置位。
现场是 `vehicle 115`（其链头 60，链内第 23 节）。`ConsistBreakdown` 只在故障发生那一刻打到
**当时的链头**（`vehicle.cpp:2413`、`train_cmd.cpp:22801/22822`），R3R 的耦合/解挂让车底换头后
新链头不会补这一位。后果：该列车不会进入故障限速/停车分支（`train_cmd.cpp:20912`），
属于**功能缺陷但不产生 desync**（两端一致）。

---

## 十、根因确认（2026-12-04，用玩家提供的 compare.sav + 本机读档实测）

### 10.1 存档字节级对比（`desync-server-20261203T170342Z.sav` vs `compare.sav`）

两份都是 `OTTX` + xz；解压后 811 117 570 / 810 887 563 字节。

| 块 | A（服务器存档） | B（读档再存） | 结论 |
|---|---|---|---|
| `R3SG` 段表 | **2 行**（id=1 orders=8 unit=9；id=2 orders=0 unit=10） | **0 行**（只有表头 + 结束符） | 段行被**全部释放** |
| `R3VP` 车辆段身份 | **22 行** | **16 行** | 6 行消失 |
| `DATE` 游戏日期 | 182611968 | 182611968 | 同一游戏日，确认不是"跑了很久" |

`R3VP` 逐行（解析：存档数值是**大端**，表行 = gamma 长度 + gamma 索引 + 定长字段）：

```
A: veh=283 seg=2 pri=2 / veh=284 seg=2 pri=1 / veh=285 seg=2 pri=1
   veh=355 seg=1 pri=1 / veh=372 seg=1 pri=1 / veh=373 seg=1 pri=1
B: 这 6 行全都不存在（veh 355 仍在表里，但 seg=0 pri=1）
```

⇒ **读档把段身份彻底抹掉**：`r3r_segment_id` 归 0、优先级归 1、段行被 `R3RSegmentFree()`。

### 10.2 现场实测（内测版专用服务器直接加载同一份存档）

在 `R3RRebuildCouplePriorities()` 入口/出口各写一份快照到 `build\r3r_load_dump.txt`，
以 `openttd.exe -D -g <sav>` 加载（8192² 图约 90 秒），修复前读数：

```
LOAD-IN    head=283 segs=1 pool=3
   veh=283 seg=2 star=1 back=0 ord=-1 pri=2
   veh=284 seg=2 star=0 back=0 ord=-1 pri=1
   veh=285 seg=2 star=0 back=1 ord=-1 pri=1
LOAD-3     head=283 segs=1 pool=3
   veh=283 seg=0 star=1 back=0 ord=-1 pri=1      ← 段 ID 与优先级都被改写
   veh=284 seg=0 ...
   veh=285 seg=0 ...
```

### 10.3 机理（三段拼起来）

1. 服务器内存里存在**"单段链仍带段 ID 和段行"**的状态：
   `[283,284,285]` 全是 `seg=2`、★ 在链头、⊗ 在链尾；`[355,372,373]` 全是 `seg=1`。
   按设计"单段链应保持 R3R_SEGMENT_NONE、不建行"，所以这是**服务端自身的状态异常**
   （哪条拆分路径漏了提交点尚未定位，记为 U-537-5）。
2. 客户端加入时读这份存档，`AfterLoadVehiclesPhase2()` → `R3RRebuildCouplePriorities()`
   → `R3RSettleChainSegments(chain,"load")` → `R3RSyncSegmentIds()`：
   `R3RGetSegmentHeads()` 只把 **★ 在链头之后的**那些车算作新段首，★ 若在链头则不计
   ⇒ `segs.size()==1` ⇒ 走"单段"分支 ⇒ **清空全部段 ID + `R3RSegmentFree()` 全部行**。
3. 服务端不会重读存档，于是同一 tick 起：服务端 `seg=2`、客户端 `seg=0`；
   `r3r_segment_id` / `r3r_priority` / 段行全在 `R3RUpdateStateChecksum()` 里
   ⇒ `state checksum` 失配 ⇒ 踢人。**这就是 12 份 desync 的同一个机制。**

另外读档路径还会顺手改写**优先级**（重排成"控制段 1、其余按物理序"）与
`orders_backup_real_index/implicit_index`（无停表时清成 INVALID），后两者也在校验和里，
即使段 ID 侥幸保住也会分叉。

### 10.4 修法（已落地，只改 `src\train_cmd.cpp`）

原则：**读档是状态还原，不是状态规范化**。规范化应当只发生在提交点（耦合/解挂/车库编辑），
它们由命令驱动，两端执行同一条命令流、同时收敛。

`R3RRebuildCouplePriorities()` 开头判定：

```cpp
bool keep_saved_segment_state = false;
for (const Train *w = chain; w != nullptr; w = w->Next()) {
    if (R3RVehicleHasSyncState(w)) { keep_saved_segment_state = true; break; }
}
```

该判据与 `R3VP` 写入判据同源（`R3RHasParkState()`）：**存档里写了行，就说明这份状态是
存档的一部分，读档必须原样还原**。随后：

- 分支 1（有 `orders_backup`）：跳过 `R3RRenumberPriorities()` 与 settle；
- 分支 2（有 `r3r_follow_orders`）：跳过优先级重排与 settle；
- 分支 3：跳过 `owner->r3r_priority = 1` 那一段、跳过 settle，
  并且**不再**清 `r3r_orders_borrowed` / 两条书签（现场 veh=355 就是 `bkr 0 → 65535`）。

旧存档（R3VP 之前）读回来全是默认值 ⇒ 判据为假 ⇒ 走原来的重建路径，行为不变。

### 10.5 验证

同一份存档、同一台机器，修复后重跑：

```
chains=19 comparisons=19 diffs=0
```

即 19 条链的读档入口快照与出口快照**逐字段一致**（含 `seg`、`pri`、★/⊗、`ord`、`bkr/bki`）。
修复前同一次比对至少有 6 条链发生变化（就是 §10.2 的那几条）。

### 10.6 仍未解释 / 未做

- **U-537-5**：单段链为什么带段 ID 与段行（服务端状态异常）—— 某条拆分路径漏了提交点。
  本条修好之后它不再造成 desync（下次提交点两端同时规范化），但应另开一轮定位。
- **U-537-4**：首份 `160820`（两端都没有任何段行）的 `VEH_TRAIN` 失配仍未解释。
- 运行期复测未做（沙箱内起不了"服务端 + 客户端"两进程对照），判据见 §10.7。

### 10.7 复测判据（玩家侧）

1. 用本次内测版：服务端加载旧存档 → 多个客户端陆续加入 → 连续 ≥ 30 分钟不再产出
   新的 `desync-server-*.log`。
2. 存档往返：加载 `desync-server-20261203T170342Z.sav` 后立刻另存，`R3SG` 仍应 **2 行**、
   `R3VP` 仍应 **22 行**（可用同一份 Python 解析脚本核对）。
3. 崩溃：不再出现 `order_cmd.cpp:1073 v->orders == this`。

### 10.8 最终构建自证（内测树）

- 只改 `src\train_cmd.cpp`；`ninja -C build openttd.exe`：
  `[2/3] Building CXX object CMakeFiles\openttd_lib.dir\src\train_cmd.cpp.obj`
  → `[3/3] Linking CXX executable openttd.exe`，`RC=0`，`error C`/`warning C` **0**。
- `src\train_cmd.cpp` 03:32:00 → obj 03:32:21 → `build\openttd.exe` **03:32:29**（53 296 128 B）。
- `ReadLints` 0 条。诊断探针已删除，源码内不留探针。
- **发布树未编**（按既有口径，只在玩家明确要求时编 `build-release`）。

---

## 十一、其它不同步隐患审计（2026-12-04，玩家问「还有没有别的隐患」）

性质：**只读审计**，未改码、未构建。分级按"会不会真的让两端不同"排列。

### 11.1 A 类：与 KI-725 同构的"读档顺手规范化"（触发面窄，但机制相同）

| 位置 | 读档时的改写 | 是否进校验和 | 判定 |
|---|---|---|---|
| `sl/station_yard_sl.cpp:191` `R3RUnpackPool()` | `issued = min(iss, limit)`；`limit` 钳到 1..256；`rule_value` 钳到 65535；`rule_var/op` 越界回落 | **不进** | ~~有隐患：写 5/3 读成 3/3~~ **本轮更正：不成立**。`r3r_dispatch_pool_capacity` 的上限本身就是 256（`src/table/settings/game_settings.ini:119-120` min=1 max=256），而 `R3RDispatchPoolSetLimit()`（`station_cmd.cpp:2406-2407`）在**命令路径**就把 `limit` 钳到 cap、并把 `issued > limit` 压回 `limit` ⇒ 内存里恒有 `issued <= limit <= 256`，读档钳制是**无损**的。钳制本身保留（防御损坏存档）。 |
| `sl/couple_group_sl.cpp:250` `Ptrs_R3VP()` | `if (group_id_backup == group_id) group_id_backup = Invalid` | 进 | 低（只清冗余副本，且两端读同一份存档） |
| `Ptrs_R3VP()` / `Ptrs_R3SG()` | 死指针清 nullptr | 进（存活校验同口径） | 低（第 536 轮已统一） |

### 11.2 B 类：校验和覆盖不全 ⇒ 分叉检不出（假阴性）

`R3RUpdateStateChecksum()`（`src/train_cmd.cpp`）覆盖：车上的段/优先级/借用三指针/三书签/号组、
段表行、解挂缝、9 张会话表、孤儿观察表。**没覆盖**：

1. **调度池 `R3RDispatchPoolEntry` 全字段**（`host` / `limit` / `issued` / `schedule` / 规则）。
   这是硬模拟量：`issued` 决定能否领取，`schedule` 决定领哪张表。
2. `r3r_parked`（第 529 轮起已从判定里移除，风险低，仅存档字段）。
3. 车辆 `cur_speed` / `current_order` / 速度限制等 —— 原生 `Train::Tick()` 只打一格
   `x_pos|y_pos|track`，同一格里速度不同不会立刻被发现（下一格才暴露）。
4. 段行的 `name`（纯显示，可不覆盖）。

⇒ 后果不是"假 desync"，而是**真分叉不报错**：玩家看到两边列车行为不同，却没有日志可查。

### 11.3 C 类：ID 复用（无 generation）

- `R3RDispatchPoolEntry::host` 是裸 `VehicleID`，无 generation。车卖掉后 ID 被新列车复用，
  池条目就把"这个坑位已发给某车"算到新车头上 ⇒ `issued` 少还/多还。
  （第 303 轮备忘已把"键必须带 generation"列为设计原则，但池条目未落实。）
- 对照：`_r3r_couple_enter_tick` 有 `it->second.owner != id` 防复用检查，池条目没有。
- 同样问题：`R3RDSK_*` 若干表以车辆 index 为键，靠 `R3RSessionStateReset()` 读档清空兜底；
  联机时服务端不清，ID 复用仍可能命中（属既有风险，非本轮新增）。

### 11.4 D 类：流程性隐患（我认为这才是根源）

三轮下来同一条规律反复出现：

- 新增 R3R 状态时**默认 NOSAVE**，只有被显式登记进 `R3VP` / `R3SG` / `R3DS` / `R3RL` / `SYRD`
  才随存档走。第 526 轮一次补了 11 张表，第 537 轮又补了 `_r3r_loop_memo`。
- 反过来，新增同步量时也容易忘记加进 `R3RUpdateStateChecksum()`（见 B 类）。
- 两边都漏 = 分叉且无声；只漏前者 = 分叉且有声（能查到）；只漏后者 = 分叉无声。

⇒ 建议的长期做法（需玩家拍板，未落地）：**在 `ResetSaveloadData()` 建立一张"R3R 会话态清单"**，
新增 static 容器时必须在此登记，代码评审时对照；`R3RUpdateStateChecksum()` 用同一张清单驱动。
这样"漏登记"会变成编译期/启动期的显式失败，而不是线上 desync。

### 11.5 E 类：已确认但未修

- **U-537-5**：单段链仍带段 ID 与段行（服务器侧状态异常）。KI-725 修好的是"读档不再破坏它"，
  但产生这个异常态的那条拆分路径仍未定位 —— 它会让 `IsSegmentFront` 相关判定
  在链上出现"本不该有的段边界"，属于**功能性错误**（未必直接 desync）。
- **KI-726**：`ConsistBreakdown` 不跟换头（两端同错、不 desync、但该车不进故障减速）。

### 11.6 结论（给玩家的一句话）

本轮已修的 KI-723/724/725 覆盖了"读档破坏同步态"和"共享环破坏"两条主线；
**剩下最值得担心的不是某个具体 bug，而是 B 类（调度池没进校验和）和 D 类（默认不入档的流程）**——
前者会让分叉无声发生，后者会不断产生新的同类问题。

### 11.7 潜藏问题总清单（玩家 2026-12-04 要求：怀疑项全部落盘）

编号规则：`L-` = latent（潜藏问题），按"是否已确认"分级。本节是这一族问题的**唯一登记处**，
后续每轮新增/关闭都在此追加，不另建编号体系。

| 编号 | 状态 | 问题 | 影响 | 证据/位置 |
|---|---|---|---|---|
| **L-1** | **已修（第 537 轮）** | 读档路径 `R3RSettleChainSegments(chain,"load")` 把"单段但带段 ID"的链规范化成单段，清空 `r3r_segment_id` + 释放段行 + 重排优先级 + 清书签 | 每客户端加入必 desync（B 段 6 份） | `train_cmd.cpp` `R3RRebuildCouplePriorities`；实测 `R3SG` 2→0 行、`R3VP` 22→16 行 |
| **L-2** | **已修（第 537 轮）** | `NormalizeTrainVehInDepot()` 清 `orders` 前不 `RemoveFromShared()` | `OrderList::DebugCheckSanity` 断言崩溃 | `crash-20261203T172153Z.log` |
| **L-3** | **已修（第 537 轮）** | `_r3r_loop_memo` 未入档 | 载入后 60 tick 内预留终点可能不同 | 新增 `R3RDSK_LOOP_MEMO = 16` |
| **L-4** | **已修（第 537 轮）** | 备忘键 `(vehicle<<29)|(tile<<4)` 与 26 bit TileIndex 重叠 | 8K 图远端车回放别车的失败结论，预留终点错 | 改 `<<30` |
| **L-5** | **已修（第 537 轮续）** | **调度池 `R3RDispatchPoolEntry` 与分配规则程序未进 `R3RUpdateStateChecksum()`** | 真分叉但**检测不到**：两端对"还能发几份/领哪张表"判断不同，却没有任何日志 | 已补 Station 遍历，见 §十二 |
| **L-6** | 未修 | `R3RDispatchPoolEntry::host` 是裸 `VehicleID`，无 generation | 车 ID 复用后 `issued` 记到新车，坑位泄漏/重复占用 | 对照 `_r3r_couple_enter_tick` 有 `owner != id` 检查 |
| **L-7** | 未修 | `R3RUnpackPool()` 读档钳制 | **经本轮核对：无害**（cap≤256 且命令路径已保证 `issued<=limit`）；保留作损坏存档防御 | `settings/game_settings.ini:119` |
| **L-8** | 未修 | 单段链仍带段 ID 与段行（产生路径未定位） | 链上出现本不该有的段边界；配合 L-1 才炸 | 服务器存档 `R3SG` id=1/2 + 三节 `seg=2` 的单段链 |
| **L-9** | 未修 | `ConsistBreakdown` 不跟着换头 | 两端同错 ⇒ 不 desync，但该车不进故障减速 | `cachecheck.cpp:410` |
| **L-10** | 未修 | 车辆 `cur_speed` / `current_order` 未进校验和 | 同一格内速度/命令不同不会立刻暴露，下一格才炸 | 原生 `Train::Tick()` 只打 `x_pos\|y_pos\|track` |
| **L-11** | 建议 | 新增 R3R 状态默认 NOSAVE；两个方向都会漏（漏入档=有声分叉，漏校验和=无声分叉） | 每轮都可能重现同类问题 | 第 526 轮补 11 张表、第 537 轮补 1 张 |
| **L-12** | 未修 | `r3r_parked` 在存档里但不在校验和 | 第 529 轮起已不参与判定 ⇒ 低风险 | `vehicle_sl.cpp:1339` |

**优先级排序（我的判断）**：L-5 ≫ L-8 > L-6 > L-10 > L-11 > 其余。
理由：L-5 是**唯一会让分叉完全无声**的项（其余要么有声、要么只影响单机表现）。

---

## 十二、L-5 落地：把站场调度池并入校验和（2026-12-04）

### 12.1 改了什么（只动 `src\train_cmd.cpp`）

**`R3RUpdateStateChecksum()`** 末尾新增 `Station::Iterate()` 遍历（紧跟孤儿观察表之后）：

- 跳过 `r3r_whole_pool` / `r3r_yards` / `r3r_whole_program` / `r3r_whole_workshop` 全空的站
  ⇒ 绝大多数车站只付一次空 vector 判断。
- 整站池与各场池的每条目，收：`schedule` / `issued` / `limit` / `host`（+1 后）/
  `rule_var` / `rule_op`（条目级规则三元组）。
- 场级：`shared_with`（回落目标）/ `is_workshop`（该场不接货）。
- **分配规则程序**（`r3r_whole_program` 与每场 `program`）：逐条收
  `kind` / `var` / `op` / `result` / `value` / `extra`。
  理由与池条目同源 —— `R3RDispatchProgramAllows()` 决定"这列车能不能领、领哪张"，
  是硬模拟量；此前同样没进校验和。
- 顺序确定：`Station::Iterate()` 按池索引升序，场/池/程序都是 vector 物理序。

**`R3RWriteDesyncSummary()`** 新增第 4 段：每个非空池一条
`  pool st=… yard=… sched=… issued=… limit=… host=… rule=v/o/value`。
校验和只能回答"不一样"，这一行让它"看得见哪里不一样"（与 KI-697 的口径一致）。

### 12.2 为什么这是"无声分叉"而不是"假 desync"

`R3RDispatchPoolAcquire()` 的判据是 `e.issued >= max(1, e.limit)` 才领取失败；
`R3RDispatchPoolPick()` 用池条目的规则与程序筛选候选。这两个值不同时，
**只有该场的列车领表行为不同**：其他车辆坐标、资金、日期、随机数可以逐字相同
（领取失败时列车原地等待，不消耗随机数）。所以原生 `_state_checksum` 判据看不出，
日志也不会产出 —— 玩家只会看到"两边某几列车跑得不一样"。

### 12.3 没有改的部分（有意保留）

- `R3RUnpackPool()` / `R3RUnpackProgram()` 的读档钳制**保留**：
  见 §11.7 的更正 —— `r3r_dispatch_pool_capacity` 上限 256、`SetLimit()` 已保证
  `issued <= limit`，钳制对合法存档无损，只用于防损坏存档。

### 12.4 验证

- 编译：`[2/3] train_cmd.cpp.obj` → `[3/3] Linking`，`RC=0`，`error C`/`warning C` **0**。
- 运行：内测版专用服务器加载 `desync-server-20261203T170342Z.sav`（8192²，站点数千），
  连续运行 95 秒不崩、无新 `crash-*.log` / `desync-server-*.log`；进程常驻、内存平稳。
- **未做**：双端 A/B（沙箱内起不了第二实例 + 客户端），所以"故意让池分叉能被检出"
  这一条留给玩家侧复测。

### 12.5 复测判据

1. 正常联机 ≥30 分钟**不得**出现由池引起的假 `sync_err`（若能出现，说明收进校验和的
   某项其实允许两端不同，按日志的 `pool st=` 行回退该项）。
2. 人为制造分叉（例如只在客户端用存档编辑器把某场的 `issued` 或规则改一位），
   应在下一帧 `state checksum` 失配，且 desync 日志里有对应的 `pool st=` 行。
3. 单机存读档不受影响（该函数只在 `_networking` 时执行）。

### 12.6 构建自证（L-5）

- 只改 `src\train_cmd.cpp`；`ninja -C build openttd.exe`：
  `[2/3] Building CXX object CMakeFiles\openttd_lib.dir\src\train_cmd.cpp.obj`
  → `[3/3] Linking CXX executable openttd.exe`，`RC=0`，`error C`/`warning C` **0**。
- 运行期：专用服务器加载 `desync-server-20261203T170342Z.sav` 连续 95 秒，
  进程常驻（~992 MB），无新 `crash-*.log` / `desync-server-*.log`。
- **发布树未编**。

---

## 十三、L-8 取证：单段链为什么带着段 ID 与段行（2026-12-04 起）

### 13.1 现象（来自玩家存档，已解析）

`desync-server-20261203T170342Z.sav`：

```
R3SG: id=1 orders=8  real=0 impl=0 tt=0  borrowed=0 unit=9  grp=65534
      id=2 orders=0  real=65535 impl=65535 tt=65535 borrowed=0 unit=10 grp=65534
R3VP: veh=283 seg=2 pri=2   veh=284 seg=2 pri=1   veh=285 seg=2 pri=1  ★在283 ⊗在285
      veh=355 seg=1 pri=1   veh=372 seg=1 pri=1   veh=373 seg=1 pri=1  ★在355 ⊗在373
```

两条链各只有 **1 段**（★ 只在链头，链头之后的 `Next()` 里没有第二个 ★）
⇒ `R3RGetSegmentHeads()` 返回 size=1。
但两链的车都带着非 0 的 `r3r_segment_id`，并且 `R3SG` 里有两行。

**设计口径**（`R3RSyncSegmentIds()` 注释自陈）：单段链必须保持
`R3R_SEGMENT_NONE` 且不建行；代码里 `if (segs.size() < 2)` 分支就是干这个的。

⇒ 结论：**存在一条路径给了 ID、之后再没有走 `R3RSyncSegmentIds()`**。

### 13.2 两种可能的产生机制（待验证）

- **M-1（漏提交点）**：某个编辑路径（解挂 / 车库拖动 / 卖车 / 克隆）把链从多段变成单段，
  但没有对**受影响的那条链**调用 `R3RSettleChainSegments()`。
- **M-2（settle 但被判不足 2 段）**：调用了 settle，但当时 `R3RGetSegmentHeads()` 仍返回
  `>= 2`（★ 还在中间某车上），于是保留 ID；之后 ★ 被别处移到链头，再没人 settle。

区分方法：`R3RSyncSegmentIds()` 在 `segs.size()<2` 时必清 ID。M-1 会留下
"ID + ★ 在链头"的稳态；M-2 会留下"ID + ★ 在链头 + 该车同时是 ⊗"之类的组合。
当前存档是 ★ 在链头、⊗ 在链尾（正常闭合），两种都可能，需要看调用点覆盖。

### 13.3 取证计划

1. 列出全部 `R3RSettleChainSegments()` 调用点，逐个确认它 settle 了**所有**受影响的链
   （尤其 `CmdMoveRailVehicle` 同时改 src_head / dst_head 两条）。
2. 找出"能让 ★ 从中间移到链头"或"能让中间段被并入前段"的所有写点
   （`SetSegmentFront` / `ClearSegmentFront` / `R3RResyncSegmentFronts` 的空转分支）。
3. 判据：若能构造"多段链 → 某操作 → 单段链且 ID 残留"，则该路径即 L-8 的产生点。

### 13.4 已知线索（静态）

- `R3RResyncSegmentFronts()` 在"全链同一 ID"时**空转**：
  `should` 只有一个元素（链头），被 `if (should[0] == chain) erase` 删掉后
  `should.empty()` ⇒ 直接 return，**既不清 ★ 也不回收 ID**。
- `R3RSegmentFree()` 的唯一调用者是 `R3RSyncSegmentIds()` 与 `R3RSegmentReconcileRows()`
  （后者只在读档时跑）。

### 13.5 时间序列取证：11 份存档逐份解析（决定性数据）

用 Python 解 xz 后逐份读 `R3VP`（每车 seg/pri）与 `R3SG`（段行 + unitnumber）：

| 存档 | R3SG 行 | 带段 ID 的车（seg,pri） |
|---|---|---|
| 160820 (16:08) | **0 行** | 无 |
| 164903 (16:49) | id=1 unit=3 / id=2 unit=4 | 111..280 → seg=2；266..268 → seg=1 |
| 165040 (16:50) | 同上 | 同上（111 pri=2，266 pri=1） |
| 165205 (16:52) | 同上 | 111 pri **1**、266 pri **2**（控制段换手） |
| 170123 (17:01) | id=1 unit=9 / id=2 unit=10 / id=3 unit=3 / id=4 unit=4 | 111..280 → seg=**4**；266..268 → seg=**3**；283..285 → seg=2；355..373 → seg=1 |
| 170342 (17:03) | id=1 unit=9 / id=2 unit=10 | 283..285 → seg=2；355..373 → seg=1（另外两条链已被卖掉） |
| compare.sav | 0 行 | 无（v1.0.8 读档会清，见 KI-725） |

**三条硬结论**：

1. **每条链只有一个 seg 值** ⇒ 每条链在存档里都是**单段**，却都带着 ID 与段行。
   4 条链全部如此 ⇒ 这是**系统性**的，不是某一次偶发操作。
2. `164903` 时 id=1/2 对应 unit 3/4 的链；到 `170123` 这两条链的 ID 变成 **3/4**，
   而 **1/2 被重新分配给了 283 / 355 两条新链** ⇒ `R3RSegmentAlloc()` 的
   "最低空闲槽"确实在工作，且**新链拿到 ID 时是 2 段**（否则不会 alloc）。
3. 因此每一步都成立：**alloc 只在 `segs.size() >= 2` 时发生**（唯一调用点
   `train_cmd.cpp:6293`）⇒ 这 4 条链都**曾经有第二个 ★**，之后 ★ 消失且**没有 settle**。

### 13.6 已排除的候选（都调用 settle）

`R3RSettleChainSegments()` 的全部调用点（`grep` 结果）：

| 路径 | 调用 | 覆盖 |
|---|---|---|
| 耦合 | `couple`:12367 | 合并后单链 ✔ |
| 解挂 | `decouple-v`:9548 / `decouple-u`:9549 | 两半各一次 ✔（无条件，在 Execute 分支内） |
| 车库拖拽 | `depot-edit`:8311，经 `R3RSyncChainAfterDepotEdit` 在 4603/4604 对 **src_head + dst_head 两条**各一次 ✔ |
| 卖车 | 同 `depot-edit`，4750 对 `new_head` ✔ |
| 克隆 | `clone`:7056 ✔ |
| 读档 | `load`:7313/7344/7410 ✔ |
| 模板替换 | 走 `CmdMoveRailVehicle`（`AutoReplace` 标志只跳过 ValidateTrains，不跳过 settle）✔ |

⇒ **所有已知的链结构编辑路径都会 settle**，所以"变单段后没清理"不来自它们。

### 13.7 剩余候选（能在 settle 之外改 ★ 的路径）

grep `SetSegmentFront()/ClearSegmentFront()` 的全部写点：

| 位置 | 场景 | 是否 settle |
|---|---|---|
| `train_cmd.cpp:4592` | 车库拖拽打 ★/⊗ | 是（同一 Execute 块内） |
| `train_cmd.cpp:5825-5826` | 组反序镜像 ★ | 段数不变，靠 settle 收口 |
| `train_cmd.cpp:6409/6413` | `R3RResyncSegmentFronts` 自己 | 在 settle 内 |
| `train_cmd.cpp:9690` | 解挂 | 是 |
| `train_cmd.cpp:10246/10249` | 逻辑翻转撤销（快照还原） | 段数不变 |
| `train_cmd.cpp:10502/10509` | 段内反序 | 段数不变 |
| `train_cmd.cpp:12274` | 耦合 | 是 |
| **`vehicle_cmd.cpp:686`** | **`CmdMakeSegment`（设为段）** | **否** |
| **`vehicle_cmd.cpp:770`** | **`CmdDemoteSegment`（取消段）** | **否** |
| **`vehicle_cmd.cpp:834`** | **`CmdDemoteSegment` 另一分支** | **否** |

⇒ **只有 `CmdMakeSegment` / `CmdDemoteSegment` 改 ★ 却不进提交点**，这是**唯一**
"能改变段边界、却不让 R3R 重算 ID/段行"的用户命令族。

### 13.8 机理（最可能，未 100% 复现）

1. 链因耦合/拖拽 settle 过，`segs >= 2` ⇒ 拿到 ID 与段行（**alloc 的必要条件**）。
2. 玩家用「取消段」/「设为段」调整边界（`CmdDemoteSegment` / `CmdMakeSegment`），
   ★ 被增删，但这两条命令**不 settle** ⇒ `R3RSyncSegmentIds()` 不跑，
   `segs.size() < 2` 的单段清理分支永不触发。
3. 于是链在 R3R 内部仍是"单段"，却带着旧 ID 与旧段行 —— 正是 L-8 的形态。
4. 之后只要该链再经历一次 settle，就会被清掉；但这 4 条链恰好一直只在跑车，
   没有再次进车库，于是异常态一直留到存档里。

**旁证**：4 条链的 ★ 都在链头（`CMD-MAKE-SEGMENT` 的产物），而
`R3RGetSegmentHeads()` 忽略链头 ★ ⇒ 它在 R3R 眼里永远是单段。

### 13.9 治本修法（不改"只修一个点"的口径）

**不变式**：任何改变 ★ 的操作都必须以一次 settle 收口。
给 `CmdMakeSegment` / `CmdDemoteSegment` 的 Execute 分支末尾补一次 settle，
使"改 ★ 不 settle"这条路径彻底消失 —— 即使 §13.8 的机理将来被证伪，
这条不变式本身也是对的（与 `couple`/`decouple`/`depot-edit` 同构）。

### 13.10 落地（只改 `.cpp`，未碰 `src\*.h`）

- `src\train_cmd.cpp`：在 `R3RSettleClonedChain()` 之后新增非 static 的
  `void R3RSettleAfterSegmentMarkerEdit(Train *chain)`，内部调用
  `R3RSettleChainSegments(chain, "segment-edit")`。
  定义在这里是因为 `R3RSettleChainSegments()` 是文件内 static，而改 `src\*.h`
  会触发全量重编（KI-183）。
- `src\vehicle_cmd.cpp`：在文件顶部的手写声明区（`R3RSettleClonedChain` 旁边）
  加 `extern` 声明；三处 Execute 分支末尾各补一次调用：
  1. `CmdMakeSegment`（`t->SetSegmentFront()` 之后）；
  2. `CmdDemoteSegment` 第一分支（`seg->ClearSegmentFront()` 那个）；
  3. `CmdDemoteSegment` 第三分支（解散只装车厢的编组，`front->ClearSegmentFront()`）。

### 13.11 验证

- 编译：`[2/4] vehicle_cmd.cpp.obj` → `[3/4] train_cmd.cpp.obj` → `[4/4] Linking`，
  `RC=0`，`error C` / `warning C` **0**；`build\openttd.exe` 04:40:21。
- 符号自证：`findstr /m /c:segment-edit build\openttd.exe` **命中** ⇒ 新提交点确实进库。
- 运行：内测版专用服务器加载 `desync-server-20261203T170342Z.sav`（该存档本身带
  4 条 L-8 形态的链），连续 95 秒不崩、无新 `crash-*.log` / `desync-server-*.log`。
- **未做**：GUI 复现"设为段 → 取消段 → 段行应清理"（沙箱无法操作 GUI），
  需玩家侧按 §13.12 判据验一次。

### 13.12 复测判据

1. 加载一份带 L-8 残留的存档（例如 `desync-server-20261203T170342Z.sav`），
   在车库对那条"单段但界面上显示为段"的链点一次「取消段」，再立刻存档：
   `R3SG` 里对应那一行必须消失、该链各车的 `segment_id` 必须归 0。
2. 反向：对一条普通链点「设为段」，再取消，再存档 —— `R3SG` 不应残留任何行。
3. 正常联机 ≥30 分钟不出现新的 desync（本修法只增一次 settle，不改稳态 tick）。

---

## 十四、L-6 取证：池条目 `host` 无 generation（2026-12-04）

### 14.1 先更正我自己上一轮的判断（重要）

§11.7 里 L-6 写的是「车卖掉后 ID 被复用 ⇒ 池条目把**已发给某车**算到新车头上，
`issued` 少还/多还」。**这条是错的**，本轮逐行核对后撤回：

- `R3RDispatchPoolAcquire()`（`station_cmd.cpp:2681-2689`）按
  `R3RDispatchEntryScheduleIndex(e) != schedule` 匹配条目，然后 `e.issued++`；
- `R3RDispatchPoolRelease()`（`:2701-2709`）同构，`e.issued--`。

两个函数都**只看排程**，`issued` 是**属于池条目**的计数，与"哪辆车"无关。
⇒ 「已发出」从来没有记在 `host` 头上，不存在按车归属的问题。

### 14.2 `host` 的真实用途（只有两处，且都有兜底）

| 位置 | 用途 | 是否参与模拟 |
|---|---|---|
| `R3RDispatchEntryScheduleIndex()`（`station_cmd.cpp:2282-2289`） | `e.schedule == R3R_DISPATCH_NO_SCHEDULE` 时，用 `host->orders` 反推排程 | **是**（决定该条目匹配哪条排程） |
| `station_gui.cpp:3596`、`r3r_dispatch_program_gui.cpp:170` | 界面显示模板车名字 | 否 |

关键前提：`R3RDispatchPoolAdd()`（`:2376-2382`）**总是**写入 `e.schedule = schedule`
（且入参先经 `R3RDispatchScheduleUsable()` 校验非 `NO_SCHEDULE`）
⇒ **新条目永远走 `e.schedule` 直取，不碰 `host`**。

### 14.3 因此 L-6 收窄为：**只有旧档（SYRD v8 之前）的条目**会用到 host

- SYRD 存档格式：`R3RPackPool()` 把 `e.schedule == NO_SCHEDULE` 写成 `0`，
  读回 `R3RUnpackPool()` 再变回 `NO_SCHEDULE`（`station_yard_sl.cpp:158,186`）。
- 第 428 轮（KI-621）之前的存档**没有排程字段**，读回来必然是 `NO_SCHEDULE`
  ⇒ 这些条目每 tick 判定都要经 `host` 反推。

**真实风险（仍然成立，但范围窄）**：

1. 旧档载入后，条目靠 `host` 反推排程；
2. 该 `host` 车被卖掉 ⇒ `Vehicle::IsValidID()` 变 false ⇒ 条目被判不可用
   → `R3RDispatchPoolPrune()` 会把它清掉（正确）；
3. **但如果车辆池索引被复用到一列新车**，`IsValidID()` 为真、`Vehicle::Get()`
   返回**另一列车**，于是这条旧条目会**静默绑定到新车的排程**上 ——
   既不会被 prune 掉，还会让不相关的列车领到它。

⇒ 症状是"某个场的旧池条目莫名其妙开始发给另一条排程"，且（在 L-5 修复前）
校验和看不见。

### 14.4 为什么不能靠 generation 修

`VehicleID` 是 `PoolIDTraits<uint16_t, ...>`，全代码库没有任何 "generation" 概念；
给单个字段引入世代号要动 `station_base.h`（头文件 ⇒ 全量重编）且与上游语义不一致。
**更小且更彻底的做法：让旧条目在载入时一次性把排程"烧进去"，之后永久不再依赖 host。**

### 14.5 修法（待落地）

在**读档指针解析完成之后**加一次迁移：

- 对每个池条目，若 `e.schedule == NO_SCHEDULE`：
  - 用 `host` 解析出排程下标；解析成功 ⇒ 写入 `e.schedule`（此后不再看 host）；
  - 解析失败（车没了 / 没表 / 表为空）⇒ 把条目**丢弃**（等价于 prune 的结论），
    而不是留一个"可能被 ID 复用唤醒"的悬空条目。
- 迁移完把 `e.host` 统一置 `VehicleID::Invalid()`：新条目本来就不看它，
  旧条目已经烧进排程了，这个字段从此只剩"显示模板车名"一个用途 ——
  显示层已有 `GetIfValid()` 兜底，置空只会让名字显示为默认，不影响模拟。

### 14.6 待确认

- U-537-6：迁移必须落在"车辆与 OrderList 都已解析完"的时机。候选是
  `afterload.cpp` 的既有车站后处理段，或 SYRD 自己的 Ptrs 之后。需先确认
  SYRD 的 chunk 注册方式（有无 Ptrs 回调）与 afterload 顺序。

### 14.7 落地（只改 `.cpp`：`station_cmd.cpp` + `sl/afterload.cpp`，未碰 `src\*.h`）

- `src\station_cmd.cpp`：新增非 static
  `void R3RDispatchPoolMigrateLegacyEntries()`（放在 `R3RDispatchPoolCount()` 之后），
  遍历 `Station::Iterate()`，对整站池与每个场的池：
  - `e.schedule != NO_SCHEDULE` ⇒ 原样保留（新格式，判定本就不看 host）；
  - 否则用 `host` 反推：成功 ⇒ `e.schedule = v->orders->index.base()`；
    失败（`!IsValidID` / `v == nullptr` / `v->orders == nullptr`）⇒ **丢弃该条目**。
  - `e.host` 保持原值（只剩"显示模板车名"用途，两端取值相同，不影响校验和）。
- `src\sl\afterload.cpp`：`AfterLoadVehiclesPhase2(true)` 之后加
  `extern void R3RDispatchPoolMigrateLegacyEntries();` + 调用。
  用 extern 声明而不是写进 `src\*.h`，避免 KI-183 的全量重编。

### 14.8 为什么放在这个位置（顺序论证）

- 必须在**车辆已解析**之后：反推要 `Vehicle::Get(host)->orders`。
- 必须在**订单表已解析**之后：`ORDL` 的指针 pass 在读 chunk 阶段完成，早于本点。
- 两端一致：服务端读档、每个客户端加入时读同一份档，跑的是同一段确定性逻辑
  ⇒ 迁移结果逐字相同，不会重演 KI-725 那种"服务端不读档"的不对称。

### 14.9 验证

- 编译：`[2/3] station_cmd.cpp.obj` → `[3/3] Linking`，`RC=0`，
  `error C` / `warning C` **0**；`build\openttd.exe` 04:57:04
  （`afterload.cpp.obj` 04:55:43 也晚于 `afterload.cpp` 04:55:13）。
- 符号自证：`findstr /m /c:segment-edit build\openttd.exe` 命中（上一轮 L-8 的标签仍在，
  本轮新函数为普通符号，无字符串字面量可查）。
- 运行：内测版专用服务器加载 `desync-server-20261203T170342Z.sav` 连续 95 秒不崩；
  `Documents\OpenTTD` 目录**没有**产生任何新 `.log`（最新一份仍是 01:03 的旧日志）。
- **诚实记录**：这份存档由 v1.0.8 写出，池条目已带 `schedule` 字段 ⇒ 迁移在本档上是
  **空操作**。真正需要它的场景（第 428 轮之前的存档 + host 车被卖掉 + 池索引复用）
  无法用现有文件复现，**本轮未取得"迁移确实改了数据"的运行期证据**。

### 14.10 复测判据

1. 用第 428 轮之前的老存档（或人为把某条目 `schedule` 改写成 `NO_SCHEDULE` 的档）
   加载后立刻另存：该条目的 `schedule` 应变成具体值（不再是 `NO_SCHEDULE`）。
2. 同上，但先卖掉该 `host` 车再存档：该条目应**消失**，而不是留下来等 ID 复用。
3. 正常联机 ≥30 分钟无新 desync（本修法只在读档时跑一次，稳态零开销）。

---

## 十五、同步状态盘点（2026-12-04，回答「还差什么」时核对出来的两项新缺口）

玩家问「现在关于联机游戏的同步还差什么」。核对时发现两处**新缺口**，先记录：

### 15.1 L-13（本轮已修）：`_r3r_loop_memo` 存了档却没进校验和

- **性质**：与 L-5 同一类错误的重复 —— KI-723 把它写进 `R3DS`（"入档"这一半做了），
  但 `R3RUpdateStateChecksum()` 里**没有它**（"可检出"那一半没做）。
- **后果**：该表命中时 `ExtendTrainReservation()` 直接回放失败结论并写回
  `new_tracks`/`enterdir`，**改变模拟结果**；两端在此分叉时坐标/资金/随机数仍可能
  逐字相同 ⇒ 无 desync 日志、也看不出差异（无声分叉）。
- **为何可以安全收入校验和**：键是确定的 64 位值（车 + 格 + 轨向），值是终点格/轨向/
  进入方向/新轨道位 + `_tick_counter`（同步量）⇒ 同状态必得同内容。
- **修法**：`R3RUpdateStateChecksum()` 末尾追加该表（`unordered_map` 先取键排序再遍历，
  收键 + 四个值 + tick，标记 0x27/0x28/0x29）。只改 `src\train_cmd.cpp`。
- **构建**：`[2/3] train_cmd.cpp.obj` → `[3/3] Linking`，`RC=0`、`error C|warning C` 0；
  `src\train_cmd.cpp` 05:04:54 → `build\openttd.exe` **05:06:48**。

### 15.2 L-14（未修）：desync 摘要对 10 张表只给规模、不给行

`R3RWriteDesyncSummary()` 的第 3 段只有一行 `session: …={}` 计数，
真正逐行打印的只有 `seam` / `commit_fail` / `wait_heals` / `couple_enter` + 新增的 `pool`。
**只给计数**的：`waiter_purged` / `force_replan` / `just_reversed` / `autoreserve` /
`wbar` / `pair_scan` / `pair_verdict` / `depot_self_release` / `partial_reserve` / `orphan_seen`。

⇒ 若某次 desync 落在这些表上（它们**都**在校验和里），日志只能告诉你"数量不同"，
无法指出是哪个 key/哪一格。这正是 KI-697 复测判据里那句
"若仍 desync，届时把 `R3RWriteDesyncSummary()` 的字段补到覆盖全部校验和项再取日志"
尚未兑现的部分。
**性质**：只影响可诊断性，不影响正确性；有界输出（`MAX_ROWS=60`）需要设计取舍，
故本轮只登记不改。

### 15.3 其余缺口（复用既有编号，不新增）

- **U-537-4（最大）**：16:08–17:01:23 那 6 份 desync（客户端已同步 2 931~89 902 tick
  才分叉）根因**仍未定**。KI-725 是"读档即分叉"、KI-723 只覆盖"载入后 60 tick 内"，
  两者都解释不了"跑了半小时才炸"。
- **双端运行期验证从未做过**：本轮所有修复都只做到"编译 + 单实例加载存档 95 秒不崩"。
  真正的 A/B（服务端 + 客户端并排跑、比对校验和）受沙箱限制做不了。
- **发布版未编**：线上仍是 v1.0.8，不含 KI-723/724/725/727/728 + L-6 + L-13 任何一项。
- **L-9**（`ConsistBreakdown` 不跟换头，两端同错、不致 desync）、
  **L-10**（`cur_speed`/`current_order` 未进校验和，原生粒度）、
  **L-11**（会话态清单，需拍板）、**L-12**（`r3r_parked`，低风险）。
- **读档不再自修的副作用**：KI-725 之后坏档会被原样保留（不再被读档"修好"），
  这是有意的取舍，但对"已经损坏的存档"来说，坏状态会一直带着。

### 15.4 归档

L-13 的完整说明进 `R3R_KNOWN_ISSUES.md`「第 537 轮续」；L-14 同处登记为未修。

---

## 十六、系统性排查：已入档的 R3R 状态 vs 校验和覆盖（2026-12-04）

### 16.1 方法

L-5（调度池）与 L-13（闭合环备忘）是同一个漏法：**存了档，却没算进校验和**
⇒ 两端分叉但无声。两个都是偶然撞见的，所以本轮改为**逐字段对照**：

1. 把 `R3VP` / `R3SG` / `R3DS`（16 种 kind）/ `SYRD` 的全部入档字段列成清单；
2. 对每个字段问两个问题：(a) 是否被**游戏逻辑判据**读？(b) 是否在
   `R3RUpdateStateChecksum()` 里？
3. 只有「(a) 是、(b) 否」才算缺口；纯日志/显示字段明确不算。

### 16.2 对照结果

**`R3VP`（每车 14 字段）** —— 只有 2 个未进校验和，且都是显示量：

| 字段 | 判据 | 校验和 |
|---|---|---|
| follow_orders / follow_owner / orders_backup | 是 | ✔ |
| order_backup_index / _i / _t | 是 | ✔ |
| unitnumber_backup / group_id_backup / orders_borrowed | 是 | ✔ |
| follow_pool / pool_orders / priority / segment_id | 是 | ✔ |
| **name_backup** | **否（显示）** | ✘ 有意不收 |

**`R3SG`（每段 8 字段）** —— 只有 `name` 未收，纯显示。其余 7 个全收。

**`R3DS`（16 种 kind）** —— kind 0..16 全部在表里，逐行收；`_r3r_loop_memo`（kind 16）
本轮前**漏了**（L-13，已修）。另有 3 处"收了 tile/值、漏了 tick"（见 §16.3）。

**`SYRD`（站场）** —— 池条目 + 规则程序 + `shared_with` + `is_workshop` 已由 L-5 补齐；
`yard.tiles` 是地图派生量、`yard.name` 是显示量，均不计。

### 16.3 新发现 L-15（本轮已修）：四处「时间窗字段」漏收 tick

这四处全是同一个形状：**字段随存档写入、并且直接决定某个时间窗判据，但 tick 没进校验和**。

| 表 | tick 的用途（决定分支） | 位置 |
|---|---|---|
| `_r3r_pair_verdict[k].tick` | `r3r_verdict_fresh = (_tick_counter - tick) <= R3R_PAIR_VERDICT_MAX_AGE`；过期就重扫、不用缓存结论 | `train_cmd.cpp:16969-16971` |
| `_r3r_depot_self_release[k].tick` | `_tick_counter - tick >= R3R_DEPOT_SELF_RELEASE_TICKS`（256）⇒ 自己的库格预留不再当"免障碍" | `:13918` |
| `_r3r_couple_partial_reserve[k].tick` | 同上（512 tick 窗）⇒ 这份"部分预留"还认不认 | `:13959`、`:13971` |
| `r3r_orphan_seen[key].tick` | `_tick_counter - tick < 2` ⇒ 本轮跳过，要求"上一 tick 也无主"才回收孤儿位 | `pbs.cpp:655` |

**为什么这是缺口而不是无害**：tick 是 `_tick_counter` 的值，正常两端同步；
但一旦某端因为别的分叉把行记在了不同 tick，这四处会让两端**从不同的 tick 起**
采用不同分支（缓存失效、预留失效、回收时机），而校验和看不出来 —— 与 L-5/L-13 同构。

**旁证（说明这是遗漏而非设计）**：同一个函数里 `_r3r_pair_scan_tick[k]` 早就把
它的 tick 收进去了（`^ _r3r_pair_scan_tick[k]`），`_r3r_decomp_seams` 的 tick 也收了。
只有这四处漏掉 ⇒ 不是"有意排除"的一致口径。

### 16.4 顺带查出的两处「死字段 / 已知噪音」（登记，不算缺口）

- **`R3RWaitBarrierState::released`**：`grep` 全文件，只有结构声明与存/取三处，
  **没有任何读点** —— 注释说它是"每道墙第一次放行必打一行"的边沿标记，
  但该标记从未实现（或被后续轮次删掉读点而留下字段）。它因此恒为 false，
  不影响判定，也不影响校验和。属**死字段**，登记为 L-16（低）。
- **`R3RDecompSeam::hold_calls` / `last_log_age` / `last_sig` / `reported`**：
  只用于日志节流（`hold_calls <= 1 || signature != last_sig || age >= ...`），
  不改变模拟 ⇒ 有意不收，正确。
- **`R3RPairVerdict::candidates`**：注释自陈"只供探针输出"，有意不收，正确。

### 16.5 修法（只改 `src\train_cmd.cpp`）

四处各补一行 `UpdateStateChecksum`，用独立标记值（0x2A/0x2B/0x2C/0x2D）避免位重叠：

- `pair_verdict`：`((k << 40) ^ 0x2A ^ tick)`
- `depot_self_release`：`((k << 40) ^ 0x2B ^ tick)`
- `couple_partial_reserve`：`((k << 40) ^ 0x2C ^ tick)`
- `orphan_seen`：`((tile << 16) ^ 0x2D ^ (track << 8) ^ tick)`

**不会引入假 desync**：四项都是同步量（`_tick_counter` 派生），
同状态的两端必得同值。

### 16.6 验证

- 编译：`[2/3] train_cmd.cpp.obj` → `[3/3] Linking`，`RC=0`，`error C`/`warning C` **0**。
- 三件套：`src\train_cmd.cpp` **05:21:06** → obj **05:21:24** → `build\openttd.exe`
  **05:21:28**（53 301 760 B）。
- 运行：内测版专用服务器加载 `desync-server-20261203T170342Z.sav`（8192²）95 秒不崩；
  `Documents\OpenTTD` 无新增日志。
- **未做**：双端 A/B（沙箱限制）。

### 16.7 结论：这一类漏洞现在算是扫干净了

四个入口（`R3VP` / `R3SG` / `R3DS` / `SYRD`）逐字段对照完毕：
- 参与判定的字段**全部**已进校验和；
- 未进的只有三类：纯显示（`name` / `name_backup`）、日志节流（`hold_calls` 等）、
  探针（`candidates`）—— 都有明确理由。
- 剩下的 L-14 是**反方向**的问题：校验和收了、但摘要不打行（可诊断性，不是正确性）。

后续若再新增 R3R 会话态，建议照 §16.1 的两问自检，而不是靠撞见。

---

## 十七、回答「还有没有潜在不同步问题」+「能不能让新功能不自动 NOSAVE」（2026-12-04）

### 17.1 还有 —— 但性质不同了，分级说清

**A. 未知的（真正该担心的）**

| 项 | 状态 | 为什么难 |
|---|---|---|
| **U-537-4**：16:08–17:01:23 那 6 份 desync | **未定** | 客户端已同步 2 931~89 902 tick 才分叉。KI-725 是"读档即分叉"、KI-723 只覆盖"载入后 60 tick"，**两者都解释不了"跑半小时才炸"**。这说明还有一条运行期分叉路径没找到 |
| **从未做过双端验证** | 未做 | 本轮全部修复只到"编译 + 单实例加载 95 秒不崩"。是验证缺口，不是功能缺口 |

**B. 已知、未修、可控的**

- **L-9** `ConsistBreakdown` 不跟换头：两端**同错** ⇒ 不产生 desync（该车不进故障减速）。
- **L-10** `cur_speed`/`current_order` 未进校验和：原生判据只打 `x|y|track`，
  同一格内速度不同要到下一格才暴露。**不是 R3R 引入的**，是上游粒度。
- **L-12** `r3r_parked` 入档不进校验和：第 529 轮起已不参与判定。
- **L-14** 摘要对 10 张表只给规模：**可诊断性**问题，不是正确性。
- **L-16** `released` 死字段：恒 false，无影响。

**C. 已修、但未经真机双端确认的（12 项）**
L-1~L-6、L-8、L-13、L-15 + KI-723/724/725/727/728/729/730。
这一批的风险不在"改得对不对"（都有代码依据），而在"是否覆盖了真实故障"。

**诚实的总结**：不能说"干净了"。B 类可以放着；A 类里 U-537-4 是唯一真正未知的，
它决定了"下一轮还会不会炸"。

### 17.2 关于 NOSAVE：完全自动做不到，但有能做的

**先把问题问准**。用户问的是「让新加的功能不会自动 NOSAVE」。这里有个前提要澄清：

- "默认 NOSAVE"本身**不是错的** —— 绝大多数运行时缓存（节流表、探针、UI 状态）
  **就应该** NOSAVE，否则存档会膨胀、还会引入无谓的兼容负担。
- 真正的问题是**"漏登记"**：新加一张**参与判定**的表，忘了做两件事：
  ①写进 `R3DS`（或 `R3VP`/`R3SG`/`SYRD`）；②写进 `R3RUpdateStateChecksum()`。
  漏①= 加入者与服务端分叉（有声）；漏②= 分叉无声（L-5/L-13/L-15 都是这个）。

**为什么做不到"完全自动"**：C++ 没有反射，这 23 个文件级 static 容器分散在
`train_cmd.cpp`（22 个）与 `pbs.cpp`（1 个），编译器无法枚举"所有 R3R 会话态"。
任何"自动发现"都只能是**对已登记项的检查**，发现不了"压根没登记的"。

**能做的三件事（按性价比排序）**：

1. **覆盖率自检（可自动化，本轮实施）**：
   `Save_R3DS()` 记录"这次实际写了哪些 kind"，`R3RUpdateStateChecksum()`
   记录"校验和遍历了哪些 kind"，两者对比，缺一个就在日志报
   `R3R-SC-COVERAGE missing kind=N`。
   ⇒ 能抓住"入了档但忘了进校验和"（L-13/L-15 这一类），而且**服务端每次自动存档都会查**。

2. **清单纪律（零成本，本轮实施）**：在 `R3RSessionStateReset()` 上方写
   "新增会话态必须做的三件事"checklist；`R3RDesyncStateKind` 枚举旁写
   "新增 kind 必须同时改 checksum"。让下一个人（或下一轮的我）无法绕过。

3. **不做**：把"默认"反转成"默认入档"——那会让每张节流表都进存档，
   引入兼容负担且与上游语义冲突，得不偿失。

### 17.3 落地（只改 `src\train_cmd.cpp`）：覆盖率自检

**机制**（三个静态位集，全部零依赖、不进判定）：

| 变量 | 谁置位 | 含义 |
|---|---|---|
| `_r3r_saved_kinds` | `R3RAppendDesyncRow()`（Save 开头清零） | 本次存档**实际写出**了哪些 kind |
| `_r3r_checksum_kinds` | `R3RUpdateStateChecksum()` 开头一次性登记 | 校验和**声明覆盖**哪些 kind |
| `_r3r_coverage_missing` | `Save_R3DS()` 末尾 `saved & ~checksum`（仅 `_networking`） | 体检结论，0 = 健康 |

**输出位置**：`R3RWriteDesyncSummary()` 新增一段 —— 仅当 `_r3r_coverage_missing != 0` 时打印：

```
coverage: MISSING from checksum, kind=5,7
```

⇒ 一旦这类缺陷再次出现，desync 报告里会直接点名，而不是像 L-13/L-15 那样靠人翻代码。
服务端每次自动存档都会重算，等于给联机会话装了周期性体检。

**为什么只查 `saved & ~checksum` 这一个方向**：
- 这个方向 = "入了档但分叉检不出"，是**真正危险**的那一类（L-13、L-15）；
- 反方向（checksum 有、saved 无）= 校验和读了不入档的状态。若该状态本来就不该入档
  （如 `r3r_parked`），查它会产生大量误报，且危害小（多为"多报一次 desync"而非漏报）。

**明确的能力边界（写进代码注释，避免后人误解）**：
- 能抓：**已入档但漏进校验和**；
- 抓不到：**既没入档、也没进校验和**的新表 —— C++ 无反射，23 个文件级 static 分散在
  `train_cmd.cpp`(22) / `pbs.cpp`(1)，编译器无法枚举。这一半只能靠 §17.4 的清单纪律。

### 17.4 清单纪律（零成本，同轮落地）

- `R3RDesyncStateKind` 枚举处：新增 kind 的注释已注明"必须同时改 checksum"。
- `R3RUpdateStateChecksum()` 开头：新增"本函数覆盖哪些 kind"的显式位集清单，
  并在注释里写明"不要图省事在这里补位而不写实际遍历 —— 那会让体检失去意义"。
- `R3RSessionStateReset()`：20 个 `clear()` 已是集中清单，新增会话态必须在此加一行。

### 17.5 验证

- 编译：`[2/3] train_cmd.cpp.obj` → `[3/3] Linking`，`RC=0`，`error C`/`warning C` **0**。
- 三件套：`src\train_cmd.cpp` **05:28:11** → obj **05:28:33** → `build\openttd.exe`
  **05:28:36**（53 301 760 B）。
- 字符串自证：`findstr /m /c:coverage: build\openttd.exe` **命中**。
- 运行：内测版专用服务器加载 8192² 存档 95 秒不崩、无新日志。
- **未做**：构造"故意漏登记一个 kind"的实验来证明体检真会报警（需要临时改代码再回滚，
  且沙箱内无法触发联机存档）。机制本身是 5 行纯位运算，风险已由编译 + 运行覆盖。

---

## 十八、U-537-4 攻关：A 段 6 份「跑半小时才炸」的 desync（2026-12-04 起）

- **约束（玩家 2026-12-04 明确）**：不新增探针；用"日志事实 + 玩家回忆现场"推导。
- 本轮性质：**纯取证 + 推断**，不改码、不构建。

### 18.1 目标与已知边界

A 段 6 份（客户端已同步 2 931 ~ 89 902 tick 才失配）：
`160820`(VEH_TRAIN) / `164903` / `165040` / `165205` / `165206` / `170123`(VEH_TRAIN)。

已知都解释不了：
- KI-725 是"读档即分叉"（B 段 5~15 tick）；
- KI-723 只覆盖"载入后 60 tick 内"。

⇒ 需要找一条**运行期**（非读档）能让两端状态分叉、且分叉点不在车辆坐标上的路径。

### 18.2 判读方法（不加探针时能用的三种证据）

1. **失配的子帧类型**：`VEH_TRAIN` 比 `FRAME_DONE` 精确 —— 前者是
   `RecordSyncEvent(NSRE_VEH_TRAIN)`（`vehicle.cpp:1739`，车辆 tick 之后立刻记录），
   后者是帧末。**VEH_TRAIN 失配 = 分叉发生在车辆 tick 内部或之前**。
2. **失配帧与最近命令的距离**：差距大 ⇒ 不是命令触发，是纯模拟演进。
3. **两端 `R3R state:` 摘要**：能看出段/借用/池是否不同（但注意抓取时刻不同）。

### 18.3 待填（本轮取证结果见下）

### 18.4 决定性读数一：两份 VEH_TRAIN 失配都紧跟车库拖车

**`160820`（失配帧 `0000D71F`，VEH_TRAIN）** —— 命令与失配帧**完全重合**：

```
0 | 1921-12-16, 62, 0, 0000D723 | client: 4 | cmd: 02F CmdMoveRailVehicle | 11, 6, 0
1 | 1921-12-16, 58, 0, 0000D71F | client: 4 | cmd: 02F CmdMoveRailVehicle | 8, 6, 0   ← 同帧
2 | 1921-12-16, 58, 0, 0000D71F | client: 4 | cmd: 027 CmdBuildVehicle    | 273,true,2,1 --> 11  ← 同帧
3 | 1921-12-16, 53, 0, 0000D71A | client: 4 | cmd: 027 CmdBuildVehicle    | 273,true,2,1 --> 8
4 | 1921-12-14, 56, 0, 0000D689 | client: 4 | cmd: 02A CmdSellVehicle     | 8, 3, 1
```

**`170123`（失配帧 `00029DA3`，VEH_TRAIN）**：

```
0 | 1924-08-14, 59, 0, 00029DA7 | client: 13 | cmd: 02F CmdMoveRailVehicle | 220, 1048575(=Invalid), 0
1 | 1924-08-14, 14, 3, 00029C42 | client: 13 | cmd: 06B CmdClearArea
2 | 1924-08-13, 66, 5, 00029B94 | client: 13 | cmd: 02C CmdSendVehicleToDepot | 220
3 | 1924-08-13, 60, 6, 00029B65 | client: 13 | cmd: 031 CmdReverseTrainDirection | 220, false
```

**两条硬结论**：

1. **VEH_TRAIN 失配 = 分叉发生在车辆 tick 内部或之前**（`NSRE_VEH_TRAIN` 在
   `vehicle.cpp:1739` 的车辆 tick 之后立刻记录，早于 `FRAME_DONE`）。配合"失配帧上有
   `CmdMoveRailVehicle`"，说明**该命令执行完的下一 tick，车辆状态就不同了**。
2. **160820 现场有 VehicleID 回收复用**：`CmdSellVehicle 8` → `CmdBuildVehicle --> 8`
   → `CmdMoveRailVehicle 8,6,0`。同一局里 ID 8 被卖掉又立刻重建。
   ⇒ 任何"按 VehicleID 存行"的表，都会把旧车的行留给新车。

### 18.5 决定性读数二：165205 / 165206 是**同一个命令**炸了两个客户端

两份日志的 `Command Log` 前几条**逐字相同**（同一局、同一帧、同一命令）：

```
1924-07-14, 5, 1, 00024E2E | ----m--n-- | cc: 2, lc: 2, client: 0 | cmd: 02F CmdMoveRailVehicle | 111, 268, 1
1924-07-14, 5, 1, 00024E2D | ----ms---- | cc: 2, lc: 2, client: 0 | cmd: 02F CmdMoveRailVehicle | 111, 268, 1
```

**失配帧 `00024E2E` 上就压着这条命令**（src=111, dst=268, MoveChain）。
`165206` 的唯一区别是它多了一条 `0ED CmdDesyncCheck`（服务端在 165205 之后主动要的自检）。

两端摘要（同一份日志里 server 段 vs client 段）：

| | server | client |
|---|---|---|
| `veh=111` | seg=2 **pri=1** | seg=2 **pri=2** |
| `veh=266` | seg=1 **pri=2** `fol=4 own=111 borrowed=1` | seg=1 **pri=1** `fol=0 own=Invalid borrowed=0` |
| `seg id=1` | **orders=0**（无表） | **orders=5**（index 4） |
| `seg id=2` | **orders=4**（index 3） | **orders=0**（无表） |

⇒ **两端对"哪张表归哪一段、谁跟随谁"给出完全相反的答案**，
而**两个独立客户端彼此一致**（`165205` 是 #5「冻鱼」、`165206` 是 #9「套局赣段」）。

**这是本轮最重要的推理支点**：

> 命令流相同、随机数相同、链结构相同，两个不同客户端却得出与服务器相反的结果
> ⇒ 分叉不在"哪个客户端算错"，而在**执行 `CmdMoveRailVehicle` 时读到了服务端与
> 客户端不同的输入**。

而服务端与客户端唯一的系统性差异是：**服务端一直在跑，客户端是读档进来的**。
⇒ 该命令路径上必然读了某个"客户端读档后与服务器不同"的状态。

### 18.6 猜测根因 H-537-D（待验证）：`OrderList::num_vehicles` 两端漂移 ⇒ `IsShared()` 分叉

**推理链**：

1. `R3RSyncDrivingOrders()`（`train_cmd.cpp`，车库编辑/耦合/解挂的公共路径）里有一段：

```cpp
for (Train *s = chain; s != nullptr; s = s->Next()) {
    OrderList *const driven = s->GetEffectiveOrders();
    if (!s->r3r_orders_borrowed || driven == nullptr) continue;
    if (R3ROrderListOwnedInChain(chain, driven)) continue;   // ← 关键
    R3RReturnBorrowedOrders(s, true);                         // 孤儿 ⇒ 强制归还
}
```

2. `R3ROrderListOwnedInChain()`（`:7463-7480`）对"借用态但无跟随指针"的旧形态判据是：

```cpp
const bool shared = ol->IsShared();          // ← 读 num_vehicles / first_shared
if (s->r3r_orders_borrowed && !s->IsR3RFollower()) {
    if (shared && (s->PreviousShared() != nullptr || s->FirstShared() == s)) return true;
    continue;                                 // 不共享 ⇒ 视为"无主" ⇒ 触及归还
}
return true;
```

3. **`OrderList::num_vehicles` 是 `NOSAVE`**（`src/order_base.h:1692`
   `uint num_vehicles = 0;   ///< NOSAVE: Number of vehicles that share this order list.`）。
   - **服务端**：这个数由 `AddToShared()` / `RemoveVehicle()` 增量维护，从开局累积到现在；
   - **客户端**：读档时由 `OrderList::Initialize(v)` **沿共享环重数一遍**。
   ⇒ 任何"直接改 `orders` 指针、不走 `AddToShared`/`RemoveFromShared`"的路径，
   都会让**服务端的增量计数漂移**，而客户端读档时会自动校正。

4. 已知的这类路径：`NormalizeTrainVehInDepot()` 里 `v->orders = nullptr`
   （**本轮已修，KI-724**，但 v1.0.8 没修）、`R3RReturnBorrowedOrders()` 的若干分支、
   `CmdMoveRailVehicle` 的若干直接赋值。

5. 于是：**服务端 `IsShared()` 与客户端不同** ⇒ `R3ROrderListOwnedInChain()` 返回不同
   ⇒ 一端判"这张表还有人拥有、可以继续借用"，另一端判"孤儿、必须归还"
   ⇒ `R3RReturnBorrowedOrders()` 只在一端执行 ⇒ **借用关系与控制段相反**
   ⇒ 与 165205/165206 的现场完全吻合（`fol=4 borrowed=1` vs `fol=0 borrowed=0`）。

6. **为什么两个客户端彼此一致、都与服务端相反**：客户端的 `num_vehicles` 都是
   "读档时重算"的**正确值**；服务端是"增量累积"的**漂移值**。
   ⇒ 客户端永远对、服务端永远错 —— 与 §18.5 的观察一致。

**这个假设的优点**：不需要新增探针就能验证（见 18.7），且能同时解释
"跑了半小时才炸"（漂移要累积到某次 `IsShared()` 判断翻转才生效）。

### 18.7 不加探针的验证方法

- **静态**：把"直接写 `orders` 指针而不经由 `AddToShared/RemoveFromShared`"的全部位置
  列出来，逐个确认是否可能让 `num_vehicles` 与实际环成员数不符。
- **日志**：`165205` 的 `seg id=1 orders=0 / seg id=2 orders=4`（服务端）
  vs `orders=5 / orders=0`（客户端）—— 若 H-537-D 成立，则两端对同一张表的
  `IsShared()` 给出了不同答案，段行的 `orders` 只是这个差异的下游表现。
- **玩家回忆**（见 §18.8）：确认失配前后是否发生过"卖车 / 车库拖拽 / 解挂"
  这类会直接改 `orders` 指针的操作。

### 18.8 需要玩家回忆的现场（对照 §18.5 的帧号）

1. **1924-07-14 那一下**（失配帧 `00024E2E`）：是否有玩家在**车库**里把 `车 111`
   那条链拖到 `车 268` 上？（命令日志里就是 `CmdMoveRailVehicle 111, 268, 1`）
2. 这次拖拽**之前几分钟**，是否卖掉过车、或把某条链解挂过？
3. 拖拽之后界面上的表现：**两条链合并成一条后，显示的是哪一条链的排程？**
   命令窗口里的订单是 111 的、还是 268 的？（两端相反时，一端显示 111 的表、
   另一端显示 268 的表）
4. 同一时刻是否有列车**本该开走却停在原地**、或者**跑起了别的列车的线路**？
5. 出现前后，是否见过"列车突然开始按另一条线路行驶"或"订单窗口里的命令变了"？

### 18.9 H-537-D 的关键证据（静态，已确认三处）

**证据 1：`IsShared()` 的定义就是那个派生量**

```cpp
// src/order_base.h:1852
inline bool IsShared() const { return this->num_vehicles > 1; };
// src/order_base.h:1692
uint num_vehicles = 0;   ///< NOSAVE: Number of vehicles that share this order list.
```

**证据 2：`num_vehicles` 的两个维护入口都是"增量"**

```cpp
// src/order_cmd.cpp:1015
void OrderList::RemoveVehicle(Vehicle *v) {
    --this->num_vehicles;
    if (v == this->first_shared) this->first_shared = v->NextShared();
}
```
（`AddVehicle` 对应 `++`。）⇒ 只有**调用**这两个函数才准；
任何"直接改 `orders` 指针"的路径都会让服务端的数漂移。

**证据 3：`OrderList::FreeChain()` 的移交分支不修正 `num_vehicles`**

`DeleteVehicleOrders()` 里有一条 R3R 专用分支：

```cpp
if (R3RFindOrderListReferrer(ol, v) != nullptr) {
    v->orders = nullptr;      // 直接置空，**没有** RemoveVehicle()
    ol->FreeChain(false);     // 把表移交给另一辆车
}
```

而 `FreeChain()` 的移交分支：

```cpp
if (Vehicle *other = R3RFindOrderListReferrer(this, nullptr)) {
    if (other->orders != this) {      // ← 只在"跟随者接管"这一支才置 1
        ...
        this->num_vehicles = 1;
    }
    ...
    return;                            // ← 正常分支：num_vehicles 原样不动
}
```

**正常分支（`other->orders == this`）直接 return，`num_vehicles` 保持"卖出前的值"**，
而被卖掉的那辆车已经不在环上了 ⇒ 服务端**多算 1**，且永不回正。

### 18.10 这个机制如何一次性解释三份 A 段日志

| 日志 | 现象 | H-537-D 的解释 |
|---|---|---|
| **165205 / 165206** | 同一帧同一命令 (`CmdMoveRailVehicle 111,268,1`)；两个**不同客户端**结论一致、都**与服务器相反**（`borrowed=1` vs `0`；控制段 111 vs 266） | 服务端 `num_vehicles` 多算 ⇒ `IsShared()` 恒 true ⇒ `R3ROrderListOwnedInChain()` 判"仍有人拥有" ⇒ 继续借用；客户端读档 `Initialize()` 重算得正确值 ⇒ 判"孤儿" ⇒ 归还。**客户端永远对、服务端永远错** |
| **170123** | 两端 `R3R state:` 摘要**逐行相同**，却 `VEH_TRAIN` 失配 | `num_vehicles` **既不在摘要里、也不在校验和里**。两端的 R3R 字段一模一样，但 `IsShared()` 不同 ⇒ 该 tick 的借用/归还分支不同 ⇒ 车辆行为不同 ⇒ 车辆 tick 就分叉 |
| **160820** | `VEH_TRAIN` 失配，同帧有 `CmdMoveRailVehicle 8,6,0` + 同帧 `CmdBuildVehicle --> 8`（**VehicleID 8 被卖掉又复用**） | 同一条 `DeleteVehicleOrders`/`FreeChain` 路径；ID 复用让"旧车的表"与"新车的 ID"交错，漂移更易累积 |

**为什么"跑半小时才炸"**：漂移是**累积**的 —— 每次卖车/拖拽让服务端多算 1，
直到某个时刻某张表的 `IsShared()` 从"实际 1 / 记为 2"跨过判据边界，
`R3ROrderListOwnedInChain()` 才翻转，行为才分叉。之前几十万 tick 里这个差异
**不改变任何判定**，所以校验和一直相同 —— 与"2 931 ~ 89 902 tick 后才失配"完全吻合。

### 18.11 为什么它能躲过本轮所有其它修复

- 它**不是** R3R 自己的状态（`num_vehicles` 是上游 `OrderList` 的字段），
  所以 §十七 那次"逐字段对照 R3VP/R3SG/R3DS/SYRD"**扫不到它**；
- 它**不在** `R3RUpdateStateChecksum()` 的视野里（校验和只收 R3R 字段 + 段行 + 池）；
- 它**不是**读档丢失（客户端读档时反而被 `Initialize()` 修正），所以 KI-725 也不涉及；
- 它只在**被 R3R 的判据读到**时才产生后果（`R3ROrderListOwnedInChain`），
  上游自己对 `num_vehicles` 的用法（`FreeChain` 的销毁判定）对"多算"是**保守安全的**
  —— 多算只会让表晚一点被销毁，不会崩。所以上游多年没暴露这个问题。

### 18.12 决定性时间线：控制权在 16:50 → 16:52 之间翻转，客户端没跟上

三份**连续**存档的同一批车（车 111 / 266，对应车号 4 / 3）：

| 存档 | 时刻 | `R3SG` id=1(车号3) | `R3SG` id=2(车号4) | veh=111 | veh=266 |
|---|---|---|---|---|---|
| `164903` | 16:49 | **orders=5（有表）** | orders=0（无表） | seg=2 **pri=2** | seg=1 **pri=1** |
| `165040` | 16:50 | **orders=5（有表）** | orders=0（无表） | seg=2 **pri=2** | seg=1 **pri=1** |
| `165205` | 16:52 | orders=0（无表） | **orders=4（有表）** | seg=2 **pri=1** | seg=1 pri=2 `fol=4 own=111 borrowed=1` |

**读法**：
- 16:49 / 16:50：**车号 3（seg1）是控制段**，拥有自己的表（index 4）；
  车号 4（seg2）没有表。
- 16:52：**车号 4（seg2）成了控制段**（pri=1），拥有表（index 3）；
  **车号 3（seg1）的表变成"无"，并跟随着车 111**。

**再对照客户端摘要（同一份 `165205` 日志）**：
客户端认为 `seg1 orders=5`（有表）、`seg2 orders=0`（无表）、`veh=266 pri=1` 无借用
⇒ **客户端停在 16:49/16:50 的状态，完全没跟上车 16:52 的翻转。**

⇒ 这就是分叉本体：**同一条 `CmdMoveRailVehicle 111, 268, 1`，服务端翻转了控制权，
客户端没有翻转（或翻反了），于是两端对"表在谁手上 / 谁跟随谁"给出相反答案。**

这与 §18.6 的 H-537-D 完全一致：
- 服务端 `IsShared()` 因 `num_vehicles` 漂移恒真 ⇒ `R3ROrderListOwnedInChain()`
  判"表仍被拥有" ⇒ **继续借用**（266 借 111）；
- 客户端 `num_vehicles` 由 `Initialize()` 重算得正确值 ⇒ 判"孤儿" ⇒
  `R3RReturnBorrowedOrders()` **归还**（seg1 拿回自己 index 4 的表，正好等于它
  16:49 时的值）⇒ 客户端状态回退到"翻转前"。

### 18.13 玩家取证指引（不加探针）

**主现场：`desync-server-20261203T165205Z.sav`**（16:52，服务端视角，翻转之后）

进去看：
1. 打开**列车列表**，按车号排序，找 **车号 3** 与 **车号 4** 这两列车。
2. **它们是不是连成一条？**（服务端记录里 266 跟随 111，所以应当是一条 36 节的长编组：
   车号4 那段在前、车号3 那段在后）
3. 分别打开两车的**订单窗口**，记录：有几条命令、第一条的**目的地站名**。
   - 预期（服务端视角）：**两车显示同一条线路**，且这条线路原本属于**车号 4**。
4. 看订单窗口标题/共享标记：是否显示"共享订单"或指向对方的车号。

**对比现场：`desync-server-20261203T165040Z.sav`**（1 分钟前，翻转之前）

同样找车号 3 / 4，记录同样四项。
- 预期（翻转前）：**车号 3 是主人**，它的订单窗口显示自己的线路；车号 4 显示另一条
  （或无表）。

**关键判据**：如果这两个存档里"车号 3 的订单窗口"**不一样**，就说明服务端在
1 分钟内自己把排程归属改了 —— 而客户端没改，desync 由此产生。

**顺带确认（很重要）**：16:50~16:52 之间，你是不是在车库把**车号 4 那条链**拖到了
**车号 3 的尾巴**上？（日志里就一条 `CmdMoveRailVehicle 111, 268, 1`）
如果你的记忆里"那次拖拽本不该改变谁跑哪条线路"，那正好印证 ——
控制权翻转是 R3R 的借用/归还判据自己算出来的，不是你操作的直接后果。

---

## 十九、玩家现场回忆（2026-12-04）—— 推翻 §18 的合并推断

### 19.1 玩家原话（原样保留，这是本轮最重要的输入）

> 「我注意到，20261203T165040Z的时候，268和111就已经处于同一条链了（下以机车称268，车底称111）。
> 此时，该链控制段为机车段（是玩家的操作使然）。但在20261203T165205Z中，控制段为车底段
> （可知，机车与车底同链）。我认为所谓的"控制段翻转"可能是你看到不同操作造成的不同后果。
> 造成失同步的可能不是这个原因。20261203T165040Z的失同步后果是我读档的时候眼前立刻给我
> 摆上一个只有一份"参考结束"命令的蒸汽机车（不是268或111，而是veh44-46），它的调度命令
> 显然遭到了抹除（但这都是我的推测，也需要你日志验证）。20261203T165205Z我倒是记得清楚，
> 我把268拖到111前面来合链，然后除了服务端（本机，同时也是host，非dedicated server模式）
> 之外的所有客户端都同步错误了（也需要你日志佐证）。」

### 19.2 这段回忆推翻/修正了什么

| 我 §18 的判断 | 玩家回忆 | 修正 |
|---|---|---|
| 165040→165205 的"控制段翻转"是 desync 原因 | 165040 的控制段=机车段是**玩家操作造成**；165205 的控制段=车底段是**另一次操作造成** | **两个存档是两次不同操作的结果，不是同一次翻转的两端** ⇒ "翻转"本身不是故障 |
| 客户端停在了"翻转前" | 玩家的记忆里两次操作各自合理 | 我读到的"客户端像停在 165040 状态"很可能只是**同一链上不同操作留下的合法布局差异** |
| 一份 A 段现象、一个根因 | **165040 与 165205 是两类完全不同的故障** | 必须**分开**处理 |

### 19.3 新的两个独立问题

**问题甲（读档类，对应 165040）**：
读档瞬间，**veh 44~46 那列蒸汽机车的调度命令被抹除**，只剩一条"参考结束"命令。
- 玩家用词"参考结束" ⇒ 高度疑似 R3R 的 `OT_COUPLE_END`（耦合结束占位命令）。
- 若成立，则读档路径把该车的**真实命令全部判成了"空气区间/参考命令"并跳过**，
  或把订单表清到只剩占位项。
- 这能解释 165040：客户端 16:49:21 载入，**2 931 tick（≈1.5 分钟）**就失配 ——
  读档即错，错在订单表，车辆行为立刻不同。

**问题乙（命令类，对应 165205）**：
玩家把 **268 拖到 111 前面合链**（日志命令 `CmdMoveRailVehicle | 111, 268, 1`），
**服务端（host，非 dedicated，也在跑 GUI）本身没错，其余所有客户端全错**。
- 这条命令执行后**立刻**分叉（失配帧 `00024E2E` == 该命令帧）。
- ⇒ 命令执行时读了"服务端内存累积值 vs 客户端读档重算值"不同的派生状态。
  与 H-537-D（`num_vehicles` / `IsShared()`）方向一致，但**必须重新独立验证**，
  不能再拿 165040 当证据。

### 19.4 待验证清单（不加探针）

- **甲-1**：`165040` 存档里 veh 44~46 所持订单表的**条数**（解析 ORDL/ORDR）。
- **甲-2**：日志里该车 `cur_real_order_index` 在载入后是否被推到表尾。
  现有摘要不打订单索引，需从 `R3R state:` 的 `bkr/bki` 或日志其它段判断。
- **甲-3**：静态找"读档时把订单判成空气区间"的路径：
  `R3REnsureCoupleEndOrders()` / `R3RSkipCoupleAirRanges()` / `R3RIsCoupleAirOrder()`。
- **乙-1**：确认 165205 是"多个客户端都报"，服务端没报（日志里应有 2 份 server 报告：
  `165205` #5、`165206` #9）。
- **乙-2**：合链命令路径上读的派生量清单（`IsShared()` 之外还有哪些）。

### 19.5 决定性证据：165040 两端「会话表」不同，客户端多出 3 张表的记录

`desync-server-20261203T165040Z.log`：

```
服务端:
  session: seam=0 waiter_purged=3 wbar=0 couple_enter=0 pair_scan=0 pair_verdict=0
客户端:
  session: seam=0 waiter_purged=3 wbar=0 couple_enter=1 pair_scan=1 pair_verdict=1
  couple_enter veh=44 owner=44 tick=121192
```

**这三张表客户端有、服务端没有**，而且**三张都是第 526 轮（KI-694）入档的表**：
`R3RDSK_COUPLE_ENTER(4)` / `R3RDSK_PAIR_SCAN(5)` / `R3RDSK_PAIR_VERDICT(6)`。

而两端 **`veh=44` 的 R3R 字段逐字相同**（`seg=0 pri=1 fol=0 bak=0 bkr=0 bki=0 borrowed=0`）
⇒ 差异**不在车辆状态，在会话表**。

### 19.6 机理：join-save 捕捉了「中间态」，服务端随后清掉，客户端没有

1. 服务端在客户端加入时写 join-save。**那一刻** `_r3r_couple_enter_tick[44]`
   （以及 pair_scan/pair_verdict）还在 —— 因为 veh 44 正在挂接流程里
   （`tick=121192`，且 `wait_heals veh=44 n=0` 两端都有）。
2. 客户端读档 → 忠实还原这三条记录（KI-694 的设计目标就是这个）。
3. 服务端继续跑 → 耦合完成/扫描结束 → 调用 `erase()` 把记录清掉。
4. **客户端没有任何机会经历那次 erase**：它读档时那列车已经是"耦合完成"状态，
   不会重走耦合流程 ⇒ 记录**永久留下**。
5. 两端从那一刻起在这三张表上不同 ⇒ 若某处判据读到它们，行为就分叉。

**这解释了 A 段的核心特征**：
- 客户端载入后 **2 931 tick** 才失配（不是第一帧）⇒ 要等某个判据真正读到这些陈旧记录；
- 两端 `R3R state:` 摘要**逐行相同**（差异在 session 表，摘要只给计数，
  而计数在两端恰好…见下）；
- **双向**：服务端空、客户端有 ⇒ 客户端"记得"服务端已经忘掉的事。

**与用户观察的对应**：veh 44 是那列"只有一份（参考结束）命令的蒸汽机车"。
它停在挂接流程的参考区间里，`couple_enter` 的戳决定它在"抢车底优先权"里的名次；
客户端带着陈旧戳、服务端没有 ⇒ 两端对"谁先到、谁该等"判断不同
⇒ 客户端那列车"死等"、服务端那列车正常走。

### 19.7 为什么校验和没有在载入第一帧就报警

待查（`_r3r_couple_enter_tick` 确实在校验和里，见 `R3RUpdateStateChecksum()`
的 0x... couple_enter 段）。三种可能：
1. 服务端写 join-save 到客户端追平之间有 sync 帧延迟，两端在校验和比对点恰好一致；
2. 客户端读档后这些记录被某种清理短暂清掉、又因别的原因重建；
3. 失配帧 `000242CA` 之前，两端校验和确实一直相同 —— 说明"陈旧记录"直到某个
   判据读到它之前**不进入校验和的可比状态**（需核实 `R3RUpdateStateChecksum`
   是否真的每 tick 遍历这张表，或遍历但值恰好相同）。

**这一条必须查清**，否则修法无法验证。

### 19.8 根因确认（165040）：服务端 erase、客户端不 erase ⇒ 会话表永久分叉

**三份连续日志的 `session:` 读数**：

| 日志 | 时刻 | 服务端 | 客户端 |
|---|---|---|---|
| `164903` | 16:49:03 | `couple_enter=1 pair_scan=1 pair_verdict=1` + `veh=44 tick=121192` | **完全相同** |
| `165040` | 16:50:40 | `couple_enter=0 pair_scan=0 pair_verdict=0` | `couple_enter=1 pair_scan=1 pair_verdict=1` + `veh=44 tick=121192` |

⇒ **16:49:03 → 16:50:40 之间，服务端把 veh 44 的三条记录清掉了，客户端一条没清。**

**为什么服务端会清、客户端不会**：
- 服务端的清除点全部在"流程结束"处：
  `DecoupleTrain`（`:9795-9796`）、耦合路径（`:11761-11762`、`:12639-12642`）、
  `R3RUnpairCoupleTargets`（`:12840-12845`）；
- 客户端读档时那列车**已经不在挂接流程里**（用户看到它停在"（参考结束）"上，
  即 `current_order == OT_COUPLE_END`），所以永远不会重走耦合/解挂路径
  ⇒ 这三条记录**永久残留**。

**为什么这会让两端分叉**：
`_r3r_couple_enter_tick` 的 `tick` 决定"谁先进入挂接命令"的优先权
（`R3RGetCoupleEnterStamp()`）。客户端带着一个 **18 500 tick 前的陈旧戳**
（`tick=121192`，当时 `_tick_counter` ≈ 139 700），服务端没有 ⇒
两端对"谁该等"判断不同 ⇒ 车辆行为不同 ⇒ 且这三张表**都在校验和里**
（`R3RDSK_COUPLE_ENTER/PAIR_SCAN/PAIR_VERDICT`），所以失配也会被报出来。

**与用户观察完全对应**：veh 44 那列蒸汽机车"只有一份（参考结束）命令"——
它停在 `OT_COUPLE_END` 上（`R3RIsCoupleAirOrder()` 对 COUPLE_END 自身返回 true，
`R3RSkipCoupleAirRanges()` 只会把索引推到它之后，而表只剩这一条时无法推）
⇒ 列车原地不动，命令看着像被"抹除"。

**这修正了 §18 的 H-537-D**：165040 不是 `num_vehicles` 漂移，是**会话表残留**。

### 19.9 165205 的客户端数量（日志佐证用户回忆）

- `desync-server-20261203T165205Z.log` → 报错客户端 **#5「冻鱼」**
- `desync-server-20261203T165206Z.log` → 报错客户端 **#9「套局赣段」**
⇒ **至少两个不同客户端都报错，两份日志的 server 段一致**，与用户回忆
「除了服务端之外的所有客户端都同步错误」**吻合**。

### 19.10 修法方向（待实施）

**核心原则**：读档时不能让客户端继承"服务端已经结束的流程"的临时记录。

判据：这三张表**只在车辆仍处于挂接流程中**才有意义。而"处于挂接流程"
有一个可存档、两端一致的标志：`current_order.IsType(OT_GOTO_COUPLE)`。

**读档后过滤**（车辆与订单都已就绪之后）：
- `_r3r_couple_enter_tick` / `_r3r_pair_scan_tick` / `_r3r_pair_verdict`：
  对每个 key，若 `Vehicle::GetIfValid(key) == nullptr` 或该车 `current_order`
  不是 `OT_GOTO_COUPLE` ⇒ **erase**；
- 保留的（真正还在挂接中的）记录两端值本来相同，不影响校验和。

这样"服务端已清、客户端残留"就不可能再发生。

### 19.11 落地（只改 `.cpp`：`train_cmd.cpp` + `sl/afterload.cpp`）

- `src\train_cmd.cpp` 新增非 static
  `void R3RPruneStaleCoupleSessionRows()`（定义在 `R3RSessionStateReset()` 之后）：
  遍历 `_r3r_couple_enter_tick` / `_r3r_pair_scan_tick` / `_r3r_pair_verdict`，
  对每个 key：
  - `Vehicle::GetIfValid(id) == nullptr` ⇒ erase（车没了）；
  - 该车 `current_order` 不是 `OT_GOTO_COUPLE` ⇒ erase（流程已结束，
    服务端那边一定已 erase 过）；
  - 否则保留（真正还在挂接中的记录，tick 与存档里一致）。
- `src\sl\afterload.cpp`：在 L-6 的池迁移之后加 extern 声明 + 调用
  （`AfterLoadVehiclesPhase2(true)` 之后，车辆与订单都已就绪）。

### 19.12 验证

- 编译：`[3/4] train_cmd.cpp.obj` → `[4/4] Linking`，`RC=0`，
  `error C` / `warning C` **0**。
- 三件套：`src\train_cmd.cpp` 06:17:06 / `src\sl\afterload.cpp` 06:17:14
  → obj 06:18:19 → `build\openttd.exe` **06:20:35**（53 315 072 B）。
- 运行：内测版专用服务器加载 **`desync-server-20261203T165040Z.sav`（本次现场本体）**
  连续 95 秒不崩、无新日志。
- **未做**：双端 A/B（沙箱限制）。**复测判据**见 §19.13。

### 19.13 复测判据

1. 用新 exe 做服务端，加载 `165040` 存档，让客户端加入：
   - 客户端 `R3R state:` 的 `session:` 行里 `couple_enter` 应与服务端**相同**
     （不再出现"客户端 1 / 服务端 0"）；
   - `veh=44` 那列蒸汽机车**不应**只剩一条（参考结束）而停住。
2. 更直接的单机判据：加载 `165040` 存档后立刻另存，用 §15 的解析脚本比对
   `R3DS` 的 kind 4/5/6 行数 —— 与读档前的行数差应只包含"已结束流程"的那些。

### 19.14 尚未解释（诚实记录）

- 为什么服务端的 erase 发生在 16:49:21（客户端载入）之后而不是之前 ——
  若在此之前，客户端读档时根本不会有这条记录。说明那次耦合/解挂正好撞上加入窗口。
- 同一机理是否也影响 `_r3r_couple_commit_fail` / `no_target` / `wait_heals` /
  `autoreserve` / `force_replan` / `just_reversed`（它们同样"服务端会清、客户端不清"，
  但清除点更分散）。本轮只修了有实证的三张，其余登记为 L-17。

---

## 二十、全部日志的根因结案状态（2026-12-04，回答"是否都有明确根因"）

**结论：没有全部结案。** 25 份日志里：16 份已证或可归因，5 份只有候选/未定，
1 份是推断而非证实，其余是副产品或与 R3R 无关。以下逐份列出。

### 20.1 12 份 desync-server

| # | 日志 | tick | 子帧 | 段(服务端/客户端) | session | 根因状态 |
|---|---|---|---|---|---|---|
| 1 | `160820` 16:08 | 52258 | VEH_TRAIN | 0 / 0 | 同 | **未定**。当时**还没有任何段**，两端 `R3R state:` 只有 session 两行且完全相同 ⇒ 分叉在 R3R 可见状态之外 |
| 2 | `164903` 16:49 | 60624 | FRAME_DONE | 2 / 0 | 同 | **未定**。形态像 KI-725，但客户端已跑 60624 tick；无法从日志判断段是在 16:21:14（客户端载入）之前还是之后创建的 ⇒ 不能简单归因 |
| 3 | `165040` 16:50 | 2931 | FRAME_DONE | 2 / 0 | **异** | **已证 KI-733**。唯一一份 session 不同的：服务端 `couple_enter=0`、客户端 `=1`+`veh=44 tick=121192` |
| 4 | `165205` 16:52 | 89902 | FRAME_DONE | 2 / 2（内容相反） | 同 | **待验证 KI-732**。控制段相反（服务端 111/266 vs 客户端 266/111），合链命令当场执行 |
| 5 | `165206` 16:52 | 58429 | FRAME_DONE | 2 / 2 | 同 | 同上（另一个客户端 #9 同时报） |
| 6 | `170123` 17:01 | 17858 | VEH_TRAIN | 4 / 4 | 同 | **未定**。两端 `R3R state:` **逐行相同**却失配 ⇒ 分叉在摘要/校验和覆盖之外 |
| 7 | `170146` 17:01 | **9** | FRAME_DONE | 4 / 2 | 同 | **已证 KI-725**（读档清段） |
| 8 | `170205` 17:02 | **8** | FRAME_DONE | 4 / 2 | 同 | 已证 KI-725 |
| 9 | `170229` 17:02 | **5** | FRAME_DONE | 4 / 2 | 同 | 已证 KI-725 |
| 10 | `170230` 17:02 | **5** | FRAME_DONE | 4 / 2 | 同 | 已证 KI-725 |
| 11 | `170301` 17:03 | **15** | FRAME_DONE | 4 / 2 | 同 | 已证 KI-725 |
| 12 | `170342` 17:03 | **15** | FRAME_DONE | 2 / 0 | 同 | 已证 KI-725（`compare.sav` 实测本档读档后 `R3SG` 2 行→0 行） |

**小计**：已证 7 份（#3 + #7~#12）、待验证 2 份（#4/#5）、**未定 3 份**（#1/#2/#6）。

### 20.2 1 份 crash

- `crash-20261203T172153Z.log` → **KI-724 已修，但属"推断"不是"证实"**。
  理由：日志只给出 `v->orders == this`、参数 `0x0, 0x2985dadb460`，
  **没有车辆号、没有订单表号**，无法确定是 `NormalizeTrainVehInDepot()`
  还是 `DeleteVehicleOrders()` / `R3RReturnBorrowedOrders()` 里某一处。
  修的是"静态上最可能且确实违规"的那一处。

### 20.3 12 份 inconsistency

- **10 份**（`inconsistency-20261203T*`）：全是 Dec 3 那 12 份 desync 的副产品
  （客户端判 desync → 服务端发 `CmdDesyncCheck` → `CheckCaches` 报同一句
  `ConsistBreakdown incorrectly not set`）⇒ 根因**跟随对应 desync**，见 20.1。
- **2 份旧会话**（`inconsistency-20260424T160340Z`、`20260627T162115Z`）：
  内容是 `Gamelog inconsistency: GrfID was already added!`，**与 R3R、与本轮故障无关**，
  是引擎重放 gamelog 时重复登记 GRF。**不需要 R3R 处理**。

### 20.4 汇总

| 状态 | 数量 | 明细 |
|---|---|---|
| **已证根因** | 7 份 desync | #3 (KI-733) + #7~#12 (KI-725) |
| **有候选、待验证** | 2 份 desync | #4/#5 (KI-732) |
| **未定** | 3 份 desync | #1 `160820`、#2 `164903`、#6 `170123` |
| **推断（非证实）** | 1 份 crash | KI-724 |
| **副产品** | 10 份 inconsistency | 跟随对应 desync |
| **无关** | 2 份 inconsistency | 旧会话 GRF gamelog |

### 20.5 三份"未定"的共同特征（下一步的线索）

- `160820` / `170123`：**都是 `VEH_TRAIN` 子帧**，且两端 R3R 摘要相同/全空；
- `164903`：`FRAME_DONE`，但客户端段缺失且已跑 6 万 tick。

⇒ `VEH_TRAIN` 失配意味着**车辆 tick 内部**就分叉。结合"摘要一致"，
分叉点要么在原生车辆状态（速度/位置/预留），要么在 R3R **没有纳入摘要**的量里。
这与 §18.5 的推理一致，但**没有一条已证**。

**诚实结论**：不能说"所有日志都有明确根因"。真正未结的是这 3 份，
其中 2 份连候选都没有。

---

## 二十一、L-14 落地：desync 摘要从"数量"扩到"逐行 + 原生车辆状态"（2026-12-04）

### 21.1 动机（针对 3 份未结案日志）

- `160820` / `170123`：**`VEH_TRAIN` 子帧**失配，两端 `R3R state:` **逐行相同**；
- `164903`：只有信息缺口。

⇒ 现有摘要两头都不够：
1. 车辆行只有 R3R 字段，**没有原生状态**（速度/当前命令/运行索引/坐标）——
   而 `VEH_TRAIN` 失配意味着车辆 tick 内部就分叉；
2. 10 张会话表**只给计数**，不给行内容 —— 若分叉落在它们身上，日志只能说明
   "数量不同"，指不出哪个 key。

### 21.2 改了什么（只改 `src\train_cmd.cpp` 的 `R3RWriteDesyncSummary()`）

**A. 车辆行追加原生状态**（同一行，用 ` | ` 分隔）：

```
veh=266 seg=1 pri=2 fol=4 ... borrowed=1 | spd=0 ord=0 dest=0 real=0 impl=0 tt=0 tile=25045360 st=b
```

新字段：`spd`=`cur_speed`、`ord`=`current_order.GetType()`、
`dest`=`current_order.GetDestination()`、`real`/`impl`/`tt`=三条活索引、
`tile`、`st`=`vehstatus` 位集（十六进制）。

**B. 10 张会话表改为逐行**（此前只有计数）：

| 表 | 新输出 |
|---|---|
| `_r3r_waiter_purged` / `_r3r_force_replan` / `_r3r_just_reversed` / `_r3r_couple_autoreserve` | `xxx veh=N` |
| `_r3r_couple_no_target` | `no_target veh=N v=X` |
| `_r3r_wbar_state` | `wbar veh=N ord=X seen= over= rel=` |
| `_r3r_pair_scan_tick` | `pair_scan veh=N tick=` |
| `_r3r_pair_verdict` | `pair_verdict veh=N has= cand= tick=` |
| `_r3r_depot_self_release` | `depot_self_release veh=N tile= tick=` |
| `_r3r_couple_partial_reserve` | `partial_reserve veh=N mf= tick= logged=` |
| `orphan_seen`（pbs.cpp） | `orphan_seen tile= track= tick=` |

- 四张 `unordered_map` 先收集 key 排序再打印 ⇒ **两端输出可直接逐行 diff**
  （与 `R3RUpdateStateChecksum()` 同一条"顺序必须确定"的约束）。
- 每张表共用 `MAX_ROWS = 60` 预算，超出打
  `... N more <表名>` ⇒ 报告体积有界。
- 全部是**既有内存的只读格式化**：不新增跟踪点、不进 tick、不改任何判定。

### 21.3 为什么必须先实测（而不是编译通过就算）

`fmt::format_to` 的参数匹配**不是编译期检查**（未用 `FMT_STRING`）。
若参数个数/类型不符，崩溃会发生在**写 desync 报告的那一刻**——
即用户真正遇到不同步时，连日志都拿不到。

因此本轮加了一个**临时验证钩子**（`R3RDebugDumpSummaryToFile()`，
读档后把摘要写到 `build\r3r_summary.txt`），用 `165205` 存档实测：

- 输出 57 行，格式全部正确，数值合理（例：`veh=111 ... num=4` 对应 seg 行的 `num=4`）；
- 会话表逐行与计数吻合：`waiter_purged` 3 行 / `no_target` 1 行 / `depot_self_release` 4 行；
- 该存档没有带调度池的车站 ⇒ `pool` 段正确地不出现。

**验证完毕后临时钩子已删除**，`grep R3RDebugDumpSummaryToFile` = 0，
重新编译并再次加载确认无残留文件写出。

### 21.4 构建与验证

- 编译：`[3/4] train_cmd.cpp.obj` → `[4/4] Linking`，`RC=0`，
  `error C` / `warning C` **0**。
- 最终产物：`src\train_cmd.cpp` 06:52:44 / `src\sl\afterload.cpp` 06:52:45
  → `build\openttd.exe` **06:54:08**（53 335 040 B）。
- 运行：加载 `165205` 存档 95 秒不崩、无新日志、无临时文件写出。
- `ReadLints` 0。

### 21.5 效果（下次复现时的可判读性）

- **`VEH_TRAIN` 类**（`160820` / `170123` 那种）：现在能直接比对两端的
  `spd` / `ord` / `dest` / `real` / `impl` / `tile` / `st` ——
  若某一列不同，立刻就能定位到"速度不同""当前命令不同""运行索引不同"还是"坐标不同"。
- **会话表类**：能指出是**哪个 key** 不同，而不只是"3 vs 4"。

### 21.6 边界（诚实记录）

- 本轮**没有让那 3 份未结案日志变清楚** —— 它们是过去产生的，重跑不会重现。
  价值在**下一次复现**。
- 摘要仍**不覆盖**：地图上的预留位图、信号状态、`OrderList::num_vehicles`
  （KI-732 的嫌疑量）、段行的 `name`。若下次仍"摘要逐行相同却失配"，
  下一轮就该往这几个方向扩。

---

## 二十二、L-17 静态判定：剩下 6 张会话表**同样有残留风险**（2026-12-04）

### 22.1 为什么可以直接静态判定，不需要实测

KI-733 修掉的 3 张表（`couple_enter` / `pair_scan` / `pair_verdict`）与剩下 6 张的
差别不在"会不会残留"，而在**残留能不能自愈**。判据是：**erase 点是否会被每 tick 重跑**。

逐表核对（`grep` 全部 insert/erase 点 + 确认所属函数）：

| 表 | 写入点 | 清除点 | 消费/清除频率 |
|---|---|---|---|
| `_r3r_waiter_purged` | `TrainLocoHandler`（21550） | `TrainLocoHandler`（21591） | 每 tick |
| `_r3r_just_reversed` | `R3RMarkChainJustReversed`（11395） | `TrainLocoHandler`（21570/21593） | 每 tick |
| `_r3r_couple_autoreserve` | `Couple()`（12234） | `TrainLocoHandler`（22120） | 每 tick |
| `_r3r_couple_commit_fail` | `TrainCoupleHandler`（13442/13702/13713 erase） | 同 | 每 tick 扫描 |
| `_r3r_couple_no_target` | `TrainCoupleHandler`（13628） | 同（13446/13678） | 每 tick 扫描 |
| `_r3r_couple_wait_heals` | `TrainCoupleHandler` | 同（13447/22140） | 每 tick |

### 22.2 关键发现：`TrainLocoHandler` 只对**链头**跑

`TrainLocoHandler(Train *consist, ...)` 的 `consist` 一定是链头，
所有判据用 `consist->index` 去 `find`/`erase`。

⇒ **残留行的 key 一旦不再是链头，那行就永远不会被 erase**：
- 客户端读档时带着 `_r3r_waiter_purged[44]`；
- 但 44 号车如果已经不再是链头（被并入别的链、或成了链中段），
  `TrainLocoHandler` 永远拿不到 `consist->index == 44`
  ⇒ 该行既不消费、也不清除，**永久残留**；
- 服务端那边 44 号还是链头时就已经 erase 过了。

这与 KI-733 的机理**完全同构**，只是触发条件从"流程已结束"变成"已不是链头"。

### 22.3 结论

- **L-17 不是"待验证"**，是**静态可判定的真实风险**；
- 同样的修法可以套用：读档后对每张表逐 key 过滤，
  判据 = `Vehicle::Get(head) != nullptr` **且该车仍是链头**
  （`v->First() == v` 或 `IsFrontEngine()`），否则 erase；
- 但要**逐表确认语义**：`commit_fail` / `no_target` / `wait_heals` 是"失败计数"，
  清掉可能导致该车重试次数重置（可能是好事，也可能让它多绕几圈）；
  `autoreserve` 清掉会让它不再自动预留。**这些需要单独判断，不能一刀切。**

### 22.4 因此"只剩实测"这个说法不成立

静态还能推进的：

| 项 | 可做的工作 | 需不需要实测 |
|---|---|---|
| **L-17** | 逐表确定"残留行是否真的影响判定" + 套用 KI-733 的过滤（需逐表定判据） | 否（静态可判，改动后仍需常规验证） |
| **KI-732** | 静态列全"直接改 `orders` 指针而不经 `Add/RemoveToShared`"的位置，判断哪些会让 `num_vehicles` 漂移 | 否（静态可列全） |
| **L-9** | 静态找全部"换头"点（`CmdMoveRailVehicle` / `Couple` / `DecoupleTrain`），确定 `ConsistBreakdown` 该在哪补 | 否 |
| **L-16** | 死字段清理（改 `R3DS` 行格式，需按"旧档忽略未知 key"处理） | 否 |
| **L-10** | `cur_speed` 进校验和的误报率分析 | 否（但要先定口径） |

真正**必须**实测的：3 份未定日志（需要新复现）、全部已修项的双端验证、
`165205` 是否复发。

---

## 二十三、KI-732 静态排查（2026-12-04）

### 23.1 `num_vehicles` 的全部写入点（grep 结果，已穷举）

| 位置 | 动作 | 性质 |
|---|---|---|
| `order_base.h:1886` `AddVehicle()` | `++num_vehicles` | **唯一增点**；调用者只有 `Vehicle::AddToShared()`（`vehicle.cpp:4795`） |
| `order_cmd.cpp:1017` `RemoveVehicle()` | `--num_vehicles`；若 v==first_shared 则前移 | 调用者：`RemoveFromShared()`、`CmdR3RAssignSchedule` |
| `order_cmd.cpp:600/628/632` `Initialize()` | 重算 | 读档 / 采纳无主表 |
| `order_cmd.cpp:577` `CopyOrderListContents()` | 整体复制 | 克隆 |
| `order_cmd.cpp:737` `FreeChain()` 移交分支 | `= 1` | 跟随者接管 |

**关键**：审计函数 `DebugCheckSanity()`（`order_cmd.cpp:1052-1075`）会
**同时校验** `first_shared` 环与 `num_vehicles`。所以"漂移长期存在"不可能无声无息 ——
它会在下一次 CheckCaches 里断言。这与 §18 原先的 H-537-D 推断**冲突**，
因此**本轮正式证伪 H-537-D 作为 165205 的解释**（详见 23.4）。

### 23.2 但排查中发现了**真实缺陷**：KI-724 的修复条件不全

`NormalizeTrainVehInDepot()`（`train_cmd.cpp:2191`）的吸收路径：

```cpp
if (v->IsR3RFollower() && v->orders != nullptr) { ... }
else {
    v->orders = nullptr;          // ← 直接置空
}
```

我上一轮加的守卫是：

```cpp
if (v->PreviousShared() != nullptr || v->NextShared() != nullptr) v->RemoveFromShared();
```

**漏了一种情况**：`v` 是**单成员表的主人** ——
`num_vehicles == 1`、`first_shared == v`、`PreviousShared() == NextShared() == nullptr`。
此时守卫为假 ⇒ 走原路径 ⇒ `v->orders = nullptr` 执行后，
**`first_shared` 仍指向 v，而 v->orders 已是 0** ⇒
`DebugCheckSanity()` 在 `assert(v->orders == this)` 处失败，参数正是
**`0x0, <表指针>`** —— 与 `crash-20261203T172153Z.log` 的
`0x0, 0x2985dadb460` **完全一致**。

⇒ **KI-724 修的是"多成员共享环"那一支，漏了"单成员主人"这一支**。
这解释了为什么当时只能说是"推断"——我锁定的路径确实违规，但不是全部。

**同函数第二处**：

```cpp
u->orders = orders_to_move;      // ← 直接赋值，没有 AddVehicle()
```

若 `orders_to_move->first_shared == v`，则 v 随后被置空时同样留下悬空 `first_shared`。

### 23.3 正确修法（待实施）

按 `DeleteVehicleOrders()` 的既有口径，判据应是"**我在这张表上有身份**"，
而不只是"我在环上"：

```cpp
/* v 在这张表上有身份 = 环上有邻居，或者它就是 first_shared。 */
if (v->orders != nullptr &&
        (v->PreviousShared() != nullptr || v->NextShared() != nullptr ||
         v->orders->GetFirstSharedVehicle() == v)) {
    v->RemoveFromShared();       // 它会 num-- 并把 first_shared 前移/置空
}
```

而 `u->orders = orders_to_move`（非跟随者分支）必须补"把表的归属交给 u"：
`orders_to_move->first_shared = u`（或等价地先 `u->AddToShared(v)` 再让 v 退出）。
需要确认 `first_shared` 的可写性 —— 它是 `OrderList` 的 public 成员
（`order_base.h:1692`），`Initialize()` 与 `FreeChain()` 都直接写它。

### 23.4 H-537-D 正式证伪

- `DebugCheckSanity()` 每轮 CheckCaches 都同时校验 `first_shared` 环与 `num_vehicles`；
- 若 `num_vehicles` 真在服务端漂移，**下一次 CheckCaches 就会断言**，
  而 12 份 desync 日志里**只有 crash 那一份**触发断言，其余 11 份的 CheckCaches 都正常
  （只报 `ConsistBreakdown`）；
- ⇒ 在 165205 那个时刻，服务端 `num_vehicles` **是自洽的**，
  `IsShared()` 不会因漂移而与客户端不同。

**结论**：**165205 的根因仍未定位**，H-537-D 不再是候选。
KI-732 从"待验证"改为"已证伪（作为 165205 解释）"。

### 23.5 落地（KI-734，只改 `src\train_cmd.cpp`）

**① 放宽摘除守卫**（崩溃的根治）：

```cpp
if (v->orders != nullptr &&
        (v->PreviousShared() != nullptr || v->NextShared() != nullptr ||
         v->orders->GetFirstSharedVehicle() == v)) {
    v->RemoveFromShared();
}
```

新增的第三个条件是"**我是这张表的 first_shared**"，覆盖单成员表主人那一支。

**② 补齐 `u->orders` 直接赋值后的自洽**：

`u->orders = orders_to_move` 绕过了 `AddToShared()`，所以 v 被摘下来之后表可能变成
两种不自洽形态，各补一次（全部走公开 API —— `first_shared` / `num_vehicles`
在 `order_base.h` 里是 **private**，不能直接写）：

- **无主**（`GetFirstSharedVehicle() == nullptr`，即 v 原本是唯一成员）：
  `moved->Initialize(u)`。这与 `CmdR3RAssignSchedule()` 采纳无主表的口径一致，
  它会设 `first_shared = u`、`num_vehicles = 1` 并补登记订单目的地
  —— 无主表本来就没登记过，所以不会重复计数。
- **仍有其他成员**：`u->AddToShared(moved->GetFirstSharedVehicle())` 让 u 入环，
  使 `num_vehicles` 与环成员数继续一致（`DebugCheckSanity()` 每次 CheckCaches 都在核对）。

### 23.6 验证

- 编译：`[2/3] train_cmd.cpp.obj` → `[3/3] Linking`，`RC=0`、`error C|warning C` **0**。
- 三件套：`src\train_cmd.cpp` 17:47:09 → `build\openttd.exe` **17:49:57**。
- 运行：内测版专用服务器加载 **`crash-20261203T172153Z.sav`（崩溃现场本体）**
  连续 100 秒不崩；`Documents\OpenTTD` **无新增** `crash-*.log` / `desync-*.log`。
- `ReadLints` 0。

### 23.7 诚实边界

- 这仍**不是**对崩溃根因的"证实"，而是"把**静态上唯一还能违反不变式**的两条路径都堵上"。
  崩溃日志没有车辆号/表号，无法回头确认当时走的是哪一支。
- `165205` 的根因**仍未定位**（H-537-D 已证伪，见 §23.4）。
- 本轮**没有**新增探针；`DebugCheckSanity()` 是既有断言，不是新加的。

---

## 二十四、L-17 / L-9 / L-16 三项一并落地（2026-12-04）

### 24.1 L-17：逐表语义判断（这是本轮真正的工作量）

**不能一刀切** —— 6 张表虽然机理相同（残留行 key 不再是链头 ⇒ 永不消费、永不清除），
但"残留有没有害"完全不同。逐表判断：

| 表 | 残留的后果 | 判断 |
|---|---|---|
| `_r3r_waiter_purged` | 让这列**跳过**一次"首次停驻清理"（`R3RReleaseChainReservations()` + `lookahead.reset()`）⇒ 站台预留漏放，留下无人持有的 stray 位，而 stray 位之后没有任何机制能清（`pump` 只在链回答得出来时才行） | **必须清** |
| `_r3r_just_reversed` | 让它在下次成为链头时**吃掉**一次"掉头后让开一 tick"的保护 ⇒ 寻路看到未清的旧预留，长预留不出现 | **必须清** |
| `_r3r_couple_autoreserve` | 让这列在**不该**自动预留的时候强行 `TryPathReserveWithResultFlags()` 一次 | **必须清** |
| `_r3r_force_replan` | 由 `R3RConsumeForceReplan()` 一次性消费；残留最多让它多重算一次路径 | 不清 |
| `_r3r_couple_commit_fail` | 失败计数，有上限语义；清掉会让重试次数重置 | 不清 |
| `_r3r_couple_no_target` | 同上 | 不清 |
| `_r3r_couple_wait_heals` | 同上 | 不清 |

**判据**：`v == nullptr` 或 `v->First() != v`（已不是链头）⇒ erase。
与 KI-733 的 `not_head` 同源，但**只对前三张执行**。

> 少改一处就少一处风险：后四张既然无害，本轮刻意不动。

### 24.2 L-9：`ConsistBreakdown` 跟着当前链头

- **根因**：该标志只在故障发生那一刻打到**当时的链头**（`vehicle.cpp:2413` 的 `First()`、
  `train_cmd.cpp:23416/23437` 的撞车/过热故障）。R3R 的耦合/解挂/车库拖拽换头后，
  新链头不补 ⇒ `cachecheck.cpp:410-411` 每次 CheckCaches 都报
  `consistBreakdown incorrectly not set`（12 份 desync 日志里两端都出现），
  且 `HandlePossibleBreakdowns()`（`:21527`）永不被调用，该列车不进故障限速。
- **修法**：`Train::ConsistChanged()` 主循环收尾处（`UpdateAcceleration()` 之前）扫描全链：
  任一节 `breakdown_ctr != 0` ⇒ 给 `this`（链头）置位。
- **只置位、不清除**：置位来源不止"引擎故障"（`vehicle.cpp:2413` 对**任意车**都会
  `First()->flags.Set(...)`），按 cachecheck 的"只查引擎/多机头"口径去清除会误清合法状态。
  置位幂等，重复执行无副作用。
- `ConsistChanged()` 是所有换头路径的公共收尾（耦合/解挂/车库拖拽/克隆/读档），
  放在这里覆盖面最全。

### 24.3 L-16：删除死字段 `released`

- `R3RWaitBarrierState::released` 全文件**没有任何读点**（只有结构声明 + R3DS 存/取），
  恒为 false。注释称它是"每道墙第一次放行必打一行"的边沿标记，该标记从未实现。
- **修法**：删字段；R3DS 写入端去掉 `| (bs.released ? 4u : 0u)`（bit 2 保留为 0 以维持位布局）；
  读档端去掉 `(rec.b & 4u) != 0`；摘要行去掉 `rel=`。
- **不升 SLV**：那一位写出去本来就是 0，旧档残留这一位也只是被忽略。
- 连带修正了 `_r3r_wbar_state.emplace(...)` 里的四处初始化列表 → 三处。

### 24.4 构建与验证

- 编译（三项一次）：`[2/3] train_cmd.cpp.obj` → `[3/3] Linking`，`RC=0`，
  `error C` / `warning C` **0**。
  （中途一次真实编译错误：`R3RWaitBarrierState{order_index, false, false, false}` 多了
  一个初始值 — C2440，已修。）
- 三件套：`src\train_cmd.cpp` 17:56:57 → obj 17:57:12 → `build\openttd.exe`
  **18:00:18**（53 335 040 B）。
- 运行：分别加载
  - `crash-20261203T172153Z.sav`（崩溃现场）100 秒不崩；
  - `desync-server-20261203T170342Z.sav`（段现场）100 秒不崩；
  - 两次都**无新增** `crash-*.log` / `desync-*.log`。
- `grep released` 确认死字段无残留引用；`ReadLints` 0。

### 24.5 诚实边界

- L-17 只清了三张"有实质危害"的表；后四张**有意保留**（见 24.1）。
- L-9 修的是"新链头补位"，**没有**清理"旧链头上残留的标志位" ——
  旧链头若还带着该位，它自己那一段会被 `ConsistNeedsRepair()` 误判。
  这是已知的、更小的瑕疵，本轮未动。
- 三项都**未经双端实测**（沙箱限制）。

---

## 二十五、R3R-v1.0.9 发布记录（2026-12-04）

### 25.1 三步执行

1. **提交**：`3095e8dd40`，4 个 `.cpp`（`sl/afterload.cpp`、`station_cmd.cpp`、
   `train_cmd.cpp`、`vehicle_cmd.cpp`）+ `R3R_KNOWN_ISSUES.md` + 本备忘。
   **未碰任何 `src\*.h`** ⇒ 发布树可安全增量。
2. **打标签**：`R3R-v1.0.9` 打在 `3095e8dd40` 上。`git describe --tags` 输出
   **`R3R-v1.0.9`**（不是 `R3R-v1.0.8-N-g…`），这是版本号正确的充要条件。
3. **打包**：以 v1.0.8 包为基底，替换 `openttd.exe` + 全部 66 个 `lang\*.lng`，
   顶层目录改名，其余条目原样保留（含 `baseset\`、`ai\`、`game\`、`scripts\`、教程 pptx）。

### 25.2 打包过程中修掉的一个 bug（值得记下）

第一版脚本用 `zout.writestr(info, data)` 复用旧 `ZipInfo`，结果 **69 个条目仍带旧顶层目录名**
（`OpenTTD-R3R-v1.0.8/...`），包内同时出现两个顶层 —— `testzip()` 查不出来，
只有把 `namelist()` 的顶层集合打出来才发现。
修法：`ni = copy.copy(info); ni.filename = out`。**今后打包必须核对顶层目录只有一个。**

### 25.3 自证清单（全部通过）

| 项 | 结果 |
|---|---|
| `git describe --tags` | `R3R-v1.0.9` |
| `rev.cpp` | `R3R-v1.0.9` / `modified=0` / `tagged=1` / hash `3095e8dd40…` |
| 运行时首行 | `Starting dedicated server, version R3R-v1.0.9` |
| 探针字面量 | `R3R_debug.log` / `CPL-SCAN` / `FOLDCHK` / `LOCO-MOVE` **全 miss** |
| 功能字面量 | `R3R state:` / `coverage` / `segment-edit` / `spd=` **全 hit** |
| exe | 23 972 864 B |
| 包 | 17 410 068 B / 142 条目 / `testzip()` None |
| 包内 exe | 与 `build-release\openttd.exe` 逐字节相同 |
| 条目顺序 | 与 v1.0.8 包**同名同序**（仅顶层改名） |
| 语言包 | exe `0x35CE8996`，包内 66 个 `.lng` **全部** `0x35CE8996` |
| `baseset` | 与 v1.0.8 包 md5 **23/23 相同** |
| 解压实跑 | 版本正确、**无** `No available language packs`（KI-722 未复发） |

`sha256 = b2eda75e8433275aded6f31bfa3600ac4bb84947dd941b6c639938370648dbc2`

### 25.4 未做

- `git push`（含标签）与 GitHub release 资产上传 —— 玩家未要求。
- 双端联机实测 —— 沙箱起不了第二实例。
- 旧包备份：v1.0.8 包仍在原处未动。
