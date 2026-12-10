# R3R 挂接：配对成功却停在出发站、速度 0 且无 Stuck（第 580 轮，2026-12-10）

## 0. 玩家报告（原话要点）

> 「在某个存档内，有列车在 A 站，前去 B 站挂接，并且成功配对，但在 A 站却被速度置为 0，
> 却没有 stuck（没有显示等待空余轨道），且轨道几何完全支持挂接寻路走通。」

拆成四个可判定的事实：

| # | 事实 | 判定意义 |
|---|------|---------|
| F1 | 车停在**出发站 A**，不是挂接目标站 B | 车没开出去 |
| F2 | 订单是「前往 B 站挂接」，且**配对成功** | `r3r_couple_target` / `r3r_couple_requester` 双向成立 |
| F3 | `cur_speed == 0` | 被某处按住或自然刹停 |
| F4 | **没有** Stuck 标志（界面不显示「等待空余轨道」） | 不是 `MarkTrainAsStuck()`；即不是"预留失败"那条路 |
| F5 | 轨道几何支持走通 | 不是路被堵 |

F2 + F3 + F4 三者同时成立，把排查范围收得很窄。

## 1. 已排除（读码确认）

### 1.1 「配对锁建立之前不许起步」门（`train_cmd.cpp:13551` `R3RShouldWaitForCouplePair`）

```cpp
static bool R3RShouldWaitForCouplePair(const Train *v)
{
	if (v == nullptr || !v->IsFrontEngine()) return false;
	if (!v->current_order.IsType(OT_GOTO_COUPLE)) return false;
	if (v->track == TRACK_BIT_DEPOT) return false;
	return R3RGetCouplePairPartner(v) == nullptr;   // 锁存在 ⇒ 放行
}
```

- 它确实会把 `cur_speed`/`subspeed` 清零并令 `j = 0`（`train_cmd.cpp:24455-24499`），
  **且不置 Stuck** —— 与 F3+F4 完全吻合。
- 但它与**界面显示配对**用的是**同一个判据**：`vehicle_gui.cpp:3541`
  `return R3RGetCouplePairPartner(Train::From(v)) != nullptr;`
  ⇒ 若玩家看到「配对成功」，本函数必然返回 false，**不是元凶**（除非界面另有显示路径）。

### 1.2 「装货结束就地刹停」闸门（`train_cmd.cpp:24417` → `:917`）

```cpp
static bool R3RStationOrderHoldsForCouple(const Train *v)
{
	if (v == nullptr || v->cur_speed == 0) return false;   // ← 已停就不再拦
	...
}
```

第一行就排除"永久按住"：速度归零后的下一 tick 必然放行。**不是元凶**（除非速度反复被抬回非 0）。

### 1.3 「等待区路点栅栏」（`train_cmd.cpp:13505` `R3RShouldHoldForCouple`）

要求前一条订单是 `OT_GOTO_WAYPOINT` 且车头正站在该路点格上；玩家现场是 A **站**。且该门**已不清零速度**
（改为原生制动，见 `:24434` 注释）。**不适用**。

### 1.4 「没有配对锁就禁止订路」门（`train_cmd.cpp:18407` `parked-no-pair`）

进入条件是 `r3r_partner == nullptr`。F2 已配对 ⇒ 不进入。**不适用**。

### 1.5 库内已配对不许订路（`train_cmd.cpp:18458` 起）

只对库格生效；玩家现场是站台。**不适用**。

### 1.6 前述崩溃与快照问题

与 F1~F5 无因果：快照只影响"终点锚在哪"，不影响"车该不该动"。

## 2. 当前最强候选（未验证）：稳态不再重试订路

`R3REnsureCouplePair()`（`train_cmd.cpp:13243` 起）在**稳态**直接返回：

```cpp
Train *partner = R3RGetCouplePairPartner(coupler);
if (partner != nullptr && partner->First() != coupler->First() && R3RIsCoupleTarget(partner) &&
        !partner->vehstatus.Test(VehState::Stopped) &&
        R3RCoupleAllowedIgnoringPair(coupler, partner)) {
    _r3r_pair_scan_tick.erase(coupler->index.base());
    _r3r_pair_verdict[coupler->index.base()] = R3RPairVerdict{ true, 1, (uint64_t)_tick_counter };
    return;                      // ← 不订路
}
```

「踢一脚订路」只在**新建锁**那一支（`:13366` `if (coupler->cur_speed == 0) TryPathReserveWithResultFlags(...)`）。

于是存在一条**结构性死锁**：

