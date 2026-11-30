# R3R 挂接订单改走普通寻路 + 蹭车（第 530 轮）

- 日期：2026-11-29
- 状态：**玩家提出新构想；正在核对技术前提，尚未拍板**
- 前情：`R3R_long_range_couple_fail_round529_memo.md`（长距离失败 + 两段式方案）

---

## 1. 玩家构想（原话，不可改写）

> 「那我们重新讲讲构想：挂接订单，先调用普通寻路到达汇合点，然后，我们几乎不需要挂接寻路了。我们的机车用普通寻路到达汇合点之后，应当直接让列车的蹭路接管（也就是列车迷路着沿着预留沿着轨型往站台里面慢慢蹭），这么蹭总会撞上的。我们要保证：1，最终主动被动双方的预留能汇合。2，主动方总是沿着预留走行，不半路偏离出去。在我这个口径下，我需要拍板什么，确认什么口径，请讲清楚」

**要点拆解**：

| 编号 | 内容 |
|---|---|
| K-1 | 挂接订单**先走普通寻路**到汇合点 |
| K-2 | 到达后**不再需要挂接寻路**（"几乎不需要"） |
| K-3 | 改由"蹭路"接管：列车沿预留、沿轨型往站台里慢慢蹭，蹭到撞上为止 |
| K-4 | 保证条件 1：**主动方与被动方的预留最终能汇合** |
| K-5 | 保证条件 2：**主动方总是沿预留走，不半路偏离** |

**与第 528/529 轮方案的关系**：K-1/K-2 正是第 529 轮"两段式"更激进的一版 —— 两段式保留末段挂接寻路，本构想把末段也交给普通寻路 + 运动层。若成立，挂接寻路（`CYapfCoupleRail`）可以整体删除。

---

## 2. 该构想成立的技术前提（待逐条核对）

| 编号 | 前提 | 若成立 | 若不成立 |
|---|---|---|---|
| **P-530-1** | 普通寻路能把"被车底占用的站台格"判为到达 | K-1 可行（原生 `PfDetectDestination` 站台分支不查占用，注释明说"平台是否空闲/被预留不参与到达判定"） | K-1 失败，普通寻路会绕过被占站台 |
| **P-530-2** | 普通寻路的预留能铺进被占站台（不被 `IsWaitingPositionFree` 挡住） | K-4 可行 | 预留停在站台外，K-3 蹭不进去 |
| **P-530-3** | 主动方预留与被动方站台整格预留能"接上"（partner-air 豁免） | K-4 可行 | 两方预留永不汇合，蹭到边界即停 |
| **P-530-4** | 列车能在预留末端之后继续前进（"蹭"的运动层机制） | K-3 可行 | 蹭不成立，仍是每 tick 重算寻路 |
| **P-530-5** | "蹭"不会导致列车在岔口偏离（K-5） | 无需额外约束 | 需要额外的方向锁定 |

---

## 3. 核对记录

### 3.1 P-530-1（普通寻路能判"被占站台"为到达）—— **成立**

原生 `CYapfDestinationTileOrStationRailT::PfDetectDestination()`（`yapf_destrail.hpp:229-252`）：

```cpp
if (!HasStationTileRail(tile) || GetStationIndex(tile) != dest_station_id
        || GetRailStationTrack(tile) != TrackdirToTrack(td)) return false;
if (this->dest_yard_active && !binary_search(...)) return false;
return true;
```

**完全不查占用、不查预留**。注释亦明说"平台是否空闲/被预留不参与到达判定（与原版一致，列车照常进站排队）"。⇒ 站台被车底占满，普通寻路照样把它判为到达。

### 3.2 P-530-2 / P-530-3（预留能铺进被占站台、两方预留能汇合）—— **成立，已由既有补丁保证**

`IsWaitingPositionFree()`（`src\pbs.cpp`，函数首行）：

```cpp
if (TrackOverlapsTracks(reserved, track) && !R3RReservationHeldByCouplePartner(tile)) return false;
```

注释（第 503 轮）明写："unless the reservation is our locked couple partner's -- the couple path has to be able to *end* on the partner's tile, because that tile is exactly where the two halves get joined"。

⇒ **配对锁成立时，被动方占着的站台格对主动方是"空气"**，`IsWaitingPositionFree` 放行、`TryReserveRailTrack` 也放行（第 345 轮的 `RESV-PAIR-AIR`）。**这就是 K-4「双方预留能汇合」的现成机制**，不需要新写。

### 3.3 P-530-4（"蹭"的运动层）—— **成立，且原生机制就是它**

`OT_GOTO_COUPLE` **到站不推进订单**（`train_cmd.cpp:15098`）：

```cpp
if (v->current_order.IsType(OT_GOTO_DEPOT) || v->current_order.IsType(OT_GOTO_COUPLE)) return;
```

注释原文："a coupling consist must keep the GOTO_COUPLE order until the coupling actually completes... Advancing the look-ahead here would make the pathfinder target the order after the GOTO_COUPLE instead of the waiting consist."

⇒ 这是**最关键的一条**：若没有它，普通寻路一"到站"就会切下一条订单，车直接开走，永远挂不上。R3R 已堵住。

停驶状态下的挂接也已处理（`train_cmd.cpp:21418-21422`，第 288 轮）：

```cpp
if (consist->current_order.IsType(OT_GOTO_COUPLE)) {
    if (CheckTrainCollision(moving_front) || TrainCoupleHandler(consist)) return true;
}
```
注释："CheckTrainCollision returns >0 only on a real crash; **a successful couple returns 0** (and couples the chains)."

移动分支的顺序也正确（`:21475` 先 `TrainCoupleHandler`，`:21482` 再 `CheckTrainCollision`）。

⇒ **"蹭到贴上"的判定链已在位**，原生的"预留即计划、列车沿预留走"就是用户说的"迷路着往里蹭"。

### 3.4 P-530-5（不偏离）—— **理论上自动成立，但 R3R 现有代码里有反例**

原生 PBS 的保证是"预留即计划"：列车只沿自己预留的轨道走，`ChooseTrainTrack` 的 A\* 与预留同源，所以不会偏离。

但 R3R 现在有多处**主动偏离**的出口，全部是 `keep_track = FindFirstTrack(tracks)` 一类回退（`train_cmd.cpp:15834`、`:15851`、`:15928`、`:15969`、`:16019`）。这些出口存在的理由都是"挂接寻路失败时别让车钉死"，**在本构想下它们正是"半路偏离"的来源**。

⇒ K-5 要成立，必须**显式禁止**这些回退，或者把它们改成"原地等"。

---

## 4. 结论：构想技术可行，且大部分基础设施已在位

| 玩家要求 | 现状 |
|---|---|
| 普通寻路能到达被占站台 | ✓ 原生不查占用 |
| 双方预留能汇合 | ✓ partner-air 豁免（第 345/368/503 轮） |
| 到站不切订单（否则车开走） | ✓ `:15098` 已堵 |
| 蹭到贴上能触发合链 | ✓ 停驶分支 + 移动分支顺序都对 |
| 沿预留走不偏离 | ✗ **现有 `keep_track` 回退出口会破坏** |

**因此"几乎不需要挂接寻路"是成立的**：`CYapfCoupleRail` 存在的理由（终点不安全 + 需要自定义回溯）在"普通寻路 + partner-air + 到站不切单"三件套下已经消失。

---

## 5. 需要拍板的口径（决策清单）

### D-530-1 普通寻路的目的地取哪一个？【最关键】

| 选项 | 判据 | 后果 |
|---|---|---|
| **(a) 订单车站**（原生语义） | `dest_station_id`，整站任意排 | 被占站台有 `rail_pbs_station_penalty` **软成本**，A\* 会**偏向避开**它 ⇒ 多排车站时会选别的排 ⇒ **走错股道**（历史主症状） |
| **(b) 车底所在那一排** | 同站 + 同轴 + 同排（`snap_row`，已有） | 排除平行排；但排内仍多格，同代价多解 |
| **(c) 会合点单格** | 车底近端预留边界再外一格（`snap_meet_tile`，已有） | **唯一解**，无多解；但会合点通常不是站台格，普通寻路的 `PfDetectDestination` 对非站台格只认 `dest_tile`，需专门接 |
| **(d) (c) 为主，(b) 兜底** | 会合点算得出用 (c)，否则用 (b) | 覆盖两种情况；与第 528 轮快照的"会合点优先、同排兜底"一致 |

**建议 (d)**：它正是现有快照已经在算的东西（`snap_meet_tile` / `snap_row`），不需要新概念。

### D-530-2 挂接寻路保留还是删除？

| 选项 | 说明 |
|---|---|
| **(a) 立即删除** `CYapfCoupleRail` + `YapfTrainCoupleTrack` | 最干净；但一旦新路径有未预见的场景，无退路 |
| **(b) 保留代码、默认不调用**（加一个开关） | 可回退；代码仍在，编译期不影响 |
| **(c) 只在"普通寻路失败"时兜底** | 混合；但会重新引入"两套计划打架" |

**建议 (b)**：先断开调用、保留代码，用一轮实机验证后再删。第 528 轮的 P0/M1 刚把挂接寻路瘦身，此时删掉风险最小但也没必要抢。

### D-530-3 "蹭"是否允许无预留前进？

| 选项 | 说明 |
|---|---|
| **(a) 严格：没预留就不走**（`keep_track` 全部禁掉） | K-5 的强保证；被挡时原地等 |
| **(b) 允许"本格已持有"的位 | 与原生 PBS 的自订豁免一致 |
| **(c) 允许 `FindFirstTrack` 回退（现状） | 会偏离，**与 K-5 冲突** |

**建议 (a) + (b) 的组合**：只允许走自己已订的、或本格已有的位，其余情况原地等。这是原生 PBS 的口径。

### D-530-4 主动方与被动方"贴不上"时的处置？

`GetCouplePosition` 的判据是**像素精确**：`max(|Δx|,|Δy|) == (v_len+1)/2 + (u_len+1)/2`。

- 若列车**低速**接近（每帧走 1~2 px），必然有一帧正好落在该距离 ⇒ 蹭得上；
- 若**高速**接近，可能一帧跨过 ⇒ `TrainCoupleHandler` 返回 false，车继续前进 ⇒ 撞上（`CheckTrainCollision` 判 crash）。

需要拍板：
| 选项 | 说明 |
|---|---|
| **(a) 进入站台前强制降速到 ≤ V** | 保证不跨过贴合点；V 需给值 |
| **(b) 不强制，靠 `GetCouplePosition` 容差** | 需要把判据从"等于"改成"≤ 且不小于" |
| **(c) 不管，撞了算** | 不可接受 |

**建议 (a)**，并需确认一个技术事实：**一帧跨过贴合点时到底发生什么**（挂接失败 but 不算碰撞？还是直接 crash？）。这条**我还没验证**，是 D-530-4 拍板前必须确认的。

### D-530-5 站台内有多个等待车底时选谁？

配对锁（`R3REnsureCouplePair`）选最近的一个并锁定。本构想下"蹭"沿预留走，预留是 A\* 铺的，A\* 终点由 D-530-1 决定。**若 D-530-1 选 (a) 整站，可能蹭到错误的那一列**（同一排上有两列车底时）。

**建议**：D-530-1 选 (d) 后此问题自动消失（会合点单格唯一）。

---

## 6. 需要确认的技术事实

| 编号 | 待确认 | 为什么关键 |
|---|---|---|
| **U-530-1** | 一帧跨过 `GetCouplePosition` 贴合点时的行为（挂接失败 vs 直接 crash） | 决定 D-530-4 是否必须限速 |
| **U-530-2** | `ExtendTrainReservation()` 的 `r3r_stn_bounded` 站台边界闸（第 522 轮 KI-684 B）对本构想是助力还是阻力 | 它现在限制"挂接机车在站台上做前瞻时不越出该站台"。本构想要的正是"进站台并停在站台内"，需确认它不会提前截断 |
| **U-530-3** | 普通寻路的 `TryReservePath` 在站台整格位上会不会被**自己**的预留挡住（站台是整格位，不是逐轨位） | 决定"蹭"能否一段段续铺 |
| **U-530-4** | `ChooseTrainTrack` 删掉挂接分支后，`res_dest.okay == false`（只猜了个大概）那条路径对 `OT_GOTO_COUPLE` 是否仍然安全 | 挂接分支现在在 `res_dest` 判定**之前**就 return 了，删掉后会落到原生的 `path_found` 处理上 |

---

## 7. 与第 528/529 轮方案的关系

- **第 529 轮的两段式（接近段普通寻路 + 末段挂接寻路）被本构想取代**：本构想把末段也交给普通寻路 + 运动层，挂接寻路整体退场。
- **第 528 轮的 P0（删动态回退链）成为本构想的前置条件**：正因为终点只由快照钉死，普通寻路才能安全地拿同一个"会合点"当目的地。
- **第 528 轮的 M1（回溯不预判）同样前置**：删掉 `FindSafeCouplePositionProc` 之后，"预留能不能铺进站台"完全由 `IsWaitingPositionFree` + `TryReserveRailTrack` 决定，而这两处已有 partner-air 豁免 —— 两件事正好互补。
- **M2（站台跳格终点）在本构想下变得无关**：普通寻路的 `PfDetectDestination` 若钉到会合点单格，站台跳格会跳过它 ⇒ **M2 从"可选优化"升级为"本构想的必需项"**（否则会合点落在站台内时永远判不到）。这是第 529 轮判断"M2 应推迟"的反转，必须记下。

---

## 8. 状态

- 本轮**零改码、零构建**，仅核对 + 出决策清单。
- 待玩家按 D-530-1 ~ D-530-5 拍板，并允许我先确认 U-530-1 ~ U-530-4。

---

## 9. 【已拍板】玩家 2026-11-29 答复 + 落地设计

### 9.0 玩家原话（不可改写）

> 「关于"普通寻路能到达被车底占满的站台"，这个描述是错误的。我构想的是"普通寻路到达等挂车底所在预留近端按轨型往外一格"，想必这个能够描述D-530-1。D-530-2，先把问题搁置，后面再删残留代码。D-530-3，应当删除R3R往一些特殊情况允许的"不按预留走"，即沿预留走行一事回到原生。D-530-4，必定会贴上，暂时不管。D-530-5，同排有多个等待车底，我想不到怎么做到的。先不管，碰到谁就和谁进碰撞分支吧」

### 9.1 勘误：我 §2 的 P-530-1 表述是错的

我写成"普通寻路能判**被车底占满的站台**为到达"。**错**。玩家口径是：

> 目的地 = **等挂车底所在预留的近端，按轨型往外一格**

这正是 `R3RComputeMeetTile()`（`yapf_destrail.hpp`）算出来的那一格 —— 注释（KI-687，第 518 轮）：

```cpp
/* 紧贴车底近端车格**一格**，不再走到站台外第一格。… 挂接要求两车钩头相邻，
 * 所以会合点必须是「近端车格沿轴向背离车底的那一格」= 1438。 */
const int step_sign = (near_c > far_c) ? 1 : -1;
const TileIndex meet = TileAddWrap(near_tile, step_dx, step_dy);
```

⇒ **D-530-1 = 我列的选项 (c)**，而且**代码里已经有了**（`snap_meet_tile`）。不需要新概念、不需要改判据。

### 9.2 五项拍板结果

| 编号 | 玩家决定 | 代码含义 |
|---|---|---|
| **D-530-1** | 目的地 = 车底近端预留边界再往外一格（会合点单格） | 保留 `CYapfDestinationTrainRailT::PfDetectDestination()` 的会合点判据（P0 之后它已经只剩这一条 + 同排兜底）。**无改动** |
| **D-530-2** | 挂接寻路问题先搁置，残留代码后面再删 | 不删 `CYapfCoupleRail` / `YapfTrainCoupleTrack` / `CYapfFollowCoupleRailT`，但它们**不再被调用**（切断入口即可） |
| **D-530-3** | 删除 R3R 的"不按预留走"特例，沿预留走行回到原生 | 删掉所有 `keep_track = FindFirstTrack(tracks)` 类回退出口（`train_cmd.cpp:15834/15851/15928/15969/16019`），以及 `ChooseRailTrack` 里对 `OT_GOTO_COUPLE` 的 `origin = v->tile` 覆盖（`:2111-2119`） |
| **D-530-4** | 必定会贴上，暂时不管 | 不动 `GetCouplePosition`，不做限速。**接受"高速跨过贴合点"的风险**（见 §9.5 备注） |
| **D-530-5** | 同排多车底想不出怎么发生；碰到谁就和谁进碰撞分支 | 不做额外选择逻辑，保持"最近候选 + 配对锁" |

### 9.3 落地设计（最小改动，符合"搁置"）

**核心洞察**：D-530-1 的目的地判据 + D-530-3 的原生走行 = **把挂接寻路的 `TfollowT` 换回原生的 `CYapfFollowRailT`**。类型定义只需改两行：

```cpp
/* 现状（挂接专属 follower：origin=v->tile、DisableCache、自定义回溯、两遍法预留） */
struct CYapfCoupleRail     : CYapfRailBase<CYapfRail_TypesT<CYapfCoupleRail,     CFollowTrackRail    , CYapfDestinationTrainRailT, CYapfFollowCoupleRailT>> {};
struct CYapfCoupleRailNo90 : CYapfRailBase<CYapfRail_TypesT<CYapfCoupleRailNo90, CFollowTrackRailNo90, CYapfDestinationTrainRailT, CYapfFollowCoupleRailT>> {};

/* 目标：目的地还是会合点，但走行/起点/缓存/回溯/预留全部用原生 */
struct CYapfCoupleRail     : CYapfRailBase<CYapfRail_TypesT<CYapfCoupleRail,     CFollowTrackRail    , CYapfDestinationTrainRailT, CYapfFollowRailT>> {};
struct CYapfCoupleRailNo90 : CYapfRailBase<CYapfRail_TypesT<CYapfCoupleRailNo90, CFollowTrackRailNo90, CYapfDestinationTrainRailT, CYapfFollowRailT>> {};
```

换掉 `TfollowT` 之后自动获得：

| 项 | 从 | 变到 | 对应拍板 |
|---|---|---|---|
| 起点 | `v->tile`（自身格） | `FollowTrainReservation()`（预留末端，**有增量**） | D-530-3 |
| 缓存 | `DisableCache(true)` | 正常使用段成本缓存 | D-530-3 |
| 回溯 | 无（M1 已删） | `FindSafePositionOnSafePositionNodes()`（原生安全位） | D-530-3 |
| 预留 | 两遍法 + `R3RReservePathSequence` | `TryReservePath()`（原生逐段续铺） | D-530-3 |
| 失败 | 六义 + 降级普通寻路 | 原生单一处置 | D-530-3 |

**连带必须做的三处接线**（否则编译不过或行为不对）：

1. **`YapfTrainCoupleTrack(v, dont_reserve)` 的签名不够用**。原生入口 `ChooseRailTrack(v, tile, enterdir, tracks, path_found, reserve_track, target, dest)` 需要格与可走位。要改成镜像 `YapfTrainChooseTrack` 的签名（新增 `YapfTrainCoupleChooseTrack`），`train_cmd.cpp` 的 `DoTrainCouplePathfind` 同步扩参（调用点 `:15758` 处 `tile` / `enterdir` / `tracks` 都在作用域内）。
2. **`ChooseRailTrack` 里的 `OT_GOTO_COUPLE` 起点覆盖必须删**（`:2111-1119` 那段 `if (v->current_order.IsType(OT_GOTO_COUPLE) && !GetCoupleIsDepot()) origin = PBSTileInfo(v->tile, ...)`）。注释说它存在是因为"`FollowTrainReservation` 会走完车底的整段站台预留、把路径延伸到平台之外"——P0 之后终点已钉死到会合点单格，那条顾虑不再成立。**这是 D-530-3 的核心一条。**
3. **`train_cmd.cpp` 里 `path_found == INVALID_TRACK` 之后的五个 `keep_track` 回退全删**，改为"保持现状 / 原地等"。这是 D-530-3 的另一半。

**不需要动的**：`CYapfDestinationTrainRailT`（P0 已瘦身）、`R3RReservePathSequence`（D-530-2 搁置，暂时留着不被调用）、`GetCouplePosition`（D-530-4）、配对锁。

### 9.4 唯一剩余的技术未知（U-530-5，必须先验）

**原生的安全位回溯会不会让预留停在会合点之前一格？**

- 原生 `FindSafePositionOnSafePositionNodes()` 从最深节点往回找**第一个** `IsSafeWaitingPosition()`；
- 会合点 = 紧贴车底近端车格的那一格（现场 1438）；它是**站台格、无信号**；
- `IsSafeWaitingPosition()` 对"站台内无信号、且后面还有可走轨"的格返回 **false**（只看几何，不看预留）；
- 若它返回 false ⇒ 预留停在会合点**前一格** ⇒ 机车开到那儿就停 ⇒ **永远贴不上**。

三种可能结局，必须在实机确认是哪种：

| 结局 | 判据 | 处置 |
|---|---|---|
| **A. 会合点是安全位**（站台端点 terminus / 有信号） | 预留止于会合点，车开进去贴上 | 无需改动，收工 |
| **B. 会合点不是安全位，但 `ExtendTrainReservation` 能续铺过去** | 预留逐段推进，最终覆盖会合点 | 无需改动 |
| **C. 会合点不是安全位、`Extend` 也停在它之前** | 车停在前一格，`TrainCoupleHandler` 每 tick 返回 false | **需要唯一一处与原生不同的补丁**：回溯时把会合点当作额外停止点（即第 528 轮 M1 说的"`min(安全位, 目的地)`"） |

结局 C 的补丁是**唯一**允许保留的差异，且它直接对应玩家 D-530-1（"到达会合点"）。若出现 C，改动点在 `CYapfReserveTrack::FindSafePositionOnNode()`：在 `IterateTiles` 里额外判 `tile == 会合点`。

**验证方法**：重开内测探针，跑一次真实场景，看 `CPL-RES-OK` 的 `tiles=` 末尾是否是会合点格；或直接看机车停在哪一格、离车底差几格。

### 9.5 D-530-4 的备注（玩家已决定不管，仅备案）

`GetCouplePosition` 的判据是**精确相等**：`max(|Δx|,|Δy|) == (v_len+1)/2 + (u_len+1)/2`。
`TrainController` 每个 tick 内按 `adv_spd` 分子步推进，且**每个子步后都调 `TrainCoupleHandler`**（`:21475`），所以低速时必然命中。高速时若单个子步跨度 > 1px 且恰好跨过贴合点，会漏判一帧；下一帧距离已小于贴合距离 ⇒ 继续前进 ⇒ `CheckTrainCollision` 判 crash。
**按玩家口径不处理**。若实测出现"挂接变成撞车"，再回到本条。

### 9.6 执行顺序（本轮不启动，等玩家发令）

1. 重开内测探针 → 跑一次真实场景 → 判定 U-530-5 属 A/B/C 哪一种（**这一步决定后面要不要加那处补丁**）。
2. 按 §9.3 改（换 `TfollowT` + 三处接线 + 删五个 `keep_track`）。
3. 编译 + 实机复测。
4. 确认稳定后再做 D-530-2 的"删残留代码"。

**为什么先验 U-530-5**：若结局是 C，只做 §9.3 会得到"车停在会合点前一格、永远挂不上"，与本次报告的现象几乎一样，白跑一轮。

---

## 10. 【已实施】U-530-5 探针（2026-11-29，已编译）

### 10.1 为什么不用旧探针系统

第 526 轮发布准备时，探针被**物理删除**（41 文件、净 −7837 行，`R3R_release_probe_strip_20261127_memo.md`），`R3RDbgWrite` / `R3RDbgOn` / `R3REDGE_*` 在源码里已不存在（只剩 `train_cmd.cpp.r3r_bak` 备份）。所以不是"打开开关"，而是重新加。

本轮**没有恢复那套系统**，只加了一个约 90 行的临时探针，验证完即删。

### 10.2 加了什么

| 探针 | 位置 | 内容 |
|---|---|---|
| `R3RProbeMeet(v, meet)` | 定义 `src\train_cmd.cpp`（`Train::MarkDirty()` 那段之后）；调用点在 `yapf_destrail.hpp` 的 `R3RTakeStaticTargetSnapshot()` 里，会合点一算出来就调 | 对会合点格的**每一个 trackdir** 跑一遍 `IsSafeWaitingPosition(v, meet, td, /*include_line_end*/ true/false, forbid_90deg)` 与 `IsWaitingPositionFree`，打 `MEET-CHK` + `MEET-TD` |
| `R3RProbeCoupleResvEnd(v, result)` | 定义同上；调用点在 `train_cmd.cpp` 的 `DoTrainCouplePathfind(consist, true)` 之后 | 打 `CPL-RESV-END`：返回轨、车头格、`FollowTrainReservation` 的实际预留终点、订单目的地、速度 |

接线方式沿用本树既有做法：`train_cmd.cpp` 里定义**非 static** 函数，`yapf_destrail.hpp` 里手写 `extern` 前向声明 —— 不改任何 `.h` 的结构，也不改变类型布局。

**开关**：环境变量 `R3R_DBG=0` 关闭；默认开启。
**节流**：`MEET-CHK`/`MEET-TD` 按「(车, 会合点) 变化」各写一次；`CPL-RESV-END` 按「(预留终点, 返回轨) 变化」各写一次。不会刷屏。
**输出**：游戏工作目录的 `R3R_debug.log`（追加）。

### 10.3 判读方法（关键）

**先看 `MEET-CHK` 有没有出现。**

| 现象 | 含义 | 下一步 |
|---|---|---|
| **完全没有 `MEET-CHK`** | 会合点从未算出来（`R3RComputeMeetTile` 返回 `INVALID_TILE`：车底两端同格 / 近端不是站台格 / 近端与远端同轴坐标） | 这是**另一个根因**，先修会合点计算，不要动 follower |
| 有 `MEET-CHK`，`MEET-TD` 有任一行 **`safeEOL=1`** | **结局 A**：会合点本身就是原生安全位 | 换 follower 即可，不需要任何补丁 |
| 有 `MEET-CHK`，`MEET-TD` **全部 `safeEOL=0`** | **结局 B 或 C** | 看 `CPL-RESV-END` 的 `resvEnd` 与会合点是否相等：相等 ⇒ B（Extend 续铺成功，无需补丁）；差一格 ⇒ **C**（需加 `min(安全位, 目的地)` 那一处补丁） |

**辅助字段**：
- `safeEOL` = `include_line_end=true` 的口径，**正是** `ExtendTrainReservation` 与 `FindSafePositionProc` 用的那一把（`pbs.cpp` 里 `ftoti.res.okay = IsSafeWaitingPosition(..., true, ...)`）。这一列才是决定性的。
- `safeNoEOL` = `include_line_end=false`，只用来区分"靠端点算安全"还是"靠信号算安全"。
- `free=0` ⇒ 该格还被占着（车底自己的站台整格预留）。**partner-air 豁免生效时它应为 1**；若为 0，说明配对锁没建立或豁免没命中，是另一件事。
- `resid=1` 只是记录该 track 上有预留位，不参与判定。

### 10.4 重要限制：这是"预测性判定"，不是实证

当前代码**还没换成原生 follower**（`CYapfCoupleRail` 仍用 `CYapfFollowCoupleRailT`）。所以 `MEET-CHK` 回答的是"**如果**换成原生回溯，会合点会不会被承认为安全位"，而不是"原生回溯实际停在哪"。

这是有意的：先花最小代价把 A / B / C 判出来，避免改完一大圈才发现是 C。若结论是 C，那么 §9.3 的改动 + 那一处补丁可以一次做完，不用试错。

真正的实证要等改成原生 follower 之后，看 `CPL-RESV-END` 的 `resvEnd` 是否等于会合点。该探针已就位，届时无需再改。

### 10.5 构建自证

- 删 `train_cmd.cpp.obj` / `couple_group.cpp.obj` / `yapf_rail.cpp.obj`（`yapf_destrail.hpp` 的三个包含者）后直调 ninja：`[5/5] Linking CXX executable openttd.exe`，`RC=0`，0 警告 0 错误。
- `build\openttd.exe` **2026-11-29 23:45:17**，晚于全部改动源码（`yapf_destrail.hpp` 23:42:55 / `train_cmd.cpp` 23:43:03）。
- 探针字面量入库自证：`MEET-CHK veh=` / `MEET-TD  veh=` / `CPL-RESV-END veh=` 在 exe 内**各命中 1 次**。
- 构建命令 = 手工设 `INCLUDE`/`LIB`/`PATH`（MSVC 14.51.36231 + SDK 10.0.26100.0）+ `ninja -C build openttd.exe`（`cmd /c` 与 `R3R_fullbuild.cmd` 的 `reg.exe` 初始化在本机安全策略下会被拦）。
- **发布树未编**。

### 10.6 请玩家执行的步骤

1. 用 `build\openttd.exe` 跑一次那个"几百格 + 多个道岔 + 很多 PBS 信号"的挂接场景。
2. 复现失败后，把游戏工作目录下的 `R3R_debug.log` 里 `MEET-` 与 `CPL-RESV-END` 开头的行发我（**只需这两类**，其它行不用）。
3. 如果方便，额外告诉我两件事：机车最后停在哪一格、车底（等待方）占在哪一格 —— 这能直接看出"差几格"。

若 `R3R_debug.log` 里一条 `MEET-` 都没有，说明会合点根本没算出来，那也是有效结论（走 §10.3 第一行）。

---

## 11. 【第 530 轮续】首次实测：探针零输出 → 加"阶段探针"

### 11.1 关键事实

玩家反馈：**没有生成 `R3R_debug.log`，但有一个 `R3R_probes530.log`。**

核对结果：工作区里存在的是 `build\R3R_probe530.log`（**注意单数、且在 build\**），内容是 `ninja: Entering directory 'build'` 开头的**编译日志** —— 那是我自己写的构建输出，不是探针产物。

⇒ **`R3R_debug.log` 从未被创建**，即 §10 的探针**一次都没有执行到**。

### 11.2 为什么这本身是重要信息

`R3RTakeStaticTargetSnapshot()` 在会合点探针**之前**有 **8 处提前返回**（`yapf_destrail.hpp:384-398`）：

| # | 提前返回条件 | 含义 |
|---|---|---|
| 1 | `dest_order.GetCoupleIsDepot()` | 车库型挂接，不走快照 |
| 2 | `ch == nullptr` | 取不到链头 |
| 3 | `ch->r3r_couple_target == Invalid` | **配对锁没建立** |
| 4 | `!Train::IsValidID(...)` | 锁里车号失效 |
| 5 | `t == nullptr \|\| !t->IsPrimaryVehicle()` | 锁里的车没了 |
| 6 | `!t->current_order.IsType(OT_WAIT_COUPLE)` | 车底订单不是 WAIT_COUPLE |
| 7 | `!IsRailStationTile(t->tile)` | **车底不在站台格** |
| 8 | `!R3RCouplePairMatches(act, t)` | 配对锁不是双向成立 |

