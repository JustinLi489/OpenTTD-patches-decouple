# R3R 第 542 轮：挂接寻路冲进第三方（非配对伙伴）预留导致撞毁

日期：2026-12-07
状态：分析中（先落盘，取证后回填）

## 一、玩家报告（原话）

> 我注意到，执行挂接寻路的列车可能会存在冲进别人（不是配对伙伴）的预留里面，导致列车撞毁。
> 我正是需要你修复这个问题。或许你可以先分析？

关键约束：
- 涉及方是**挂接寻路**（`OT_GOTO_COUPLE` 非车库型 → `CYapfCoupleRail`）；
- 被侵犯的是**第三方**的预留（既不是自己，也不是配对伙伴）；
- 结果是**撞毁**（说明列车真的开到了那格，不只是"预留画错"）。

## 二、待验证（取证清单）

- V-1：挂接寻路里"别人预留算不算障碍"的判据在哪个函数？是 YAPF 展开层（
  `CYapfReserveTrack` / `HasReservedTracks`）还是 `TryReserveRailTrackdir()` 的返回值？
- V-2：`partner-air` 豁免的具体作用域 —— 是否只放行配对伙伴的格，还是把"目标格上的任何预留"都放行了？
- V-3：`R3RReservePathSequence()` 逐格订位时，失败（被第三方占）是否真的停止并回滚，
  还是"跳过继续订后面的格"？
- V-4：`DoTrainCouplePathfind()` 失败后回退 `DoTrainPathfind()` 的那一段，是否复用了
  同一个起点/可走位，从而绕过挂接分支的保护？
- V-5：撞毁现场的日志与栈（需要玩家提供 `crash-*.log` / `build\R3R_debug.log`）。

## 三、取证结论（待填）

### 3.1 已核对的代码事实（按 V 编号）

- **V-1 定论**：挂接寻路"别人预留算不算障碍"有**两条**路径：
  1. 写位层：`CYapfReserveTrack::ReserveSingleTrack()`（`yapf_rail.cpp:335`）→
     普通轨走 `TryReserveRailTrackdir()` → `TryReserveRailTrack()`（`pbs.cpp:432`）；
     站台格走 `ReserveRailStationPlatform()`（`yapf_rail.cpp:281`），内部逐格
     `TryReserveRailTrack()`（站台分支订**整格位** `SetRailStationReservation`）。
  2. 终点层：`IsWaitingPositionFree()`（`pbs.cpp:2667`）在 `TryReservePath` 里做
     `check_target_free`。
- **V-2 定论（豁免只给伙伴/自己，判据见下）**：
  - `R3RReservationHeldByCouplePartner()`（`pbs.cpp:328`）：plain rail 逐位判
    "①伙伴车体压在这根轨上"或"②沿这一位双向走，**第一个碰到的车体**都是伙伴
    （没车的方向忽略，至少一个方向要碰到车）"；站台/道口/桥隧用
    `GetTrainForWholeTileReservation()` / 格上车的推断。
  - `R3RReservationHeldBySelf()`（`pbs.cpp:2157`）：plain rail 双向走
    `R3RFollowReservationToOwner()`，任一侧 owner 不是本车头即 false；
    站台用 `GetTrainForWholeTileReservation(tile)->First() == head`。
  - 两条豁免命中时 **返回 true 但不写地图**（"air"语义）——这是本节的关键：
    `booked` 会 +1，而地图上仍是别人的位。
- **V-3 定论**：`R3RReservePathSequence()`（`yapf_rail.cpp:418`）逐格订，
  `booked > 0` 就返回 true（部分预留，KI-563 A），只有 `booked == 0` 返回 false；
  返回 false 时**一格都没订**。但**调用方在调用它之前**就已经把
  `SetReservationTarget(pNode, r3r_last...)` 设成了**会合点**（`:1729`），
  而收缩分支的条件是 `if (reserved && r3r_booked > 0 && r3r_booked < size())`
  （`:1739`）—— **`reserved == false` 时不做任何收缩** ⇒ `res_dest_*` 留在会合点。

### 3.2 候选根因（待验证）

**G-542-A（备选，仍成立但非首选）：预留失败时 `res_dest_*` 仍停在会合点。**