1. 锁刚建立 → 踢一次订路；
2. 那一次订路失败（当时被别人的预留挡住、信号未开、或 `TryReservePath` 只铺到一半）；
3. 车停住 ⇒ `cur_speed == 0` ⇒ `j < adv_spd` ⇒ **永不进移动分支** ⇒ `TrainController`/`ChooseTrainTrack` 再也不跑；
4. 锁进入稳态 ⇒ `R3REnsureCouplePair()` 每 tick 直接 return ⇒ **不再踢**；
5. ⇒ 车永久停在 A 站，速度 0，**没有 Stuck**（因为从头到尾没有一次"预留失败"走到 `MarkTrainAsStuck`）。

这与 F1~F5 **逐条吻合**，且解释了「几何明明能走通」——几何没问题，只是**再没人去订路**。

`parked-no-pair` 的失败处置（`:18434`）也印证了这套设计里"停住"是常态，
但它只覆盖"没有锁"的形态；**有锁但订路失败**这一支没有任何重试。

## 3. 待验证 / 需要的现场

- **需要玩家提供该存档**（停在 A 站那一刻）。判定顺序：
  1. 车头 `cur_speed == 0`、`current_order` = `OT_GOTO_COUPLE`、目的地 = B 站；
  2. 双向配对锁成立（`r3r_couple_target` ↔ `r3r_couple_requester` 互指且都是链头）；
  3. 车头格**没有**自己的预留（`GetReservedTrackbits` 上无本车）；
  4. `flags` 无 `Stuck`、`force_proceed == TFP_NONE`。
  ⇒ 四条同时成立即证实 §2。
- 若第 3 条反而显示"有自己的预留"，则改为查"订了路为什么不走"
  （`lookahead` 为空 + `TrainCheckIfLineEnds` 判前方为段尽头，属正常刹车，不置 Stuck）。

## 4. 候选修法（待玩家认可，尚未改码）

- **S-1（外科）**：稳态分支里补一次"停车重试"——若 `coupler->cur_speed == 0` 且本车当前格上没有自己的预留
  （或 `lookahead == nullptr`），按节流（如每 8 tick）调用 `TryPathReserveWithResultFlags(coupler, false, false)`。
  与新建锁那一脚同源，只是不再只发生一次。
- **S-2（更保守）**：给 `_r3r_pair_verdict` 增加"已配对但订路失败"状态，让门在超时后
  `MarkTrainAsStuck()`，至少界面能告诉玩家"它卡住了"，而不是静默停住。
- 两个方案都不碰配对锁与快照的生命周期，也不碰答案本/虚预留。

## 5. 反例记录（避免误判）

- §1.1 的"同一个判据"这一点很关键：**只要界面确实显示配对成功，就不要再去怀疑
  `R3RShouldWaitForCouplePair`**。若玩家看到的"配对成功"其实只是订单文字
  （「前往挂接」）而不是配对标记，则 §1.1 立刻重新成为嫌疑，需要先确认界面读的是哪一个。

## 6. 主处理函数里"清零速度并 return / 不置 Stuck"的全景（`train_cmd.cpp`）

玩家现象是「速度 0 + 无 Stuck」，所以把 `cur_speed = 0;` 的点逐个列出来对号
（行号为 2026-12-10 版本）：

| 行 | 分支 | 是否可能命中现场 |
|----|------|-----------------|
| 23973 / 23983 | **库内**到达目标车库的挂接分支（"stays parked inside it"），并 `return true` | 玩家说 A **站**，若存档显示车实际在库格则命中；需存档确认 |
| 24185 | `r3r_may_reverse`（离开车站时判定要掉头） | 会伴随掉头，不是静止 |
| 24238 | `R3RDecoupleInterlockWait()` 解挂启动互锁 | 只对刚解出的后半，且需超时；玩家未提解挂 |
| 24281 | `R3RIsCarOnlyFormation(consist) && !R3RChainHasRealTraction(consist)` | **若这列车被 R3R 判成"纯车底编组"，就会被永久按住且无 Stuck** —— 需确认订单侧身份 |
| 24419 | `R3RStationOrderHoldsForCouple()`（OT_LEAVESTATION 就刹停） | 首行 `cur_speed == 0 → false`，不会永久 |
| 24446 | `R3RShouldWaitForCouplePair()`（无锁按住） | 与界面同判据，已配对时不命中 |
| 24523/24531 | realistic braking 的停住档 | 只是把 ≤2 归零 |
| 24686 | 移动分支里 `TrainCoupleHandler()` 成功 | 挂接成功瞬间，正常 |

