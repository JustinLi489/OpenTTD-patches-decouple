# R3R 对原生寻路机制的改动清单（第 573 轮）

基准：JGRPP **0.73.5**（`fafab88eb1^2` = `5389ea187f`，2026-09-07 之后首个合入点）
方法：`git diff 5389ea187f HEAD -- <寻路相关文件>`，逐条剔除纯注释/探针行。
日期：2026-12-09

## §1 净改动规模

| 文件 | 增 | 删 | 性质 |
|---|---|---|---|
| `src/train_cmd.cpp` | 24458 | 2901 | 大量为解挂/挂接/移动闭塞；寻路核心只占少数 |
| `src/pathfinder/yapf/yapf_rail.cpp` | 1960 | 14 | 绝大部分是注释与探针 |
| `src/pbs.cpp` | 1135 | 44 | 一半是归属推断与探针 |
| `src/pathfinder/yapf/yapf_destrail.hpp` | 546 | 4 | 新增挂接目的地类 + yard 过滤 |
| `src/pathfinder/yapf/yapf_costrail.hpp` | **22** | 2 | 3 处，全部会合点门控 |
| `src/pathfinder/yapf/yapf_base.hpp` | 6 | 0 | 1 个只读 getter |
| `src/pathfinder/follow_track.hpp` | **3** | 1 | 1 个开关（默认原生） |

## §2 A 类：**完全未改**（原生原样，重要）

| 机制 | 结论 | 证据 |
|---|---|---|
| `IsSafeWaitingPosition()` | **零改动** | `git diff` 对 `bool IsSafeWaitingPosition` 无任何 hunk |
| `TryReserveSafeTrack()` / `YapfTrainFindNearestSafeTile()` | 判据未改，只多出参 `found_path` | 函数体一字未动 |
| `DoTrainPathfind()` | 签名未改 | 仅空白差异 |
| `TryPathReserve()` | 未出现在 diff 中 | — |
| `ChooseTrainTrack()` 主流程 | 签名未改，R3R 分支全部 `OT_GOTO_COUPLE` 门控 | — |
| YAPF 成本模型（普通列车） | 未改 | costrail 3 处全在 `R3RMeetActive()` 内 |
| 节点预算 / 启发式 / 段缓存语义（普通列车） | 未改 | yapf_base 只加 getter |

⇒ **"安全位"这个核心判据本身，R3R 一个字都没动。**

## §3 B 类：改了，但有门控（普通列车不受影响）

1. **`follow_track.hpp`：新增 `platform_leap`**
   默认 `true`（原生行为）。只有挂接搜索把它关掉，让 `CFollowTrackRail::Follow()`
   站台不再整段跳跃、逐格走（KI-676）。
   ⇒ 影响的是**挂接寻路的节点粒度**，不是普通寻路。

2. **`yapf_costrail.hpp`：3 处，全部 `Yapf().R3RMeetActive()` 门控**
   - 会合点激活时禁用段缓存（否则整段被复用、会合点被跳过）；
   - 段推进途中逐格问 `PfDetectDestination()`，命中即把该格钉成段末；
   - 站台罚分前加 `IsRailStationTile()` 守卫（否则 `BaseStation::GetByTile()` 断言）。

3. **`yapf_destrail.hpp`：新增 `CYapfDestinationTrainRailT`**
   挂接专用目的地类，供 `CYapfCoupleRail` 使用，普通寻路实例（`CYapfRail`）不引用。

4. **`pbs.cpp` `IsWaitingPositionFree()`：2 处伙伴豁免**
   - `TrackOverlapsTracks(reserved, track) && !R3RReservationHeldByCouplePartner(tile)`
   - 下一格被预留时的冲突检查同样豁免伙伴
   闸门：`r3r_resv_actor` 的链头 **订单是 `OT_GOTO_COUPLE`** 且**有活的双向配对锁**。

5. **`pbs.cpp` `TryReserveRailTrack()`：4 处 air 豁免**
   plain rail / 站台 / 道口 / 桥隧，全部同一闸门；命中时 `return true` 但**不写地图**。

6. **`train_cmd.cpp` 全部 R3R 插入点**：`OT_GOTO_COUPLE` 门控（已逐条核对 diff）。

## §4 C 类：改了**共用路径**（普通列车也会走到）—— 这是重点