- `SetReservationTarget()` 先于 `R3RReservePathSequence()` 执行（`:1729` → `:1730`），
  失败分支只置 `_r3r_couple_path_blocked = true`（`:1735`），**不改 `res_dest_*`**；
  上层 `train_cmd.cpp:16693` 的兜底又因 `R3RCouplePathBlockedByThirdParty()` 被跳过。
- 若 lookahead 由 `res_dest_*` 写入 `reservation_end_tile`，下一 tick 的
  `FollowTrainReservation()` 会从会合点往回走 —— 同样因为不校验 owner 而"看到路"。

**G-542-C（本轮定案根因）：`has_own_resv` 用不校验主人的 `FollowTrainReservation()` 判
"我手上有预留"，把第三方的预留段当成自己的。**

- 现场代码 `src\train_cmd.cpp:16867-16870`（KI-479 修法）：

  ```cpp
  const PBSTileInfo own_resv = FollowTrainReservation(consist, nullptr,
          FollowTrainReservationFlag::IgnoreLookahead);
  const bool has_own_resv = r3r_own_front != nullptr && own_resv.tile != r3r_own_front->tile;
  if (has_own_resv) return { keep_track, result_flags };
  ```

- `FollowTrainReservation()` → `FollowReservation()`（`pbs.cpp:909-918`）**只检查
  `HasReservedTracks()`，从不校验预留的主人**（原生约定"一条预留链只属于一列车"）。
- 挂接恰好打破该约定：机车订到第三方预留前就停下（`R3RReservePathSequence` 的
  `booked>0` 部分成功，或 `booked==0`），**断点之后紧接着就是第三方的长预留**。
  `FollowReservation` 从车头格沿预留走，会**穿过断点**一路走到第三方预留的末端，
  于是 `own_resv.tile != 车头格` ⇒ `has_own_resv = true` ⇒ 返回 `keep_track`
  ⇒ 列车以为"手上有预留"，不减速、不停车，按 `keep_track`（本格第一条可走轨）
  继续前进 ⇒ 进入第三方预留格。
- 为什么要紧：`TrainController` 进入新格时调 `TryReserveRailTrack(gp.new_tile, ...)`
  （`:21367`）**忽略返回值**；上游 `assert(chosen_track & (bits | GetReservedTrackbits(new_tile)))`
  （`:21285`）只要求"该格有**任何**预留"，第三方的位同样满足 ⇒ 断言放行、
  订位失败被忽略 ⇒ 车真的开进第三方的格 ⇒ 与那列车相撞、撞毁。
- 原生为什么不会：原生的 `has_own_resv` 等价判据不存在，它依赖"自己的预留链不会
  被别人的段插入"（PBS 互斥 + 每 tick 从车头 `ExtendTrainReservation` 续订）。
  挂接的"一次摸完整条路再订"打破了这个前提。

（待填）

## 四、根因（定案）

**KI-763：挂接分支用"不校验主人"的 `FollowTrainReservation()` 判断"我手上有预留"，
把断点之后属于第三方的预留段当成自己的，于是"保持现状继续前进"，硬开进别人的格。**

两条同时成立才撞车：
1. 记账层（`train_cmd.cpp:16909` 一带，KI-479 的 `has_own_resv`）：`FollowReservation()`
   穿过断点一路走到第三方预留末端 ⇒ 判成"有预留"⇒ 返回 `keep_track` 继续走；
2. 执行层（`train_cmd.cpp:21408`）：`TrainController` 进格时 `TryReserveRailTrack()`
   的失败被忽略，`assert(chosen_track & (bits | GetReservedTrackbits(new_tile)))`
   只要求"该格有**任何**预留"，第三方的位同样满足。

原生的隐含契约是"一条预留链只属于一列车"（PBS 互斥 + 每 tick 从车头续订）；
挂接的"一次摸完整条路再逐格订"必然造出"自己的段 + 别人的段"首尾相接的链，
契约被打破，两处都会失守。

## 五、修法（已落地，仅 `src\train_cmd.cpp`）

### 5.1 `has_own_resv` 增加归属校验（`:16867` 起）