⇒ 除 §2 的"稳态不重试"之外，**24281（纯车底编组）** 是第二强候选，且同属"没有任何
Stuck、速度恒 0"的形态。两者都只能靠**现场存档**区分：看 `current_order` 是否
`OT_GOTO_COUPLE`、`R3RIsCarOnlyFormation()` 是否为真、车头格是否有自己的预留。

## 7. 实测收口（玩家存档 `Tredean Transport, 1953-02-26.sav`，veh 218 主动方 / 164 被动方）

### 7.1 现场数据（读档后一次性 dump，见 §7.2 的方法）

```
veh=164 unit=14 front=1 ord=17 dest=0 spd=0 stuck=0 pairR=218 snap=-1 tile=4368,6647 stn=38
veh=218 unit=21 front=1 ord=16 dest=38 spd=0 stuck=1 pairT=164 snap=-1 tile=4399,6639 stn=69
        la=1 res=0x2 destTile=4368,6647 curDest=4374,6648 ordIdx=14
```

- 双向配对锁成立（`pairT=164` / `pairR=218`）。
- **`snap=-1`：会合点快照为空。**
- 218 的 `destTile` 就是 164 所在格，`stuck=1`、本格有预留（`res=0x2`）。

### 7.2 根因 1（KI-819）：快照为空 ⇒ 目的地永远不可达

`yapf_destrail.hpp` 的 `PfDetectDestination()` 在第 528 轮被改成"快照不成立 ⇒
任何目的地都不接受 ⇒ `false`"（动态回退链整块删除）。而快照只在
`R3RPairCoupleTargets()` 建锁那一刻写一次，于是两条路径都会留下**"有锁、无快照"的永久死态**：

1. 旧存档没有 `couple_snap_tile` 键 ⇒ 读回 `INVALID_TILE`，而锁是从存档恢复的 ⇒
   `R3REnsureCouplePair()` 走稳态分支直接 `return`，永不重建；
2. 建锁时车底还没停进站台格 ⇒ `R3RCoupleSnapTileOf()` 返回 `INVALID_TILE`，同样没有第二次机会。

**修法**：新增 `R3RRefreshCoupleSnapTile()`（`couple_group.cpp`），由
`R3REnsureCouplePair()` 的稳态分支每轮调用——只在快照为空时重算（O(链长)），
取到站台格即写回两端，之后零开销。实测写入成功（`cSnap=pSnap`，值对应 4368,6647）。

### 7.3 根因 2（KI-820）：`CheckNumberOfWagons()` 读到垃圾，永久拒绝

快照补齐后 `found` 仍为 0，实测各闸门：

```
SNAP ... rej=-1 allowed=1 fit=1 isTarget=1 load=1 cargo=1 wag=0
NUMCOUPLE want=68 have=4
```

`snap_rej` 只能由 `CheckNumberOfWagons()` 置 3。读数 `want=68 / have=4`：

- `Order::GetNumCouple()` = `GB(flags, 1, 7)`（`order_base.h:843`）；
- **`Order::SetNumCouple()` 在整个代码库里零调用点**，订单窗口也没有"挂接节数"控件
  （`lang/english.txt` 无对应串）；
- 同一段位被**解挂**的 setter 写入：`SetNumDecouple()` 占第 1..6 位、
  `SetDecoupleFromHeadBoundary()` 占第 7 位；
- ⇒ 一个曾经是「解挂 N 节」的订单槽被改成「前往挂接」（不经过 `MakeGoToCouple()`
  的 `flags = 0`）之后，`GetNumCouple()` 读到的是残留解挂数据。`68` 对应
  `flags = 0x88`，其第 0..2 位为 0（装货=任意、非车库），与观测 `load=1 / depot=0` 吻合。

**修法**：`CheckNumberOfWagons()` 恒真。合法值只可能是 0（无约束），保留它只会把
"过期位"变成"永久死锁"。要支持"挂接指定节数"必须另给位域并接 UI，属独立功能。

**实测**：修完 `found=0 → found=1`（136/136），玩家确认"列车不再迷路"。

### 7.4 回归（KI-821）：贴合但不耦合 —— 已回退

玩家实测：**两车已经像素级贴合，但没有合并成一列车**（就是 218/164）。

成因是第 578 轮 KI-816 把 `CheckTrainCollision()` 的两处判定从
`R3RCouplePairMatches()` 换成了 `R3RCoupleAllowed()`（含分组 + 目的地 + 公司边界）。
当时加它的理由是"锁可能比理由活得久"，但那个理由的正确落点是**建锁扫描**
——KI-816 同时恢复了"被拒候选一律 `continue`"，能建立的锁因此已是"分组 + 目的地 +
公司边界"全通过的凭证。在物理贴合那一刻**再判一次**完整闸门是有害的：订单副本、
临时分组位、段分组归属都可能与建锁那一 tick 不同，一旦判否就出现"贴合不合并"。