### C-1 `ExtendTrainReservation()` 被整体重写（最大风险点）

| 项 | 原生（0.73.5） | R3R |
|---|---|---|
| 签名 | `(v, new_tracks, enterdir)` | `(v, origin, new_tracks, enterdir, temporary_slot_state, dry_run)` |
| 起点 | 内部 `FollowTrainReservation(v)` 自推 | 由调用方传入 `origin` |
| 循环边界 | 无（靠 `ft.Follow()` 自然结束） | 新增 `unordered_set` 闭环检测（KI-371/384）+ `_r3r_loop_memo` 跨 tick 备忘 |
| 站台边界 | 无 | 挂接专用 `r3r_stn_bounded` |
| 安全位判据 | `IsSafeWaitingPosition(-1, ...)` | **相同**（判据未改） |
| 岔道/目标出口 | `return PBSTileInfo(new_tile, old_td, false)` | **相同语义**，多打 `why=choice` |
| 失败回滚 | 沿几何路径逐格 `UnreserveRailTrack` | 同 + 跳过 air 格（第 571 轮） |
| 移动闭塞 | 无 | `r3r_mb_*` 整套（`TBM_REALISTIC && lookahead && !dry_run && !OT_GOTO_COUPLE`） |
| 挂接分支 | 无 | `r3r_couple_keep_dest` 等 |

⇒ **"安全位"判据没变，但"什么时候退出循环"变了**：
原生只有「到安全位」「到岔道/目标」「订不上」三个出口；
R3R 增加了闭环、站台边界、移动闭塞预算、挂接保留目的地等出口。
每一次提前退出，都可能让**最后订下的格不是安全位**。

### C-2 `FreeTrainTrackReservation()` 被重写

- 原生：`FreeTrainTrackReservation(const Train *)`，释放起点由函数自推。
- R3R：`FreeTrainTrackReservation(Train *, TileIndex origin, Trackdir orig_td)`——
  允许调用方指定起点；释放时对**普通轨**加归属检查（KI-479：
  `GetTrainForReservation()` 答成别的车就跳过，答成 nullptr 或本链则照放）。
- **整格位**（站台/路点/桥隧/道口）在 0.73.5 里**没有**归属检查，第 571 轮才补上。

### C-3 `TryReserveRailTrackdir()`

- 语义变化：**"已被本链订着"算成功**（KI-361），否则挂接路径上的第二次 trackdir 级预订
  会失败并导致信号不变绿。
- 影响所有调用方（普通寻路也用这个函数），是"自己人让路"的一个缺口。

### C-4 `yapf_destrail.hpp` 的 yard（站场）过滤

- 普通车站寻路也被过滤：`dest_yard_active` 时只接受选定场内的 tile。
- 闸门是订单字段 `GetR3RYard() != R3R_YARD_NONE`，默认 NONE ⇒ 普通订单不变。

### C-5 `SetRailStationPlatformReservation()` 的粒度变化

- 原生：整段平台一次布尔置位。
- R3R（第 432 轮）：改成逐格 `TryReserveRailTrack()`，于是**第一次真的逐格检查该轨是否存在**，
  失败语义也随之改变（遇到不可兼容格即停）。

## §5 D 类：原生根本没有的机制

| 机制 | 位置 | 备注 |
|---|---|---|
| 挂接寻路器 `CYapfCoupleRail(No90)` | `yapf_rail.cpp` | 独立的 YAPF 实例 |
| 会合点（meet tile）与强制断段 | `costrail` / `destrail` / `yapf_rail` | `R3RMeetActive()` |
| 移动闭塞（预算式预留） | `train_cmd.cpp:15508-15985` | v1.1.0 新增 |
| 预留归属推断 `R3RReservationHeldByCouplePartner` / `HeldBySelf` | `pbs.cpp` | 沿链走 + 仲裁 |
| `GetTrainForReservationArbitrated` / `GetTrainForWholeTileReservationArbitrated` | `pbs.cpp` | 两端都算再仲裁 |
| ~~孤儿位回收~~ | 第 525 轮加入，**第 569 轮整体删除** | 已不存在 |

## §6 对本轮 bug 的直接含义