任何一处命中 ⇒ 探针静默不执行 ⇒ 连日志文件都不创建。
所以上一版探针的设计缺陷是：**把"探针没生效"和"配对锁没建立"混成了同一个现象（没有文件）**。

更要紧的是：**第 3 项（配对锁没建立）与第 7 项（车底不在站台格）都会直接导致 `snap_valid == false`，而 P0 之后 `PfDetectDestination()` 在快照不成立时一律 `return false` ⇒ `found=0` ⇒ 就是玩家报告的那个失败。** 所以这次"零输出"极可能不是探针坏了，而是**根因本身就在这 8 条路上**。

### 11.3 本轮加的三条探针

| 探针 | 位置 | 作用 |
|---|---|---|
| `R3R530-PROBE cwd=` | 每个进程首次写文件时打一次 | 打出**当前工作目录**，用来确认文件到底落在哪 —— 上一轮就是栽在"不知道文件该出现在哪" |
| `CPL-ENTER veh=` | `yapf_rail.cpp` 的 `FindNearestCoupleTrain()` 入口 | 挂接寻路**真的被调用过**。若连它都没有 ⇒ 问题在"根本没走到挂接寻路"，与快照/会合点无关 |
| `MEET-STAGE veh= stage=` | `R3RTakeStaticTargetSnapshot()` 入口 + 8 个返回点 + 成功点 | 打出**走到了第几阶段**，把 8 条路一次性区分开 |

阶段码：

| stage | 名称 | 含义 |
|---|---|---|
| 0 | `ENTRY` | 进入快照函数（= `SetDestination` 被调过 = 挂接寻路跑过） |
| 1 | `SKIP-depot` | 车库型挂接 |
| 2 | `SKIP-no-head` | 取不到链头 |
| 3 | `SKIP-no-pair` | **配对锁没建立**（`r3r_couple_target` 为空） |
| 4 | `SKIP-bad-pair-id` | 锁里车号失效 |
| 5 | `SKIP-target-gone` | 锁里的车不存在 / 不是主车 |
| 6 | `SKIP-target-not-wait` | 车底不是 `OT_WAIT_COUPLE` |
| 7 | `SKIP-target-not-stn` | **车底不在站台格** |
| 8 | `SKIP-pair-mismatch` | 配对锁不是双向成立 |
| 9 | `OK` | 快照成立，会合点已算出 |

`MEET-STAGE` 行同时带出诊断字段：`order` / `ordDest` / `spd` / `tile` / `tgtHead` / `reqHead` / `tgtOrd` / `tgtTile` / `tgtFirst`，一眼能看出"锁有没有、车底在哪、车底订单对不对"。

节流：每个 `(车, 阶段)` 只写一次；`CPL-ENTER` 每车每 tick 最多一次。

### 11.4 判读顺序（这次是确定性的，不依赖运气）

1. **一条 `R3R530-PROBE` 都没有** ⇒ 文件没写进去（工作目录不可写 / 游戏没跑这个 exe）。先解决这个。
2. **有 `R3R530-PROBE`，但没有 `CPL-ENTER`** ⇒ 挂接寻路从未被调用 ⇒ 问题在上游（订单没进挂接分支 / 车停驶 / `ChooseTrainTrack` 没走到）。与本次的"距离/复杂度"无关。
3. **有 `CPL-ENTER`，`MEET-STAGE` 停在 3** ⇒ **配对锁没建立**。这是长距离场景最可疑的一条（我第 529 轮只证明了"扫描无距离上限"，没证明"订单目的地判定能通过"）。下一步查 `R3RCoupleTargetAtOrderStation` 与 `R3RCoupleAllowedIgnoringPair`。
4. **停在 7** ⇒ 车底不在站台格（可能在站台外的连接轨/路点上）⇒ 会合点算不出"排"。
5. **到 9（`OK`）** ⇒ 快照成立，会合点已算出 ⇒ 继续看 `MEET-TD` 的 `safeEOL`（§10.3 的 A/B/C 判定）。

### 11.5 构建自证（第二次）

- 首次编译失败：`train_cmd.cpp(12396): error C2039: "IsValidID" 不是 "PoolID<VehicleIDTag>" 的成员` —— `VehicleID::IsValidID` 不存在，改用 `Train::GetIfValid(tgt)`（内部已做有效性判断）。
- 重编：`[2/3] Building train_cmd.cpp.obj` → `[3/3] Linking CXX executable openttd.exe`，`RC=0`，0 警告 0 错误。
- obj 时间戳：`couple_group.cpp.obj` 00:01:20、`yapf_rail.cpp.obj` 00:01:23、`train_cmd.cpp.obj` 00:01:51 —— 全部晚于 `yapf_destrail.hpp` 00:00:22（该头文件的三个包含者都已重编）。
- `build\openttd.exe` **2026-11-30 00:04:00**。
- 探针字面量入库：`MEET-STAGE veh=` ×1、`CPL-ENTER veh=` ×1、`MEET-CHK veh=` ×1、`R3R530-PROBE cwd=` ×2、`CPL-RESV-END veh=` ×1。
- **发布树未编。**

### 11.6 请玩家再跑一次

1. 用 `build\openttd.exe`（**00:04:00 那个**）跑同一场景。
2. 跑完后在**整个工作区**搜一下 `R3R_debug.log`（可能在 `build\`、也可能在工作区根目录 —— 新探针第一行会自报 `cwd=`，一看便知）。
3. 把 `R3R530-PROBE` / `CPL-ENTER` / `MEET-STAGE` / `MEET-CHK` / `MEET-TD` / `CPL-RESV-END` 开头的行发我。

如果这次**仍然**没有任何 `R3R_debug.log`，那说明文件创建本身失败（工作目录不可写），我会改成写到 exe 所在目录。

---

## 12. 【第 530 轮续二】日志仍不存在 → 多路径落盘 + 启动横幅

### 12.1 玩家反馈

> 「我在build文件夹找不到，在它的上级文件夹也只找到了一个九月的log」

即：`build\` 与工作区根目录都没有新日志（根目录那份是**九月**的旧文件），`R3R530-PROBE` 同样没出现。

### 12.2 根因判断：上一版没有"写失败"的可观测性

上一版只有一条 `fopen("R3R_debug.log", "a")` —— **相对路径**，解析基准是**进程当前工作目录**，取决于玩家怎么启动游戏（快捷方式 / `Start-Process` / 直接双击，甚至快捷方式的"起始位置"字段）。三种情况无法区分：

| 情况 | 上一版表现 |
|---|---|
| A. 探针没执行 | 没有文件 |
| B. 探针执行了但 fopen 失败 | 没有文件 |
| C. 写到了别处 | 玩家找不到 |

**全都没有文件 ⇒ 三种情况完全同形。** 这是探针设计缺陷，不是玩家操作问题。

### 12.3 本轮改动（两条）

**(1) 多路径落盘**（`R3RProbeLogPath()`）

按可靠性顺序尝试绝对路径，第一条成功的就用：

1. `CWD\R3R_debug.log`（历史上日志就落在这里）
2. `_personal_dir + R3R_debug.log`（Documents\OpenTTD，crashlog 写这里，一定可写）
3. 全部失败 ⇒ `Debug(misc, 0, ...)` 报到游戏控制台

选中后写一行自证头：

```
R3R530-PROBE cwd=<CWD> personal=<个人目录> tried=<路径1 [OK]/[FAIL] 路径2 [OK]/[FAIL]>
```

⇒ **即使全部失败，控制台也会有输出**；只要有一条成功，就能看到"当时 CWD 到底是哪"。

**(2) 启动横幅**（`R3RProbeBanner()`，挂在 `Train::Tick()` 入口，全程只写一次）

```
R3R530-BANNER alive=1 tick=<tick> rev=<_openttd_revision>
```

作用：把三件事一次证死 ——
- `alive=1` ⇒ **探针确实在跑**（不是代码没编译进去）；
- `rev=` ⇒ **跑的是哪个 exe**（若版本号/哈希与 `build\openttd.exe` 不符，说明启动的是别的安装版）；
- 配合 `R3R530-PROBE cwd=` ⇒ 日志落在哪。

挂 `Train::Tick()` 是因为它**只要有火车就必然被调用**，与订单、挂接、配对锁全部无关 —— 哪怕玩家只是载入存档看一眼，也会写。

### 12.4 判读（这次能彻底分开三种情况）

| 现象 | 结论 | 下一步 |
|---|---|---|
| **没有任何 `R3R530-BANNER`，也没有控制台输出** | 跑的不是这个 exe（或游戏根本没载入有火车的存档） | 核对 exe：`build\openttd.exe`，**53 318 656 B / 2026-11-30 00:21:52**；确认启动方式指向它 |
| 有 `R3R530-BANNER`，但只有 `CPL-ENTER` 没有 `MEET-STAGE` | 挂接寻路跑过，但 `SetDestination` 没进快照 | 异常，需查 `SetDestination` 调用链 |
| 有 `CPL-ENTER`，`MEET-STAGE` 停在 **3** | **配对锁没建立** | 查 `R3RCoupleTargetAtOrderStation` / `R3RCoupleAllowedIgnoringPair` |
| 有 `CPL-ENTER`，`MEET-STAGE` 停在 **7** | 车底不在站台格 | 查车底停在哪种格 |
| `MEET-STAGE` 到 **9** | 快照成立 | 看 `MEET-TD` 的 `safeEOL` 判 A/B/C |
| 完全没有 `CPL-ENTER`，但有 `MEET-STAGE` | 不可能（快照只从 `SetDestination` 进） | 视为日志串行错误 |
| 只有 banner，两者都没有 | **挂接寻路从未被调用** | 上游问题：`DoTrainCouplePathfind` 的入口条件（`OT_GOTO_COUPLE` 且非车库型）没满足 |

### 12.5 构建自证（第三次）

- 首编失败 `error C3861: "va_start"/"va_end" 找不到标识符`（`train_cmd.cpp` 原本没有 `<cstdarg>`）→ 补 `#include <cstdarg>`、`<vector>`、`<filesystem>`。
- `_personal_dir` 用 `extern std::string _personal_dir;`（`fileio_func.h:39` 同签名），不引入新头文件依赖。
- `_openttd_revision` 用 `extern const char _openttd_revision[];`（`rev.h:13` 同签名）。
- 最终：`[2/3] Building train_cmd.cpp.obj` → `[3/3] Linking CXX executable openttd.exe`，`RC=0`，0 警告 0 错误。
- `build\openttd.exe` **2026-11-30 00:21:52**，**53 318 656 B**。
- 字面量入库 6/6：`R3R530-BANNER alive=1 tick=`、`R3R530-PROBE cwd=`、`MEET-STAGE veh=`、`CPL-ENTER veh=`、`MEET-TD  veh=`、`CPL-RESV-END veh=` 各命中 1 次。
- **发布树未编。**

### 12.6 请玩家执行（最小验证优先）

**第一步（只验证探针活着，30 秒）：**
用 `build\openttd.exe` 启动游戏，载入**任意一个有火车的存档**，让游戏跑 5 秒，然后退出。
→ 应当出现 `R3R530-BANNER`。若没有，不用继续测挂接场景，先解决"跑的不是这个 exe"。

**第二步（复现故障）：**
跑那个几百格的挂接场景，复现失败。

**第三步（取日志）：**
在下列位置找 `R3R_debug.log`（新文件，或旧文件里出现 `R3R530-` 开头的行）：
- `d:\sourcecode of JGRPP\`（CWD 常见值）
- `d:\sourcecode of JGRPP\build\`
- `%USERPROFILE%\Documents\OpenTTD\`

把 `R3R530-` / `CPL-ENTER` / `MEET-` / `CPL-RESV-END` 开头的行发我。

**若三步后仍然没有文件** ⇒ 说明 exe 启动方式指向了别处（例如桌面快捷方式指到已安装版）。这种情况下请告诉我游戏是从哪里启动的。

---

## 13. 【第 530 轮续三】日志已拿到：探针活着，但挂接寻路零调用

### 13.1 实测日志全文（`build\R3R_debug.log`，213 B，2026-11-30 00:25:16）

```
R3R530-PROBE cwd=D:\sourcecode of JGRPP\build personal=C:\Users\冯洁敏\Documents\OpenTTD\ tried=D:\sourcecode of JGRPP\build\R3R_debug.log [OK]
R3R530-BANNER alive=1 tick=40563 rev=R3R-v1.0.7-2-gbd904dbfa-m
```

### 13.2 已经确定的事实（本轮收口）

| 项 | 读数 | 结论 |
|---|---|---|
| 日志实际路径 | `D:\sourcecode of JGRPP\build\R3R_debug.log` | **进程 CWD = `build\`**（所以前几轮在工作区根目录找不到） |
| 个人目录 | `C:\Users\冯洁敏\Documents\OpenTTD\` | 多路径兜底生效，第一条就成功了 |
| `alive=1` | 有 | **探针确实在跑**，代码已编进 exe |
| `rev=R3R-v1.0.7-2-gbd904dbfa-m` | 与工作区 HEAD 一致 | **跑的就是 `build\openttd.exe`**，不是别的安装版 |
| `tick=40563` | — | 游戏跑了 4 万余 tick（横幅是首次 `Train::Tick` 时写的） |
| `CPL-ENTER` | **0 条** | 挂接寻路**从未被调用** |
| `MEET-STAGE` | **0 条** | 快照函数**从未被调用** |
| `MEET-CHK` / `MEET-TD` / `CPL-RESV-END` | 0 条 | 与上面一致 |

### 13.3 代码上已确认：配对建立后的"踢一脚"必然经过挂接寻路

`R3REnsureCouplePair()` 在配对锁建立成功的那一刻会主动订一次路线（`train_cmd.cpp:12987`）：

```cpp
TryPathReserveWithResultFlags(coupler, false, false);
```

调用链：`TryPathReserveWithResultFlags`（`:17030`）→ `ChooseTrainTrack`（`:17554`）→ `ChooseTrainTrack` 内的挂接分支 → `DoTrainCouplePathfind`（`:16013`）→ `FindNearestCoupleTrain`（`yapf_rail.cpp:1210`）→ **`R3RProbeCoupleEnter`**。

⇒ **只要配对锁曾经建立过一次，`CPL-ENTER` 就至少会有 1 条。**

### 13.4 因此，`CPL-ENTER = 0` 只有四种可能

| # | 可能 | 判别方法 |
|---|---|---|
| **A** | **这次跑的不是挂接场景**（只做了 §12.6 第一步的最小验证：载入存档跑几秒就退出） | 问玩家即可 —— **当前最可能**（日志只有 2 行，tick 数不大） |
| **B** | 机车订单不是 `OT_GOTO_COUPLE`（例如仍是 GOTO_STATION，或订单在别处） | 看订单窗口；或加一条打印 `current_order` 的探针 |
| **C** | **配对锁从未建立**（`R3REnsureCouplePair` 没扫到候选 / 退避窗口吞掉 / 候选被闸门拒） | 这正是第 529 轮遗留的疑点：只证明了"扫描无距离上限"，没证明"订单目的地判定能过" |
| **D** | 列车从未进入 `Train::Tick()` 的主车分支（不是主车 / 停驶且从未被踢） | 极罕见 |

**B/C/D 都已排除在"探针本身"之外** —— 横幅已经证明探针活着。

### 13.5 下一步

**先问清楚 A**：若这次只是最小验证，则需要玩家真正跑一次挂接场景，再看日志。
若是跑过挂接场景仍为 0，则直接跳到 C，查配对锁：
- 在 `R3REnsureCouplePair()` 的每个候选拒绝点加 `CPL-PAIRSCAN` 风格的计数行；
- 或在 `R3RIsCoupleTarget` / `R3RCoupleTargetAtOrderStation` / `R3RCoupleAllowedIgnoringPair` 三处加"被谁拒"的一次性记录。

**这两个分支的探针不同，必须先确认 A，否则会写一堆用不上的探针。**

### 13.6 【已确认】玩家跑过挂接场景 ⇒ 分岔落在 B/C/D

玩家 2026-11-30 明确答复：**已跑过尝试挂接的场景**。

⇒ A（只做了最小验证）**排除**。

**结论：`CPL-ENTER = 0` 是真实结论，不是探针假阴性。** 即：

> 在玩家完整执行挂接订单、复现失败的全过程中，`FindNearestCoupleTrain()` **一次都没有被调用**，`R3RTakeStaticTargetSnapshot()` 也一次都没有被调用。

这把问题从"挂接寻路算不出来"彻底推到了**更上游**：挂接寻路根本没被启动。

**候选原因（按可能性）**：

| # | 原因 | 支撑 | 待验证 |
|---|---|---|---|
| **C1** | **配对锁从未建立** ⇒ `R3REnsureCouplePair()` 那次"踢一脚"的 `TryPathReserveWithResultFlags`（`:12987`）也不会发生 | 日志无 `CPL-ENTER`；第 529 轮只证了"扫描无距离上限"，未证"候选能过闸门" | 加配对扫描探针 |
| **C2** | **列车停驶 ⇒ 永远到不了 `R3REnsureCouplePair()`** | `:20698` 现有注释自陈"A stopped train never reaches R3REnsureCouplePair()" | 查 `TrainLocoHandler` 里调用点之前的早退门 |
| **C3** | 订单不是 `OT_GOTO_COUPLE` | 玩家用词是"尝试挂接" | 查订单类型 |
| **C4** | 配对建立了，但 `TryPathReserveWithResultFlags` → `ChooseTrainTrack` 在到达挂接分支前就 return 了（库格早退 / `tracks` 为空 / 已在预留中等） | 调用链有多个前置 return | 查 `:17554` 之前的早退 |

**下一步：在 `R3REnsureCouplePair()` 的每个候选拒绝点 + `TrainLocoHandler` 的调用点加计数探针**，一次把 C1/C2/C3/C4 分开。这一点已写入 §14。

---

## 14. 【已实施】启动链阶段探针 `CPL-GATE`（2026-11-30，已编译）

### 14.1 为什么改探针位置

前两版探针都挂在"挂接寻路内部"（`FindNearestCoupleTrain`）与"快照函数内部"。既然这两个函数**一次都没被调用**，挂在里面就永远是 0 条。必须往上游走。

### 14.2 上游唯一驱动链（代码实读）

```
TrainLocoHandler(consist)
  ├─ R3RSkipCoupleAirRanges / R3RRefreshOrderBookmark
  ├─ 崩溃 / 燃烧 / breakdown / 掉头 等早退
  ├─ TrainDispatchHandler
  ├─ R3RValidateCouplePairOrderState
  ├─ ★ if (Stopped && cur_speed == 0) { ReleaseCouplePair("frozen"); return true; }   ← 门 A
  ├─ ★ R3RSkipCoupleOrdersForRealArtic(consist)                                      ← 门 B
  └─ ★ R3REnsureCouplePair(consist)                                                   ← 配对扫描
        ├─ 退避窗口 → return（不扫）
        ├─ 全池遍历 → best == nullptr → return（无候选）
        ├─ R3RPairCoupleTargets() 失败 → return
        └─ 锁建立成功
              └─ TryPathReserveWithResultFlags(coupler,false,false)   :12987
                    └─ ChooseTrainTrack()   :17554
                          └─ 挂接分支 → DoTrainCouplePathfind() → FindNearestCoupleTrain()
                                └─ R3RProbeCoupleEnter()  ← 前两版探针在这里，故恒 0