```cpp
Vehicle *r3r_own_other = nullptr;
const PBSTileInfo own_resv = FollowTrainReservation(consist, &r3r_own_other,
        FollowTrainReservationFlag::IgnoreLookahead);
bool has_own_resv = r3r_own_front != nullptr && own_resv.tile != r3r_own_front->tile;
if (has_own_resv) {
    /* ① 跟随链末端格上若有车，必须是本链 */
    if (r3r_own_other != nullptr && Train::From(r3r_own_other)->First() != consist->First()) {
        has_own_resv = false;
    } else if (own_resv.trackdir != INVALID_TRACKDIR) {
        /* ② 末端是普通轨：沿这一位两向找到的最近车体必须是本链 */
        if (IsPlainRailTile(own_resv.tile) && HasReservedTracks(own_resv.tile, TrackToTrackBits(own_track))) {
            const Train *r3r_owner = GetR3RReservationOwnerNearby(own_resv.tile, own_track);
            if (r3r_owner == nullptr || r3r_owner->First() != consist->First()) has_own_resv = false;
        /* ②' 末端是站台整格位：用整格位主人复核 */
        } else if (IsRailStationTile(own_resv.tile) && HasStationReservation(own_resv.tile)) {
            const Train *r3r_owner = GetTrainForWholeTileReservation(own_resv.tile);
            if (r3r_owner == nullptr || r3r_owner->First() != consist->First()) has_own_resv = false;
        }
    }
}
```

判成"没有自己的预留"⇒ 落到既有 KI-316 处置（撤预留 + `MarkTrainAsStuck` 原地等），
与玩家「预留失败时原地保号、等待重试」的口径一致。

### 5.2 进格硬防线（`:21406` 起，`TrainController`）

```cpp
const bool r3r_couple_entry = first->current_order.IsType(OT_GOTO_COUPLE) &&
        !first->current_order.GetCoupleIsDepot();
const bool r3r_entry_reserved = TryReserveRailTrack(gp.new_tile, TrackBitsToTrack(chosen_track), false);
if (!r3r_entry_reserved && r3r_couple_entry) return false;
```

- 只对**非车库型 GOTO_COUPLE** 生效；其它订单保持上游"忽略返回值"的行为逐字不变。
- 订不上（该轨属第三方，或无法追溯主人）⇒ `return false`：位置不更新、不触发倒车
  （与 `:21357` 的 Stuck 早退同款），不再硬闯。
- 正常挂接不受影响：自己已订的位（`R3RReservationHeldBySelf`）、伙伴的位
  （`R3RReservationHeldByCouplePartner`）、以及尚未预留的空格（`TryReserveTrack` 成功）
  都返回 true。

### 5.3 刻意不做
- **不改 `FollowReservation()` / `FollowTrainReservation()` 本身**：它们是全局原语，
  默认"链只属于一列车"的语义被原生各处依赖；在局部加归属校验风险最小。
- **不改 `res_dest` 在预留失败时的落点**（G-542-A）：属独立的一处（KI-719 同族），
  本轮只登记为 U-542-1，避免一次改两个变量后无法归因。

### 5.4 为什么不引入「预留账本」（玩家 2026-12-07 明确担心的点）

玩家原话：「我害怕的一点在你说记账，会不会把屎山的"预留账本"请回来」。

先说清"账本"是什么：第 303 轮之前，R3R 维护过一套 `_r3r_resv_ledger`
（谁订了哪一位的**第二份记录**）。它的死因写死在 `src\pbs.cpp:66-67`：

> the reservation ledger used to be asked first who owned the bit.
> **The ledger (both generations) is gone**, so this is now purely a defensive release.

即：地图上的预留位是唯一事实，账本是它的影子副本。两者一旦不同步（位被
RESV-REAP 清掉、格被拆轨重建、车被卖掉、读档顺序变化……），账本就变成
"给错误答案的第三方"，比没有更糟；两代账本都被删除。

**本轮的"记账"是误称，实际动作是"现场问人"，零存储：**