**修法**：两处恢复 `R3RCouplePairMatches()`（只认配对锁）。锁的失效由
`R3RValidateCouplePairOrderState()` / `R3RReleaseCouplePair()`（订单变化、玩家停止、
车辆销毁）负责，不需要在碰撞路径重复校验。跨组错配的防护仍在建锁扫描层。

> 未确证项：本轮**没有**取到 218/164 各自的分组掩码，所以"闸门是在分组还是目的地
> 分支拒绝的"没有直接证据；回退依据是设计正确性（闸门位置错误），而不是对这两个值的实测。
> 若回退后仍出现不耦合，需取 `couple_groups` 与 `dest` 两个值再定。

## 8. 诊断基建（保留，默认关闭）

- `R3R_PAIRDBG=1`：输出 `R3R_pairdbg.log`（读档一次性车辆状态）、`R3R_steady_dbg.log`
  （218 的稳态+链布局）、`R3R_cpl_dbg.log`（挂接寻路 found/pf/tgt/ok）、
  `R3R_snap_dbg.log`（快照/会合点/各闸门/车数）。
- `R3R_UNPAUSE=1`：读档后清掉暂停位并把 `min_active_clients` 降为 0
  —— **专用服务器默认因玩家数不足永久暂停，tick 探针不会触发**，这是让模拟跑起来的唯一办法。
- 两者都在 `getenv` 保护下，正常游玩零开销、不写任何文件。

## 9. 复测判据

1. 218 能开到 164 旁边并**合并成一列车**（本轮回归的验收点）。
2. 无关的孤儿预留/挡道车被清掉后，"配对成功却找不到路线"不再出现。
3. 不同挂接分组的两列车贴合时**不**合并（建锁扫描层的防护仍有效）。
4. 同组挂接、开放组跨组公司挂接照常。

## 10. 合链失败的实证（玩家实测日志，2026-12-10）

### 10.1 探针取数

玩家用带探针的 exe 正常游玩，`build\R3R_coll_dbg.log`：

```
COLL tick=64217 loco=218 vfirst=164 mf=219 locoOrd=16 vOrd=17
         isGoto=1 isWait=1 pairMatch=1 dist=0 min=49
```

- `isGoto=1`（218 在前往挂接）、`isWait=1`（164 在等挂）、`pairMatch=1`（双向锁）。
- `dist=0`（平方距离，即中心完全重合 = **已经穿模**）≤ `min=49` ⇒ 进入耦合块。

`build\R3R_couple_dbg.log`：

```
COUPLE tick=64213 v=218 u=164 sameFirst=0 vFirst=218 uFirst=164
COUPLE tick=64220 v=218 u=164 sameFirst=0 vFirst=218 uFirst=164
```

**`sameFirst=0`：`Couple()` 返回后两条链仍然分开。** 全日志只有 2 次 `COUPLE`，
却有 992 次 `NOU`（找不到候选）。

### 10.2 定位

`Couple()` 在 `train_cmd.cpp:12298`：

```cpp
if (!TryTrainCouple(v, u, merged_first)) { ...报道...; return; }
```

⇒ **`TryTrainCouple()` 返回了 false**，合链根本没发生。

### 10.3 为什么车会穿模（KI-823）

合链失败后紧跟着的是：

```cpp
Couple(loco, v->First());
moving_front->cur_speed = 0;   // ← 清的是运动前端（现场 219，链中第二节）
moving_front->progress = 0;
```

速度存在**链头** 218 上，清 `moving_front`(219) 等于没清 ⇒ 机车每 tick 继续顶进
1 像素：距离 7→6→…→0，**两车互相穿模**，且永远重试、永远失败（玩家实测确认“直接穿模”）。

**修法**：`Couple()` 之后用 `loco->First() == v->First()->First()` 判断合链是否真的发生；
没发生就把**链头**刹死并 `MarkTrainAsStuck()`，刹在贴合位而不是穿进对方身体，
界面也能看到"等待空余轨道"。

### 10.4 合链分支未被最近几轮改动过

`git diff -U0 R3R-v1.0.9 HEAD -- src/train_cmd.cpp` 的所有 hunk 起始行**没有一个落在
11300~12500**（`TryTrainCouple` 11363 + `Couple` 12254 的整个区间）⇒
**合链逻辑从 v1.0.9 到现在零改动**。