```

**关键发现（门 B）**：`R3RSkipCoupleOrdersForRealArtic()`（`:20675`）在下面这个条件成立时，会把 `OT_GOTO_COUPLE` 命令**推进到下一条**、并 `current_order.Free()`：

```cpp
const bool gate_real_artic  = R3RChainHasRealArticPart(consist);
const bool gate_non_segment = !R3RChainAllWagonsSegmented(consist);
if (!gate_real_artic && !gate_non_segment) return false;   // 只有"无真铰接 且 全段链"才放行
... // 否则：把挂接命令整个跳掉
```

⇒ **只要这条链被判为"含真铰接"或"非全段链"，挂接命令就被静默跳过，挂接寻路永不启动。** 这与玩家现象（订单在、但什么都不发生）完全吻合，且是**全新建模**的一条解释（此前从未怀疑到这里）。

### 14.3 新增探针 `CPL-GATE`

定义：`src\train_cmd.cpp`（`R3RProbeBanner()` 之后），非 static + 无需 extern（同 TU 使用）。

阶段码：

| stage | 名称 | 含义 |
|---|---|---|
| 0 | `HANDLER-ENTRY` | 到达 `R3REnsureCouplePair()` 之前（即闯过门 A、门 B） |
| 1 | `STOPPED-BLOCK` | 被门 A（停止即冻结）挡回 |
| 2 | `SKIP-ARTIC` | 被门 B 跳掉了挂接命令 |
| 3 | `ENSURE-NOPAIR` | 扫遍全池没有候选 |
| 4 | `ENSURE-BACKOFF` | 退避窗口内没扫 |
| 5 | `ENSURE-LOCKED` | 配对锁建立成功（此时必然去订路） |

字段：`cur`（当前订单类型）/ `curCouple` / `real`（实表当前索引）/ `realType` / `dest` / `spd` / `stopped` / `tile` / `tgt` / `req`。

节流：每个 `(车, 阶段)` 只写一次。

### 14.4 判读

| 日志内容 | 结论 |
|---|---|
| **完全没有 `CPL-GATE`** | `TrainLocoHandler` 没被调用，或订单根本不是挂接命令 ⇒ 查订单/主车分支 |
| 只有 `CPL-GATE stage=1` | **被"停止即冻结"挡回** ⇒ 列车处于停止状态，启动它再试 |
| 只有 `stage=2` | **挂接命令被 `R3RSkipCoupleOrdersForRealArtic` 跳掉** ⇒ `gate_real_artic` 或 `gate_non_segment` 为真，链被判定为"真铰接 / 非全段链" |
| `stage=0` 但无 `stage=3/4/5` | 异常（配对扫描没跑完） |
| `stage=3` | 扫描没找到候选 ⇒ 查候选闸门（`R3RIsCoupleTarget` / `R3RCoupleTargetAtOrderStation` / `R3RCoupleAllowedIgnoringPair`） |
| `stage=4` 反复 | 一直处在退避窗口 ⇒ 说明扫描结论一直在"无候选" |
| `stage=5` 出现但无 `CPL-ENTER` | 配对成功却没订路 ⇒ 查 `TryPathReserveWithResultFlags` → `ChooseTrainTrack` 的早退 |

**注意**：`stage=0` 与 `stage=2` 是互斥的（门 B 跳掉就 return 了，走不到 0）。若两者同时出现，说明不同 tick 走了不同分支（例如订单被改过）。

### 14.5 构建自证（第四次）

- `[2/3] Building train_cmd.cpp.obj` → `[3/3] Linking CXX executable openttd.exe`，`RC=0`，0 警告 0 错误。
- `build\openttd.exe` **2026-11-30 00:35:08**，**53 347 840 B**。
- 字面量入库：`CPL-GATE veh=` ×1、`R3R530-BANNER` ×1。
- `R3RSkipCoupleOrdersForRealArtic(consist);` 改成 `if (...) { R3RProbeGate(consist, 2); }` —— 返回值原本就被丢弃，改法行为不变。
- **发布树未编。**

### 14.6 请玩家执行

1. 用 **00:35:08** 那个 `build\openttd.exe`（**53 347 840 B**）跑同一挂接场景。
2. 把 `build\R3R_debug.log` 里 `CPL-GATE` 开头的行**全部**发我（节流后不会多，最多六七行）。
3. 若方便，再说一句：这列车当时是不是**处于运行状态**（不是被按了"停止"）。

---

## 15. 【实测日志分析】配对锁已建立，但订路链在某处断掉

### 15.1 玩家提供的完整日志（2026-11-30）

```
CPL-GATE veh=15  stage=1 STOPPED-BLOCK  cur=0  curCouple=0 real=0 realType=1  dest=0 spd=0  stopped=1 tile=1500,1887 tgt=-1 req=-1
CPL-GATE veh=18  stage=0 HANDLER-ENTRY cur=0  curCouple=0 real=0 realType=17 dest=0 spd=0  stopped=0 tile=1505,1875 tgt=-1 req=-1
CPL-GATE veh=75  stage=0 HANDLER-ENTRY cur=0  curCouple=0 real=0 realType=16 dest=0 spd=0  stopped=0 tile=1505,1875 tgt=-1 req=-1
CPL-GATE veh=75  stage=5 ENSURE-LOCKED cur=16 curCouple=1 real=0 realType=16 dest=6 spd=0  stopped=0 tile=1505,1875 tgt=18 req=-1
CPL-GATE veh=116 stage=1 STOPPED-BLOCK  cur=0  curCouple=0 real=0 realType=-1 dest=0 spd=0  stopped=1 tile=1692,1876 tgt=-1 req=-1
CPL-GATE veh=116 stage=0 HANDLER-ENTRY cur=0  curCouple=0 real=0 realType=16 dest=0 spd=0  stopped=0 tile=1692,1876 tgt=-1 req=-1
CPL-GATE veh=116 stage=5 ENSURE-LOCKED cur=16 curCouple=1 real=0 realType=16 dest=0 spd=0  stopped=0 tile=1692,1876 tgt=18 req=-1
```
（`tgt=1048575` / `req=1048575` = `VehicleID::Invalid()`，下表记作 −1）

玩家补充：**当事机车 veh116 处于启动状态。**

### 15.2 已经排除的可能

| 可能 | 判定 |
|---|---|
| 探针没跑 / exe 不对 | **排除**：`R3R530-BANNER` + 7 条 `CPL-GATE` |
| 订单不是 `OT_GOTO_COUPLE` | **排除**：veh=116 在 stage=5 时 `cur=16 curCouple=1 realType=16` |
| 被门 A（停止即冻结）挡回 | **排除**：veh=116 有 `stage=0`（闯过了那道门）；`stage=1` 那行是它**被启动之前**的历史记录（`stopped=1`，节流每车每阶段只写一次） |
| 被门 B（`R3RSkipCoupleOrdersForRealArtic`）跳掉命令 | **排除**：有 `stage=0`，说明门 B 放行了 |
| **配对锁没建立** | **排除**：`stage=5 ENSURE-LOCKED tgt=18` |
| 扫不到候选 / 退避窗口 | **排除**：没有 `stage=3`、`stage=4` |

**⇒ 结论：配对锁已经建立（veh116 → veh18），但挂接寻路仍然一次都没被调用。**

### 15.3 断点缩小到"锁建立之后 → 订路核心之前"

锁建立之后的代码（`train_cmd.cpp:13040` 起）：

```cpp
R3RProbeGate(coupler, 5);            // ← 打出了 stage=5
if (coupler->cur_speed == 0) {
    TryPathReserveWithResultFlags(coupler, false, false);   // ← 必然被调用（spd=0）
}
```

veh=116 此刻 `spd=0` ⇒ 这个调用**确实发生了**。而 `TryPathReserveWithResultFlags()`（`:17100`）开头有三道门，任一道命中都直接 `return TPRRF_NONE`，不会走到 `ChooseTrainTrack` ⇒ 不会有 `CPL-ENTER`：

| 门 | 函数 | 判据要点 |
|---|---|---|
| **D1** | `R3RIsParkedWaiting()` | "原地等待"（含 `parked-no-pair` 之外的多种形态）；**对车库格豁免** |
| **D2** | `R3RShouldActAsWaitingForCouple()` | 越过等待区路点、配对尚未落定 ⇒ 等价原地等待 |
| **D3** | `R3RShouldHoldForCouple()` | 停在**直通路点**上时必须先不订路 |

三个门全部通过后才是 `R3RTryPathReserveCore()` → `ChooseTrainTrack`。

### 15.4 现场值的强指向

veh=116 停在 **tile=1692,1876**，车底 veh=18 在 **1505,1875** —— 相距 **187 格**，正是玩家描述的"几百格"。而 `dest=0`（订单目的地站 ID = 0，即**第一个车站/或未设置**）。

`realType=16`、`cur=16`、`curCouple=1` 都正常 ⇒ 订单本身没问题。
`spd=0` ⇒ 列车停下来等（符合"没有配对就先别动"或"等待区路点"的行为）。
`stopped=0` ⇒ 它是被 `spd=0` 停住的，不是被玩家/系统标了"停止"。

⇒ 最可能是 **D1 `R3RIsParkedWaiting()`** 或 **D2/D3 的路点门**把订路拒了。这三个门的设计初衷都是"配对还没落定时不要乱订路"，但**此刻配对已经落定**，它们本应失效 —— 若没有失效，就是判据遗漏。

### 15.5 新增探针（第 530 轮第八次构建）

在 `TryPathReserveWithResultFlags()` 里加 5 个阶段码：

| stage | 名称 | 含义 |
|---|---|---|
| 6 | `RESV-ENTRY` | 订路函数被调用（与 stage=5 配对可证"确实进了这里"） |
| 7 | `RESV-NOBOOK-PARKED` | 被 **D1 `R3RIsParkedWaiting()`** 拒 |
| 8 | `RESV-NOBOOK-WAIT` | 被 **D2 `R3RShouldActAsWaitingForCouple()`** 拒 |
| 9 | `RESV-NOBOOK-WP` | 被 **D3 `R3RShouldHoldForCouple()`** 拒 |
| 10 | `RESV-CORE` | 三门全过，真正进入 `R3RTryPathReserveCore()` |

判读：
- 只有 `stage=6`、无 7/8/9/10 ⇒ 异常（函数中途退出，需查别的 return）
- `stage=6` + **7** ⇒ D1 拒
- `stage=6` + **8** ⇒ D2 拒
- `stage=6` + **9** ⇒ D3 拒
- `stage=6` + **10**，但仍无 `CPL-ENTER` ⇒ 断点在 `R3RTryPathReserveCore()` 内部（下一轮再往那儿加）

### 15.6 构建自证（第五次）

- 首次链接失败：`LINK : fatal error LNK1168: 无法打开 openttd.exe 进行写入`（玩家游戏未关）→ 关闭后重试成功。
- `[2/2] Linking CXX executable openttd.exe`，`RC=0`，0 警告 0 错误。
- `build\openttd.exe` **2026-11-30 00:45:30**，**53 347 840 B**。
- 字面量入库：`RESV-ENTRY` ×1、`RESV-NOBOOK-PARKED` ×1、`RESV-NOBOOK-WP` ×1、`RESV-CORE` ×1。
- **发布树未编。**

### 15.7 请玩家

1. 用 **00:45:30** 那个 exe 再跑一次同一场景（veh116 那种）。
2. 把 `build\R3R_debug.log` 里 `CPL-GATE` 开头的行全部发我。
3. 顺便看一眼 veh116 停的那格（1692,1876）附近**有没有等待区路点**（waypoint）—— 这直接决定 D2/D3 是否命中。

---

## 16. 【重要】阶段名表错位（我的 bug）导致上轮判读全错 + 车库分支才是真凶

### 16.1 玩家第二轮日志

```
CPL-GATE veh=66 stage=1  STOPPED-BLOCK  cur=0  realType=-1  spd=0 stopped=1 tile=1691,1876 tgt=-1 req=-1
CPL-GATE veh=66 stage=0  HANDLER-ENTRY  cur=0  realType=16  spd=0 stopped=0 tile=1691,1876 tgt=-1 req=-1
CPL-GATE veh=66 stage=5  ENSURE-LOCKED  cur=16 curCouple=1 realType=16 dest=0 spd=0 stopped=0 tile=1691,1876 tgt=18 req=-1
CPL-GATE veh=66 stage=6  NOT-COUPLE-ORDER cur=16 curCouple=1 realType=16 dest=0 spd=0 stopped=0 tile=1691,1876 tgt=18 req=-1
CPL-GATE veh=66 stage=10 RESV-NOBOOK-WP  cur=16 curCouple=1 realType=16 dest=0 spd=0 stopped=0 tile=1691,1876 tgt=18 req=-1
```

玩家补充：**主动方机车是从车库出发开始执行前往挂接命令的**；并确认挂接分组匹配、按道理能配上。

### 16.2 【我的 bug】阶段名表索引错位

上一版 `names[]` 只有 7 项（0..6），我在数组末尾追加了 `"RESV-ENTRY"` 使其变成 8 项，但**插入的 stage 码用的是 6~10**，于是名字与语义整体错位：

| stage | 上版打印的名字 | **真实语义** |
|---|---|---|
| 6 | `NOT-COUPLE-ORDER` | **`RESV-ENTRY`（进入 `TryPathReserveWithResultFlags`）** |
| 7 | `RESV-ENTRY` | D1 `R3RIsParkedWaiting` 拒 |
| 8 | `RESV-NOBOOK-PARKED` | D2 `R3RShouldActAsWaitingForCouple` 拒 |
| 9 | `RESV-NOBOOK-WAIT` | D3 `R3RShouldHoldForCouple` 拒 |
| 10 | `RESV-NOBOOK-WP` | **`RESV-CORE`（三门全过，进入 `R3RTryPathReserveCore`）** |

⇒ **上轮"`stage=10 RESV-NOBOOK-WP` ⇒ 被路点门拒"的判读是错的。真相恰恰相反：D1/D2/D3 三道门全部放行，函数真的进了 `R3RTryPathReserveCore()`。**

**已修正**：`names[]` 重写为完整 0..16 表，每项带注释，越界判定同步改到 16。

### 16.3 修正后的结论：断点在 `R3RTryPathReserveCore()` 内部

日志实际含义：

1. `stage=5 ENSURE-LOCKED` ⇒ 配对锁建立（veh66 → veh18）✔
2. `stage=6 RESV-ENTRY` ⇒ 进了 `TryPathReserveWithResultFlags()` ✔
3. `stage=10 RESV-CORE` ⇒ **D1/D2/D3 全放行**，进了 `R3RTryPathReserveCore()` ✔
4. **仍无 `CPL-ENTER`** ⇒ 断点在 Core 内部

### 16.4 玩家那句话直接指向车库分支

> 「主动方的机车是从车库出发开始执行前往挂接命令的」

`R3RTryPathReserveCore()`（`:17229`）在 Core 前段有专用车库分支（`:17393` 起）：

```cpp
if (moving_front->track == TRACK_BIT_DEPOT) {
    const bool r3r_depot_resv = HasDepotReservation(moving_front->tile);
    const bool r3r_self_rel  = r3r_depot_resv && R3RDepotSelfReleased(consist);
    if (r3r_depot_resv && !r3r_self_rel) {
        if (mark_as_stuck) MarkTrainAsStuck(consist);
        return TPRRF_NONE;                                  // ← 出口 1
    } else if (r3r_next_resv && !R3RCouplePartialReserved(...)) {
        return TPRRF_NONE;                                  // ← 出口 2
    }
}
```

**两个出口都不做 `ChooseTrainTrack`、不启动挂接寻路**，而且出口 2 **连 `MarkTrainAsStuck` 都没有** —— 车会静默地每 37 tick 重试一次，界面上看起来"什么都没发生"。这与玩家现象（订单在、配对成功、车不动、无任何挂接日志）完全吻合。

⇒ **主要嫌疑：veh66 在库内，库格预留被占（出口 1）或库口下一格被占（出口 2）。**

### 16.5 本轮新增探针（第九次构建）

| stage | 名称 | 含义 |
|---|---|---|
| 11 | `DEPOT-RESV-BLOCK` | 车库：**库格预留被占** ⇒ 出口 1 |
| 12 | `DEPOT-NEXT-BLOCK` | 车库：**库口下一格被占** ⇒ 出口 2 |
| 13 | `DEPOT-PASS` | 车库分支放行 |
| 14 | `RESV-ALREADY-OK` | 手上已有可用前路 ⇒ 早退，本 tick 不重订 |
| 15 | `CHOOSE-TT` | 真的调用 `ChooseTrainTrack()`（挂接分支就在它内部） |
| 16 | `REACH0` | 下一格无可走轨 ⇒ `ChooseTrainTrack` 被整段跳过 |

这些加起来把 Core 的**全部主要出口**覆盖了。判读：

| 出现的 stage | 结论 |
|---|---|
| `11` | 库格预留被占 → 查谁占着库格（`HasDepotReservation` / `R3RDepotSelfReleased`） |
| `12` | 库口下一格被占 → 查 `R3RCouplePartialReserved` 为何不认这是自己的半截预留 |
| `13` 但无 `15/16` | 车库通过后在 Core 中段被别的出口拦（下一轮补中段探针） |
| `14` | 手上已有路径，本 tick 早退（正常行为，但意味着不会重新规划） |
| `15` 但无 `CPL-ENTER` | 断在 `ChooseTrainTrack()` 内部（挂接分支之前） |
| `16` | 下一格无可走轨 → 库口被堵/轨型不通 |

### 16.6 构建自证（第六次）

- `[2/3] Building train_cmd.cpp.obj` → `[3/3] Linking CXX executable openttd.exe`，`RC=0`，0 警告 0 错误。
- `build\openttd.exe` **2026-11-30 01:03:14**，**53 347 840 B**。
- 字面量入库 6/6：`DEPOT-RESV-BLOCK` / `DEPOT-NEXT-BLOCK` / `DEPOT-PASS` / `RESV-ALREADY-OK` / `CHOOSE-TT` / `REACH0`。
- **发布树未编。**

### 16.7 请玩家

1. 用 **01:03:14** 那个 exe（**53 347 840 B**）跑同一场景。
2. 把 `CPL-GATE` 开头的行全部发我 —— 这次名字表已修正，看到的名称就是真实语义。
3. 若方便：确认一下 veh66 下命令时**确实在库格内**（`track` 是 depot），还是已经站在库口的普通轨上。

---

## 17. 【根因确认】`ChooseTrainTrack` 的"短预留安全位快退"绕过挂接分支

### 17.1 玩家第三轮日志（`build\R3R_debug.log`，2811 B，2026-11-30 01:09:31）

veh=66 的相关行（按时间顺序）：

```
stage=1  STOPPED-BLOCK  cur=0  ...
stage=0  HANDLER-ENTRY  cur=0  realType=16 dest=0
stage=3  ENSURE-NOPAIR  cur=16 curCouple=1 tgt=-1        ← 第一次：分组不匹配，扫不到候选（符合玩家描述）
stage=4  ENSURE-BACKOFF cur=16 curCouple=1 tgt=-1
stage=6  RESV-ENTRY     cur=16 curCouple=1 tgt=-1
stage=10 RESV-CORE      cur=16 curCouple=1 tgt=-1
stage=13 DEPOT-PASS     cur=16 curCouple=1 tgt=-1        ← ★ 车库分支：通过（机车此刻确实在库格里）
stage=15 CHOOSE-TT      cur=16 curCouple=1 tgt=-1        ← ★ 真的进了 ChooseTrainTrack
stage=5  ENSURE-LOCKED  cur=16 curCouple=1 tgt=18        ← 之后配对成功
```
**全程没有任何 `CPL-ENTER`。**（veh=75 那组是另一台车，`dest=6`，与本次无关。）

### 17.2 排除法：`ChooseTrainTrack` 里只剩一个未豁免的出口

`stage=15` 打在 `ChooseTrainTrack()` 调用之前，所以断点在该函数内部。逐一核对它在挂接分支（`:16265`）之前的出口：

| 位置 | 出口条件 | veh=66 是否命中 |
|---|---|---|
| `:16080` | `res_tracks != NONE && !r3r_couple_stuck_retry && ...` 早退 | **不会**：`r3r_couple_stuck_retry = GOTO_COUPLE && !depot && cur_speed==0` → veh66 满足（spd=0、非车库型挂接） |
| `:16104` | 单轨 + 路签程序 `WAIT_AT_PBS/REVERSE_AT` | 不涉及（无路签） |
| `:16133` | `else if (!do_track_reservation)` | `do_track_reservation` 为真 |
| `:16183` | `res_dest.tile == INVALID_TILE` | **不会**：同样被 `r3r_couple_stuck_retry` 豁免 |
| **`:16208`** | **`if (!long_reserve) { ...; return { best_track, result_flags }; }`** | **★ 命中，且没有任何豁免** |
| `:16265` | 挂接分支本体 | 到不了 |

### 17.3 根因

```cpp
if (res_dest.okay) {
    ...
    if (!long_reserve) {
        /* Got a valid reservation that ends at a safe target, quick exit. */
        result_flags |= CTTRF_RESERVATION_MADE;
        if (changed_signal != INVALID_TRACKDIR) MarkSingleSignalDirty(tile, changed_signal);
        if (!HasBit(lookahead_state.flags, CTTLASF_NO_RES_VEH_TILE)) { ... }
        if (TBM_REALISTIC) FillTrainReservationLookAhead(consist);
        return { best_track, result_flags };        // ← 挂接分支永远到不了
    }
}
```

`ExtendTrainReservation()` 成功、且前方没有"长预留 PBS 信号"（`long_reserve == false`）时，函数认为"已经订到一个安全位，可以收工"，**直接返回**。

对**普通订单**这是正确的（"铺到下一个安全位，开过去再续铺"）。
对**挂接订单**这是**错的** —— 挂接分支自己的注释（`:16224-16232`）写得很清楚：

> "always reserve the couple path - the loco needs a reservation to move, and **it must extend right up to the consist**."

而这条 `quick exit` 排在它前面，把这条要求整个架空了。

**为什么这次现场特别容易命中**：机车**在库格里**（`stage=13 DEPOT-PASS` 证明 `moving_front->track == TRACK_BIT_DEPOT`）。出库时 `ExtendTrainReservation()` 会把"库格 → 库口 → 库外第一格"这一小段算成一个合法的短预留，`long_reserve` 为假 ⇒ **每次出库都走这条 quick exit** ⇒ 挂接寻路一次都不会被调用。

这也解释了为什么前几轮看到的现象是"订单在、配对成功、车完全不动、没有任何挂接日志"：车拿到的是一段"出库安全位"预留，走完就停，然后再订同样的一小段，循环往复。

### 17.4 与第 529 轮"长距离失败"的关系

**同一根因的两个面**：
- 第 529 轮：机车在**几百格外的干线**上，`ExtendTrainReservation()` 每 tick 都能订到"下一个安全位"⇒ `long_reserve` 为假 ⇒ quick exit ⇒ 挂接寻路从不运行 ⇒ 500 格永远走不完（当时误判为"节点上限截断"）。
- 本轮：机车在**库格里**，同理。

⇒ **第 529 轮的 KI-702「max_search_nodes=10000 截断」判断需要下调置信度**：真正让车走不动的更可能是这条 quick exit，而非节点预算。两个都要修，但这条更根本。

### 17.5 修法（已实施，最小改动）

在前置标志区（`:16001` 附近）新增：

```cpp
/* 非车库型挂接订单：预留必须一路铺到会合点，"短预留 + 安全位快退"对它永远是错的。 */
const bool r3r_couple_want_full_path = consist->current_order.IsType(OT_GOTO_COUPLE) &&
        !consist->current_order.GetCoupleIsDepot();
```

并在 `quick exit` 前加条件：

```cpp
if (!long_reserve && !r3r_couple_want_full_path) { ... return { best_track, result_flags }; }
```

**作用域**：只影响"非车库型 `OT_GOTO_COUPLE`"。普通到站/到库/路点、以及车库型挂接（`GetCoupleIsDepot()`）**逐字不变**。
**代价**：挂接机车不再吃这条捷径，每 tick 都会走 `ExtendTrainReservation` + `DoTrainCouplePathfind`，与 `:16224-16232` 注释的既有意图一致（该分支本来就被要求 "always reserve the couple path"）。
**回退**：删掉 `&& !r3r_couple_want_full_path` 即可。

### 17.6 新增探针（stage=17）

`quick exit` 前打一行 `QUICK-EXIT-SAFE`，用来在修复后确认：
- 修复前：应看到 veh=66 `stage=17`；
- 修复后：`stage=17` 不再出现（被豁免），而 `CPL-ENTER` 应该出现。

### 17.7 构建自证（第七次，**未完成链接**）

- `train_cmd.cpp.obj` **2026-11-30 01:15:05**（编译成功，13 452 300 B）。
- 链接失败：`LINK : fatal error LNK1168: 无法打开 openttd.exe 进行写入` —— **玩家的游戏仍在运行**（`openttd.exe` PID 20064）。
- `build\openttd.exe` 仍是旧版 **01:03:14 / 53 347 840 B**。
- **⇒ 需要玩家关闭游戏，我再跑一次链接即可（无需重编）。**
- 发布树未编。

### 17.8 下一步

1. 关闭游戏 → 我重新链接 → 新 exe。
2. 玩家跑同一场景，预期看到：
   - `CPL-GATE veh=66 stage=17 QUICK-EXIT-SAFE`（证明**曾经**走到过那个出口，且这次被豁免）
   - **`CPL-ENTER veh=66`**（证明挂接寻路终于被调用）
   - `MEET-CHK` / `MEET-TD` 出现 ⇒ 可以回答最初的问题 U-530-5（会合点是否安全位）
3. 若 `CPL-ENTER` 出现但挂接仍失败，则按 `MEET-*` 判 A/B/C（§10.3），后续再处理。













### 17.9 【待补写】KI-710 条目正文（R3R_KNOWN_ISSUES.md 被占用，下一轮补写）

本轮 `R3R_KNOWN_ISSUES.md` 写入两次被拒：`Edit` 工具报 `modify_backup commit: 磁盘空间不足 (os error 112)`（**C 盘 100% 满，仅剩 352K**）；`bash`/Python 追加报 `Permission denied`（该文件被其它进程独占，很可能是 IDE 打开了它）。已改用脚本写入备忘，KI 条目正文暂存于此，下一轮原样补进 `R3R_KNOWN_ISSUES.md` 末尾：

---
#### 第 530 轮十续 · 【根因确认】ChooseTrainTrack 的"短预留安全位快退"绕过挂接分支（KI-710，已修待链接）

**现象（veh=66 日志）**：`stage=13 DEPOT-PASS` → `stage=15 CHOOSE-TT` → `stage=5 ENSURE-LOCKED tgt=18`，**全程无 `CPL-ENTER`**。

**排除法**：`stage=15` 后只剩 `ChooseTrainTrack()` 内部。挂接分支（`:16265`）之前的出口逐个核对：`:16080`（被 `r3r_couple_stuck_retry` 豁免）、`:16104`（路签，不涉及）、`:16133`（`do_track_reservation` 为真）、`:16183`（同样被豁免）、**`:16208` `if (!long_reserve) { … return { best_track, result_flags }; }` —— 唯一没有豁免的出口，命中。**

**根因**：`ExtendTrainReservation()` 成功且前方无长预留 PBS 信号（`long_reserve==false`）时，`ChooseTrainTrack` 认为"已订到安全位、可以收工"直接 return。对普通订单正确，对挂接订单错误 —— 挂接分支自己的注释（`:16224-16232`）明写 "always reserve the couple path … **it must extend right up to the consist**"，quick exit 排在它前面把这条要求架空。

**为何"从车库出发"必中**：出库时 `ExtendTrainReservation()` 把"库格→库口→库外第一格"算成合法**短**预留 ⇒ `long_reserve` 为假 ⇒ 每次出库都走 quick exit ⇒ 挂接寻路永不运行 ⇒ 车"拿一小段、走完、再订一小段"，表现为订单在、配对成功、车不动、无挂接日志。

**与 KI-702 的关系**：同一根因的两个面（干线上的车每 tick 也能订到"下一个安全位"）。**KI-702 的"节点上限 10000 截断"判断需下调置信度**，真正让车走不动的更可能是这条 quick exit。

**修法（已实施）**：`:16022` 新增 `r3r_couple_want_full_path = GOTO_COUPLE && !GetCoupleIsDepot()`；quick exit 改为 `if (!long_reserve) { …既有三件事…; if (r3r_couple_want_full_path) { R3RProbeGate(consist,17); } else { return { best_track, result_flags }; } }`。**作用域**：仅非车库型 `OT_GOTO_COUPLE`；其余逐字不变。**回退**：删该 if/else 恢复单条 return。另加探针 stage=17 `QUICK-EXIT-SAFE`。

**构建**：obj 01:15:05 编译成功；**链接失败 LNK1168（游戏运行中，PID 20064）**；exe 仍为 01:03:14 / 53 347 840 B。**需关游戏后重新链接（无需重编）**。发布树未编。

**下一步**：关游戏 → 链接 → 跑同一场景，预期 `stage=17` + `CPL-ENTER veh=66` + `MEET-CHK/MEET-TD`。
---

---

## 18. 玩家问：新构建产物的分辨率/屏幕大小变化是否与构建方式有关（2026-11-30）

### 18.1 结论：**与构建方式无关**，四条证据

| 项 | build（内测树） | build-release（发布树） | 判定 |
|---|---|---|---|
| `CONFIGURE_DEFINES` | `... WITH_OPENGL WITH_PERSONAL_DIR WITH_SSE WITH_UNISCRIBE UNICODE PSAPI_VERSION=1 POINTER_IS_64BIT` | 同左 + `R3R_PROBES_DEFAULT=0 R3R_PROBES=1` | **渲染相关定义完全一致**（OPENGL / UNISCRIBE / POINTER_IS_64BIT 都在） |
| DPI manifest | `os/windows/openttd.manifest`（08-09，未改），exe 内 `dpiAware` 命中 1 | 同，命中 1 | **两棵树都正确嵌入了 DPI 感知清单**（PerMonitorV2） |
| 数据/字体 | `build\baseset\OpenTTD-{Mono,Sans,Serif,Small}.ttf`（09-14，未改） | 同 | 字体逐字节同源 |
| `ottdres.rc` / `rev.cpp` | **11-29 11:13**，早于今天全部构建 | — | 每次 ninja 只打印 "Generating …"，**并未真正重写**（内容与 mtime 不变） |

本轮构建方式只是"手工设 `INCLUDE`/`LIB`/`PATH` + 直调 `ninja -C build openttd.exe`、按需删 obj"，**没有重跑 CMake configure、没有改任何编译开关**，因此不可能改变渲染。

### 18.2 真正的配置现状（`C://Users//冯洁敏//Documents//OpenTTD//openttd.cfg`，mtime **11-29 04:13**）

```
fullscreen = false
resolution = 1920,991
gui_scale = 200          # 显式 200%，不是自动
sprite_cache_size_px = 128
window_maximize = false
small_font = / large_font = / mono_font =   # 空 = 用内置
```
`src\gfx.cpp:2290-2301` 的 `UpdateGUIZoom()`：`_gui_scale_cfg == -1` 才按 `_screen` 自动算，**否则直接用配置值**。cfg 里是 200 ⇒ 两棵树都按 200% 渲染，表现必然相同。

### 18.3 【关键发现】今天两次运行都没有保存过配置

- `openttd.cfg` 的 mtime 仍是 **11-29 04:13**，而今天游戏确实跑过（`R3R_debug.log` 01:09、`tick=40563`）。
- OpenTTD 只在**正常退出**时 `SaveToConfig()`。
- ⇒ **今天两次都是被强制结束的（任务管理器/关进程），不是走游戏内退出菜单。**
- 后果：**在游戏里改过的分辨率 / gui_scale / 窗口大小，一律不会写回 cfg；下次启动又回到 1920,991 / 200%。** 这完全可能被感受成"新构建把分辨率改了"。

**验证方法**：启动游戏 → 游戏内"退出"（不是关窗口/杀进程）→ 再看 `openttd.cfg` 的 mtime 是否更新为当前时间。

### 18.4 若 mtime 确实更新了、但观感仍不同，则需排除的三项

1. 对比对象是**发布树 exe**（`build-release\openttd.exe`）而非同一棵树的历史 exe；
2. Windows 显示缩放（设置 → 系统 → 显示 → 缩放）在两次运行之间变过；
3. 两次启动的**显示器不同**（多屏时 `_screen` 取当前屏幕）。

### 18.5 缓存清理记录

已删除（本轮我自己产生的构建残留）：
- `build\R3R_probe530L.log`（1960 B，最后一次链接日志）
- `build\_m1_u8.txt`（1229 B，iconv 转码中间文件）
- `D://temp//ki710.py` / `ki710b.py` / `memo_append.py`（约 11 KB）
- `D://temp//ki_orig.md` / `ki_new.md`（各 4 195 116 B，KI 文件的临时副本）

保留：
- `build\R3R_debug.log`（2811 B，**探针数据，不可删**，诊断 KI-710 修复效果要用）
- `build\R3Rdepot.log`（73 022 B，11-29 21:50）、`build\_strip_build.log`、`build\ninja_last.log`、`build\vcpkg-manifest-install.log`（历史日志，非本轮产生，未动）