现象 1（预留停在不安全位 ⇒ 卡死）落在 **C-1**：
`ExtendTrainReservation()` 的退出条件被扩充到十来个，而 `res_dest.okay=false`
表示"交给 A* 接手"。原生在 0.73.5 里也有这个出口（r13954 就是这么设计的），
但原生的 `Handle stuck trains` 块会**每 `path_backoff_interval` 重试**，
而实测 veh 87 在停摆后 740 tick 零事件 ⇒ 重试块没有为它运行。

⇒ 所以"预留停在不安全位"本身是原生设计里合法的交接点；
**真正的 R3R 侧可疑处是"交接之后不再重试"**，而那属于 C-2/C-3 的副作用面
（`Stuck` 位被谁清掉、或 `TryPathReserve` 早退）。

## §7 待确认（下一步只需回答一个）

`Stuck` 在 veh 87 停摆后是被谁清掉的：
- 若被 R3R 的某处 `Reset(VehicleRailFlag::Stuck)` 误清 ⇒ 改那一处；
- 若从未置位 ⇒ 查 `ChooseTrainTrack` 里 `!res_dest.okay` 分支的 `mark_stuck` 实参。

---

## §8 追加发现（假设，待确认）：`origin.okay` + 前瞻 ⇒ 原生重试块被永久绕开

### 8.1 两段代码

`TryPathReserve()` 的早退（本树 `:19064`，原生 0.73.5 `:4889` 同构）：

```cpp
if (!r3r_force_replan && origin.okay && (moving_front->tile != origin.tile || first_tile_okay)) {
    /* Can't be stuck then. */
    if (consist->flags.Test(VehicleRailFlag::Stuck)) SetWindowWidgetDirty(...);
    consist->flags.Reset(VehicleRailFlag::Stuck);      // ← 每 tick 清 Stuck
    ...
    return TPRRF_RESERVATION_OK;
}
```

`origin.okay` 的来源（`pbs.cpp:1535`，`FollowTrainReservation()`）：

```cpp
ftoti.res.okay = IsSafeWaitingPosition(v, ftoti.res.tile, ftoti.res.trackdir, true, forbid_90deg);
```

而在真实制动模型下，`ftoti.res.tile` 取自 **`lookahead->reservation_end_tile`**（前瞻的计划终点），
不是"实际已订下的终点"——除非调用方传 `IgnoreLookahead`。

### 8.2 推论

真实制动 + 前瞻存在时：

1. `lookahead->reservation_end_tile` 是**计划**终点，通常是前方某个人为安全位（真实制动下它能超前几十格）；
2. 于是 `origin.okay = true`；
3. 车停在 `1084,1443`、前瞻终点在别处 ⇒ `moving_front->tile != origin.tile` 为真；
4. ⇒ 早退成立 ⇒ **每 tick `Reset(VehicleRailFlag::Stuck)`**；
5. `TrainLocoHandler()` 的重试块要求 `flags.Test(VehicleRailFlag::Stuck)`，
   **`Stuck` 每 tick 被清 ⇒ 重试块永不运行**。

⇒ 这正好解释 veh 87 在 tick 58049 之后 **740 tick 零事件**：
不是"被挡住所以不动"，而是**引擎以为它没卡住**（前瞻说它有一条通向安全位的路），
于是既不重试、也不报"列车卡住"。

### 8.3 为什么这不是纯原生问题

原生同样有这个早退，但原生在真实制动下**不会**长期保留一条"终点安全、实际不连通"的前瞻：
它的 `FreeTrainTrackReservation()` 会 `lookahead.reset()`（`train_cmd.cpp:15016`
`if (origin == INVALID_TILE) consist->lookahead.reset();`）。
R3R 大量调用的是 `FreeTrainTrackReservation(consist, origin.tile, origin.trackdir)`
（**带 origin**），这条路径**不 reset 前瞻** ⇒ 陈旧前瞻得以存活，
早退条件恒真。

### 8.4 验证方法（只读，一次即可）

在 `TryPathReserve()` 的早退分支加一行，记录：
`origin.okay`、`origin.tile`、`moving_front->tile`、`lookahead != nullptr`、
`lookahead->reservation_end_tile`、`IsSafeWaitingPosition(实际终点)`。
若 veh 87 停摆期间该行每 tick 出现且 `origin.okay=1` ⇒ 假设成立。