变的是上游：挂接寻路以前根本订不到路（KI-820 的死锁），车开不过来，所以这个
"合链失败 + 继续挤"的既有缺陷从未暴露。KI-820 修好后车能开到位，它才显形。

### 10.5 探针跑崩：其实是真 bug（KI-822），并推翻第 578 轮的结论

玩家跑探针时崩溃，日志 `crash-20261209T231104Z.log`：

```
Assertion failed at line 143 of follow_track.hpp
[05] CFollowTrackT::Follow              follow_track.hpp:138
[06] IsSafeWaitingPosition              pbs.cpp:2625
[07] FollowTrainReservation             pbs.cpp:1362
[08] GetCouplePosition                  train_cmd.cpp:13852
tile: 33EB127 (4391 x 6645), type: 04 (Clear)
```

崩溃栈里**没有任何探针帧** ⇒ 与探针无关。

真正原因：`FollowTrainReservation()` 优先用 `lookahead->reservation_end_tile` 作为跟随起点，
而 lookahead 可能已过期（预留被释放/改铺）。全文件只有 `ClearLookAheadIfInvalid()`
（`train_cmd.cpp:190`）会清它，且只在 `ChooseTrainTrack` / `TryPathReserve` 里调用
—— **`GetCouplePosition()` 这条挂接几何命中路径不经过它们**。于是把一格格内没有轨道的
Clear 格交给 `IsSafeWaitingPosition()`，断言当场炸。

**修法**：`FollowTrainReservation()` 用 lookahead 之前先 `ValidateLookAhead(v)`
（`pbs.cpp:1308`，判据正是"这一格还有没有这个 trackdir"），不过就回落到车头实际所在格，
与"没有 lookahead"的原生口径逐字相同。

> **重要更正**：第 578 轮 KI-814 判"该断言只存在于旧测试版探针 `R3RProbeExtExit` 里，
> v1.1.1 不含此路径" —— **这个结论是错的**。`crash-20261209T110232Z.log` 的栈里
> 确实有 `R3RProbeExtExit` 帧，但同一断言在 **v1.1.1 / 当前树**上经由
> `GetCouplePosition` 也能触发，是真实缺陷。KI-814 已按此更正。

### 10.6 未确证：`TryTrainCouple` 的哪一步拒绝

`TryTrainCouple()` 有多个 return false 出口（真 artic 硬否决 `:11393`、折叠修正三候选
全败 `:11771` / `:11791`、`SpliceFolded` / `WrongSpliceEnd` 几何判据）。
本轮**没有**取到 `vDir/uDir/vLen/uLen/vArtic/uArtic` 这几个值，所以只能确定"合链被拒"，
不能确定"被哪一条拒"。

已按玩家的指示**清除全部临时探针**，不再为这个结论加新探针。若后续仍需确诊，
最小取数是：失败分支打印 `R3RChainHasRealArticPart(v/u)`（区分硬否决 vs 几何折叠）
＋ `v_last`/`u_head` 的 `x_pos/y_pos/cached_veh_length/direction`（算 `SpliceFolded` 的
`|dist - expected|` 是否 > 8）。

**当前的止血效果**：即使 `TryTrainCouple` 仍失败，车也会停在贴合位并显示"等待空余轨道"，
不再穿模、不再无限挤压。合链本身能否成功，仍取决于那个未确诊的拒绝分支。

## 11. 第 580 轮最终改动清单（探针已全部移除）

| 文件 | 内容 | 性质 |
|------|------|------|
| `strings.cpp` | `{DEPOT}` 判空 | 崩 溃修复（KI-812） |
| `train_cmd.cpp` | `R3RReturnBorrowedOrders` orphan 支先离环 | 崩溃修复（KI-813） |
| `train_cmd.cpp` | 扫描层恢复"被拒即 continue" | 跨组错配修复（KI-816） |
| `train_cmd.cpp` | 碰撞耦合恢复只认配对锁 | 回归回退（KI-821） |
| `train_cmd.cpp` | 合链失败时刹链头 + MarkStuck | **穿模修复（KI-823）** |
| `vehicle_base.h` / `couple_group.cpp` / `sl/couple_group_sl.cpp` / `train_cmd.cpp` | 快照与配对锁同生共死 + 入档 + 校验和 | KI-818 |
| `couple_group.cpp` + `train_cmd.cpp` | 稳态补齐快照 `R3RRefreshCoupleSnapTile()` | KI-819 |
| `yapf_destrail.hpp` | 快照改读锁字段、去 `current_order` 判据 | KI-818 |
| `yapf_destrail.hpp` | `CheckNumberOfWagons()` 恒真 | KI-820 |
| `yapf_costcache.hpp` | 挂接寻路不碰全局段缓存 | 隔离 |
| `pbs.cpp` | `FollowTrainReservation` 用 lookahead 前先 `ValidateLookAhead` | **崩溃修复（KI-822）** |