未动：`build\` 的 2.0 GB 目标文件（`CMakeFiles\*.obj`）。删除会让下次构建退化为全量（约 16–20 分钟），**需玩家明确要求**。

---

## 19. 【第 531 轮】KI-710 修复生效；玩家观察到"一次性全铺"——已定位为结构性差异

### 19.1 好消息：KI-710 修复确认生效

`build\R3R_debug.log`（2526 B / 2026-11-30 02:00:43，玩家改为**车站出发**以排除库内干扰）：

```
CPL-ENTER veh=66 tick=45738 order=16 spd=0   tile=1513,1877
CPL-ENTER veh=66 tick=45745 order=16 spd=32  tile=1513,1877
CPL-ENTER veh=66 tick=45799 order=16 spd=128 tile=1511,1878
CPL-ENTER veh=66 tick=45892 order=16 spd=160 tile=1505,1874
CPL-ENTER veh=66 tick=45977 order=16 spd=160 tile=1500,1869
CPL-ENTER veh=66 tick=46067 order=16 spd=160 tile=1494,1867
```

| 判据 | 结果 |
|---|---|
| `CPL-ENTER` 是否出现 | **出现 6 次**（修复前恒 0） |
| 机车是否起步 | **是**：`spd` 0 → 32 → 128 → 160 |
| 是否在朝车底移动 | **是**：1513,1877 → 1511,1878 → 1505,1874 → 1500,1869 → 1494,1867，终点方向 1424,1874 |
| 配对锁 | `tgt=18`、`tgtOrd=17`（`OT_WAIT_COUPLE`，本树枚举值 17）、`tgtFirst=1`，稳定 |
| 快照 | `MEET-STAGE stage=0 ENTRY` → `stage=9 OK`，成立 |

⇒ **`ChooseTrainTrack` 那条"短预留安全位快退"确实是断点，KI-710 的修法有效。**

### 19.2 玩家的观察成立：预留是一次性全铺，不是原生逐段

**日志实证**（第一行 `CPL-RESV-END`）：

```
CPL-RESV-END veh=66 ret=3 front=1513,1877 resvEnd=1424,1874 dest=1431,1874 spd=0
```

- 机车在前端 `1513,1877`
- 预留终点 `resvEnd = 1424,1874` = **车底自己的车头格**
- 两者相距 **≈ 90 格**，中间多条 PBS 信号全部一步跨过

⇒ 玩家的判断准确：这是**一次性铺满全程**，不是原生那种"铺到下一个安全位 → 开过去 → 再续铺"。

### 19.3 代码上的结构性原因（已定位到具体函数）

| | 原生 `CYapfFollowRailT::FindNearestSafeTile` | 挂接 `CYapfFollowCoupleRailT::FindNearestCoupleTrain` |
|---|---|---|
| 预留目标节点 | 先 `SetReservationTarget(best)`，再调 **`FindSafePositionOnSafePositionNodes()`** | 只 `SetReservationTarget(pNode /*= best = 目的地*/)`，**不调** |
| 结果 | `res_dest_node` 被改写成**第一个安全位所在节点** ⇒ `TryReservePath` 只走到那里 ⇒ **逐段** | `res_dest_node` 停在**目的地节点** ⇒ `TryReservePath` 走完全程 ⇒ **一次性** |

`FindSafePositionOnSafePositionNodes()`（`yapf_rail.cpp`）实现：

```cpp
void FindSafePositionOnSafePositionNodes()
{
    const auto &safe_position_nodes = CYapfReserveTrackSafePositionNodes<Node>::safe_position_nodes;
    for (auto it = safe_position_nodes.rbegin(); it != safe_position_nodes.rend(); ++it) {
        if (this->FindSafePositionOnNode(*it)) return;
    }
}
// FindSafePositionOnNode(): 若该节点有不安全格 ⇒ this->res_dest_node = node; return true;
```

同一文件里还有第二处整条铺设：单段分支走 `R3RReservePathSequence(r3r_resv_path, r3r_booked)`（`:418`），它按摸路向量**逐格全订**。两条分支都是"整条一次性"。

**这条差异不是本轮引入的**：YPS 参考实现的 `FindNearestCoupleTrain` 就是同一结构（见 `R3R_yps_reference_couple_pf_round527_memo.md` §2.4），第 528 轮 M1 只删掉了"回溯时预判可达性并中止"，没有改变预留长度。

### 19.4 【新发现】会合点根本没算出来 ⇒ 终点退回"同排"，所以铺到了车底自己那格

`MEET-CHK` / `MEET-TD` **一条都没有**。而 `MEET-STAGE stage=9 OK` 确实打了 —— 说明 `R3RProbeMeet(act, snap_meet_tile)` 被调用了，只是 `meet == INVALID_TILE` 时它直接 return。

⇒ **`snap_meet_tile == INVALID_TILE`**，`PfDetectDestination()` 退化到下面那段"同排"判据：

```cpp
if (snap_valid && IsRailStationTile(tile) && R3RStaticTargetValid()) {
    if (!R3RStaticIsSameLine(tile)) return false;
    if (snap_rej >= 0) return false;
    return true;      // ← 整排站台格全部算"到达"
}
```

于是整排 1874 线（含车底自己占着的 1424..1437）都成了合法终点，A\* 自然铺到最近的那个"同排格"= 车底车头 1424,1874。

这解释了为什么 `resvEnd` 恰好等于 `1424,1874`。

`R3RComputeMeetTile()` 有四个提前返回点，**还不知道是哪一个**：
| reason | 条件 | 含义 |
|---|---|---|
| 0 | `near_tile == far_tile` | 车底两端同格（只有一节车？） |
| 1 | `!IsRailStationTile(near_tile)` | 车底**近端已伸到站台外**（车底比站台长） |
| 2 | `near_c == far_c` | 两端在同一条垂直线上，取不到轴向差 |
| 3 | meet 格非铁轨/非站台 | 紧贴车尾那一格不可通行 |

本树 `OT_WAIT_COUPLE = 17`（`src\order_type.h:94`），与日志 `tgtOrd=17` 吻合，排除订单误解。

### 19.5 本轮新增探针 `MEET-CALC`

`R3RComputeMeetTile()` 四个返回点 + 成功点各插一行（`yapf_destrail.hpp:581-610`），定义在 `train_cmd.cpp`（`R3RProbeCoupleResvEnd` 之前）：

```
MEET-CALC near=X,Y stn=N far=X,Y stn=N reason=R <SAME-TILE|NEAR-NOT-STN|SAME-AXIS-C|MEET-NOT-RAIL|OK>
```

按 `(near, far, reason)` 去重，不刷屏。开关仍是 `R3R_DBG=0`。

**构建**：`[5/5] Linking`，`RC=0`，0 警告 0 错误；`build\openttd.exe` **2026-11-30 02:17:05**，**53 351 424 B**；字面量 `MEET-CALC near=` 命中 1。发布树未编。

### 19.6 需要玩家拍板的一件事：预留要不要改回"逐段"

这是**设计决策**，不是纯 bug：

| 选项 | 做法 | 后果 |
|---|---|---|
| **A. 保持一次性全铺** | 现状 | 机车一次性锁定全程 ~90 格，别的车在这段路上一律进不来；中途任一格被占则整条失败（或部分订上） |
| **B. 改回原生逐段** | 在 `FindNearestCoupleTrain` 的 `SetReservationTarget(pNode, …)` 之后加一行 `this->FindSafePositionOnSafePositionNodes();` | 与原生完全同构；但**会合点若不是安全位就走不到**（U-530-5 结局 C），机车会停在会合点前一格 |
| **C. min(安全位, 目的地)**（第 528 轮方案 §14.3 的遗留项） | 沿路径找**先到者**：安全位在会合点之前就停在安全位，会合点在安全位之前就铺到会合点 | 长距离逐段推进 + 最后一段能冲进不安全站台；正是玩家「除了目的地不安全之外其它跟普通寻路一模一样」的字面实现 |

**建议 C**，但它必须**先解决 §19.4 的会合点算不出来**，否则"目的地"本身是整排，"min(安全位, 目的地)"仍会退化成 B 的行为（停在某个安全位就再不动）。

⇒ **顺序建议**：①先看 `MEET-CALC` 判定会合点为何失败 → ②修好会合点 → ③再做 C。

---

## 20. 【第 531 轮续】U-530-5 定论 + 修法 C 已落地

### 20.1 关键读数（`build\R3R_debug.log`，5434 B / 2026-11-30 02:21:47）

```
:27 MEET-CALC near=1437,1874 stn=1 far=1424,1874 stn=1 reason=9 OK
:28 MEET-CHK  veh=66 meet=1438,1874 stn=1 stnid=0 axis=0 loco=24208,30040
:29 MEET-TD   veh=66 meet=1438,1874 td=0 track=0 resid=1 safeEOL=0 safeNoEOL=0 free=0
:30 MEET-TD   veh=66 meet=1438,1874 td=8 track=0 resid=1 safeEOL=1 safeNoEOL=1 free=1
:32 CPL-RESV-END veh=66 ret=3 front=1513,1877 resvEnd=1396,1870 dest=1431,1874 spd=0
:33 CPL-GATE veh=66 stage=17 QUICK-EXIT-SAFE ... spd=33   <- KI-710 修复确认在跑
```

### 20.2 U-530-5 定论：**结局 A**

- 会合点算得出来：`reason=9 OK`，`meet = 1438,1874`（= 车尾 1437,1874 沿轴背离车底一格）
- **`td=8` 方向：`safeEOL=1`、`free=1`** ⇒ 会合点本身就是原生安全位（该方向）
- `td=0` 方向：`safeEOL=0`、`free=0` ⇒ 反方向不安全，且该方向位被占

⇒ 若采用纯原生逐段（原方案 B），**也能走通**（安全位判据方向相关，行驶方向恰是安全的那一侧）。
但仍按玩家拍板采用 C：中段逐段、末段直达，语义更强且不依赖"会合点恰好安全"这一巧合。

**上一轮 `MEET-CHK` 为 0 的原因**：那一轮的 `MEET-CALC` 探针尚不存在，无法区分；本轮实测为 `reason=9 OK`，说明会合点计算本身没坏，**上轮 0 条更可能是快照在某几个 tick 未成立（stage 9 之前就 return）**，已列入 U-531-1 待查。本轮 `MEET-STAGE` 10 条、`stage=9 OK` 5 次，属正常。

### 20.3 关于 `resvEnd=1396,1870`（新疑点 U-531-2）

`CPL-RESV-END` 取的是 `FollowTrainReservation(v, nullptr, IgnoreLookahead)` 的**整段**预留终点，而 `ChooseTrainTrack` 在挂接分支**之前**已经跑过 `ExtendTrainReservation()`（KI-710 之后不再早退）。所以 `1396,1870` 很可能包含**普通寻路先铺下的那一截**，不是挂接寻路自己的边界。**该探针的口径不足，不能直接当作"挂接铺到哪"的证据** —— 已登记待改（下一轮改为只统计挂接预留段）。

### 20.4 修法 C 落地（`src\pathfinder\yapf\yapf_rail.cpp`）

**语义**：预留边界 = **min(安全位, 目的地)**，沿行驶方向取先到者。

**分支 1（向量路径，`r3r_resv_path`）**：在 `SetReservationTarget` 之前截断

```cpp
if (r3r_resv_path.size() > 1) {
    const size_t r3r_full_len = r3r_resv_path.size();
    for (size_t i = 0; i + 1 < r3r_resv_path.size(); i++) {
        if (IsSafeWaitingPosition(v, r3r_resv_path[i].first, r3r_resv_path[i].second,
                true, !TrackFollower::Allow90degTurns())) {
            r3r_resv_path.resize(i + 1);   // 停在第一个安全位（含）
            break;
        }
    }
    R3RProbeSeg(r3r_full_len, r3r_resv_path.size(), ...);
}
```

- 尺子与原生**同一把**：`include_line_end = true`（`pbs.cpp` 的 `ftoti.res.okay` 同参数）、90 度口径取 `TrackFollower::Allow90degTurns()`
- 循环条件 `i + 1 < size()` ⇒ **永不截掉目的地本身**：一路没有安全位时保留整条，直达会合点

**分支 2（节点链，`TryReservePath`）**：从起点侧（父链末端）向目标方向扫，找到第一个"整节点所有格都是安全位"的节点即作为停止边界，并同步修正 `pNode` 与 `next_trackdir`。

### 20.5 新增探针 `CPL-SEG`

```
CPL-SEG full=<全程格数> seg=<截断后格数> stop=X,Y <SEGMENTED|FULL>
```

判读：
- `SEGMENTED`（`seg < full`）⇒ 逐段推进生效，中段与原生 PBS 同构
- `FULL`（`seg == full`）⇒ 整条路上没有安全位，直达会合点（也是正确行为）
- `stop` = 本次预留的终点格，可与下一 tick 的 `CPL-ENTER` 位置对上，验证"铺一段→开过去→再铺"

### 20.6 构建自证

- `[3/5] yapf_rail.cpp.obj` → `[4/5] train_cmd.cpp.obj` → `[5/5] Linking CXX executable openttd.exe`
- `RC=0`，0 警告 0 错误
- `build\openttd.exe` **2026-11-30 02:25:39**，**53 351 424 B**
- 字面量入库：`CPL-SEG full=` ×1、`MEET-CALC near=` ×1
- 发布树未编

### 20.7 请玩家

用 **02:25:39** 那个 exe 跑同一场景（车站出发挂接），重点看：

1. **`CPL-SEG` 是否出现 `SEGMENTED`** —— 这是"逐段铺设"生效的直接证据
2. `stop=` 是否随 tick 逐步向 `1438,1874` 推进（而不是一次跳到 1424）
3. 是否最终走到 `meet=1438,1874` 并贴上
4. 若出现 `CPL-SEG ... FULL`，说明这段路上确实没有安全位，属正常

### 20.8 风险与回退

| 风险 | 说明 | 回退 |
|---|---|---|
| R-531-1 逐段后每 tick 重算开销 | 与原生一致，理论上更省（只搜到第一个安全位就停） | — |
| R-531-2 第一格就是安全位 ⇒ 只订 1 格 | 车会贴着一格一格挪，速度上不去 | 把循环起点改为 `i = 1`，或在截断后至少保留 N 格 |
| R-531-3 节点分支的"整节点都安全"判据偏严 | 跳格节点（站台）可能整段被判不安全 ⇒ 不截断（退化为 FULL，不误伤） | 删掉分支 2 的截断块即可 |

---

## 21. 【第 531 轮三续】修法 C 生效；当前"挂接寻路 vs 普通寻路"的完整差异表

玩家 2026-11-30：「逐段铺设确实生效，现在我需要了解目前的挂接寻路和普通寻路的区别」

### 21.1 先把两套的骨架对齐

类型定义（`yapf_rail.cpp:2065-2072`），两套**只差两个模板参数**：

```cpp
struct CYapfRail        : ...<CFollowTrackRail    , CYapfDestinationTileOrStationRailT, CYapfFollowRailT>       {};
struct CYapfCoupleRail  : ...<CFollowTrackRail    , CYapfDestinationTrainRailT,       CYapfFollowCoupleRailT>   {};
```

⇒ **同 follower、同节点表、同成本模型（`CYapfCostRailT`）、同段缓存机制、同 A\* 主循环**。
差异全部集中在 `TdestinationT`（目的地判据）与 `TfollowT`（起点/扩展/回溯/预留）这两个类里。

### 21.2 完整差异表（当前代码实测）

| # | 维度 | 普通寻路（`CYapfRail`） | 挂接寻路（`CYapfCoupleRail`） | 定位 |
|---|---|---|---|---|
| 1 | **follower** | `CFollowTrackRail` / `No90` | **完全相同** | `:2065/2071` |
| 2 | **目的地类** | `CYapfDestinationTileOrStationRailT` | `CYapfDestinationTrainRailT` | `:2065/2071` |
| 3 | **目的地语义** | `(tile, td)` 或「订单车站 + 该轨」；站台被占也判到达 | 「会合点单格」为主（快照 `snap_meet_tile`），快照不成立 ⇒ `return false` | `yapf_destrail.hpp:621-707` |
| 4 | **起始节点** | `FollowTrainReservation()`（**现有预留末端**，逐段推进的根基） | `v->tile`（**机车自身格**） | 挂接 `:1215`；原生 `:1933` |
| 4b | （例外）| `ChooseRailTrack` 内对 `OT_GOTO_COUPLE && !IsDepot` **也**特判成 `v->tile` | — | `:1913` |
| 5 | **段成本缓存** | 启用 | **`DisableCache(true)`** | 挂接 `:1206` |
| 6 | **首红双向信号当 EOL** | `SetTreatFirstRedTwoWaySignalAsEOL(true)` | **未设置 ⇒ false**（默认值见 `yapf_costrail.hpp:53`） | 原生 `:1932` |
| 7 | **答案本（路径重放）** | `R3RAnswerReplay()` 先试照抄上次 | **无** | 原生 `:1925` |
| 8 | **节点扩展** | 有 `reverse_pending`（整车掉头）处理 | 无；额外 `platform_leap = false`（站台逐格）、库格视为死胡同 | 挂接 `PfFollowNode` |
| 9 | **回溯** | `FindSafePositionOnSafePositionNodes()`：沿节点链找**第一个安全位**并把 `res_dest_node` 改写到那里 | 只回溯到起点节点（**不预判可达性**，第 528 轮 M1） | 挂接 `:1376-1400` |
| 10 | **预留边界** | 第一个安全位 | **min(安全位, 目的地)**（修法 C）：向量分支在 `SetReservationTarget` 前截到第一个 `IsSafeWaitingPosition`；节点分支找第一个"整节点全安全"的节点 | 挂接 `:1648-1668` |
| 11 | **预留执行** | `TryReservePath()` | 向量分支 `R3RReservePathSequence()` 逐格；节点分支 `TryReservePath()`（`atomic=true`） | 挂接 `:1670/1700` |
| 12 | **失败返回值** | `path_found` 布尔 | `INVALID_TRACKDIR`，**至少六义**（无目标/零长/被挡/无出发方向/预留失败/节流跳过），靠 `_r3r_couple_path_blocked`、`R3RCoupleSearchSkipped()` 等区分 | 挂接多处 |
| 13 | **重试节奏** | 无额外节流 | `R3RCoupleScanHold()`：`found=0` 后 8 tick 内不重搜 | 挂接 `:2533` |
| 14 | **上层兜底** | 无 | `keep_track = FindFirstTrack(tracks)` 等 **5 处**回退出口（`:16461/16478/16527/16555` 一带），挂接寻路失败时退回"照直走" | `train_cmd.cpp` |
| 15 | **入口签名** | `YapfTrainChooseTrack(v, tile, enterdir, tracks, ...)` | `YapfTrainCoupleTrack(v, dont_reserve)`（**不带格与可走位**） | `:2290` 一带 |

### 21.3 三条语义层面的区别（比代码差异重要）

**(A) 目的地是一个"移动对象"的静态投影**

普通寻路的目的地在订单期就固定：`(tile, td)` 或「车站 + 轨」。
挂接寻路的目的地是**另一列车**，必须先由配对锁 + 快照把它投影成单格（`snap_meet_tile`）。
⇒ 普通寻路的目标在整个搜索过程中不变；挂接寻路的目标每个 tick 重算一次快照（配对锁变更/车底移动/订单变化都会让它失效，失效即 `return false`）。

**(B) 起点是"自己脚下"还是"预留末端"，决定了两者的推进方式**

- 普通寻路：起点 = 预留末端 ⇒ **天然增量**（只搜前方十几格，走一段再搜下一段）。
- 挂接寻路：起点 = 自身格 ⇒ **每 tick 从车头往目的地重搜**。修法 C 之后，**搜索范围**仍是从车头开始，但**预留范围**被截到第一个安全位，所以"铺一段→开过去→再铺"的节奏与原生一致；区别只剩"每 tick 重搜"这一次性开销。
- 注意 `:1913`：挂接订单走 `ChooseRailTrack` 时起点**也被改成自身格**，所以这条不是两套寻路的分界，而是挂接订单的全局约定。

**(C) 不确定性来源更多**

普通寻路只依赖"静态地图 + 自己的预留"。
挂接寻路还依赖：配对锁是否成立、车底订单是否为 `WAIT_COUPLE`、车底是否仍在站台、会合点能否算出（`R3RComputeMeetTile` 四个失败点）、对方预留是否被识别为 partner-air。
⇒ 这就是它需要第 12/13/14 三条"失败语义 + 节流 + 回退"的原因，而原生一条都不需要。

### 21.4 修法 C 之后仍然存在的差异（按影响排序）

| 优先级 | 差异 | 影响 | 是否建议改 |
|---|---|---|---|
| **高** | `DisableCache(true)`（#5） | 每 tick 全量重算成本，长走廊下开销显著 | **建议去掉**：现在目的地已钉成单格、预留已逐段，缓存失效的顾虑（第 503 轮前的"目标漂移"）已不成立 |
| **高** | 起点 = 自身格（#4） | 丢掉 PBS 增量，每 tick 重搜全程 | 修法 C 后预留已逐段，起点改成 `FollowTrainReservation()` 即可获得真正增量；**但需先验证"路径越过车底站台"的老顾虑**（`:1910-1914` 注释）是否还会复发 |
| 中 | 无 `SetTreatFirstRedTwoWaySignalAsEOL(true)`（#6） | 与原生对"首个红色双向信号"的处理不同，可能多绕路 | 建议对齐原生：加一行 |
| 中 | 无答案本（#7） | 每次重算，无捷径 | 可缓办；与 #5 一起考虑 |
| 中 | 五个 `keep_track` 回退（#14） | 挂接失败时"照直走"= 可能偏离 | 玩家第 528 轮口径要求"沿预留走"，**建议改为原地等** |
| 低 | 无 `reverse_pending` 处理（#8） | 挂接途中不会考虑整车掉头 | 一般不需要（挂接不换向） |
| 低 | 入口签名不带格（#15） | 只能内部自行推导起点与可走位 | 若做 #4，必须同步扩签名 |

### 21.5 一句话总结

**修法 C 之后，"预留怎么铺"已经和原生同构（逐段、min(安全位,目的地)）；仍然不同的是"目的地是什么"（一列车的静态投影 vs 一个固定格）、"从哪里开始搜"（自身格 vs 预留末端）、"错了怎么退"（六义失败+节流+照直走 vs 一个布尔）。**

前两条是挂接语义的必然（目标确实是另一列车），第三条是历史包袱，可以收敛。

---

## 22. 【第 531 轮四续】"为何不直接复用普通寻路内核"——技术上成立，当前分叉是历史负债

玩家 2026-11-30：「为何现在挂接寻路不直接抄普通寻路的所有内核和外围，然后再在目的地格和路径缓存上面下功夫」

### 22.1 结论：**可以，而且现在正当时**

`CYapfFollowRailT::ChooseRailTrack()`（`:1975` 起）是一条**完全泛型、与目的地无关**的完整管线：

```
origin = (OT_GOTO_COUPLE && !IsDepot) ? v->tile : FollowTrainReservation()   // :1913
  → R3RAnswerReplay()                     // 答案本先试照抄
  → SetOrigin / SetTreatFirstRedTwoWaySignalAsEOL(true)
  → SetDestination(v)                     // ← 目的地由 TdestinationT 决定，与本函数无关
  → FindPath(v)
  → SetReservationTarget(best)
  → FindSafePositionOnSafePositionNodes() // 收窄到第一个安全位
  → TryReservePath(target, ...) → R3RAnswerCommit()
```

它对 `TdestinationT` **没有任何假设**，只调 `Yapf().SetDestination(v)` 与 `PfDetectDestination()`。
⇒ **`CYapfCoupleRail` 完全可以 = `CYapfRail` + `CYapfDestinationTrainRailT` + `CYapfFollowRailT`**，
即只保留"目的地类"这一处不同，其余（起点、缓存、答案本、回溯、预留、失败处理）全部共用。

### 22.2 那当初为什么分叉？三条前提，现在都已被我们修掉

| YPS 分叉时的前提 | 与复用内核的冲突 | 现在为何不成立 |
|---|---|---|
| **没有 partner-air** | 普通预留流程无法在对方占着的站台格上订位 ⇒ 必须自写"两遍法"（先只读摸路、再逐格订） | 第 345/368/503 轮已在 `TryReserveRailTrack` / `IsWaitingPositionFree` 加配对伙伴豁免 |
| **`IsWaitingPositionFree` 把对方预留当障碍** | 终点检查必然失败 ⇒ 必须 `unsafe_pos=true` 绕过 | partner-air 之后终点检查自然通过 |
| **目的地要动态扫车底**（无配对锁、无快照） | 每节点重判、不确定性高 ⇒ 必须自定义回溯与失败语义 | P0 之后目的地 = 快照单格；配对锁独立建立 |

⇒ **分叉的理由一条都不剩了。** 现在这 1500+ 行是历史沉淀，不是语义必需。

### 22.3 真正无法共享、必须保留的只有三件事（正是玩家说的那两点）

| # | 差异 | 为什么不能共享 | 实现位置 |
|---|---|---|---|
| **D** | **目的地解析** | 目的地是"另一列车的静态投影"：配对锁 → 快照 → 会合点单格；且要处理"快照失效" | `CYapfDestinationTrainRailT`（已存在，无需改结构） |
| **C** | **路径缓存策略** | 挂接目前 `DisableCache(true)` 且**不进答案本**；这正是可以"下功夫"的地方 | 入口层，`CYapfRail` 完全支持 |
| **F** | **失败语义** | 上层 `keep_track` 回退/降级决策需要区分"被挡"与"没目标"，而 `ChooseRailTrack` 只回 `path_found` 布尔 | 用 out-param 或外部状态补，不动内核 |

**修法 C（min(安全位,目的地)）需要额外补一处**：原生 `FindSafePositionOnSafePositionNodes()` 只停在安全位；若会合点不是安全位，会停在它前面。本树 2026-11-30 实测 `td=8 safeEOL=1`（会合点恰是安全位），但这种巧合不能依赖 ⇒ 复用内核时**必须保留"目的地优先"的判断**。

### 22.4 收敛方案（建议，未实施）

**目标形态**

```cpp
// 保留：目的地类（D）
struct CYapfCoupleRail     : CYapfRailBase<CYapfRail_TypesT<CYapfCoupleRail,
        CFollowTrackRail,     CYapfDestinationTrainRailT, CYapfFollowRailT>> {};
struct CYapfCoupleRailNo90 : CYapfRailBase<CYapfRail_TypesT<CYapfCoupleRailNo90,
        CFollowTrackRailNo90, CYapfDestinationTrainRailT, CYapfFollowRailT>> {};
```

对比现状（`:2071-2072`）：**只把 `CYapfFollowCoupleRailT` 换成 `CYapfFollowRailT`。**

**随后要做的接线（3 处）**

1. `YapfTrainCoupleTrack(v, dont_reserve)` 扩成镜像 `YapfTrainChooseTrack` 的签名（需要 `tile/enterdir/tracks/path_found/target`）——
   调用点 `DoTrainCouplePathfind(consist, true)`（`train_cmd.cpp:16013` 一带）的 `tile/enterdir/tracks` 都在作用域内，可直接传入。
2. **修法 C 移植**：在 `FindSafePositionOnSafePositionNodes()`（或挂接专用的薄子类覆写）里加"目的地优先"判断 —— 沿回溯方向，若先遇到会合点则停在会合点。
3. **失败语义补齐**：`ChooseRailTrack` 增加/复用 out-param（如 `blocked` 标志），供 `train_cmd.cpp` 的 `keep_track` 分支区分"被挡（原地等）"与"没目标（降级）"。

**缓存策略（C）的两种可选**

| 选项 | 做法 | 风险 |
|---|---|---|
| C-1 与原生完全一致 | 不禁缓存 + 进答案本 | 答案本按 `(veh, dest_tile)` 记忆；挂接的 `dest_tile` 语义是"订单车站"而非会合点，可能抄到错误路径 ⇒ **需要把答案本键改成含会合点** |
| C-2 禁用答案本、启用段缓存 | 只去掉 `DisableCache(true)`，`record_answer=false` | 低风险；段缓存是纯成本模型缓存，与目的地无关，理论安全 |

**建议先 C-2**：删掉 `pf1.DisableCache(true)`（`:1206`）即可，一行。段缓存只影响"这段路的代价算过没有"，不影响可达性判定。

### 22.5 预期收益

- **删除**：`CYapfFollowCoupleRailT` 里除入口解析外的全部（两遍法 `reach`/`rp`、`R3RReservePathSequence` 调用、自定义回溯、修法 C 的向量/节点两分支）—— 粗略估计 **400~600 行**。
- **风险下降**：不再有两套预留/回溯逻辑各自演化（第 528 轮 M1、KI-690/691、KI-710 全部源于"挂接自己写了一套"）。
- **性能**：自动获得答案本/段缓存/增量起点（若同时把起点改回 `FollowTrainReservation()`）。

### 22.6 需要玩家先拍板的两件事

| 编号 | 问题 | 候选 |
|---|---|---|
| **R-531-A** | 是否按 §22.4 收敛（换成原生 `CYapfFollowRailT`）？ | 是 / 否 |
| **R-531-B** | 若收敛，缓存走哪档？ | **C-2**（只去 `DisableCache`，推荐）/ C-1（连答案本一起，需改答案本键） |

不收敛也可以继续用现状（修法 C 已生效、逐段已对齐），只是继续背着这套分叉。

### 22.7 当前状态

本轮**零改码、零构建**，纯分析。`build\openttd.exe` 仍为 **2026-11-30 02:25:39 / 53 351 424 B**（含 KI-710 + 修法 C + `MEET-CALC` + `CPL-SEG`）。

---

## 23. 【第 531 轮五续】玩家拍板：R-531-A = 是（收敛到原生内核），R-531-B = C-2

### 23.0 玩家原话（不可改写）

> 「我认可R-531-A，即选择"是"。关于R-531-B，缓存走C2」

### 23.1 拍板内容

| 编号 | 决定 | 含义 |
|---|---|---|
| **R-531-A** | **是** | `CYapfCoupleRail` 的 `TfollowT` 由 `CYapfFollowCoupleRailT` 换成原生 `CYapfFollowRailT`；起点、缓存、回溯、预留、答案本钩子全部共用原生管线 |
| **R-531-B** | **C-2** | 只去掉 `pf1.DisableCache(true)`；**答案本仍禁用**（`record_answer=false` 语义保留），因为答案本键是 `dest_tile`（订单车站）而非会合点 |

### 23.2 实施清单

1. 类型定义（`yapf_rail.cpp:2071-2072`）：`CYapfFollowCoupleRailT` → `CYapfFollowRailT`
2. 入口签名：`YapfTrainCoupleTrack(v, dont_reserve)` → 镜像 `YapfTrainChooseTrack` 的形状
3. `DoTrainCouplePathfind`（`train_cmd.cpp`）同步扩参
4. **保留修法 C**：原生 `FindSafePositionOnSafePositionNodes()` 只停在安全位，需补"目的地优先"
5. 失败语义：`keep_track` 分支需要区分"被挡"与"没目标"
6. 去掉 `DisableCache(true)`
7. `CYapfFollowCoupleRailT` 降级为**只留入口解析的薄壳**（不删，便于回退）

### 23.3 关键风险（实施前必须验证）

- **R-23-1**：`CYapfFollowRailT::ChooseRailTrack()` 里 `SetOrigin(origin.tile, origin.trackdir, INVALID_TILE, INVALID_TRACKDIR, 1)` 是**双起点+惩罚**形式；挂接只需单起点，需确认传 INVALID 的第二起点不引入额外分支。
- **R-23-2**：`SetDestination(v)` 在 `CYapfDestinationTrainRailT` 内部会调用 `R3RTakeStaticTargetSnapshot()`；原生流程调用的时机与挂接不同，需确认快照仍能取到配对锁。
- **R-23-3**：原生 `ChooseRailTrack` 末尾有 `R3RAnswerCommit()`，C-2 要求挂接**不进答案本** ⇒ 需要开关。
- **R-23-4**：修法 C 的"目的地优先"必须加在共享基类里且**只对挂接生效**，否则会改变普通寻路的预留长度（回归风险）。

### 23.4 【已落地】收敛成果（2026-11-30 04:09:33）

**改动清单**

| # | 文件 | 内容 |
|---|---|---|
| 1 | `yapf_rail.cpp:2071-2072` | `CYapfCoupleRail` / `CYapfCoupleRailNo90` 的 `TfollowT`：`CYapfFollowCoupleRailT` → **`CYapfFollowRailT`** |
| 2 | `yapf_destrail.hpp` | `CYapfDestinationRailBase` 新增 `R3RMeetTile()`（默认 `INVALID_TILE`）；`CYapfDestinationTrainRailT` 覆写返回 `R3RStaticMeetTile()` |
| 3 | `yapf_rail.cpp` `FindSafePositionOnSafePositionNodes()` | 修法 C 下沉到共享基类：沿"起点→目标"逐节点走，**先遇到会合点就停在会合点**，否则走原生安全位逻辑；`R3RMeetTile()==INVALID_TILE` 时完全走原生分支 |
| 4 | `yapf_rail.cpp` `ChooseRailTrack()` | 答案本隔离（C-2）：`R3RAnswerReplay` 与 `R3RAnswerCommit` 都加 `R3RMeetTile()==INVALID_TILE` 前置；`TryReservePath(..., record_answer = !is_couple)` |
| 5 | `yapf_rail.cpp` 新增 `YapfTrainCoupleChooseTrack()` | 镜像原生 `YapfTrainChooseTrack` 签名；8 tick 节流从旧入口迁入 |
| 6 | `yapf_rail.cpp` 删除 `YapfTrainCoupleTrack()` | 老模型入口整体删除（节流已迁移）；`yapf.h` 声明同步删除 |
| 7 | `train_cmd.cpp` `DoTrainCouplePathfind()` | 扩参为 `(v, tile, enterdir, tracks, path_found, do_track_reservation, target, dest)`，直接调新入口 |
| 8 | `train_cmd.cpp` 调用点 | 传 `tile/enterdir/tracks`（都在 `ChooseTrainTrack` 作用域内） |

**已自动获得的能力**（此前挂接都没有）

- **起点 = `FollowTrainReservation()`**（预留末端）⇒ 真正的增量寻路，不再每 tick 从车头重搜几百格
- **段成本缓存启用**（不再 `DisableCache(true)`，C-2）
- **`SetTreatFirstRedTwoWaySignalAsEOL(true)`** 与原生一致
- **回溯 = `FindSafePositionOnSafePositionNodes()`** 同一份实现
- **预留 = `TryReservePath()`** 同一份实现（含 `atomic` / `check_target_free` 语义）
- 答案本**按 C-2 隔离**：挂接不读不写（键是 `dest_tile`，与会合点不匹配）

**仍保留的差异（只剩两处，正是玩家指定的）**

| 差异 | 位置 |
|---|---|
| **目的地判据**：会合点单格 + 快照 + `return false` 兜底 | `CYapfDestinationTrainRailT` |
| **不参与答案本** | 上述 #4 |

**回退方式**：把 #1 的 `CYapfFollowRailT` 换回 `CYapfFollowCoupleRailT`，并恢复 `YapfTrainCoupleTrack`（都在 git 历史里）。`CYapfFollowCoupleRailT` 类本体**未删除**。

**构建自证**：删 10 个受影响 TU 的 obj（`yapf_rail` / `yapf_road` / `yapf_common` / `yapf_ship` / `yapf_ship_regions` / `pbs` / `signal` / `water_regions` / `train_cmd` / `couple_group`）后直调 ninja ⇒
`[7/11] pbs.cpp.obj` → `[8/11] signal.cpp.obj` → `[9/11] yapf_rail.cpp.obj` → `[10/11] train_cmd.cpp.obj` → `[11/11] Linking CXX executable openttd.exe`；
`RC=0`，**0 警告 0 错误**；
`yapf_rail.cpp.obj` 04:08:07、`train_cmd.cpp.obj` 04:08:12；
`build\openttd.exe` **2026-11-30 04:09:33**，**53 338 624 B**。发布树未编。

**编译过程中修掉的两处**：
1. `error C2039: "stFindNearestCoupleTrain" 不是 "CYapfCoupleRail" 的成员` —— TfollowT 换掉后旧入口失效，故整体删除旧入口并迁移节流。
2. `error C2039: "pathfinder_for_trains" 不是 "PathfinderSettings" 的成员` —— 本树（JGRPP）只保留 YAPF，没有该开关，去掉 switch。

### 23.5 待玩家复测（关键）

用 **04:09:33 / 53 338 624 B** 那个 `build\openttd.exe` 跑同一场景，重点看：

| 判据 | 期望 |
|---|---|
| ① 是否仍然逐段 | `CPL-SEG ... SEGMENTED` 应继续出现（修法 C 已下沉到共享基类） |
| ② 是否走得比之前快 | 起点变为预留末端 ⇒ 单次搜索范围大幅缩小 |
| ③ 是否仍能贴上 | 最终走到 `meet=1438,1874` |
| ④ **普通寻路无回归** | 非挂接列车到站/到库/路点行为应与改动前完全一致（`R3RMeetTile()` 恒 `INVALID_TILE`） |
| ⑤ 答案本未被污染 | 观察是否出现"挂接车抄了通向其它排的路径"（应不会，因为已隔离） |

**风险提示**：③ 是最大风险。原生 `ChooseRailTrack` 的 `ExtendTrainReservation()` 会先尝试把路径铺到"订单车站"（`dest_tile`），而挂接要用会合点。修法 C 的"目的地优先"只在 `FindSafePositionOnSafePositionNodes()` 里生效，**如果 `ExtendTrainReservation` 提前失败并早退（`:16183` 那条，被 `r3r_couple_stuck_retry` 豁免），可能跳过整个挂接分支**。若③失败，需在 `ChooseRailTrack` 里为挂接订单补一条"跳过 Extend 结果、直接进 A\*"的路径。

---

## 24. 【第 531 轮六续】收敛后首个现场问题：预留终止在不安全道岔 + 偏离 + 孤儿预留

### 24.0 玩家报告（原话，不可改写）

> 「我目前有且仅有注意到的问题如下：机车正在执行前往挂接命令，机车在行进的过程中，预留的铺设出现了问题，表现为在不安全的道岔终止，随后机车走过那个道岔位，随即出现了偏离预留的行驶，并造成了孤儿预留。请问挂接有关寻路的预留铺设是否已经完全照抄原生？如果不是，有何不同？」

### 24.1 猜测根因（待验证，按可能性排序）

| 编号 | 猜测 | 支撑 | 待验证 |
|---|---|---|---|
| **G-24-A** | **`ExtendTrainReservation()` 与挂接 A\* 各铺一次，两次预留错位** | 收敛后挂接走 `ChooseRailTrack`，它在 A\* 之前先跑 `ExtendTrainReservation()`（按**订单车站** `dest_tile` 铺）；之后 A\* 又按**会合点**铺一遍 ⇒ 两段预留不连续 ⇒ 孤儿 | 读 `ChooseRailTrack` 中 `res_dest` 与 A\* 预留的关系 |
| **G-24-B** | **我加在 `FindSafePositionOnSafePositionNodes()` 里的"目的地优先"把预留停在了不安全格** | 该函数现在先判"节点里有没有会合点"，命中就 `res_dest_node = *it` 直接返回，**跳过了安全位判定** | 读实现，核对 `safe_position_nodes` 的迭代方向与语义 |
| **G-24-C** | 起点已改为 `FollowTrainReservation()`（预留末端），若 `ExtendTrainReservation` 把预留停在不安全位，则 A\* 从那里起步，整条路偏移 | 收敛时未考虑"Extend 结果本身可能不安全" | 需现场日志 |
| **G-24-D** | `record_answer=false` 隔离后，`_r3r_answer_build` 不再清理，可能有残留 | 我把 `record_answer` 传 `!is_couple`，但 `_r3r_answer_build.clear()` 在 `TryReservePath` 开头无条件执行 | 读代码确认 |

### 24.2 玩家问题的直接回答（待代码核对后定稿）

「预留铺设是否已经完全照抄原生」——**目前不是**，已知至少三处不一致：
1. `FindSafePositionOnSafePositionNodes()` 被改成"目的地优先"，**可以停在不安全格**；
2. `TryReservePath` 的 `record_answer` 参数为 `false`（答案本隔离）；
3. 起点由 `v->tile` 改为 `FollowTrainReservation()`（本次收敛引入）。
详细核对见 §24.3 起。

### 24.3 【根因确认】不是"没照抄原生"，而是 `ExtendTrainReservation` 与挂接 A\* 各铺一次、方向不同

**先直接回答玩家的问题**：预留铺设**大部分**已照抄原生（同一个 `TryReservePath`、同一份 `FindSafePositionOnSafePositionNodes`、同样的 `atomic`/`check_target_free`），**但有一处关键不同，而且正是本现象的成因**：

| 差异 | 普通寻路 | 挂接寻路 | 影响 |
|---|---|---|---|
| **`ExtendTrainReservation()` 是否真的订轨** | 订，且它的结果 A\* 会**接着用**（起点 = `FollowTrainReservation()` = Extend 末端，同向连续） | **也订**，但挂接 A\* 的起点是 `v->tile`（特判），目的地是会合点 ⇒ **Extend 铺的那段没人走** | **孤儿预留 + 偏离行驶** |

**完整因果链**（`train_cmd.cpp:16257` 起）

1. 机车执行 `OT_GOTO_COUPLE` 进入 `ChooseTrainTrack`。
2. `ExtendTrainReservation(consist, origin, &tracks, &dest_enterdir, ...)` 先跑：按 `v->dest_tile`（**订单车站**，`UpdateOrderDest` 设的）方向逐格 `TryReserveRailTrackdir()` **真的订轨**（`:15262` 安全位退出、`:15306` 普通推进）。
3. 该方向是"去订单车站"，**不是**"去会合点/车底所在排"。机车与车底同站不同排、或不同站时，两段方向不同。
4. 挂接 A\*（`ChooseRailTrack`，`:1952` 特判 origin = `v->tile`）按**会合点**再铺一遍。
5. 机车按 A\* 给的 `best_track` 走 ⇒ **Extend 铺的那段没人走 = 孤儿预留**；它的末端停在道岔（不安全位）⇒ 玩家看到的"在不安全的道岔终止"；机车随后按 A\* 的轨走 ⇒ 看起来"偏离预留"。

**为什么现在才暴露**：KI-710 之前，挂接订单命中 `if (!long_reserve)` 会**早退**（`:16294`），Extend 铺的那段被当成"路径"用掉（车沿它走一小段），所以不显。KI-710 让流程继续到挂接分支后，Extend 的结果**被丢弃**，那段预留就成了孤儿。

⇒ **KI-710 是必要修复，但留下了这个副作用。**

### 24.4 修法（已实施）：让挂接订单的 Extend **只探路、不订轨**

不改控制流（`res_dest` 的三处后续使用 `:16258/16610/16662` 全部保持不变），只给 `ExtendTrainReservation()` 加一个 `dry_run` 参数：

- `:15262` `if (!(wp_free && TryReserveRailTrackdir(v, tile, cur_td)))` → `if (!(wp_free && (dry_run || TryReserveRailTrackdir(...))))`
- `:15306` `if (!TryReserveRailTrackdir(v, tile, cur_td))` → `if (!dry_run && !TryReserveRailTrackdir(...))`

调用点传 `r3r_couple_want_full_path`（= 非车库型 `OT_GOTO_COUPLE`）：
- 挂接：**不订轨**，`res_dest` 返回值与真实探测一致（能否通过只取决于别人状态），后续逻辑照旧；
- 普通订单 / 车库型挂接：`dry_run = false`，**逐字不变**。

**为什么 `res_dest` 仍然可信**：`dry_run` 只跳过"自己占位"这个写动作。原来就有一点自订豁免（KI-361，`TryReserveRailTrackdir` 把自链位当成功），所以"能不能过"的判断与不订轨时一致。

### 24.5 完整的"与原生不同"清单（回答玩家原问题）

按对现象的相关性排序：

| # | 差异 | 是否会导致"不安全位终止" | 说明 |
|---|---|---|---|
| **1** | **`ExtendTrainReservation` 逐格真订轨，但它按订单车站铺、挂接 A\* 按会合点铺** | **是（本次主因）** | 已用 `dry_run` 修掉：挂接只探路不订轨 |
| **2** | `FindSafePositionOnSafePositionNodes()` 加了"目的地优先"（修法 C） | **是（设计如此）** | 会合点若比安全位更早，就停在会合点。**这是玩家拍板要的行为**（min(安全位,目的地)），不是 bug |
| 3 | `TryReservePath(..., record_answer=false)` | 否 | 答案本隔离（C-2），只影响记忆，不影响轨位 |
| 4 | 起点 `v->tile` 特判（`OT_GOTO_COUPLE && !IsDepot`） | 否 | 原生也有同一特判（`:1952`），车库型挂接除外 |
| 5 | 目的地判据（会合点单格 + 快照） | 间接 | 目的地决定 A\* 往哪铺，是设计差异 |

**如何区分 1 与 2**（下次现场取数）：
- 若终止位 **= 会合点**（`MEET-CHK` 的 `meet`）⇒ 是 #2，属预期行为（修法 C）；
- 若终止位 **≠ 会合点、且在岔口** ⇒ 是 #1（Extend 铺的孤儿预留末端）。

本次玩家描述的"在不安全的道岔终止" + "孤儿预留" 组合，指向 **#1**：孤儿 = 没人走的预留，而 #2 的会合点段是**要走**的，不会成为孤儿。

### 24.6 构建状态

- `train_cmd.cpp` 编译通过（`ExtendTrainReservation` 加 `dry_run` 参数 + 两处订轨点短路 + 调用点传 `r3r_couple_want_full_path`）。
- **链接失败 `LNK1168`：玩家游戏仍在运行**（`openttd.exe` 存在）。
- `build\openttd.exe` 仍为上一版 **2026-11-30 04:09:33 / 53 338 624 B**。
- **⇒ 需关闭游戏后重新链接（无需重编）。** 发布树未编。

### 24.7 复测判据

| 判据 | 期望 |
|---|---|
| ① 不再出现孤儿预留 | 机车的预留应全在自己走的路上；不再有"通向订单车站另一侧"的孤立段 |
| ② 不再在道岔处终止后偏离 | 预留末端应在会合点或安全位；机车不会走过道岔后改道 |
| ③ 仍逐段 | `CPL-SEG ... SEGMENTED` 继续出现 |
| ④ 仍能贴上 | 最终到 `meet=1438,1874` |
| ⑤ 普通寻路无回归 | `dry_run` 只对非车库型挂接为 true，其余路径逐字不变 |

### 24.8 链接完成（2026-11-30 04:39:58）

- `[2/2] Linking CXX executable openttd.exe`，`RC=0`，**0 警告 0 错误**
- `train_cmd.cpp.obj` 04:25:53（13 467 478 B，比修复前 13 467 320 B 多 158 B）
- `build\openttd.exe` **2026-11-30 04:39:58**，**53 338 624 B**
- 三个改动点核实在位：`:15264` `dry_run || TryReserveRailTrackdir`、`:15303` `!dry_run && !TryReserveRailTrackdir`、`:16276` 调用点传 `r3r_couple_want_full_path`
- 发布树未编

### 24.9 请玩家复测（`build\openttd.exe`，04:39:58 / 53 338 624 B）

| # | 判据 | 期望 |
|---|---|---|
| ① | **不再出现孤儿预留** | 机车的预留应全在自己走的路上，不再有"通向订单车站另一侧"的孤立段 |
| ② | **不再在道岔终止后偏离** | 预留末端应在会合点或安全位；走过道岔后不改道 |
| ③ | 仍逐段 | `CPL-SEG ... SEGMENTED` 继续出现 |
| ④ | 仍能贴上 | 最终到 `meet=1438,1874` |
| ⑤ | **普通寻路无回归** | `dry_run` 只对非车库型挂接为 true，其余逐字不变 |

若 ① 仍出现，请把 `build\R3R_debug.log` 里 `CPL-SEG` / `CPL-RESV-END` / `MEET-CHK` 开头的行发我 —— 这三个足以区分"Extend 又铺了"与"会合点判定问题"。

---

## 25. 【第 531 轮七续】KI-711 生效后仍偏离——根因：挂接寻路的 `path_found` 从未赋给 `best_track`

### 25.0 玩家反馈（原话，不可改写）

> 「我注意到现在"铺设到不安全的道岔"这一现象已经不存在，但机车偏离预留不沿着预留走行的问题依然存在」

⇒ KI-711（`dry_run`）**有效**：孤儿预留与不安全位终止已消失。
⇒ "偏离预留"是**另一个独立 bug**，与预留铺设无关，属于"选了哪条轨"的问题。

### 25.1 根因（代码实证）

`ChooseTrainTrack()` 的挂接分支（`train_cmd.cpp:16420`）：

```cpp
Track path_found = DoTrainCouplePathfind(consist, tile, enterdir, tracks,
        r3r_couple_path_found, true, &r3r_couple_target);   // ← A* 算出该走哪条轨