| 要回答的问题 | 本轮用的手段 | 是否存状态 |
|---|---|---|
| 跟随链末端格上是谁 | `FollowTrainReservation()` 的 out 参数 | 否（`CheckTrainsOnTrack()` 当场扫该格车辆链表） |
| 这根轨的预留主人是谁 | `GetR3RReservationOwnerNearby()` | 否（沿预留位双向走到第一个车体，KI-210 口径） |
| 站台整格位是谁的 | `GetTrainForWholeTileReservation()` | 否（格上有车即主人，否则沿位回溯） |
| 这一格能不能订 | `TryReserveRailTrack()` 的返回值 | 否（这是**写地图**的返回值本身） |

四条的共同点：**答案每次现算，答完就丢**。代码里没有新增任何
`static` 容器、成员变量或存档字段（本轮 diff 新增的三个符号全是
`static bool/void` 函数），所以不存在"影子副本与地图失同步"这个结构性问题 ——
因为它根本没有副本。

反过来，原来的写法才是隐式账本：`has_own_resv` 依据 `FollowReservation()`
"链只属于一列车"的假设去**推断**归属，把"链走到哪"当成"我的预留有多长"。
假设一破（挂接的链上插了别人的段），推断就给出错误答案。本轮把这个隐式推断
换成显式询问，是**减少**对推断的依赖，不是增加账本。

补充两条边界，避免过度设计：

- 该分支只在"挂接寻路已经失败（`path_found == INVALID_TRACK`）+ 车还在动 +
  配对已建立"时执行，属低频路径；车一停下（`cur_speed == 0`）就不再进入。
- `GetR3RReservationOwnerNearby()` 有 `assert_msg_tile(HasReservedTracks(...))`
  前置条件，调用点已先判 `HasReservedTracks()`，不会踩断言。

## 五之二、构建自证（2026-12-07 02:47）

- 手工 INCLUDE/LIB + 直接 ninja（`R3R_fullbuild.cmd inc` 的 vcvars64/沙箱问题未变）：
  `[2/3] train_cmd.cpp.obj → [3/3] Linking CXX executable openttd.exe`、`RC=0`、
  `error C` / `fatal error` / `warning C` 计数 0。
- `src\train_cmd.cpp` 02:45:21 → obj 02:45:57（13,261,876 B）→
  `build\openttd.exe` **2026-12-07 02:47:18**（53,368,320 B）；`read_lints` 0；
  `build\R3R_incbuild.done` = `EXIT_CODE=0`。
- 发布树未编（仍为 v1.0.9，不含 KI-764/765/766/763）。

## 六、复测判据

1. 正判据：挂接机车遇到第三方长预留时，**停在断点**（`CPL-*` 显示 booked < total，
   或 `CPL-PATHFOUND found=0`），不再越过断点；无新 crash。
2. 正判据：不再出现"挂接机车沿别人预留开到很远"的 `LOCO-MOVE` 序列；
   断点后方的格子上没有本车留下的预留（`RESV-*` 不出现那些格）。
3. 负判据：正常挂接（无第三方阻挡）仍能铺满整条到会合点、`COUPLE-OK` 照常，
   速度不因新判据下降（不进 `MarkTrainAsStuck`）。
4. 负判据：普通订单（到站/到库/路点）的速度、预留、进格行为逐字不变
   （5.2 只对 `OT_GOTO_COUPLE && !GetCoupleIsDepot()` 生效）。
5. 负判据：车库型挂接（`GetCoupleIsDepot()`）不受影响。
6. 联机：新判据不含任何新的存档字段，两端由同一套活状态推导 ⇒ 不新增分叉面。

## 七、未确认

- U-542-1（G-542-A）：预留失败时 `res_dest_*` 仍停在会合点（`yapf_rail.cpp:1729` →
  `:1735` 无收缩）。是否会让 lookahead 声称"铺到会合点"，待下一轮单独验证与修复。
- U-542-2：`R3RReservationHeldByCouplePartner()` 的双向判据只要求"至少一个方向碰到
  伙伴"，理论上存在"一个方向没人"时的过宽可能；本轮未在日志中取证到该形态，
  若复测仍见"越过断点"，下一轮优先查这里。
- U-542-3：`GetR3RReservationOwnerNearby()` 对站台整格位不适用（内部走 plain rail），
  站台分支改用 `GetTrainForWholeTileReservation()`；后者的"格上有车即主人"早退
  （`pbs.cpp:2074`）仍是已知盲区（多车同格时无法仲裁）。