构建：`[3/3] Linking`，exit 0，`build\openttd.exe` 2026-12-10 07:2x（约 53.4 MB）；
`src/sl/afterload.cpp` 已完全还原（探针全部移除）。


---

## 12. 双头链合链失败（玩家对照试验定位，2026-12-10）

### 12.1 玩家对照试验（决定性）

> 「耦合的两条链都是双头列车！而我之前测试说"没问题""撞上必然挂上"的列车都是单头和铰接式！
> 我做了一次对照试验，用铰接式，两条铰接式的链成功合链了」

⇒ 合链失败只出现在**双头（multiheaded）**链上。单头、铰接式均正常。

### 12.2 三条追查结论

#### ① `IsEngine()` 与 `IsDualHeadRear()` 的关系（`train.h:191-205`）

```cpp
inline bool IsDualHeadRear() const
{
    return this->IsMultiheaded() && (!this->IsEngine() ||
            this->flags.Test(VehicleRailFlag::FakeDualHead));
}
```

| 形态 | `IsEngine()` | `IsDualHeadRear()` | 说明 |
|------|-------------|-------------------|------|
| 双头前半台 | true | false | 正常链头 |
| 双头后半台（原生） | **false** | true | 链尾，**不能当链头** |
| 双头后半台（KI-343 假双头） | true | true | 被刻意授予 engine 位 |

#### ② 翻转后链头身份落在哪一半

- `CmdReverseTrainDirection()` 的 C-2 库内反序路径，在调用
  `R3RRelocateFrontIdentity()` **之前**先补引擎位（`train_cmd.cpp:6179-6184`）：

  ```cpp
  if (!new_head->IsEngine()) {
      new_head->SetEngine();
      new_head->ClearWagon();
      new_head->ClearFreeWagon();
      new_head->SetFrontEngine();
  }
  ```

  注释写明原因：`R3RRelocateFrontIdentity()` 内部的 `NormaliseSubtypes()` 有
  `assert(chain->IsEngine())`（`:3856`），所以**调用方必须先补**。

- **`R3RFlipChainBySegments()`（`TryTrainCouple` 用的那个，`:10972`）没有这一步。**
  它只搬段头身份（`R3RMoveSegmentOwner`）、段边界标记、artic 角色位。

#### ③ 候选 1 失败后，候选 2/3 必然全灭

- **候选 1（只翻 u=164）**：链头仍是 `v`(218) ⇒ 不触发 `v_flip_head != v` 守卫。
  它的失败只可能来自 `ChainFolded` 或 `SpliceFolded`。
- **候选 2（只翻 v=218）**：翻后新链头 = 218 链尾 **219**。219 是双头后半台，
  `IsEngine() == false` ⇒ `:11714` 守卫 `if (v_flip_head != v && !v_flip_head->IsEngine())`
  判"结构不可行"，回滚后转候选 3。
- **候选 3（双翻）**：同样让新链头落到非引擎的 219 ⇒ `:11757` 同一守卫
  ⇒ **`return false`**。
- ⇒ **候选 1 一旦失败，2/3 从结构上就不可能成功，每 tick 全灭。**

### 12.3 为什么"设为段"能解决（玩家记忆正确）

`CmdMakeSegment()`（`vehicle_cmd.cpp:663`）在设 ★ 之后调用
`SetSegmentTailFakeEngine(t)`（`:706`）：

```cpp
if (last->IsMultiheaded()) last->SetFakeDualHead();
last->SetEngine();
last->ClearWagon();
last->ClearFreeWagon();
```

（`vehicle_cmd.cpp:615-618`）

注释（KI-343）写的现场正是本次现象：

> 「A later logical flip (R3RFlipChainBySegments) then promoted exactly this rear
> half to the chain head, where NormaliseSubtypes() asserts IsEngine() and every
> flip guard rejects it (**KI-342: v_head_not_engine, retried each tick**).」

**必须同时设 `FakeDualHead`**：只 `SetEngine()` 而不设它，`IsDualHeadRear()` 会变成
`IsMultiheaded() && (false || false) == false`，双头后半台的识别就丢了（卖车、配对、
engine 计数等都会错）。

### 12.4 为什么 218/164 没有假双头

存档实测 `segid=0`（`R3R_SEGMENT_NONE`，`couple_group_type.h:78`）：
**这两条链从未被手动"设为段"**，所以尾巴上没有 `FakeDualHead`。