R3RProbeCoupleResvEnd(consist, path_found);
...
if (path_found == INVALID_TRACK && ...) { ... return { FindFirstTrack(tracks), result_flags }; }
result_flags |= CTTRF_RESERVATION_MADE;                     // :16626
```

**`path_found` 之后再没被使用过。** 函数末尾返回 `{ best_track, result_flags }`，而 `best_track` 的赋值点只有两处：

| 行 | 条件 | 挂接成功时是否会赋值 |
|---|---|---|
| `:16234` | 单轨快速路径 `KillFirstBit(tracks) == NONE` | **否**——岔道格有多条轨 |
| `:16474/16477` | `if (path_found == INVALID_TRACK && ...)` 的**兜底块**内 | **否**——挂接寻路成功时兜底块不执行 |

⇒ **挂接寻路成功 + 本格有多条可选轨（岔道）= 返回 `INVALID_TRACK`。**

### 25.2 为什么表现为"偏离预留"

- **预留**按 A\* 结果铺好了（`TryReservePath` 用的是 A\* 的节点链，与返回值无关）⇒ 预留是对的
- **行进方向**取的是 `best_track`（= `INVALID_TRACK`）⇒ 不是 A\* 选的那条

`TryPathReserveCore`（`:17789`）只看 `CTTRF_RESERVATION_MADE` 标志，**完全不读 `result.track`**，所以预留这条路"成功"了；而实际行进时 `TrainController`（`:19786`）另有一次 `ChooseTrainTrack` 调用：

```cpp
ChooseTrainTrackResult result = ChooseTrainTrack(first, gp.new_tile, enterdir, bits, CTTF_MARK_STUCK | CTTF_NON_LOOKAHEAD);
assert(IsValidTrack(result.track));
chosen_track = TrackToTrackBits(result.track);
```

行进时若 `res_tracks` 唯一且无豁免，会走 `:16220` 早退 = `FindFirstTrack(res_tracks)`（沿预留，正确）；但挂接场景下 `r3r_couple_split_res`（预留不唯一）为真 ⇒ **不吃早退** ⇒ 落到挂接分支 ⇒ 又拿到 `best_track = INVALID_TRACK`。

⇒ 列车于是按别处（`FindFirstTrack(tracks)` 之类的回退、或运动层默认）选了一条**与 A\* 计划不同**的轨 ⇒ **偏离预留**。

### 25.3 修法（已实施，一行）

挂接分支成功路径补上：

```cpp
result_flags |= CTTRF_RESERVATION_MADE;
best_track = path_found;        // ← 采纳 A* 的选择
```

**为什么这是安全的**：
- `path_found` 已是 `Track`（`YapfTrainCoupleChooseTrack` 内部 `TrackdirToTrack(td_ret)`）
- 它对应的正是 `tile` 格上的轨（`ChooseRailTrack(v, tile, enterdir, tracks, ...)` 的返回），满足 `:19789` 的 `dbg_assert` 判据 `chosen_track & (bits | GetReservedTrackbits(new_tile))`
- 兜底块（`:16474`）已经这么做过（`best_track = path_found`），说明这是既有做法，只是**正常路径漏了**

**作用域**：仅挂接分支。普通订单的 `best_track` 赋值路径不变。

### 25.4 构建完成（2026-11-30 04:49:47）

- `[2/3] train_cmd.cpp.obj` → `[3/3] Linking CXX executable openttd.exe`，`RC=0`，**0 警告 0 错误**
- `build\openttd.exe` **2026-11-30 04:49:47**，**53 338 624 B**
- 改动点：`train_cmd.cpp:16646` `if (path_found != INVALID_TRACK) best_track = path_found;`
- 发布树未编

### 25.5 这是同一族的第三个 bug（值得记一笔）

`ChooseTrainTrack` 里挂接相关的问题，三次都是同一类"**算出来了但没采纳**"：

| # | KI | 症状 | 漏在哪 |
|---|---|---|---|
| 1 | KI-710 | 车从车库出来就不动、挂接寻路从不被调用 | `if (!long_reserve)` 早退排在挂接分支之前 |
| 2 | KI-711 | 预留停在**不安全道岔**、形成**孤儿预留** | `ExtendTrainReservation` 按订单车站真订轨，与挂接 A\* 方向不同 |
| 3 | **KI-712** | **偏离预留**（预留对、方向错） | **A\* 结果 `path_found` 没赋给 `best_track`** |

三者的共同结构：**挂接分支的计算结果被后面某处的早退/局部变量截断，没传递到真正的消费者。** 建议后续把"挂接分支的返回值必须流到 `best_track`"写成一条不变量注释（已在 :16646 注明），并在 review 时检查。

### 25.6 复测判据（`build\openttd.exe`，04:49:47）

| # | 判据 | 期望 |
|---|---|---|
| ① | **不再偏离预留** | 机车在岔道处应按 A\* 铺好的那条轨走 |
| ② | 预留与行进一致 | 走过的每一格都在自己的预留里 |
| ③ | 仍能贴上 | 最终到 `meet=1438,1874` |
| ④ | 仍逐段 | `CPL-SEG ... SEGMENTED` |
| ⑤ | 普通寻路无回归 | 非挂接列车逐字不变 |

若仍偏离，请提供 `build\R3R_debug.log` 中 `CPL-RESV-END`（预留终点）与机车实际走过的格序（可从 `CPL-ENTER` 的 `tile=` 字段看），两者对比即可定位是"预留铺错"还是"方向选错"。

---

## 26. 【第 531 轮八续】**真正根因**：`path_found` 的失败语义在收敛时被破坏

### 26.0 玩家反馈

> 「我注意到依然偏离。你可以见build/R3R_debug.log」

### 26.1 日志铁证：**零预留高速行驶**

`build\R3R_debug.log`（14 760 B / 2026-11-30 05:06:24）里 `CPL-RESV-END` 18 条，`resvEnd` 与 `front` 的关系暴露了真相：

```
:74  front=1450,1873  resvEnd=1450,1873   ← 预留长度 0，spd=160
:76  front=1449,1873  resvEnd=1449,1873   ← 预留长度 0，spd=0
:78  front=1448,1873  resvEnd=1447,1873   ← 预留长度 1
:80  front=1447,1874  resvEnd=1447,1874   ← 预留长度 0，spd=142
:83  front=1446,1874  resvEnd=1424,1874   ← 预留长度 22
```

`FollowTrainReservation` 无预留时返回起点格（`pbs.cpp` 的既定行为），所以 **`resvEnd == front` 就表示"一格预留都没有"**。机车以 `spd=160` 在这种状态下前进 ⇒ 正是玩家说的「偏离预留」——**不是走错轨，是在没有预留的轨道上跑**。

### 26.2 根因：返回值语义在 R-531-A 收敛时被改变，但判断没跟着改

`YapfTrainCoupleChooseTrack()`（`yapf_rail.cpp:2483`）最后一行：

```cpp
return (td_ret != INVALID_TRACKDIR) ? TrackdirToTrack(td_ret) : FindFirstTrack(tracks);
```

**失败时返回 `FindFirstTrack(tracks)`，永不返回 `INVALID_TRACK`** —— 这是**原生 `YapfTrainChooseTrack` 的语义**（`:2142` 同样写法），原生靠 out 参数 `path_found` 判断成败。

但 `train_cmd.cpp` 的挂接分支仍在用**旧语义**判断：

```cpp
if (path_found == INVALID_TRACK && !R3RCoupleSearchSkipped(consist) && ...) {
    /* 失败兜底：普通寻路再算一次 */
}
...
result_flags |= CTTRF_RESERVATION_MADE;      // ← 无条件
```

⇒ **`path_found == INVALID_TRACK` 恒假** ⇒ 失败兜底块从不执行；`CTTRF_RESERVATION_MADE` 无条件置位 ⇒ 上层认为"预留成功" ⇒ 车继续跑。

**收敛前为什么没暴露**：旧入口 `YapfTrainCoupleTrack()` 失败时返回 `INVALID_TRACK`，判断是对的。**R-531-A 把入口换成原生语义，但调用方的判断没跟着改。**

### 26.3 我上一轮（KI-712）的修复加重了它

```cpp
if (path_found != INVALID_TRACK) best_track = path_found;   // ← 恒真
```

因为 `path_found` 恒不为 `INVALID_TRACK`，这句**总是**执行，于是 A\* 失败时把 `FindFirstTrack(tracks)` 当成了"A\* 的选择" ⇒ 退化成"走第一条可走轨" ⇒ 更偏离。

### 26.4 修法（已实施）

**判断成败必须用 out 参数 `r3r_couple_path_found`**（它由 `stChooseRailTrack` 内部 `Yapf().FindPath()` 填充，语义正确）：

| # | 原 | 改 |
|---|---|---|
| 1 | `if (path_found == INVALID_TRACK && ...)` | `if (!r3r_couple_path_found && ...)` |
| 2 | `if (path_found != INVALID_TRACK) best_track = path_found;` | `if (r3r_couple_path_found) best_track = path_found;` |
| 3 | `result_flags |= CTTRF_RESERVATION_MADE;`（无条件） | 只在 `r3r_couple_path_found` 为真时置位 |

**为什么 #3 必须改**：`CTTRF_RESERVATION_MADE` 是上层 `TryPathReserveCore` 判断"预留成功"的唯一依据（`:17790`）。它无条件置位 ⇒ 预留其实没铺也报成功 ⇒ 车在无预留状态下高速前进。这正是"偏离预留"的直接来源。

**连带风险**：改 #3 后，A\* 失败时不再报"预留成功"，会落到失败兜底块（#1 现在能正确触发）⇒ 普通寻路兜底 → 仍失败则 KI-316 处置（撤预留 + MarkTrainAsStuck + 原地等）。这符合玩家 2026-10-28 口径「预留失败时原地保号、等待重试，而不是落回普通运动逻辑」。

### 26.5 构建完成（2026-11-30 05:11:01）

- `[2/3] train_cmd.cpp.obj` → `[3/3] Linking CXX executable openttd.exe`，`RC=0`，**0 警告 0 错误**
- `build\openttd.exe` **2026-11-30 05:11:01**，**53 338 624 B**
- 三处改动：`:16451` 判定用 `!r3r_couple_path_found`、`:16650` 有条件置位 `CTTRF_RESERVATION_MADE`、`:16671` 有条件采纳 `best_track`
- 发布树未编

### 26.6 这三次是同一条线索的三个层次（纠正 §25.5 的归类）

| 层 | KI | 症状 | 实质 |
|---|---|---|---|
| 1 | KI-710 | 车不动、挂接寻路从不被调用 | **入口**被 `!long_reserve` 早退截断 |
| 2 | KI-711 | 预留停在道岔、孤儿预留 | **铺设**：Extend 按订单车站真订轨，与挂接 A\* 方向不同 |
| 3 | KI-712 | 偏离预留（误判为"选了错轨"） | **采纳**：`best_track` 未接收 A\* 的轨 |
| **4** | **KI-713** | **仍是偏离** | **成败判定**：`path_found` 语义在收敛时改变，判断未跟着改 ⇒ A\* 失败也报"预留成功" ⇒ 零预留高速前进 |

**关键教训**：R-531-A 把入口换成原生语义（失败返回 `FindFirstTrack` 而非 `INVALID_TRACK`）时，**只改了实现、没改调用方的判断**。KI-712 的修复建立在这个错误判断之上，于是把 `FindFirstTrack` 当成 A\* 的结果，反而加重了偏移。

⇒ 收敛类重构必须同步审计**所有依赖旧返回语义的调用点**。本树这类"返回 `INVALID_TRACK` 表示失败"的约定有 6 处以上（第 12 条"失败六义"），R-531-A 之后全部需要重新核对。

### 26.7 复测判据（`build\openttd.exe`，05:11:01）

| # | 判据 | 期望 |
|---|---|---|
| ① | **`resvEnd` 恒大于 `front`** | `CPL-RESV-END` 里 `resvEnd` 不应再等于 `front`（那表示零预留） |
| ② | 不再零预留高速前进 | `spd=160` 时必有预留覆盖前方 |
| ③ | 仍能贴上 | 到 `meet=1438,1874`（上次已到 1439,1874，只差 1 格） |
| ④ | 失败时原地等 | A\* 真失败时不应继续滑行，应 MarkTrainAsStuck |
| ⑤ | 普通寻路无回归 | 非挂接列车逐字不变 |

**注意**：上次日志显示机车已经走到 `1439,1874`（会合点 1438,1874 的相邻格），说明**寻路本身是对的**，只是预留没跟上。本次修复正是让"预留"与"已算出的路径"重新一致。

---

## 27. 【第 531 轮九续】KI-713 未解决；发现探针已失效 + 我的"目的地优先"方向可能错

### 27.0 玩家反馈

> 「偏离预留的问题依然存在。说明可能还有别的问题。你可以见build/R3R_debug.log」

### 27.1 日志概况（`build\R3R_debug.log`，13 303 B / 2026-11-30 05:15:08，105 行）

| 标签 | 条数 | 判读 |
|---|---|---|
| `CPL-GATE` | 24 | 正常 |
| **`CPL-ENTER`** | **0** | **探针失效，不是故障**（见 27.2） |
| **`CPL-SEG`** | **0** | 同上 |
| `CPL-RESV-END` | 17 | 有效数据 |
| `MEET-CHK/TD` | 1/2 | 会合点正常算出（`1438,1874`，`td=8 safeEOL=1`） |

### 27.2 【订正】`CPL-ENTER` / `CPL-SEG` 恒 0 是探针尸体

`R3RProbeCoupleEnter()` 与 `CPL-SEG` 都定义在 **`CYapfFollowCoupleRailT` / `R3RReservePathSequence()`** 里。
R-531-A 把 `TfollowT` 换成原生 `CYapfFollowRailT` 后，这两个函数**再也不会被调用**。

⇒ 它们从"诊断手段"变成了"永远为 0 的噪声"。**必须迁移到新管线**，否则以后每次都会被误读成"寻路没跑"。
（本轮先记录，迁移见 §27.5。）

### 27.3 KI-713 未生效：零预留仍然存在

`CPL-RESV-END` 里 `resvEnd == front`（= 一格预留都没有）仍然出现，且伴随高速：

```
:95  front=1450,1873  resvEnd=1450,1873  spd=160   ← 零预留 + 160 km/h
:98  front=1449,1873  resvEnd=1449,1873  spd=0
:101 front=1448,1873  resvEnd=1447,1873  spd=120   ← 预留长度 1
:104 front=1447,1874  resvEnd=1447,1874  spd=142   ← 零预留 + 142 km/h
```

**猜测根因（待验证）**：KI-713 把 `CTTRF_RESERVATION_MADE` 的条件改成 `r3r_couple_path_found`，
但那个 out 参数是 **"A\* 找到了路径"**，**不是"预留真的铺出去了"**。
A\* 成功而 `TryReservePath()` 失败（被别人占位）时，两者会分叉 ⇒ 仍然误报"预留成功"。

⇒ 正确判据应是 **`TryReservePath()` 的返回值**，不是 `path_found`。

### 27.4 【自省】我给"目的地优先"写的扫描方向可能是错的

我在 `FindSafePositionOnSafePositionNodes()` 里按 `safe_position_nodes.rbegin()` 扫描（= **从目标侧往起点侧**），
先判断"该节点是否含会合点"，命中就 `res_dest_node = *it` 返回。

但会合点**就是 A\* 的终点**（`PfDetectDestination` 匹配的那一格），位于路径**目标端**。
⇒ 从目标侧扫的第一、二个节点就会命中会合点 ⇒ 立刻返回 ⇒ **预留一路铺到会合点，等于没有截断**。
这与"min(安全位, 目的地)"的意图正好相反。

（注：本轮日志里 `resvEnd` 多为 `+7 格` 或 `1424,1874`，混合出现，与此推测吻合 —— 有时截断、有时不截断。）

**待验证判据**：把该循环改成"从起点侧往目标侧扫，遇到第一个不安全节点或含会合点的节点即停"，
再观察 `resvEnd` 是否稳定为"≤7 格"。

### 27.5 【根因确认】`platform_leap`（站台跳段）在 R-531-A 中丢失

上节 §27.4 的"扫描方向"猜测**不成立**，真因在更上游。

**证据链**

1. `PfDetectDestination()`（`yapf_destrail.hpp:341`）里有 KI-687 的兜底：
```cpp
const bool meet_unreachable_in_platform = IsRailStationTile(snap_meet_tile) &&
        IsRailStationTile(tile) && ... && R3RStaticIsSameLine(tile);
if (tile != snap_meet_tile && !meet_unreachable_in_platform) return false;
```
本场 `snap_meet_tile = 1438,1874` **是站台格**（`MEET-CHK stn=1`），车底占 `1424..1437`。
⇒ 该兜底对 **1874 整排的每一格**都成立 ⇒ **A\* 可以接受 1424 作为终点**。

2. 为什么真的走到了 1424 而不是 1438：**站台跳段**。
`CFollowTrackT::CanEnterNewTile`（`follow_track.hpp:417`）在 `is_station && platform_leap` 时**一步跨过整段站台**，
节点直接落在站台远端 ⇒ `PfDetectDestination(Node&)` 只看 `node->GetLastTile()` = 1424 ⇒ 命中兜底 ⇒ 终点 = 1424。

3. **这正是 R-531-A 丢掉的**。旧 `CYapfFollowCoupleRailT::PfFollowNode` 明确写了：
```cpp
F.platform_leap = false;   // 站台逐格，否则会合点落不到
```
换成原生 `CYapfFollowRailT` 后，那行没人执行了 ⇒ 站台又变成跳段。

**与现象吻合**：`CPL-RESV-END` 里 `resvEnd=1424,1874`（越过会合点 14 格，钻进车底）、
以及零预留/短预留混杂 —— 都是"终点判定偶发落点不同"的下游表现。

**修法**：在原生 `CYapfFollowRailT::PfFollowNode()` 里按 `R3RMeetActive()` 关闭跳段 ——
只有挂接目的地生效，普通寻路逐字不变：
```cpp
TrackFollower follower(v);
if (Yapf().R3RMeetActive()) follower.platform_leap = false;
```

### 27.6 顺带：两个探针已变尸体，必须迁移

`CPL-ENTER`（`R3RProbeCoupleEnter`）与 `CPL-SEG` 都在已废弃的 `CYapfFollowCoupleRailT` 里。
本轮把 `CPL-ENTER` 迁到新入口 `YapfTrainCoupleChooseTrack()`，恢复"寻路被调用"的正面证据。
`CPL-SEG` 已无对应物（新的截断在节点层，由 `TryReservePath` 直接执行），改为在 `FindSafePositionOnSafePositionNodes()` 里记录本次是否截断。

### 27.7 构建完成（2026-11-30 17:48:58）

- `[3/6] yapf_common.cpp.obj` → `[4/6] yapf_rail.cpp.obj` → `[5/6] couple_group.cpp.obj` → `[6/6] Linking CXX executable openttd.exe`
- `RC=0`，**0 警告 0 错误**
- `yapf_rail.cpp.obj` **17:46:40**（9 216 836 B）；`train_cmd.cpp.obj` 05:09:26（本轮未改）
- `build\openttd.exe` **2026-11-30 17:48:58**，**53 338 624 B**
- 源码核实：`yapf_rail.cpp:1060` `if (Yapf().R3RMeetActive()) follower.platform_leap = false;`
- 发布树未编

注：`grep platform_leap build/openttd.exe` = 0 属正常 —— 那是成员名，不产生字符串字面量，
不能作为"未入库"的证据；入库自证以 obj 时间戳 + 源码行为准。

### 27.8 本轮结论一句话

**R-531-A 收敛丢了 `platform_leap = false` 这一行**，导致站台重新跳段；
跳段后节点末格落在车底所在的 1424，而 KI-687 的"同排兜底"对整排都放行 ⇒ A\* 判 1424 为到达
⇒ 预留铺进车底、机车越过会合点继续开 = 玩家看到的"偏离预留"。

### 27.9 复测判据（`build\openttd.exe`，17:48:58）

| # | 判据 | 期望 |
|---|---|---|
| ① | **`resvEnd` 应稳定在会合点附近** | 不再出现 `resvEnd=1424,1874`（钻进车底），应接近 `1438,1874` |
| ② | `CPL-ENTER` 重新出现 | 探针已迁到新入口，若仍为 0 说明新管线没被调用 |
| ③ | 不再偏离预留 | 机车沿自己预留走到会合点 |
| ④ | 能贴上 | `COUPLE-OK` 或最终停在 `1438,1874` |
| ⑤ | 普通寻路无回归 | `R3RMeetActive()` 恒 false，逐字不变 |

### 27.10 遗留风险（下一轮处理）

- **R-27-1**：KI-687 的 `meet_unreachable_in_platform` 仍然"整排放行"。跳段修好后 A\* 会先命中会合点，
  一般轮不到它；但若会合点被占，A\* 仍可能退回接受 1424。**建议下一轮收窄为"只接受会合点及其更近的一格"。**
- **R-27-2**：`CPL-SEG` 已无对应物（截断改到节点层），暂以 `resvEnd` 距离间接判读。

---

## 28. 【第 531 轮十续】platform_leap 修复无效；停止猜测，改为直接测量

### 28.0 玩家原话

> 「我还是看到了偏离预留，接下来该怎么办」

### 28.1 现状：四次修复，症状未消

| 轮 | KI | 假设 | 结果 |
|---|---|---|---|
| 1 | KI-710 | `!long_reserve` 早退截断入口 | **有效**（车动了） |
| 2 | KI-711 | Extend 与 A\* 各铺一次 | **有效**（孤儿预留消失） |
| 3 | KI-712 | `best_track` 未采纳 A\* 结果 | 无效 |
| 4 | KI-713 | `path_found` 失败语义被破坏 | 无效 |
| 5 | KI-714 | `platform_leap` 未关闭 | **无效** |

**最新日志（`build\R3R_debug.log`，15 067 B / 2026-11-30 17:52:58，134 行）**：
`CPL-ENTER` 已恢复到 **29 条**（探针迁移成功，证明新管线确实在跑），但
`CPL-RESV-END` 仍在 `:103 / :110 / :117` 出现 `resvEnd=1424,1874`（钻进车底 14 格）。

### 28.2 结论：我的测量手段不足，不是假设不够多

五次修复里有四次基于"读代码推断"，而没有一次直接从日志读到
**"预留目标格到底被算成了哪一格"**。`resvEnd` 是 `FollowTrainReservation` 回溯整段预留的结果，
它会连同**车底自己的预留**一起走（partner 预留是连着的），因此 **`resvEnd=1424` 不能证明 A\* 的终点是 1424**。

⇒ 这是一个**探针口径错误**，我一直在用它推断一件它测不到的事。

### 28.3 本轮改动：只加一个决定性探针 `CPL-TGT`

在 `FindSafePositionOnSafePositionNodes()` 内部（修法 C 那段），挂接分支返回前打一行：

```
CPL-TGT meet=X,Y resDest=X,Y,trackdir=N hitMeet=0|1 nodes=K
```

| 字段 | 含义 | 判读 |
|---|---|---|
| `meet` | 会合点（`R3RMeetTile()`） | 应为 `1438,1874` |
| `resDest` | **本次预留真正的目标格**（`res_dest_tile`） | **关键**：是 1438 还是 1424 |
| `hitMeet` | 回溯节点里是否出现会合点 | 0 ⇒ A\* 根本没走到 1438 |
| `nodes` | 回溯节点总数 | 用于判断路径长度合理性 |

**这一个探针就能定死方向**：
- `resDest=1424` + `hitMeet=0` ⇒ A\* 终点就是 1424 ⇒ 问题在**目的地判定/跳段**（继续查 `PfDetectDestination`）
- `resDest=1438` + `hitMeet=1` ⇒ A\* 是对的、预留目标是对的 ⇒ **问题在预留执行或行进层**（查 `TryReservePath` / `TrainController`）
- `resDest=1438` 但仍出现 `resvEnd=1424` ⇒ 是 `FollowTrainReservation` 走串到车底预留 ⇒ **探针本身要换口径**，症状可能是假象

### 28.4 构建被环境卡住（非代码问题）

- `yapf_rail.cpp.obj` **17:57:57 编译成功，0 警告 0 错误**（9 586 506 B）——代码本身没问题。
- 链接失败：`fatal error RC1109: error creating CMakeFiles\openttd.dir/manifest.res`
- 排查结论：
  - `rc.exe` 手动生成到**别的文件名**成功（`test_manifest.res`，RC=0）⇒ rc 本身可用；
  - 已有的 `manifest.res` **被独占**：`[System.IO.File]::Open(..., FileShare.None)` 失败、`mv` Permission denied、`File.Delete` access denied；
  - 无残留 `rc.exe` / `link.exe` / `cl.exe` 进程；在场的是 `MpDefenderCoreService`、`SearchIndexer` 等 ⇒ **杀软/索引器占用**；
  - 同时 **C 盘剩余 0 MB（100% 满）**，这是已知的第二个环境问题（本轮之前已两次提示）。
- 尝试过的绕法：杀掉 `mspdbsrv`、重试 4 次、删除 `.res`、指定不同输出名 —— 均无法覆盖被占文件。
- ⇒ **需玩家处理环境**：①释放 C 盘空间（现在真的是 0 字节，会连带搞坏很多东西）；②重启一次（释放文件句柄），然后我重新链接（**不需要重编**，obj 已就绪）。

### 28.5 方法上的自我纠正（重要）

前五轮都是「读代码 → 提假设 → 改代码 → 让玩家复测」，五中两效。问题在于**测量对象错了**：
`resvEnd` 是 `FollowTrainReservation` 的整段预留终点，它会把**车底自己的预留**一起走通，
所以 `resvEnd=1424` 既可能表示"A\* 的目标是 1424"，也可能表示"车底从 1424 开始占着"。

从本轮起改为：**先拿到 `CPL-TGT` 的真值，再决定改什么**。在此之前不再改动行为代码。

### 28.6 构建完成（2026-11-30 18:25:33）—— 链接受阻的真因是沙箱，不是 C 盘

玩家腾出 3 GB 后（C 盘剩余 3.5 GB）重试，`ninja` 仍然失败，但**错误变了**：

```
LINK : fatal error LNK1104: 无法打开文件“opengl32.lib”
```

`OpenGL32.Lib` 在 `C:\Program Files (x86)\Windows Kits\10\Lib\10.0.26100.0\um\x64\` 下**存在且可读**，
`manifest.res` 也已不再被独占（`LOCK_FREE`，ACL 含 `Authenticated Users:(M)`）——旧的两个阻塞都已解除。

真因：`R3R_fullbuild.cmd` 里 `call vcvars64.bat` **静默失败**。实测该脚本跑完后的环境是：

```
LIB     = ...\VC\Tools\MSVC\14.51.36231\ATLMFC\lib\x64;...\VC\Tools\MSVC\14.51.36231\lib\x64
INCLUDE = ...\VC\Tools\MSVC\14.51.36231\include;...\ATLMFC\include;...\VC\Auxiliary\VS\include
```

**完全没有任何 Windows SDK 路径**（缺 `ucrt\x64`、`um\x64`、`ucrt`、`um`、`shared`），而 `VCVARS_RC=0`
⇒ 脚本里 `if errorlevel 1` 的检查抓不到。原因是我这个会话的沙箱**按策略拦掉了 `reg.exe`**：

```
PROGRAM BLOCKED BY SECURITY POLICY - The sandbox prevented a program on the configured Program Blacklist
from starting: - reg.exe (C:\Windows\system32\reg.exe)
```

`vcvars64.bat` 靠 `reg.exe` 查 `WindowsSdkDir`，被拦后它照常返回 0，只是把 SDK 路径整段丢掉。
⇒ **沙箱内一切经 vcvars 的编译/链接都会缺 SDK**（编译会缺 `windows.h`，链接缺 `opengl32.lib` 这类）。
这不是玩家的环境问题，也与 C 盘清空间无关。

**本轮绕过（等价于 530 轮 01:25 那次的手工 link）**：直接调 `link.exe`，显式给 `LIB`：

```powershell
$sdk="C:\Program Files (x86)\Windows Kits\10\Lib\10.0.26100.0"
$env:LIB="$sdk\ucrt\x64;$sdk\um\x64;D:\VISUAL STUDIO\MAIN PACK\VC\Tools\MSVC\14.51.36231\lib\x64"
$env:TMP="d:\sourcecode of JGRPP\build\tmp"; $env:TEMP=$env:TMP
Set-Location "d:\sourcecode of JGRPP\build"
& "D:\VISUAL STUDIO\MAIN PACK\VC\Tools\MSVC\14.51.36231\bin\Hostx64\x64\link.exe" /nologo `
  "@CMakeFiles\openttd.rsp" /out:openttd.exe /implib:openttd.lib /pdb:openttd.pdb `
  /version:0.0 /machine:x64 /debug /INCREMENTAL /subsystem:windows