`SetSegmentTailFakeEngine()` 的**唯一**调用点就是 `CmdMakeSegment()` —— 普通购买、
克隆、铰接生成的链都拿不到。

⇒ 这是"修复依赖玩家手动操作"的结构性缺口：同一种双头链，设过段就能合链，
没设段就永远合不上，而界面上没有任何提示说"你得先设为段"。

### 12.5 候选修法（**尚未改码，等玩家拍板**）

- **方案 A（推荐）**：在 `TryTrainCouple()` 的翻转候选里，翻 v/u **之前**对链尾做与
  `SetSegmentTailFakeEngine()` 等效的授予，但**不设 `SegmentBack`**（那是段右边界，
  会改变段语义）；回滚路径（`R3RUndoLogicalFlip`）必须一并撤销。
- **方案 B**：把 `:11714` / `:11757` 两个守卫放宽成 `IsEngine() || IsDualHeadRear()`，
  并在翻转成功后立即给新链头补 engine 位 + `FakeDualHead`（仿 `:6179`）。
  **注意**：只补 `SetEngine()` 不补 `FakeDualHead` 会让 `IsDualHeadRear()` 失效，
  所以 B 实质上退化成 A 的时机差异。
- 两者都改动 `TryTrainCouple`，而该函数自 v1.0.9 起未变，改动需要单独验证
  单头/铰接式不受影响。

---

## 13. 收口与回归审查（2026-12-10）

### 13.1 玩家实测确认

> 「经过我的手操实测，双头列车的挂接目前已经没有发现问题。」

KI-824 生效。抓到的实测证据（修复前）：
`TCFAIL why=cand3-head-not-engine` × 73，`merged=1` 0 次，`TCOK` 0 次；
`DH rear=219 rearEngine=0 rearMulti=1 rearFake=0 rearIsRear=1 adjacent=0 inSeg=1`。

### 13.2 提交记录

```
25a0309583  R3R: re-apply the order-ring fixes lost in a working-tree revert (KI-813)
df8f1c2fe3  R3R: keep the segment-tail engine identity on the actual chain tail (KI-824)
a490adb449  docs: dual-head couple failure
df64668974  docs: record rounds 578-580
0ab9374217  R3R: couple snapshot lifetime, crash fixes, and no-cram on failed merge
```

### 13.3 **回归审查发现：KI-813 曾丢失，已补回**

审查中最重要的一项：`0ab9374217` 的提交说明写了 KI-813 的两处修复，但**实际 diff 里没有**——
本会话中途我用过一次 `git checkout -- src/train_cmd.cpp` 撤销临时探针，把这两处一起撤了，
之后只补回了其余改动。

现已重新应用并单独提交（`25a0309583`）：
- `R3RReturnBorrowedOrders()` 的 `orphan` 支在清空 `orders` 前先离环；
- `R3ROrderListOwnedInChain()` 去掉 `shared &&` 前置。

⇒ **教训**：`git checkout -- <file>` 会连同该文件里所有未提交的功能改动一起丢，
不能用来"只撤探针"。要撤探针必须逐块删。

### 13.4 逐项回归风险清单

| # | 改动 | 风险等级 | 结论 |
|---|------|---------|------|
| 1 | `strings.cpp` `{DEPOT}` 判空 | 极低 | 只在车库已拆时改变显示（由"崩溃"变"空名"），正常路径不变 |
| 2 | `pbs.cpp` lookahead 先 `ValidateLookAhead` | **中** | 影响**所有**用真实制动的列车。已核实 `GetTileTrackdirBits` 对隧道/桥梁返回对应 track 位，`ValidateLookAhead` 不会误判；只有真正过期的 lookahead 才回落。回落等价于"没有 lookahead"，是原生既有形态 |
| 3 | `yapf_costcache.hpp` 挂接寻路绕开全局段缓存 | 低 | 只影响挂接寻路，结果等价、略有性能代价；普通寻路逐字不变 |
| 4 | `yapf_destrail.hpp` 快照改读锁字段 | **中** | 见 §13.5 的第 1 条保留风险 |
| 5 | `yapf_destrail.hpp` `CheckNumberOfWagons` 恒真 | 低 | `SetNumCouple()` 无调用点、UI 无控件，位域本来只可能读到解挂残留；`snap_rej=3` 成为死分支（无害）。`CountVehiclesInChain` 仍有其它用户，无死代码 |
| 6 | `vehicle_base.h` 新增字段 + `R3VP` 新键 | **中** | 见 §13.5 的第 2 条 |
| 7 | `R3RRefreshCoupleSnapTile()` 稳态补快照 | 低 | 仅在快照为空时 O(链长) 计算一次，之后零开销 |
| 8 | `CheckTrainCollision` 回退为只认配对锁 | 低 | 恢复 v1.0.9 行为；跨组错配的防护仍在建锁扫描层（KI-816） |
| 9 | 合链失败时刹链头 + `MarkTrainAsStuck` | **中** | 见 §13.5 的第 3 条 |
| 10 | `R3RNormaliseSegmentTailEngineIdentity()`（KI-824） | 见 §13.5 第 4 条 | 纯新增、四处调用，且玩家已实测通过 |
| 11 | KI-813 两处环修复 | 低 | 与 `:2404`/`:8099` 同一守卫口径 |