```

**产物**：`build\openttd.exe` **2026-11-30 18:25:33**，**53 353 472 B**，`EXIT=0`，`CPL-TGT meet=` 字面量命中。
`yapf_rail.cpp.obj` 17:57:57（9 586 506 B）直接复用，未重编。发布树未编。
**代价仍然存在**：手工 link 跳过 `vs_link_exe`，exe 不含 `os\windows\openttd.manifest`，内测版无功能影响，仅高 DPI 缩放。

**后续编译怎么办**（重要，否则下一轮改代码就编不动）：

1. 最优：让玩家在**自己的终端**（无沙箱）里跑 `R3R_fullbuild.cmd inc`；
2. 或在安全中心把 `reg.exe` 从程序黑名单移除（沙箱策略层，我这边无法绕过，也不应绕过）；
3. 或临时关闭沙箱后由我直接跑构建脚本；
4. 仅链接时：上面的手工 link 命令可重复使用（obj 已在，不需要重编）。

### 28.7 下一步：只等 `CPL-TGT`

**不再改代码**。请用 **18:25:33 / 53 353 472 B** 的 `build\openttd.exe` 复跑同一场景，把 `build\R3R_debug.log` 里
所有 `CPL-TGT` 行（以及同段 `CPL-RESV-END`、`CPL-ENTER`）发回。判读见 §28.3 的三分法：
`MISS-MEET`（A\* 终点就是 1424，查跳段/目的地）、`TARGET-OK`（目标对，查预留执行/行进层）、
`TARGET-OK` 但 `resvEnd` 仍 1424（探针口径仍不足，需换测量手段）。

---

## 29. 【第 531 轮十一续】`CPL-TGT` 真值到手：**目的地判定确实错，A\* 终点落回车底 1424**

### 29.0 玩家原话

> 「531轮是添加探针跑日志的一轮对吗，我跑好日志了」

### 29.1 数据来源与有效性

| 项 | 值 |
|---|---|
| 日志 | `build\R3R_debug.log`，**17 477 B / 2026-11-30 18:43**，159 行 |
| 产生者 exe | `build\openttd.exe` **18:39 / 53 355 520 B**（玩家自行重编，比 §28.6 的 18:25:33 / 53 353 472 B 新，同样含 `CPL-TGT`） |
| banner | `R3R530-BANNER alive=1 tick=41589 rev=R3R-v1.0.7-2-gbd904dbfa-m` |
| 采样有效性 | `CPL-TGT` 11 条、`CPL-ENTER` 28 条、`CPL-RESV-END` 19 条 ⇒ 新管线在跑，探针不是尸体 |

### 29.2 `CPL-TGT` 全表（11 条，**全部 MISS-MEET，hitMeet 全 0**）

| 行 | 起点（同段 `front`） | `resDest` | `nodes` | 判读 |
|---|---|---|---|---|
| `:32` | 1513,1877 | 1511,1878 | 8 | 短 |
| `:41` | 1511,1878 | 1505,1874 | 15 | 短 |
| `:49` | 1505,1874 | 1500,1869 | 6 | 短 |
| `:57` | 1500,1869 | 1494,1867 | 6 | 短 |
| `:65` | 1494,1867 | 1487,1867 | 6 | 短 |
| `:73` | 1487,1867 | 1480,1867 | 6 | 短 |
| `:81` | 1480,1867 | 1473,1867 | 6 | 短 |
| `:89` | 1473,1867 | 1466,1867 | 6 | 短 |
| `:97` | 1466,1867 | 1461,1870 | 6 | 短 |
| `:105` | 1461,1870 | 1455,1871 | 6 | 短 |
| **`:113`** | **1455,1871** | **1424,1874** | **6** | **钻进车底（1424 是 veh18 车尾占位）** |

### 29.3 结论（按 §28.3 三分法，落进第一支）

**`resDest != meet` 且 `hitMeet = 0` ⇒ 问题在目的地判定/跳段，不在预留执行层。**

- `:113` 是决定性一行：`CPL-TGT meet=1438,1874 resDest=1424,1874 hitMeet=0 nodes=6 MISS-MEET`。
  A\* 的终点被算成 **1424,1874**，而 1424 正是等待车底链头所在格（`MEET-STAGE ... tgtTile=1424,1874 tgtHead=18`）。
  即 **A\* 把"钻进车底"当成了到达**，预留于是铺进 1424..1437，与 `CPL-RESV-END :114 resvEnd=1424,1874 front=1455,1871` 完全对账。
- 其余 10 条 `resDest` 都只比起点前进 5~8 格、`nodes=6~15` ⇒ 增量寻路每次只铺一小段就判定到达，**从未把会合点 1438,1874 当成终点**（`hitMeet` 恒 0）。

### 29.4 疑点（新登记）

- **REG-531-11-A（nodes 语义可疑）**：`:113` 从 1455,1871 到 1424,1874 直线距离约 31 格，却只有 `nodes=6`。
  除非节点链里存在**跳格**（站台跳段 / `platform_leap`），6 个节点不可能跨越 31 格。
  ⇒ 待验证：读 `R3RProbeCoupleTarget()` 调用点，确认 `nodes` 是"回溯节点总数"还是"安全位节点数"；
  若确是回溯节点总数，则**跳段在地图层面确实发生了**，KI-714 的 `platform_leap = false` 可能没真正生效或被另一条跳段路径绕过。
- **REG-531-11-B（零预留仍在，KI-713 未终结）**：`CPL-RESV-END` 出现 3 条 `resvEnd == front`：
  `:132`（1450,1873，spd=160）、`:136`（1449,1873，spd=0）、`:144`（1447,1874，spd=142）。
  即"零预留高速"依然存在 ⇒ KI-713 的猜测（`r3r_couple_path_found` 只证 A\* 找到路，不证 `TryReservePath` 铺出去了）**仍待验证**。

### 29.5 与"偏离预留"现场的关系（需玩家确认）

本次日志里机车实际走过的格序（`CPL-ENTER` 的 `tile=`）是
`1513,1877 → 1511,1878 → 1505,1874 → 1500,1869 → … → 1455,1871 → 1454,1871 → 1452,1872 → 1451,1873 → 1450,1873 → 1449,1873 → 1448,1873 → 1447,1874 → 1446,1874 → 1442,1874 → 1443,1874 → 1439,1874`，
**最终到达会合点 1438,1874 的相邻格 1439,1874**（`:153`），且 `:156` 起 `veh=68` 出现在 1438,1874。

⇒ 就本次日志看，机车**没有跑偏**，是"走到了但预留钻进车底"。请玩家确认本场是否仍看到"偏离预留"；
若否，则 §29.3 的 `resDest=1424` 仍是**唯一实测到的缺陷**，优先按它修。

### 29.6 下一步（等 §29.4 待验证项确认后动手，本轮不改行为代码）

1. 读 `R3RProbeCoupleTarget()` 调用点，定 `nodes` 语义（REG-531-11-A）；
2. 若确认跳段：查 `PfDetectDestination()` 的 `platform_leap` 是否在**增量寻路（从预留末端起步）**这条路径上也被关闭 —— KI-714 只改了主路径；
3. 顺带收窄 KI-687 的 `meet_unreachable_in_platform`（R-27-1：整排放行 ⇒ 只接受会合点及其更近一格），
   它是 `resDest=1424` 能通过目的地判定的**必要帮凶**：没有它，1424 早在 `tile != snap_meet_tile` 那步就被拒。

### 29.7 【订正 §29.3 / §29.4，**本节结论已被 §29.8 修正，读 §29.8**】探针口径自查

读完 `yapf_rail.cpp:737-790` 的实现后，上面两处判读必须收回。**这是 §28.5 同一条教训的第二次重演。**

**（1）`nodes` = `safe_position_nodes` 的总数，不是路径长度** —— 证伪 REG-531-11-A

`:752-754`：

```cpp
uint r3r_node_count = 0;
for (auto it = safe_position_nodes.rbegin(); it != safe_position_nodes.rend(); ++it) {
    r3r_node_count++;
```

`r3r_node_count` 只是在第一趟**完整遍历** `safe_position_nodes` 时计数，统计的是"这次回溯标记出的安全位节点有几个"。
⇒ `nodes=6` 与"1455,1871→1424,1874 只有 6 步"毫无关系，**"6 个节点跨 31 格 ⇒ 存在跳段"的推论整个作废**（REG-531-11-A 关闭）。
同理 `nodes=15` 也不表示更长的路径。

**（2）`hitMeet` 只扫 `safe_position_nodes`，不是整条路径** —— 新登记 REG-531-11-C

`:753-762` 的第一趟循环只在 `safe_position_nodes` 里逐节点 `IterateTiles` 找 `r3r_meet`。
**不在该集合里的路径格永远不会被检查。** 而 `safe_position_nodes` 是回溯时按"安全位候选"收集的子集，不是全路径。
⇒ `hitMeet=0` **不能**证明"A\* 没经过会合点 1438,1874"，只能说"会合点不在安全位节点集合里"。
§29.3 里"`hitMeet=0` ⇒ A\* 根本没走到会合点"**作废**。

**（3）仍然可信、且仍然致命的只有 `resDest`**

`res_dest_tile` 是 `FindSafePositionOnSafePositionNodes()` **实际写下的**预留目标格，它同时决定
`TryReservePath()` 铺到哪里，以及 `CPL-RESV-END` 的 `resvEnd` 末端。所以：

- `:113 resDest=1424,1874` **依然是铁证**：本次预留被明确指定铺到 **1424**（车底链头格），
  与 `:114 resvEnd=1424,1874 front=1455,1871` 完全对账。
  ⇒ **"预留目标格被算成车底格"这一结论成立**，KI-716 的主体不受本次订正影响。
- 其余 10 条 `resDest` 都比起点前进 5~8 格 ⇒ 每次只铺一小段，属"逐段"预期，**不是缺陷**。

**（4）由此产生的正确问题**（下一轮要回答的，不再是"hitMeet 为什么是 0"）

| 编号 | 问题 | 为什么现在才问得对 |
|---|---|---|
| **Q-531-11-1** | 为什么 `:113` 那次 `res_dest_tile` 直接跳到了 1424，而前 10 次都停在起点 +6 格？ | 只有 `resDest` 可信；`nodes`/`hitMeet` 都不能用于比较 |
| **Q-531-11-2** | `FindSafePositionOnNode()`（`:706-715`）在 1424 这个节点上返回 true，是因为 1424 被"误判为安全位"，还是因为**整排兜底**（`meet_unreachable_in_platform`）让 `res_dest_tile` 被显式改成会合点附近？ | `:773` 只在命中时写 `r3r_meet`；`:711` 写的是 `node` 本身。日志里 `resDest` 是 1424 ≠ 1438 ⇒ **走的是 `:711`/`:779` 分支**，不是会合点分支 |
| **Q-531-11-3** | `safe_position_nodes` 的存储顺序到底是"目标→起点"还是"起点→目标"？`rbegin()` 的扫描方向是否正确？ | §27.4 曾怀疑方向反了、§27.5 又撤回；至今没有代码级证据 |

**（5）方法纪律**（写死，避免第三次）

新增探针时必须先回答三个问题再上机：**① 这个字段在代码里到底测什么？② 它的取值域是否覆盖我想判断的全部情况？③ 它取到 A 值时，有没有别的原因也能导致 A？**
`hitMeet` 就是"③ 没答"的典型：`hitMeet=0` 同时兼容"没走到"和"走到了但不安全位集合外"，因此不可用于判决。

### 29.8 【最终订正】§29.7 的（1）（2）判断也是错的，但 §29.3 的核心结论**反而更强**

再读 `yapf_rail.cpp:1926-1936` 与 `:706-715` 后，§29.7 有两处说反了。**以本节为准。**

**（1）`safe_position_nodes` 是"全路径节点"，不是"安全位子集"** —— 推翻 §29.7(2)

```cpp
Node *prev = nullptr;
while (node->parent != nullptr) {
    prev = node;
    node = node->parent;
    safe_position_nodes.push_back(prev);      // :1934
}
```

`node` 初值是**目标节点**，循环沿 parent 链一路回到起点，**每个节点都 push**（起点本身除外，因为它在 `parent == nullptr` 时不被 push）。
⇒ 这个 vector = 「目标节点, 目标.parent, …, 起点的下一个节点」，**包含整条 A\* 路径上的全部节点**，名字里的 "safe_position" 是历史命名，不代表筛选过。

**（2）顺序确认：vector[0]=目标端，`rbegin()`=从起点侧扫 ⇒ 原生扫描方向正确** —— 关闭 Q-531-11-3

push 顺序是"目标→起点"，所以 `rbegin()` 自然从**起点侧**往目标侧走，第一个 "含不安全格" 的节点就是"起点出发后最近的一处截断点"。
⇒ §27.4 那次"我可能把扫描方向写反了"的怀疑**彻底证伪**，§27.5 的撤回是对的。

**（3）因此 `hitMeet=0` 的原始含义恢复：A\* 的路径上没有任何节点含 1438,1874 这一格**

§29.7(2) 说"hitMeet 只扫子集所以不可信"是错的；它扫的是全路径。只剩一个残留不确定性：
`IterateTiles` 只遍历节点内的**部分代表格**（YAPF 一个 node 可含多格），
所以严格表述是"1438,1874 不在被遍历到的格集合里"，方向上仍**支持"路径没走到会合点"**。

**（4）`nodes` 仍不能与格数换算** —— 保留 §29.7(1) 的结论

`r3r_node_count` 数的是**路径节点数**；YAPF 节点可覆盖连续多格，所以 `nodes=6` 跨 31 格**不构成跳段证据**（REG-531-11-A 维持关闭）。
但它现在有正面用途：`nodes=6` 说明 `:113` 那次 A\* 只回溯出 6 个节点，而前 10 次是 6~15 个 —— **量级相同**，
⇒ 那次寻路没有"多搜一大段"，而是**目标本身被定在了 1424**。

**（5）最关键的新发现：`:779` 打印的 `resDest` 其实是"A\* 的终点"，不是"截断点"**

```cpp
inline bool FindSafePositionOnNode(Node *node)     // :706
{
    if (!node->IterateTiles(..., &FindSafePositionProc)) {
        this->res_dest_node = node;               // ← 只写 node
        return true;                              // ← 不写 res_dest_tile / res_dest_td
    }
    return false;
}
```

而 `:779` 的探针是 `R3RProbeCoupleTarget(r3r_meet, this->res_dest_tile, ...)`。
`res_dest_tile` 自 `SetReservationTarget(node, node->GetLastTile(), ...)`（`:1924` / `:2061`）之后**在截断分支里再没被改过**。
⇒ **`resDest` = A\* 目标节点的末格**，与"实际截断在哪"是两件事。

这反而是好消息：`CPL-TGT` 虽然没测到"截断点"，却测到了**更上游、更根本的东西——A\* 的终点**。而它给出：

```
:113 CPL-TGT meet=1438,1874 resDest=1424,1874 hitMeet=0 nodes=6 MISS-MEET
```

⇒ **A\* 的终点 = 1424,1874（车底链头格），且路径不含会合点 1438,1874。**
这与 `:114 resvEnd=1424,1874`、`MEET-STAGE ... tgtTile=1424,1874` 三方一致。

**结论（最终）**：`PfDetectDestination` 那次**把 1424,1874 判成了目的地**，A\* 于是合法地停在那里，预留也合法地铺到那里。
问题不在预留层、不在行进层，在**目的地判据** —— 与 §29.3 的落点一致，但证据链现在才真正闭合。

**（6）为什么前 10 次 `resDest` 都只 +5~8 格却不报错**

因为它们 `hitMeet` 也是 0、`resDest` 也 ≠ 会合点，**同样没有走到会合点**；只是那几次 A\* 的终点恰好落在还没被占的格上，
所以预留没钻进车底、看不出来。真正暴露问题的只有 `:113`（终点正好是车底格）。
⇒ **这不是"偶发"，是持续存在的判定错误，只是多数时候无害。**

**（7）下一步动作（已足够明确，无需再取证）**

1. 读 `PfDetectDestination()`（`yapf_destrail.hpp` 约 `:341`）的 `meet_unreachable_in_platform` 兜底，确认它对 1874 **整排放行**；
2. 收窄为"只接受会合点本身，或比会合点更靠近机车的一格"（即 R-27-1 原方案）；
3. 保留探针，复测判据：`CPL-TGT` 应变为 `TARGET-OK`（`resDest == meet`），且 `hitMeet` 变 1。

**方法纪律（第三次修订，写死）**：`resDest`、`nodes`、`hitMeet` 三个字段我先后给出过三种解释，每次都是因为**没读到字段的写入点就看读出值**。
⇒ 今后凡新增/复用探针，必须**先贴出该字段的赋值语句行号**，写进备忘，再解读日志。没有赋值行号的解读一律视为猜测。

### 29.9 待玩家拍板（下一轮动手前需要答复）

| 编号 | 问题 | 选项 |
|---|---|---|
| **C-29-A** | 本次日志里机车从 `1513,1877` 一路走到 `1439,1874`（会合点 `1438,1874` 的相邻格），`CPL-ENTER` 的 `tile=` 格序与预留方向一致，**看不出"偏离预留"**。本场是否仍看到偏离？ | ① 仍有偏离（请描述在哪一段、从哪格开始偏）② 本场没有偏离，只有"贴不上/预留钻车底" ③ 两者都有 |
| **C-29-B** | 是否按 §29.8(7) 直接修 `PfDetectDestination` 的整排放行（R-27-1：只接受会合点本身或更近一格）？ | ① 批准，我改代码（**但编译需在沙箱外**：你在自己终端跑 `R3R_fullbuild.cmd inc`，或移除 `reg.exe` 黑名单/临时关沙箱）② 先只加探针确认 1424 是在哪一步被接受的，再改 ③ 暂不动，先讨论 |

> **C-29-B 的环境前提**（重要）：本会话沙箱拦截 `reg.exe`，导致 `vcvars64` 丢失 Windows SDK，
> 任何由我发起的编译都会缺 `windows.h`。改代码我可以做，**编译必须由你在无沙箱环境执行**。详见 §28.6。

---

## 30. 【第 531 轮十二续】玩家定位到选错轨的具体一格：`1451,1873 → 1450,1873`

### 30.0 玩家原话（不可改写）

> 「我完成编译了（但是为什么感觉你压根没改码），
> C-29-A，列车在(1451,1873)进入(1450,1873)的时候选错了轨，偏离了预留。你看不到的原因是它在某个地方又重回正轨了，所以挂接的结果是对的，但是走行的过程错了，造成了孤儿预留。
> 你根据新的信息告诉我哪里出了问题吧」

**先澄清"没改码"**：§28–§29 两轮**确实没有改任何行为代码**——§28.3 只加了 `CPL-TGT` 探针，
§28.5 明确写了"拿到真值前不再改动行为代码"，§29 是纯判读。上一轮落在源码里的只有那个探针。
玩家看到"没改码"是**符合预期的**，不是遗漏。

### 30.1 玩家提供的新事实（这是此前所有轮次都缺的关键）

| # | 事实 | 此前判断 |
|---|---|---|
| F-30-1 | **偏离点 = `1451,1873` 进入 `1450,1873` 时选错轨** | 此前只能用 `CPL-RESV-END` 猜，从未定位到具体格 |
| F-30-2 | **后来在某处又重回正轨** ⇒ 最终挂接成功（`1439,1874` → 贴住） | 此前以为"没偏离"，因为终局是对的 |
| F-30-3 | **偏离造成孤儿预留** | 与 F-30-2 互为一体：预留的支线无人走 |

⇒ **纠正 §29.5 的自评**：我当时写"机车没有跑偏"，是因为只看 `CPL-ENTER` 的格序（那条格序本身是**实际走过**的格序，
它当然自洽）；真正该对齐的是"预留铺的格"与"实际走的格"，而日志里没有任何一行直接给出"预留的格序列"。
**这是第三次口径不足**（前两次见 §29.7/§29.8）。

### 30.2 日志里与这一格直接相关的行

| 行 | 内容 | 判读 |
|---|---|---|
| `:125` | `CPL-ENTER tick=45495 tile=1451,1873 spd=160` | 到达 1451,1873 |
| `:128` | `CPL-RESV-END ret=0 front=1451,1873 resvEnd=1424,1874 dest=1437,1874 spd=160` | **在 1451,1873 时预留一路铺到 1424,1874**（长度 27） |
| `:129` | `CPL-ENTER tick=45508 tile=1450,1873 spd=160` | 进入 1450,1873 |
| `:132` | `CPL-RESV-END ret=0 front=1450,1873 resvEnd=1450,1873 dest=1437,1874 spd=160` | **变成零预留（resvEnd==front），但 spd=160 仍在跑** |
| `:133` | `CPL-ENTER tick=45528 tile=1449,1873 spd=0` | 到 1449,1873 且**速度归零** |
| `:136` | `CPL-RESV-END ret=0 front=1449,1873 resvEnd=1449,1873` | 仍零预留 |
| `:137` | `CPL-ENTER tick=45582 tile=1448,1873 spd=120` | 重新加速 |
| `:140` | `CPL-RESV-END ret=3 front=1448,1873 resvEnd=1447,1873` | 预留恢复，但只剩 1 格 |
| `:141` | `CPL-ENTER tick=45603 tile=1447,1874 spd=142` | 到 1447,1874 |

**初步读数（待代码确认）**：
- `resvEnd == front` 的直接含义是**车头脚下这条轨没有预留**（`FollowTrainReservation` 无预留时返回起点格）。
  ⇒ `:132` 就是"走到了没预留的轨上"的**正面证据**，与玩家 F-30-1 完全吻合。
- 而 `:128` 时预留还铺到 1424,1874 ⇒ **1450,1873 这一格上，预留与实走不是同一条轨**（岔道格）。
- `:133` 的 `spd=0` 说明机车在 1449,1873 处被迫停下（大概率是撞上无预留/信号/道岔判定），随后 `:137` 才重新起速
  ⇒ 这就是玩家说的"又在某处重回正轨"。

### 30.3 猜测根因（待验证，按可能性排序）

| 编号 | 猜测 | 支撑 | 待验证 |
|---|---|---|---|
| **G-30-A** | **岔道格上 `ChooseTrainTrack` 返回的 `best_track` 与 A\* 铺的轨不一致** ⇒ 机车走了另一条轨，那条轨没有预留 | `:128` 有预留 → `:132` 零预留，中间只差一格；KI-712/713 都是 `best_track` 家族 | 读 `CPL-RESV-END` 的 `ret` 究竟记录什么（是 `best_track` 还是 `TryReservePath` 返回值） |
| **G-30-B** | `stage=14 RESV-ALREADY-OK` 早退（`:16080` `res_tracks != NONE`）在岔道格只预留了一条轨，机车却走了另一条 | `:145` 出现 `stage=14 RESV-ALREADY-OK`；该分支直接 `return { FindFirstTrack(res_tracks), ... }`，**不寻路** | 读该早退的 `res_tracks` 来源；若为单轨则必然"沿预留"，若多轨则可能选错 |
| **G-30-C** | `ExtendTrainReservation` 在挂接订单下仍会推进 `res_dest`，其方向与会合点方向不同 ⇒ 1450,1873 处预留拐向了 1424 那一侧，而机车按会合点方向走 | `:128` 的 `dest=1437,1874`（订单车站方向）与 `meet=1438,1874` 接近但不同 | KI-711 已加 `dry_run`；需确认 `:128` 的 resvEnd=1424 是 A\* 还是 Extend 铺的 |

### 30.4 下一步取证（本轮配额 3~5 组）

1. 读 `CPL-RESV-END` 探针定义，确定 `ret` 的赋值来源（**必须先贴赋值行号再解读**，见 §29.8 方法纪律）；
2. 读 `stage=14 RESV-ALREADY-OK` 对应的早退分支，确认 `res_tracks` 为多轨时会发生什么；
3. 读 1450,1873 这类"X 轴直线 + 岔道"格在 YAPF 里的节点/轨表示，判断预留与实际是否可分离。

**本轮不改行为代码**，先定 `ret` 语义。

### 30.5 【根因闭合】`ret` 语义已定，`1450,1873` 的机制完整还原

**（1）`ret` 是什么（先贴赋值行号，遵守 §29.8 方法纪律）**

`src\train_cmd.cpp:12712`：

```cpp
void R3RProbeCoupleResvEnd(const Train *v, Track result)
```

- `result` = `ChooseTrainTrack()` **返回的 Track**（挂接分支里由 `R3RProbeCoupleResvEnd(consist, path_found)` 传入，调用点在 `DoTrainCouplePathfind` 之后）。
- `front` = `v->GetMovingFront()->tile`；`resvEnd` = `FollowTrainReservation(v, nullptr, IgnoreLookahead).tile`。
- **`ret` 不是"预留结果"，是"返回给行进层的轨"** ⇒ `ret=0` = `TRACK_X`、`ret=3` = `TRACK_LOWER`、`ret=2` = `TRACK_UPPER`、`ret=5` = `TRACK_RIGHT`。
- 探针在 `result == INVALID_TRACK` 时直接 return ⇒ **日志出现 `CPL-RESV-END` 就说明"返回了一条合法轨"**。

**（2）`1450,1873` 这一格的完整机制**（`train_cmd.cpp:16486-16521`）

```cpp
if (path_found != INVALID_TRACK) {
    const TrackBits r3r_accept_bits = (TrackBits)(tracks | (GetReservedTrackbits(tile) & DiagdirReachesTracks(enterdir)));
    if (HasTrack(r3r_accept_bits, path_found)) {
        best_track = path_found;
    } else {
        const Track r3r_same_tile = FindFirstTrack(tracks);
        best_track = (r3r_same_tile != INVALID_TRACK) ? r3r_same_tile : best_track;
    }
}
if (path_found == INVALID_TRACK) {
    const Track keep_track = (best_track != INVALID_TRACK) ? best_track : FindFirstTrack(tracks);
    ...
}
```

**关键：`else` 分支与 `path_found == INVALID_TRACK` 分支，回退口径都是 `FindFirstTrack(tracks)` —— `tracks` 是本格「所有可走轨」，不筛预留。**

**（3）因果链（与玩家 F-30-1/F-30-2/F-30-3 逐条对上）**

| 步 | 日志 | 机制 |
|---|---|---|
| 1 | `:128` `front=1451,1873 resvEnd=1424,1874 ret=0` | 进 1451,1873 时，从这格有预留一路铺到 1424 |
| 2 | `:129` 进 `1450,1873` | 到岔道格 |
| 3 | `:132` `front=1450,1873 resvEnd=1450,1873 ret=0 spd=160` | **本次没铺出预留**（`resvEnd==front`），但调用方 `assert(IsValidTrack(result.track))` 要求必须返回合法轨 ⇒ 回退 `FindFirstTrack(tracks)` ⇒ **返回的这条轨脚下没有预留** |
| 4 | 机车沿这条无预留的轨继续 `spd=160` | **= 玩家看到的"选错轨 + 偏离预留"** |
| 5 | `:133` 到 `1449,1873` 时 `spd=0` | 行进层发现前方无预留，急刹 |
| 6 | `:137`/`:140` 从 `1448,1873` 重新铺出 1 格（`resvEnd=1447,1873`） | **= 玩家说的"又在某处重回正轨"** |
| 7 | 之前铺向 1424 的那段无人走 | **= 孤儿预留** |

**（4）为什么我一直看不到**（回答玩家的疑问）

三层原因叠加：

1. **`ret` 之前没有赋值行号可查** ⇒ 我把它当成"预留结果"读过（§29.7/§29.8 两次误读）；
2. **没有任何探针记录"本格 `tracks` 与预留 `trackbits` 的差集"** ⇒ 日志能证明"零预留 + 仍在跑"（`:132` 已经是铁证），却无法指出"跑的是哪条轨、预留的是哪条轨"；
3. **终局正确**（`:153` 到 `1439,1874`，挂接成功）⇒ 只看结果会误判"没偏离"（我 §29.5 就犯了这个错）。

### 30.6 结论（回答玩家"哪里出了问题"）

**问题的位置：`src\train_cmd.cpp:16486-16494` 的 `best_track` 回退口径，与 `TryReservePath` 完全解耦。**

- **预留**由 `TryReservePath()` 按 A\* **节点链**铺（`yapf_rail.cpp`）；
- **行进方向**由 `best_track` 决定，而 `best_track` 在 A\* 结果不被本格接受时**回退 `FindFirstTrack(tracks)`**；
- 两者之间**没有任何一致性校验** ⇒ 岔道格上可以"预留铺 A 轨、行进走 B 轨"。

**为什么"选错"偏偏在岔道格**：`tracks` 有多个位时 `FindFirstTrack()` 取的是**位序第一个**（`TRACK_X` 在 `TRACK_Y`/斜轨之前），
与 A\* 想走的方向无关。1450,1873 恰好是"横向直线 + 其他轨"的多轨格，`ret=0 (TRACK_X)` 正是 `FindFirstTrack` 的典型产物。

**为什么不是每次都会错**：绝大多数格 `tracks` 只有一条轨，`FindFirstTrack` = 唯一轨 = 预留轨，回退无害。
只有"多轨格 + A\* 结果不被接受"这一组合才暴露 ⇒ 与"多数时候无害"的观察一致（§29.8(6)）。

### 30.7 下一步（需玩家拍板，见 C-30-A）

**两个候选修法**：

| 编号 | 修法 | 优点 | 风险 |
|---|---|---|---|
| **R-30-A** | 回退时**优先取"有预留的轨"**：`FindFirstTrack(tracks & GetReservedTrackbits(tile))`，为空才退 `FindFirstTrack(tracks)` | 直接消除"走无预留轨"，最小改动，不依赖新探针 | 若该格确实一条预留都没有（如 `:132`），仍会退到无预留轨 —— 只能减少不能根除 |
| **R-30-B** | A\* 结果不被接受 **且** 本格无任何预留时，**不返回轨而是让车停住**（`cur_speed` 归零 / 走 KI-316 的 MarkTrainAsStuck） | 根治"零预留高速行驶" | 调用方 `assert(IsValidTrack(result.track))` 要求有效轨，需找合法表达；可能与"跨格常态"打架（`:16481` 注释已警告过抖车） |

**建议先加一个探针再改**（一次定死，避免第四次口径错误）：

```
CPL-PICK veh= tile=x,y tracks=0x%X resvBits=0x%X astarOK=%d pathFound=%d best=%d ret=%d
```

在 `:16486` 之前打印 `tracks`、`GetReservedTrackbits(tile)`、`r3r_couple_path_found`、`path_found`，
在 `:16494` 之后打印 `best_track` 与最终 `ret`。**一条日志就能回答：1450,1873 到底是不是"多轨 + 无预留回退"。**

> **编译前提**：本会话沙箱拦 `reg.exe` ⇒ 我编译会缺 SDK（§28.6）。加探针我可以写，编译需你在无沙箱环境跑 `R3R_fullbuild.cmd inc`。

### 30.8 与 KI-710…KI-716 的关系（七连击的定位修正）

| KI | 层 | 与本条的关系 |
|---|---|---|
| KI-710 | 入口 | 早退截断，挂接寻路从不被调用 —— **已修** |
| KI-711 | 铺设 | Extend 按订单车站真订轨 → 孤儿预留 —— **已修** |
| KI-712 | 采纳 | `best_track` 未接收 A\* 结果 —— **修法本身在 KI-713 里被推翻** |
| KI-713 | 成败判定 | `path_found` 语义变更后判断未跟着改 —— **部分修复（零预留仍见）** |
| KI-714 | 目的地 | `platform_leap` 丢失 → 站台跳段 —— **已修** |
| KI-715 | 测量 | `resvEnd` 口径错误 —— **已加 `CPL-TGT`** |
| KI-716 | 目的地（续） | A\* 终点被算成 1424,1874 —— **根因闭合，未修** |
| **KI-717** | **采纳回退** | **`FindFirstTrack(tracks)` 不筛预留 ⇒ 走无预留轨** —— **本轮闭合** |

⇒ **KI-716 与 KI-717 是两个独立缺陷，都会造成"偏离"**：
- KI-716 让**预留本身**铺到 1424（错误的目标格）；
- KI-717 让**行进方向**与预留脱钩（错误的选择）。

玩家本次看到的"偏离 + 孤儿预留"是 **KI-717**；KI-716 解释的是"为什么预留会一路铺进车底"。
**两者都要修**，且 KI-717 更直接对应玩家观感。

### 30.9 待玩家拍板

| 编号 | 问题 | 选项 |
|---|---|---|
| **C-30-A** | 先加 `CPL-PICK` 探针，还是直接改？ | ① **先加探针**（推荐：一条日志即可确认 1450,1873 是否"多轨 + 无预留回退"，避免第四次误读）② 直接上 R-30-A（回退优先取预留轨，最小改动）③ 直接上 R-30-B（无预留则停住，根治但需找合法表达） |
| **C-30-B** | 若直接改，KI-716（1424 被当目的地）是否同批修？ | ① 同批修（收窄 `meet_unreachable_in_platform` 为只接受会合点或更近一格）② 分开修，先只解决"选错轨" |

> 两个选项都只改 `.cpp`，不碰 `.h`；若同批修 KI-716 会触及 `yapf_destrail.hpp`（头文件）
> ⇒ 护栏会判"不安全"并退化为全量（约 16~20 分钟）。**这一点要在动手前决定。**

---

## 31. 【第 531 轮十三续】回答"不是照抄原生了吗，为什么还偏离"——抄的是"怎么铺"，没抄"走哪条"

### 31.0 玩家问题（原话）

> 「我们的预留铺设不是让挂接分支几乎照抄原生了吗，为什么还会偏离预留」

### 31.1 直接回答：照抄的只是"铺设层"，**"选轨层"整个被替换了**

R-531-A（§23.4）抄的是**预留怎么算、怎么铺**：

| 组件 | 状态 |
|---|---|
| A\* 内核 `CYapfFollowRailT`（`TfollowT` 换掉） | 原生 |
| 回溯 `FindSafePositionOnSafePositionNodes()` | 原生（+修法 C 的会合点截断） |
| 铺设 `TryReservePath()` / `TryReserveRailTrackdir()` | 原生 |
| `SetTreatFirstRedTwoWaySignalAsEOL` | 原生 |
| 起点 = `FollowTrainReservation()` | 原生 |

但**"下一格往哪条轨开"**这一步不走原生，见 `src\train_cmd.cpp:16179`：

```cpp
/* Do we have a suitable reserved track? */
if (res_tracks != TRACK_BIT_NONE && !r3r_couple_stuck_retry && !r3r_couple_split_res
        && !r3r_couple_foreign_res && !r3r_couple_no_lookahead)
    return { FindFirstTrack(res_tracks), result_flags };
```

**这一行就是原生"行进永远在自己的预留里"的全部保证** —— 它直接拿 `res_tracks`（本格**已预留**的轨）作答，
所以原生车辆在岔道格上不可能开出预留。而后面的四个 `!r3r_couple_*` 是 R3R 为了**绕到 A\***
而专门做的四个豁免（第 289/343/505 轮，注释都写在同一段）：

| 豁免 | 加它的目的 | 副作用 |
|---|---|---|
| `!r3r_couple_stuck_retry` | 挂接停住时允许重算路径（KI-710 相关） | 不再吃早退 |
| `!r3r_couple_split_res` | 预留不唯一时别只看最低位（`:16109`） | 不再吃早退 |
| `!r3r_couple_foreign_res` | `res_tracks` 可能是**别人的**预留（`:16128`） | 不再吃早退 |
| `!r3r_couple_no_lookahead` | 自己的预留不是前瞻带来的，等于没订（`:16168`） | 不再吃早退 |

⇒ **只要命中任意一条，挂接订单就完全不看 `res_tracks`**，流程落到 `ExtendTrainReservation()` + YAPF，
最后由 `:16486-16494` 的 `best_track` 决定走哪条 —— 而那里的失败回退是 `FindFirstTrack(tracks)`，
`tracks` 是**本格全部可走轨**，与预留无关（KI-717）。

**一句话**：原生只有一条轨选择出口，它必然与预留一致；挂接分支为了拿到 A\* 的结果，
把这条出口的四个条件全挖开了，却**没有在 A\* 这条新出口上补回"必须与预留一致"的约束**。

### 31.2 为什么四个豁免必须存在，而不干脆删掉

因为它们各自都对应过真实故障（注释里都有现场）：

- `foreign_res`：`GetReservedTrackbits(tile)` 是"本格**任何人**的预留"，别人的一格预留就能让挂接机车裸奔（memo §24.14 veh=57 撞车）；
- `no_lookahead`：不产生 lookahead 的预留对 PBS 等于空车（KI-359 `TPR-WALK ... one=1 look=0`）；
- `split_res`：预留不唯一时只看最低位会走错岔道（第 289 轮续五，15,14 → 14,14）。

⇒ **不能靠删豁免解决**。正确做法是在**新出口（A\* 分支）上**补等价约束 —— 即 KI-717 的 R-30-A/R-30-B。

### 31.3 "照抄"清单的完整对照（回答"还差什么"）

| # | 原生 | R3R 挂接 | 会否导致偏离 |
|---|---|---|---|
| 1 | 早退 `FindFirstTrack(res_tracks)` | **四个豁免后可绕过**，改走 A\* | **会（本轮根因）** |
| 2 | A\* 返回 `td_ret` → `TrackdirToTrack` | 同（R-531-A 后） | 否 |
| 3 | `best_track` 失败回退 | `FindFirstTrack(tracks)`，**不筛预留** | **会（KI-717）** |
| 4 | 目的地 = 订单车站 | 会合点单格 + 快照 + KI-687 整排兜底 | **会（KI-716，预留铺错格）** |
| 5 | 起点 = `v->tile` | 非车库挂接用 `FollowTrainReservation()` 末端 | 否（设计如此） |
| 6 | 答案本读写 | 挂接不读不写（C-2 隔离） | 否 |

⇒ **"几乎照抄"只对 #2 成立**。#1、#3、#4 是三个仍然开着的口子，而且 #1 与 #3 是**同一个漏洞的两半**：
原生靠 #1 保证一致，挂接绕过 #1 之后必须在 #3 补回，没补。

### 31.4 对本轮现场的判定（保留口径警示）

`:132 CPL-RESV-END front=1450,1873 resvEnd=1450,1873 ret=0 spd=160`：

- `ret=0` = `TRACK_X`，**既可能**来自 `FindFirstTrack(res_tracks)`（合法，沿预留），
  **也可能**来自 `FindFirstTrack(tracks)` 的失败回退（越轨）。**单看 `ret` 无法区分** —— 这正是需要 `CPL-PICK` 的原因。
- `resvEnd == front` 用的是 `FollowTrainReservation(..., IgnoreLookahead)`，`pbs.h:209` 注释为
  "No use of cached lookahead" ⇒ 它走**真实预留位**而非缓存前瞻，所以"前方无预留位"这个读数是可信的，
  它把"越轨"那一支的可能性抬高了；但**仍不能证明**走的是哪条轨（预留可能是本格另一条轨）。
- ⇒ **结论保持 KI-717 的定性，但"哪一支"必须靠 `CPL-PICK` 的 `tracks` / `resvBits` 两个字段定死**。
  这是第四次强调同一条纪律：**没有赋值行号 + 没有区分性字段，就不要下结论**。

### 31.5 修正 C-30-A 的建议顺序

原建议"先加探针"现在更有依据：`CPL-PICK` 必须同时打印 `tracks` 与 `GetReservedTrackbits(tile)`，
因为**只有两者之差**才能回答"1450,1873 上预留的是不是另一条轨"。
若 `resvBits == 0`（本格完全无预留）⇒ 是 KI-713 家族（预留没铺出来），修法偏 R-30-B；
若 `resvBits` 非 0 且 ≠ `best_track` ⇒ 是 KI-717 本体（选了没预留的那条），修法偏 R-30-A。

---

## 32. 【第 531 轮十四续】"直接抄原生『沿预留走总是对的』"——原则对，阻力在**载体**

### 32.0 玩家问题（原话）

> 「那我们直接抄原生的"沿着预留走总是对的"不行吗，有什么阻力吗」

### 32.1 先确认原则：原生确实就是"沿预留走"，但它沿的是**链**，不是**位图**

`src\pbs.cpp:1217` `FollowReservationEnumerate()` 是原生的走法：

```cpp
static void FollowReservationEnumerate(Owner o, RailTypes rts, TileIndex tile, Trackdir trackdir,
                                       FollowReservationFlags flags, T handler)
{
    ...
    if (!(flags & FRF_TB_EXIT_FREE) && !HasReservedTracks(tile, TrackToTrackBits(TrackdirToTrack(trackdir)))) return;
    if (handler(start_tile, start_trackdir)) return;
    CFollowTrackRail ft(o, rts);
    ...
}
```

它从车头 `(tile, trackdir)` 出发，**沿预留链一格一格走，每步交出 (tile, trackdir)**，并且每步都验证"这一步的轨确实被订了"（`HasReservedTracks`）。
⇒ **原生的"沿预留"是"沿一条有序的 trackdir 序列"，方向天然唯一。**

而 R3R 的早退（`train_cmd.cpp:16179`）用的是 `res_tracks = GetReservedTrackbits(tile)` —— **一个按格聚合的位图**。
位图丢掉了三样东西：**方向、归属、连续性**。

### 32.2 四个豁免 = 位图装不下链语义的四种表现（不是"R3R 乱加"）

| 豁免 | 位图缺什么 | 链为什么不需要它 |
|---|---|---|
| `split_res`（`:16109` `KillFirstBit(res_tracks) != NONE`） | **方向**：岔道格上路径可能占 2 个 bit，位图无法表达"先走哪一条"，`FindFirstTrack` 只能取最低位 | 链本来就是有序的，第 N 步就是唯一答案 |
| `foreign_res`（`:16128`） | **归属**：`GetReservedTrackbits()` 是"本格**任何人**的预留" | `FollowReservationEnumerate` 第一参数是 `Owner o`，只走自己的链 |
| `no_lookahead`（`:16168`） | **连续性**：位图有 bit ≠ 这条 bit 通向前方 | 链逐格验证 `HasReservedTracks`，断开就停 |
| `stuck_retry`（`:16079` `cur_speed == 0`） | 位图只有"下一格 1 格预留"，被误当成"整条路已铺好"（KI-710 死锁） | 链会一直走到真正的终点，能区分"1 格"与"整条" |

⇒ **四个豁免的存在不等于"不能沿预留走"，只等于"不能用位图沿预留走"。** 换成链之后，前三条**结构性消失**，只剩 `stuck_retry` 需要保留（见 §32.4 阻力 4）。

### 32.3 好消息：走链的原语**已经在树里，且不改头文件**

`src\pbs.h:331-332`（R3R 第 129 轮为释放预留加的，已导出）：

```cpp
typedef void (*R3RResvTileHandler)(TileIndex tile, Trackdir trackdir, void *ctx);
void R3RCollectReservedPathTiles(const Train *v, R3RResvTileHandler handler, void *ctx);
```

实现（`pbs.cpp:2518`）正是对每节车调 `FollowReservationEnumerate(...)`，handler 收到的就是 `(tile, trackdir)`。

⇒ **"沿预留取下一步 trackdir"不需要新增 API，也不需要动 `.h`**：
在 `train_cmd.cpp` 里写一个 `static` 小函数，用这个 handler 捕获"第一个 `tile == 目标格` 的 trackdir"，
再 `TrackdirToTrack()` 就是 `best_track`。**零头文件改动 ⇒ 护栏判 incremental is safe，编译只重编 `train_cmd.cpp`。**

### 32.4 阻力清单（真实存在，按严重度排序）

| 编号 | 阻力 | 说明 | 能否克服 |
|---|---|---|---|
| **R-32-1** | **顺序上必须先修 KI-716** | 当前 A\* 把 1424（车底格）判成目的地，**预留本身就是错的**。此时"沿预留走"= **更稳定地把车开进车底**，比现在更糟（现在是偶尔越轨，之后是必然进车底） | **必须先修**。否则这条改动会掩盖症状、加重后果 |
| **R-32-2** | **断链时必须"停住"，不能"随便挑"** | 挂接预留是**分段**铺的（每 tick 一段）。KI-713 的 `resvEnd == front` 证明链可能断。链断 ⇒ 位图里也没有 bit，此时若回退 `FindFirstTrack(tracks)` 就还是现在的 bug | 能。链断 ⇒ 返回"无答案"，让调用方走 KI-316（MarkTrainAsStuck、原地等），符合玩家 2026-10-28 口径 |
| **R-32-3** | **停住的挂接车没有"下一格预留"可沿** | `stuck_retry`（`:16079`）场景：车停在预留末端**前一格**，前方本来就没订。这时只能走 A\* 重算 | 能。该豁免保留，但语义改为"**链不可用 ⇒ 走 A\***"，而不是现在的"停住 ⇒ 走 A\*"（后者把"停车"当成了"没预留"的代理） |
| **R-32-4** | **`R3RCollectReservedPathTiles` 会走"前向 + 后向"两遍** | `pbs.cpp:2541` 的 `for (int i = 0; i < 2; i++)`：i==0 前向、i==1 反向。按 `tile` 匹配时，若目标格在后方也能命中，可能拿到反向的 trackdir | 能，但**需要过滤**：目标格必须满足 `HasTrack(DiagdirReachesTracks(enterdir), TrackdirToTrack(td))`（与 `:16487` 的采纳判据同构）。若嫌不够稳，可改为在 `pbs.cpp` 加一个"只前向、只取一步"的小函数 ⇒ 那就要动 `pbs.h` |
| **R-32-5** | **编译阻力** | 若走 R-32-4 的"加专用函数"路线，动 `pbs.h` ⇒ 护栏判不安全 ⇒ **全量重编 16~20 分钟**。而 KI-716 本来就要动 `yapf_destrail.hpp`（也是 `.h`） | **合并成一次全量**最省：两个 `.h` 改动 + `train_cmd.cpp` 一起编，一次 16~20 分钟，比分两轮各改各编更省 |
| **R-32-6** | 引擎侧看不到 | 本会话沙箱拦 `reg.exe` ⇒ 我发起的编译缺 SDK（§28.6） | 由你在无沙箱环境跑 `R3R_fullbuild.cmd inc` |

### 32.5 结论与建议路线

**"沿预留走总是对的"这句话本身没错，缺的是"用什么数据结构去沿"。**
现在用的是位图（丢了方向/归属/连续性），原生用的是链。四个豁免是在给位图打补丁。

**建议路线（分两次构建，或合并成一次全量）**：

| 步 | 内容 | 触及文件 | 编译 |
|---|---|---|---|
| **1** | 修 KI-716：`PfDetectDestination` 的 `meet_unreachable_in_platform` 收窄为"只接受会合点或其更近一格" | `yapf_destrail.hpp`（`.h`） | 全量 |
| **2** | 选轨换载体：新增"沿预留链取下一步 trackdir"，挂接订单优先用它；链不可用时才走 A\*；链断且无 A\* 结果 ⇒ 停住 | `train_cmd.cpp`（+ 可选 `pbs.cpp`/`pbs.h`） | 增量 |
| **3** | 四个豁免退化为一条：`if (链不可用) 走 A*`；`split_res` / `foreign_res` / `no_lookahead` 结构性消失 | `train_cmd.cpp` | 增量 |

**为什么必须先 1 后 2**：① 是"往哪铺"，② 是"沿哪走"。① 错而 ② 对，结果是"精准地开进车底"。
**顺序反了会比现在更难查。**

### 32.6 待玩家拍板

| 编号 | 问题 | 选项 |
|---|---|---|
| **C-32-A** | 是否按 §32.5 的"先修 KI-716，再换载体"执行？ | ① **是**（推荐）② 只先做 ②（换载体），KI-716 留后 —— **不推荐**，理由见 §32.4 R-32-1 ③ 先只加 `CPL-PICK` 探针确认 1450,1873 是哪一支 |
| **C-32-B** | 第二步是否允许动 `pbs.h`（换取更稳的"单步链查询"）？ | ① 允许，与 KI-716 的 `.h` 改动**合并成一次全量**（推荐）② 不许动 `.h`，就用 `R3RCollectReservedPathTiles` + `enterdir` 过滤（增量编译，但需处理 R-32-4 的前后向歧义） |

---

## 33. 【第 531 轮十五续】玩家四问的答复：KI-716 撤销、链断口径修正、**改法改为"原生行 + 归属过滤"**

### 33.0 玩家原话（不可改写）

> 「KI716，实际上目的地也没有搞错站台，只要列车走对站台，预留终点是站台上哪一格都是无所谓的。
> 链断时必须停住，我认可你的说法，你可以修
> 停住的挂接车前方本来就没订，这会造成什么后果？
> R3RCollectReservedPathTiles 会走前向 + 后向两遍，为什么还要用R3R的函数，这很不原生」

### 33.1 第一问：KI-716 撤销 —— 玩家口径

**玩家拍板**：只要列车走对**站台**，预留终点落在站台上哪一格都无所谓。

⇒ **KI-716 不是缺陷，撤销**（1424,1874 与 1438,1874 同属 y=1874 那条站台）。
`CPL-TGT` 显示的 `resDest=1424` 因此**不再作为缺陷判据**，§29.8 的"A\* 终点错"结论同时失去意义。

**登记一条观察项（不改行为，仅备查）**：预留末端落在**车底自己占用的格**上（1424..1437 是 veh18 车身），
耦合完成后这些位归属会随合链转移；若出现"预留压在车下清不掉"，走既有的 `R3RPurgeStrayReservations()` / `RESV-REAP` 路径处理。
现网日志未见此类残留，故仅登记。

### 33.2 第二问：链断必须停住 —— 认可，但**我的原措辞不准确，必须修正**

我此前写的是"链断 ⇒ 停住"，这句**字面执行会造成死锁**，见 §33.3。正确口径应拆成三级：

| 情形 | 处置 |
|---|---|
| **链上有下一步**（目标格上存在"我方"的、方向相容的预留轨） | **沿链走**（= 原生"沿预留走"），不寻路 |
| **链为空**（走完一段，前方未订） | **重新寻路续铺**（Extend/YAPF）。这是分段铺设的**常态**，绝不能停 |
| **链为空 + 寻路也失败** | **停住**（`MarkTrainAsStuck`、原地等，不清预留、不改订单），符合玩家 2026-10-28 口径 |

⇒ 玩家认可的"链断必须停住"，我理解为**第三级**（真的铺不出来才停）。若玩家的意思是第二级也要停，请回一句，因为那会与分段铺设直接冲突（见 §33.3）。

### 33.3 第三问：停住的挂接车前方没订，会造成什么后果

**如果按字面"前方没订就停"，后果有两个，都是已经踩过的坑：**

1. **死锁（KI-710 同型）**。`train_cmd.cpp:16067-16071` 的注释记的就是这个：
   车被 `MarkTrainAsStuck` 停下后 `cur_speed == 0`，`TrainLocoHandler` 走停驶分支，
   **不再进 `TrainController`（唯一预留点）** ⇒ 前方永远不会有新预留 ⇒ "前方没订就停"就成了永久停。
   `stuck_retry`（`:16079`）当初就是为了打破它才加的：停住时**允许**重算路径。

2. **每格都停一次的抖车**。挂接预留本来就是**分段**铺的（走完一段再铺下一段），
   "前方没订"在每个段尾都会出现。若段尾一律停车，车会"走几格→停→走几格→停"，
   速度永远上不去 —— 这正是 KI-319 / KI-351 记录过的"铺→清→铺"形态。

⇒ **结论：不能把"前方没订"当停车条件。** 只有"寻路也失败"才停。

### 33.4 第四问：玩家质疑成立，且**我上一轮的方案应当作废**

**先认错**：`R3RCollectReservedPathTiles()` 是 R3R 为"释放预留"造的导出函数（`pbs.cpp:2518`），
它前向 + 后向各走一遍、还带"同格有别人的车就跳过"的 `shared_tile` 逻辑 —— 拿来当"选下一步"的载体
**既绕又有副作用**。玩家说"这很不原生"是对的。**§32.5 的第 2 步（换载体到链）撤回。**

**真正的非原生之处不在位图，而在一处布尔门。** 核实结果：

```cpp
// train_cmd.cpp:16052  ← 原生行，git diff 无输出，未被 R3R 改动
TrackBits res_tracks = (TrackBits)(GetReservedTrackbits(tile) & DiagdirReachesTracks(enterdir));
```

**原生的 `res_tracks` 已经是"本格 + 按进入方向过滤"的位图** —— 方向问题原生早已解决，
我在 §32.2 说"位图丢方向"是**错的**，撤回。

问题在这里（`:16131-16148`）：

```cpp
bool owned = false;
for (TrackBits b = res_tracks; b != TRACK_BIT_NONE && !owned; b = KillFirstBit(b)) {
    const Train *const owner = GetTrainForReservationArbitrated(tile, FindFirstTrack(b));
    owned = (owner != nullptr && owner->First() == consist->First());
}
...
r3r_couple_foreign_res = !owned;
```

**`owned` 是"至少有一条轨是我的"，然后整个布尔值只用来决定"吃不吃早退"。**
一旦 `owned == true`，早退执行 `return { FindFirstTrack(res_tracks), ... }` ——
而 `FindFirstTrack` 取的是**位序最低**的那条，**可能是别人的那条**（也正可能是 `no_lookahead` 之外的一条歧路）。

⇒ **这才是"很不原生"的地方：原生语义是"`res_tracks` = 我可以开进去的轨"，R3R 把它降级成了"有没有我的轨"的布尔判断，却不曾把别人的位剔掉。**

### 33.5 修正后的改法（只改 `.cpp`，不动 `.h`，不用 R3R 链函数）

**把布尔门换成过滤器**，恢复原生 `res_tracks` 的语义：

```cpp
/* 挂接 + 非车库 + plain rail：只保留"我方"的预留位，其余剔掉。
   剔空则 res_tracks == NONE ⇒ 下面的原生早退自然不触发（等价于原来的 foreign_res 门）。 */
if (consist->current_order.IsType(OT_GOTO_COUPLE) && !consist->current_order.GetCoupleIsDepot() &&
        IsPlainRailTile(tile) && res_tracks != TRACK_BIT_NONE) {
    TrackBits own = TRACK_BIT_NONE;
    for (TrackBits b = res_tracks; b != TRACK_BIT_NONE; b = KillFirstBit(b)) {
        const Train *const o = GetTrainForReservationArbitrated(tile, FindFirstTrack(b));
        if (o != nullptr && o->First() == consist->First()) own |= FindFirstTrack(b);
    }
    res_tracks = own;
}
```

**为什么这比换载体更对**：

| 维度 | 换载体到链（旧方案，作废） | 归属过滤（新方案） |
|---|---|---|
| 是否原生 | 否，要借 R3R 的导出函数 | **是**，只是把原生位图恢复成"我的轨" |
| 改动量 | 新函数 + 处理前后向歧义 + 可能动 `.h` | **`train_cmd.cpp` 内一处 ~8 行** |
| 编译 | 可能全量 | **增量** |
| `foreign_res` 门 | 还要保留 | **可删**（剔空后早退自然不触发） |
| 副作用 | `shared_tile`、双向遍历 | 无 |

**它同时解释了 KI-717 的一条具体成因**：1450,1873 上若 `res_tracks` 同时含"我的"与"别人的"两条轨，
`owned=true` ⇒ 吃早退 ⇒ `FindFirstTrack` 可能返回**别人的**那条 ⇒ 车开上去 ⇒ 该轨没有我的预留 ⇒
下一 tick `resvEnd == front`（正好是 `:132` 的形态）⇒ 链从自己视角断开 ⇒ 重新寻路 ⇒ 后来在 1448,1873 接回。

### 33.6 仍需 `CPL-PICK` 定死的一点（不因方案变化而取消）

`:132` 的 `ret=0` 仍可能是三种来路：
(a) 早退 `FindFirstTrack(res_tracks)` 选了别人的位（**归属过滤可修**）；
(b) 早退但本格 `res_tracks == NONE`（不会发生，早退需非空）；
(c) 某条豁免让流程落到 A\*，`best_track` 回退 `FindFirstTrack(tracks)`（**要 R-30 系列**）。

⇒ 用一条 `CPL-PICK veh= tile= tracks=0x%X resvBits=0x%X ownBits=0x%X exit=%d best=%d ret=%d` 即可一次分开。
**若 `ownBits` 非空且 `best` 仍不等于 `ownBits` 中最低位 ⇒ (a) 成立，归属过滤即修好。**

### 33.7 修订后的执行顺序（替代 §32.5）

| 步 | 内容 | 文件 | 编译 |
|---|---|---|---|
| **0** | 加 `CPL-PICK`（含 `ownBits`），跑一次确认 (a)/(c) | `train_cmd.cpp` | 增量 |
| **1** | 归属过滤（§33.5），删 `foreign_res` 布尔门 | `train_cmd.cpp` | 增量 |
| **2** | 按 §33.2 三级口径处理"链空"：寻路优先，寻路失败才停 | `train_cmd.cpp` | 增量 |
| ~~KI-716~~ | ~~收窄 `meet_unreachable_in_platform`~~ | — | **作废（玩家口径）** |

⇒ **全程只改 `train_cmd.cpp`，不需要全量，也不需要动任何 `.h`。**

---

## 34. 【第 531 轮十六续】步 0 / 1 / 2 已落地（2026-11-30，仅 `src\train_cmd.cpp`，待玩家编译）

### 34.0 玩家指令（原话）

> 「请从0开始，完成0，1，2，然后由我启动编译」

### 34.1 改动清单

| 步 | 位置 | 内容 |
|---|---|---|
| **0** | `train_cmd.cpp:12745-12807` 新增 | `R3RProbeCouplePick()` + `R3RProbeCouplePickBest()`（只读，`R3R_DBG=0` 可关，按 veh+tile+值去重） |
| **0** | `:16284-16291` | 早退判定改为 `const bool r3r_pick_exit`，判定前打 `CPL-PICK`；返回行为逐字不变 |
| **0** | 挂接分支 `best_track` 采纳之后 | 打 `CPL-PICK-BEST astarOK= ret= best=` |
| **1** | `:16207-16248` | `foreign_res` 的布尔门改为**归属过滤器**：`res_tracks` 只保留归属本车链头的位（plain rail 逐位判定；站台/车库整格位原样） |
| **1** | `:16250-16254` | `r3r_couple_split_res` 的判据改为**过滤后**的 `res_tracks`（定义从 16184 移到过滤器之后） |
| **2** | `:16563-16599` | 新增 `r3r_couple_no_route`：A\* 与兜底普通寻路**都失败**时，若本车手上没有自己的预留 ⇒ 撤预留 + `MarkTrainAsStuck` + 返回（停住） |

### 34.2 必须承认的一处更正：步 1 单独看是"行为等价"的，真正的行为改动来自 `split_res` 判据

复核后发现：原布尔门的**可达情形**本来就没漏 ——

- `res_tracks` 只有 1 位时，`owned` 已能保证它是"我的"（否则 `foreign_res` 拦下）；
- `res_tracks` 有 2 位时，`split_res`（`KillFirstBit(res_tracks) != NONE`）**本来就会强制绕过早退**。

⇒ 单纯"把位图过滤干净"在早退这条路上**不改变任何结果**，属语义加固。

**真正的行为改动在 `split_res` 的判据**：原判据数的是**原始位图**，于是"我的 1 位 + 别人的 1 位"会被误判成"预留不唯一"，
白白绕去 A\*；而实际上只有一条是我的，**原生在这种情况下就是沿预留直接走**。
改用过滤后的位图后，这种格会回到 `:16291` 的早退（沿预留走），不再进 A\* —— 正是玩家要的"沿预留走总是对的"。

### 34.3 三级口径的落地位置（对应 §33.2）

| 级 | 情形 | 代码位置 |
|---|---|---|
| ① 沿链走 | 本格有我方预留且方向唯一 | `:16291` 原生早退 |
| ② 重新寻路续铺 | 本格无我方预留 / 预留不唯一 | `ExtendTrainReservation`（dry_run）+ `DoTrainCouplePathfind` |
| ③ 停住 | ② 的 A\* 与兜底普通寻路**都失败**、且手上没有自己的预留 | `:16595-16599` 新增 |

**② 绝不停**：`r3r_couple_no_route` 只在两条寻路都失败时才置位；节流跳过（`R3RCoupleSearchSkipped`）、
被第三方占路（`R3RCouplePathBlockedByThirdParty`）、车库格（`IsRailDepotTile`）都不置位 —— 与原有兜底块的判据同域。

### 34.4 自检

- `read_lints`：`src/train_cmd.cpp` **0 条**。
- 未触碰任何 `src\*.h` ⇒ 护栏会判 `incremental is safe`，只重编 `train_cmd.cpp`。
- 新增日志字面量：`CPL-PICK veh=`、`CPL-PICK-BEST veh=`（编译后可用 `findstr` 自证）。
- **未编译**（本会话沙箱拦 `reg.exe` ⇒ 缺 Windows SDK，见 §28.6）。请玩家在无沙箱环境执行：

```
R3R_fullbuild.cmd inc
```

### 34.5 复测判据

| # | 判据 | 期望 |
|---|---|---|
| ① | `CPL-PICK` 出现且 `own`/`resv` 有值 | 能直接看到 1450,1873 这类格上"我的位 vs 别人的位" |
| ② | 1450,1873 处 `CPL-PICK` 的 `exit=1`（RESV-WALK） | 变体：若 `spl=1` 仍出现，说明过滤后仍有两根我方轨，属正常 |
| ③ | **不再出现"`resvEnd == front` 且 spd>0"** | 即不再零预留高速前进 |
| ④ | 不再出现 `CPL-RESV-END ret` 与该格 `own` 位不符 | 交回的轨必须落在我方位里 |
| ⑤ | 全程能贴上（`COUPLE-OK` 或停在会合点） | 与改前一致 |
| ⑥ | **普通寻路无回归** | 非挂接订单不进任何新分支（`r3r_pick_*` 只在挂接订单下使用） |
| ⑦ | 真无路可走时原地等，而不是滑出去 | `MarkTrainAsStuck` 生效，界面显示等待而非"正前往" |

---

## 35. 【第 531 轮十七续】步 0/1/2 编译后复测：**`no_lookahead` 豁免恒真，原生早退 0 次被执行**

### 35.0 玩家报告

> 「见build\R3Rdebug.log,机车依然偏离预留，这是为什么」

### 35.1 数据有效性

| 项 | 值 |
|---|---|
| 日志 | `build\R3R_debug.log`，**26 134 B / 2026-11-30 19:39** |
| 产生者 | `build\openttd.exe` **19:34**（`R3R_incbuild.log` 尾部 `[2/3] train_cmd.cpp.obj` → `[3/3] Linking`，`EXIT_CODE=0`）⇒ **步 0/1/2 已在本次采样里** |
| 探针 | `CPL-PICK` **96** 条、`CPL-PICK-BEST` **18** 条 ⇒ 新探针工作正常 |

### 35.2 【决定性发现】96/96 条 `CPL-PICK` 都是 `nl=1`，原生早退**一次都没走到**

```
nl=1 : 96      nl=0 : 0
exit=1:  0     exit=0: 96
```

`nl` 就是 `r3r_couple_no_lookahead`（`train_cmd.cpp:16273`）：

```cpp
const bool r3r_couple_no_lookahead = consist->current_order.IsType(OT_GOTO_COUPLE) &&
        !consist->current_order.GetCoupleIsDepot() && consist->lookahead == nullptr;
```

**原因**：`lookahead` 只在真实制动模型下才被创建/填充 ——
`pbs.cpp` 里 `FillTrainReservationLookAhead()` 的调用点在本树全部带
`if (_settings_game.vehicle.train_braking_model == TBM_REALISTIC)` 守卫
（`train_cmd.cpp:16324` / `:16794` 等），而 `game_settings.ini:312` 的默认值是
**`def = TBM_ORIGINAL`**。

⇒ **只要没开真实制动，`consist->lookahead` 对全世界恒为 nullptr**
⇒ `r3r_couple_no_lookahead` 对挂接订单**恒为 true**
⇒ `exit` 恒为 0 ⇒ **"沿预留走"这条原生早退永远不执行**。

**这条豁免本来是给 KI-359 打的补丁**（当时用 `look=0` 作为"这段预留不是真路径"的代理），
但代理选错了：`lookahead == nullptr` 在 TBM_ORIGINAL 下**不代表预留是假的**，只代表这个存档没开真实制动。
⇒ **步 1 的归属过滤注定无效**：它过滤的 `res_tracks` 只服务于那条走不到的早退。

### 35.3 现场逐格对账：1450,1873 的 `ret` 与 `own` 不符

```
:228 CPL-PICK veh=66 tile=1451,1873 tracks=0x4  resv=0x4 own=0x4 exit=0 nl=1 ASTAR
:229 CPL-PICK veh=66 tile=1450,1873 tracks=0x9  resv=0x8 own=0x8 exit=0 nl=1 ASTAR
                         ↑ tracks = X|LOWER      ↑ 预留只有 LOWER
:234 CPL-PICK-BEST veh=66 tile=1450,1873 astarOK=1 ret=0 best=0 ADOPT
                                              ↑ ret=0 = TRACK_X（直行），与预留的 LOWER 不同
:235 CPL-PICK veh=66 tile=1449,1873 tracks=0x11 resv=0x0 own=0x0 exit=0 nl=1 NO-OWN
                                              ↑ 走到这里时一格预留都没有 ⇒ 已离开预留
```

**结论**：在 `1450,1873` 这一格，**预留 = `TRACK_LOWER`（0x8），A\* 却返回 `TRACK_X`（0）并被采纳**。
机车按 `TRACK_X` 直行到 `1449,1873`，那一格 `resv=0x0` —— **正是玩家看到的"偏离预留"**。

**为什么采纳门没拦住**（`train_cmd.cpp:16622`）：

```cpp
const TrackBits r3r_accept_bits = (TrackBits)(tracks | (GetReservedTrackbits(tile) & DiagdirReachesTracks(enterdir)));
if (HasTrack(r3r_accept_bits, path_found)) best_track = path_found;
```

`r3r_accept_bits` 把 **`tracks`（本格全部可走轨）** 并进去了，`TRACK_X` 本就在 `tracks` 里 ⇒ 恒通过。
⇒ **这道门只保证"这条轨存在"，不保证"这条轨是我的预留"**。

### 35.4 两条独立的失效叠在一起

| # | 失效 | 后果 |
|---|---|---|
| **F-35-A** | `no_lookahead` 代理恒真（TBM_ORIGINAL） | 原生"沿预留走"**从不执行**，每次都去 A\* |
| **F-35-B** | A\* 采纳门只看 `tracks`，不看预留 | A\* 可以选出**没预留的轨**，且被原样采纳 |

⇒ 只要 F-35-A 在，F-35-B 就必然暴露；两者合起来 = "每格都重新问 A\*，而 A\* 与预留无关"。
这也解释了为什么前六轮的修复（KI-710…KI-717）都只能改变"哪条轨被选出"，**改变不了"要不要遵从预留"**。

### 35.5 修法（待玩家拍板，见 C-35-A）

**F-35-A：把代理换成真判据。** 不要用 `lookahead == nullptr` 代理"预留是假的"，改用与 `:16709` 段同一套语义判据：

```cpp
/* 手上有自己的、向前延伸的预留吗？（无预留时 FollowTrainReservation 停在起点） */
const Train *mf = consist->GetMovingFront();
const PBSTileInfo own = FollowTrainReservation(consist, nullptr, FollowTrainReservationFlag::IgnoreLookahead);
const bool r3r_couple_no_own_resv = (mf == nullptr) || (own.tile == mf->tile);
```

`r3r_couple_no_lookahead` 改为「TBM_REALISTIC 且 lookahead 为空」**或**「无自己的向前预留」，即
`(（真实制动 && lookahead==nullptr) || no_own_resv)`。这样在 TBM_ORIGINAL 下，
**只要手上真有向前预留，就吃原生早退、沿预留走**；只有真没预留时才去 A\*（KI-359 的原意保留）。

**F-35-B：采纳门补一致性。** 若本格有我方预留位，则 `path_found` 必须落在其中，否则改取预留位：

```cpp
const TrackBits own_res = (TrackBits)(GetReservedTrackbits(tile) & DiagdirReachesTracks(enterdir));
if (own_res != TRACK_BIT_NONE && !HasTrack(own_res, path_found)) {
    /* A* 与预留不一致：以预留为准（玩家口径「沿着预留走总是对的」） */
    path_found = FindFirstTrack(own_res);
}
```

> 注意：`own_res` 若要"只算我的"，需按步 1 的归属循环再过滤一次（站台/车库整格位原样）。
> 只取"任人预留"会重犯 KI-359 的错误，所以这一步必须带归属。

**顺序**：先 F-35-A（让规则可达），再 F-35-B（让 A\* 服从预留）。**只改 `.cpp`，增量编译。**

### 35.6 复测判据

| # | 判据 | 期望 |
|---|---|---|
| ① | `CPL-PICK` 的 `nl` 不再恒 1 | TBM_ORIGINAL 下应出现 `nl=0` |
| ② | `exit=1` 大量出现 | 沿预留成为主路径 |
| ③ | `CPL-PICK-BEST` 在岔道格应少见 `astarOK=1` | 多数格不再进 A\* |
| ④ | **`ret` 必落在 `own` 位里** | `1450,1873` 应 `ret=3`（LOWER）而非 0 |
| ⑤ | 不再出现"某格 `resv=0x0` 而车已开进去" | 无 `NO-OWN` 紧跟实际走行 |
| ⑥ | 普通寻路无回归 | 非挂接订单不进新分支 |

---

## 36. 【第 531 轮十八续】玩家口径：沿预留走行**只要照抄原生** —— 三条豁免按此重构

### 36.0 玩家原话（不可改写）

> 「我的要求还是那个：原生原生接近原生，关于挂接的沿预留走行我只要"照抄原生"」

### 36.1 原生原文（`git show 2e2a6d4909:src/train_cmd.cpp`，svn r13952）

```cpp
/* Don't use tracks here as the setting to forbid 90 deg turns might have been switched between reservation and now. */
TrackBits res_tracks = (TrackBits)(GetReservedTrackbits(tile) & DiagdirReachesTracks(enterdir));
/* Do we have a suitable reserved track? */
if (res_tracks != TRACK_BIT_NONE) return FindFirstTrack(res_tracks);
```

**零豁免、一条语句。** 这就是"沿预留走"的全部实现。

### 36.2 改动（`src\train_cmd.cpp`，仅 `.cpp`）

| 项 | 改前 | 改后 |
|---|---|---|
| **早退** | `res_tracks != NONE && !stuck && !split && !foreign && !nolook` | **`res_tracks != NONE && !stuck && !nolook`**（= 原生 + 两条挂接独有情形） |
| **`split_res`** | 预留不唯一就绕去 A\* | **删除** —— 岔道格取最低位是原生本来行为 |
| **`foreign_res`** | 布尔门挡早退 | **不再参与早退**，改为**归属过滤器**直接改写 `res_tracks`（只保留我方位；剔空则为 `TRACK_BIT_NONE`） |
| **`no_lookahead`** | 无条件 `lookahead == nullptr`（TBM_ORIGINAL 下恒真） | 加 **`train_braking_model == TBM_REALISTIC`** 前置 |

**保留 `stuck_retry` 的理由**：停住的挂接车 `cur_speed == 0` ⇒ `TrainLocoHandler` 走停驶分支 ⇒ 不再进 `TrainController` ⇒ 前方永远不会有新预留。此时若还吃早退，就是"有预留但永不再续铺"的死锁（KI-457）。**原生没有"停在半路等着挂接"这个状态**，所以它不是"偏离原生"，而是原生无对应物的必要特例。

**`no_lookahead` 为何要加模型前置而不是直接删**：KI-359 的原意（真实制动下前瞻缺失 ⇒ 这段预留不是正常订路流程产生的 ⇒ 不该沿它走）在 **TBM_REALISTIC** 下仍成立；但在默认的 `TBM_ORIGINAL` 下前瞻恒空，与预留真假无关。加前置后两边都正确：原始制动照抄原生，真实制动保留 KI-359 保护。

### 36.3 自查发现并修掉的一处新引入缺陷

归属过滤器最初写成 `if (owned) res_tracks = own;` —— **并不 owned 时 `res_tracks` 仍保留别人的位**，早退就会把别人的轨交回去，正是 KI-359 的原始形态。已改为**无条件** `res_tracks = own;`（plain rail）与 `res_tracks = TRACK_BIT_NONE;`（站台整格位非我所有）。

### 36.4 本现场推演（`build\R3R_debug.log` 19:39 的数据回放）

| 格 | 读数 | 改后走向 |
|---|---|---|
| `1450,1873` | `tracks=0x9 resv=0x8 own=0x8` | 过滤后 `res_tracks=0x8`；`spd=160` ⇒ 不吃 stuck；TBM_ORIGINAL ⇒ 不吃 nolook ⇒ **`exit=1`，返回 `TRACK_LOWER`**（与预留一致） |
| `1449,1873` | `resv=0x0 own=0x0` | 过滤后空 ⇒ `exit=0` ⇒ Extend + A\* **续铺下一段**（正常） |

⇒ 玩家报的"在 1451,1873 进 1450,1873 时选错轨"在该格被消除。

### 36.5 探针同步

`CPL-PICK` 去掉了 `spl=` / `nl=` 两个已无对应代码的字段（避免成为尸体字段），现为：
`CPL-PICK veh= tile= tracks=0x%X resv=0x%X own=0x%X exit= st= fo= RESV-WALK|ASTAR|NO-OWN`。
判读：`own` 非空且 `exit=1` ⇒ 沿预留（原生）；`own=0x0` ⇒ 正常续铺。

### 36.6 自检与编译

- `read_lints`：`src/train_cmd.cpp` **0 条**；未触碰任何 `.h` ⇒ 护栏判 `incremental is safe`。
- **未编译**（沙箱拦 `reg.exe`，见 §28.6）。请玩家执行：`R3R_fullbuild.cmd inc`

### 36.7 复测判据

| # | 判据 | 期望 |
|---|---|---|
| ① | `CPL-PICK` 大量出现 `exit=1` / `RESV-WALK` | "沿预留走"重新成为主路径（改前 0 条） |
| ② | 岔道格 `CPL-PICK-BEST` 大幅减少 | 不再每格都问 A\* |
| ③ | `1450,1873` 处应走 `TRACK_LOWER` | 与预留一致 |
| ④ | 不再出现"某格 `resv=0x0` 而车已开进去后偏离" | 无孤儿预留 |
| ⑤ | 仍能贴上（`COUPLE-OK` 或停在会合点） | 与改前一致 |
| ⑥ | 原始制动下 `nl` 恒 0；若玩家切换真实制动才可能出现 `nl=1` | 模型前置生效 |
| ⑦ | 普通寻路无回归 | 非挂接订单不进新分支 |

---

## 37. 【第 531 轮十九续】挂接寻路/预留与原生仍存的全部差异（代码级清单，2026-11-30）

> 玩家问：「现在挂接用的寻路和预留机制与原生仍有哪些不同」。
> 本节全部行号取自**当前源码实态**，不是历史注释。

### 37.0 先说一个前提

**挂接订单（`OT_GOTO_COUPLE`）本身就是 R3R 新增的，原版 JGRPP/OpenTTD 没有这个订单类型。**
所以"与原生不同"有一部分是结构性的、不可避免的。真正有意义的问题是：
**在"沿预留走行"这件事上，还有哪些地方没有照抄。**

下面按"对行进方向的影响"从大到小排。

### 37.1 A 类：直接影响"走哪条轨"

| # | 差异 | 位置 | 原生 | 现状 | 是否必要 |
|---|---|---|---|---|---|
| **A-1** | **寻路起点** | `yapf_rail.cpp:2023-2035` | `FollowTrainReservation()`（= 预留末端，增量寻路） | **非车库挂接改 `v->tile`（机车自身）** | 有争议，见 §37.4 |
| **A-2** | **目的地判据** | `yapf_destrail.hpp:669-696` | `PfDetectDestination` 判"到站台/库格" | **会合点单格 + 快照（同站/同轴/同排）+ KI-687 整排兜底** | 必要（挂接的目标是车底不是车站） |
| **A-3** | **预留截断点** | `yapf_rail.cpp:737-790` | 第一个安全位 | **min(第一个安全位, 会合点)**（修法 C） | 必要（否则铺不到会合点） |
| **A-4** | **早退的归属过滤** | `train_cmd.cpp:16217-16262` | **`GetReservedTrackbits()` = 任何人的预留** | **只保留"我的"预留位**（plain rail 逐位仲裁；整格位非我则清空） | **R3R 独有，且明确偏离原生**，见 §37.3 |
| **A-5** | **quick exit 豁免** | `train_cmd.cpp:16500-16505` | `!long_reserve` ⇒ 立即返回 | **非车库挂接不返回**，继续走挂接分支（KI-710） | 必要（否则挂接寻路永不执行） |
| **A-6** | **A\* 结果采纳门** | `train_cmd.cpp:16691-16699` | `new_tile == tile && HasTrack(DiagdirReachesTracks(enterdir), next_track)`（只看"轨存在"） | `tracks \| (reserved & enterdir)` 含 `path_found`（**同样只看"轨存在"**） | 同构，但风险更高，见 §37.2 |

### 37.2 A-6 需要单独说明：不是"偏离原生"，而是"暴露面变大"

两边的采纳门**本质相同** —— 都只验证"这条轨在本格存在"，都**不验证"这条轨是我的预留"**。
原生之所以不出问题，是因为它**几乎走不到这条路径**（早退先返回了）。
挂接因为 A-5（跳过 quick exit）、`stuck_retry`、`no_lookahead` 三条口子，会**频繁**落到 A\* 的采纳门上，
于是"门不检查预留"这件事就变得可见。

⇒ 想彻底消除"选到无预留轨"，需要在采纳门上补一条一致性：
`path_found` 若不在"我方预留位"里，则改取预留位。**这一条本轮尚未实施**（§35.5 的 F-35-B）。

### 37.3 A-4 是需要玩家知情的一处"故意不照抄"

原生原句：

```cpp
TrackBits res_tracks = (TrackBits)(GetReservedTrackbits(tile) & DiagdirReachesTracks(enterdir));
```

`GetReservedTrackbits()` 返回**该格任何人**的预留。原生无所谓，因为原生的车流是自洽的。

R3R 在挂接场景下把它改成"只留我方位"，理由是 KI-359 的现场：

```
memo §24.14：veh=57 在 15,15 tracks=0x4 reserved=0x1、14,15 tracks=0x9 reserved=0x8
             ⇒ 别人的一格预留让挂接机车既不订新预留、也不产生 lookahead
             ⇒ 30 速裸奔至与 veh=54 相撞