### 13.5 保留的风险点（未改码，供后续观察）

**① 快照不会跟随"车底换到另一条到发线"**

`R3RRefreshCoupleSnapTile()` 只在**快照为空**时补齐。若等待车底在配对锁存续期间被移到
同站的**另一条**到发线，`R3RStaticTargetValid()` 因"不同排号"返回假 ⇒ 挂接寻路 `found=0`
⇒ 机车一直等，直到锁被释放/重建。

可达性低（WAIT_COUPLE 车底不会自己开走；库内移动时快照本来就是空的，会正常补齐），
但**不是零**。若要更稳，可把补齐条件从"为空"放宽成"为空或车底已不在锚点那条线上"。

**② 存档格式变化 + 状态校验和变化**

- `R3VP` 新增 `couple_snap_tile` 键：旧存档可正常读（`Load_R3VP()` 显式归零后再读），
  新存档被旧二进制读取时该键会被忽略。
- `R3RUpdateStateChecksum()` 新增标记 `0x30`：**本版本与 v1.1.1 联机会立即失步**。
  这是预期行为（版本不同），但发布说明里必须写清楚不能混版本联机。
- 快照由"锁 + 车底位置"唯一确定，两端在建锁的同一 tick 必然算出同一个值，
  因此**不应**产生假失步。

**③ 合链失败时的 `MarkTrainAsStuck` 可能触发自动掉头**

Stuck 处理在 `wait_counter % (wait_for_pbs_path * DAY_TICKS) == 0 && reverse_at_signals`
时会尝试掉头。合链失败现在会被标 Stuck，理论上约 2000+ tick 后机车可能自行掉头重试。

- 该路径只在 `TryTrainCouple()` 连续失败时到达；KI-824 修好后已大幅少见。
- 若不希望掉头，可改成只清链头速度、不标 Stuck（同样能止住穿模，因为下一 tick
  走停驶分支时 `TrainCoupleHandler()` 仍会重试）。
- **需要玩家在实际游玩中留意**：是否出现"挂接贴住后机车自己掉头走开"。

**④ `NormaliseDualHeads()` 按玩家要求未改动**

它在段内会把双头两半强行搬成相邻（`train_cmd.cpp:3817-3824`）。实测现场是
`adjacent=0 inSeg=1`，即它每次都想动手，只是 `ArrangeTrains` 的改动被
`RestoreTrainBackup` 回滚了。KI-824 让链尾有了 engine 位后，`:3807` 的早退守卫
（`other_multiheaded_part->IsEngine()`）会直接放行，所以这条现在**不再触发**。
但"双头两半可以分居链的两端"这个形状仍然存在，未来若有人改动该守卫需要重新评估。

**⑤ 未验证：`R3RRefreshCoupleSnapTile` 只由主动方稳态分支调用**

被动方（等待车底）那一侧的快照由 `R3RPairCoupleTargets()` 同时写入，所以两端一致。
若将来出现"只有一端被调用"的路径，快照会半边为空；`R3RRefreshCoupleSnapTile()`
两端一起写，可自愈。

### 13.6 本次审查使用的验证手段

- 逐条 `grep` 全部 10 个 KI 编号 → 均在源码中出现。
- `git diff ed9a89df26..HEAD -- src/` 逐文件人工复核。
- `grep -c "^-"` 确认 KI-824 是**纯新增**（61 行、0 删除）。
- `GetTileTrackdirBits` → `GetTileTrackStatus_TunnelBridge` 源码确认隧道/桥梁不会误判。
- `read_lints` 8 个改动文件 → 0 诊断。
- 加载 `Tredean Transport, 1953-02-26.sav` 冒烟 90 秒 → 无崩溃、无新崩溃日志。
- 全量编译 `[5/5] Linking`，exit 0，`build\openttd.exe` 2026-12-10 10:0x。