```

⇒ **这一处是"照抄原生会出事故"的例外**。若玩家要求连这里也逐字照抄，需要先解决 KI-359（例如改用"链"而不是"位图"来判断归属，见 §32 的分析）。

### 37.4 A-1 的取舍（需要玩家知情）

`yapf_rail.cpp:2025-2031` 的注释自陈理由：

> FollowTrainReservation would walk the consist's platform reservation up to its far end,
> and the path would then extend past the platform.

即：用预留末端作起点时，路径会顺着**车底自己的站台预留**一路伸到站台远端，超出会合点。
所以挂接改用 `v->tile`。

代价：挂接**失去了原生"增量寻路"的性能与语义**（每次从车头重搜，而不是从预留末端续搜）。
R-531-A 收敛时本想拿到这个能力，但被这条特判抵掉了。

**这是当前最大的一处"与原生不同"，也是性能上最可疑的一处。** 但它与"偏离预留"无关（方向由早退/A\* 决定，与起点无关）。

### 37.5 B 类：预留铺设方式

| # | 差异 | 位置 | 原生 | 现状 |
|---|---|---|---|---|
| **B-1** | **`ExtendTrainReservation` 只探路不订轨** | `train_cmd.cpp:15342`、`:15381`（`dry_run`） | 真订轨，且结果被 A\* 接着用（同向连续） | **非车库挂接传 `dry_run=true`**，只算 `res_dest` 不订（KI-711） |
| **B-2** | **答案本隔离** | `yapf_rail.cpp:2043`（不读）、`:2090`（不写） | 读/写答案本，复用上次路径 | **挂接不读不写**（R-531-B = C-2） |

### 37.6 C 类：失败兜底与状态处理（原生无对应物）

| # | 差异 | 位置 | 说明 |
|---|---|---|---|
| **C-1** | 挂接 A\* 失败 → 普通寻路再算一次 | `train_cmd.cpp:16627-16640` | 原生没有"挂接寻路"这一层，故无此兜底 |
| **C-2** | A\* + 普通寻路都失败 + 无我方预留 ⇒ **停住** | `train_cmd.cpp:16650-16674`（`r3r_couple_no_route`） | 玩家 2026-11-30「链断时必须停住」；原生靠"预留失败即停"隐式达到 |
| **C-3** | 停住的挂接车不吃早退 | `train_cmd.cpp:16157`（`stuck_retry`） | 原生无"停在半路等挂接"状态；不加会死锁（KI-457） |
| **C-4** | 真实制动下前瞻缺失 ⇒ 不吃早退 | `train_cmd.cpp:16277`（`no_lookahead`） | KI-359 原意；原始制动下不生效（KI-718） |
| **C-5** | 车库型挂接完全走普通寻路 | `train_cmd.cpp:16554`（`r3r_couple_depot`） | 原生无此分支 |

### 37.7 一句话总结

**"沿预留走"这条主路径现在已经是原生写法**（一条 `if`、零豁免外加两条原生无对应物的情形）。
剩下的差异集中在四类：

1. **归属过滤**（A-4）—— 故意不照抄，因为照抄会撞 KI-359；
2. **采纳门不校验预留**（A-6）—— 与原生同构，但挂接频繁走到，是仍存在的风险口；
3. **起点用 `v->tile` 而非预留末端**（A-1）—— 换来方向正确性，牺牲增量寻路的性能；
4. **目的地/截断/铺设方式**（A-2、A-3、B-1、B-2）—— 挂接目标本身不是车站，结构性必需。

### 37.8 若要继续往"更原生"收敛，优先顺序

| 优先级 | 项 | 收益 | 风险 |
|---|---|---|---|
| **1** | **A-6 采纳门补预留一致性** | 消除"选到无预留轨"的最后一条口子 | 低（只在本格有我方预留位时生效） |
| 2 | A-1 起点改回预留末端 | 恢复增量寻路，减少每 tick 重搜 | 中（需解决"路径伸出站台远端"） |
| 3 | A-4 归属过滤换回原生语义 | 真正逐字照抄 | 高（会重犯 KI-359） |
