# YPS 参考补丁包的挂接寻路实现（第 527 轮续）

- 日期：2026-11-29
- 性质：**只读外部仓库 `D:\OpenTTD-YPS`，零改动（两边都没改）、零构建**
- 问题：R3R 的挂接/解挂功能源自 YPS，本报告回答"YPS 里的挂接寻路到底怎么做的"
- 取证方式：`git diff master...origin/Decouple`（当前 checkout 的是干净上游 master，**未切分支**）

---

## 0. 关键前提：代码在哪

`D:\OpenTTD-YPS` 的工作区是**上游 OpenTTD master**，挂接功能不在 master 上，而在远端分支：

| 分支 | 说明 |
|---|---|
| `origin/Decouple` | 功能完成版，40+ 文件、+2139/-301 |
| `origin/Decouple-wip` | 未合并的试验分支（含编译错误修复、StationIDStack 混用修复等） |

**本文所有行号均指 `origin/Decouple` 分支上的文件内容**，不是工作区文件。读法：`git show origin/Decouple:src/...`。

改动规模（对比 R3R 的挂接相关代码量）：

| 文件 | YPS 改动 | 内容 |
|---|---|---|
| `src\pathfinder\yapf\yapf_destrail.hpp` | +80 | 挂接目的地类（全部终点判据） |
| `src\pathfinder\yapf\yapf_rail.cpp` | +203 | 挂接 follower、回溯、预留、入口 |
| `src\pathfinder\npf\npf.cpp` | +37 | NPF 版（**入口被注释掉，实际不可用**） |
| `src\pbs.cpp` / `pbs.h` | +55 | `FollowTrainReservation` 加起点参数与 self 排除、`IsRailStationPlatformFree` |
| `src\train_cmd.cpp` | +934 | 订单/解挂/耦合/整备（寻路只占其中约 40 行） |

**挂接寻路本体 ≈ 280 行**（80 + 203，其中还有探针与空行）。这是理解 R3R 那座山的基准线。

---

## 1. 三个订单类型（寻路的输入前提）

`src\order_type.h`：

```cpp
OT_GOTO_COUPLE = 9,   // 主动方：开去挂接
OT_WAIT_COUPLE = 10,  // 被动方：原地等着被挂
OT_DECOUPLE   = 11,   // 解挂（不是寻路，是订单执行）
```

`OT_GOTO_COUPLE` 附带三个"筛选被动方"的属性，它们**直接参与终点判定**：

| 属性 | 枚举 | 判据 |
|---|---|---|
| 载货状态 | `ODC_ANY / ODC_IS_EMPTY / ODC_IS_FULL` | `cargo.StoredCount()` 与 `cargo_cap` |
| 货种 | `GetCoupleCargoType()` | 链上任一节 `cargo_type` 匹配 |
| 车数 | `GetNumCouple()` | `NumCouple == CountVehiclesInVehicles(t)`，0 = 不限 |

**被动方 `OT_WAIT_COUPLE` 根本不动**（`train_cmd.cpp:4339-4344`）：

```cpp
if (v->current_order.IsType(OT_WAIT_COUPLE)) {
    if (v->cur_speed > 0) { v->cur_speed = 0; v->subspeed = 0; }
    return true;
}
```

即：**"等待"不是一个状态机，就是一个 early return**。它不寻路、不预留、不参与任何调度。这是 YPS 敢把挂接寻路写这么短的前提。

---

## 2. 挂接寻路的四个部件

### 2.1 入口：`ChooseTrainTrack` 里的一个 if 块

`train_cmd.cpp:2695-2701`、`:2967-2986`：

```cpp
static Track DoTrainCouplePathfind(const Train *v, bool do_track_reservation)
{
    switch (_settings_game.pf.pathfinder_for_trains) {
        case VPF_NPF:  return INVALID_TRACK; //NPFTrainCoupleTrack(v, do_track_reservation);
        case VPF_YAPF: return YapfTrainCoupleTrack(v, !do_track_reservation);
    }
}
```

在 `ChooseTrainTrack()` 尾部（**注意位置：在普通寻路与订单推进之后**）：

```cpp
if (v->current_order.IsType(OT_GOTO_COUPLE)) {
    Track path_found = DoTrainCouplePathfind(v, do_track_reservation);
    if (path_found != INVALID_TRACK && res_dest.tile == tile) best_track = path_found;
    if (path_found == INVALID_TRACK) {
        if (mark_stuck) MarkTrainAsStuck(v);
        FreeTrainTrackReservation(v);
        if (changed_signal) SetSignalStateByTrackdir(...);
        return FindFirstTrack(origin_tracks);
    }
    if (got_reservation != NULL) *got_reservation = true;
    return best_track;
}
```

另有前置放行（`:2928`）：`ExtendTrainReservation()` 失败时，若订单是 `OT_GOTO_COUPLE` **不早退**，让流程继续走到挂接分支。

**就这么点接线**：成功就返回轨道、失败就撤预留 + 标 stuck。没有"失败原因分类"，没有"降级普通寻路"，没有"节流"。

### 2.2 终点判据：`CYapfDestinationTrainRailT`（yapf_destrail.hpp:240-288）

全部逻辑 12 行：

```cpp
inline bool PfDetectDestination(TileIndex tile, Trackdir td)
{
    TrackdirBits tdb = TrackdirToTrackdirBits(td);
    if (!HasReservedTracks(tile, TrackdirBitsToTrackBits(tdb))) return false;
    if (!IsRailStationTile(tile)) return false;
    Train *t = GetTrainForReservation(tile, TrackdirToTrack(td));
    if (t == NULL) return false;
    if (t->current_order.IsType(OT_WAIT_COUPLE)) {
        if (TrainFitStation(t) && CheckOrderLoad(t) && CheckOrderCargoType(t) && CheckNumberOfWagons(t)) return true;
    }
    return false;
}
```

四个条件，依次是：

1. **这一格有预留**（`HasReservedTracks`）—— 这条最要命：**被动方必须先给自己铺一块预留**，否则它根本不可见。而 `OT_WAIT_COUPLE` 的车在 §1 里是"停住不寻路"，所以这块预留只能是它**到达站台时留下的站台整格预留**，或者解挂流程故意铺的。
2. **是站台格**（车库挂接走 `GetCoupleIsDepot()` 的另一条路，不进这里）。
3. **反查预留主人**（`GetTrainForReservation`）—— 注意 pbs.cpp:380 起这个函数对站台格会**沿平台整板扫描**（"Special case for stations: check the whole platform for a vehicle"），所以它返回的是"这一整段站台上的那台车"，**不区分排号**。
4. 主人是 `OT_WAIT_COUPLE` 且 站台装得下 + 载货/货种/车数满足。

代价函数（`:284-288`）：

```cpp
inline bool PfCalcEstimate(Node &n)
{
    n.m_estimate = n.m_cost;
    return true;
}
```

**`estimate = cost`，即 h ≡ 0 —— 没有启发式**。这个类里连 `dest_tile` 成员都没有（基类 `CYapfDestinationRailBase::SetDestination` 只设 `compatible_railtypes`），所以它**想算也算不出**。搜索因此退化成均匀代价扩散，靠 §2.3 的深度限制收敛。

### 2.3 节点扩展：`CYapfFollowCoupleRailT::PfFollowNode`（yapf_rail.cpp:300-306）

```cpp
inline void PfFollowNode(Node &old_node)
{
    TrackFollower F(Yapf().GetVehicle(), Yapf().GetCompatibleRailTypes());
    if (F.Follow(old_node.GetLastTile(), old_node.GetLastTrackdir())
            && (old_node.m_num_signals_passed == 0)) {
        Yapf().AddMultipleNodes(&old_node, F);
    }
}
```

**多了一个条件：`m_num_signals_passed == 0`**。

含义：**一旦路径跨过任何一个信号，该节点就不再向外扩展**。也就是"搜索半径 = 起点所在的信号区间"。这既是剪枝，也是它敢用 h=0 的原因 —— 搜索空间被信号切得很小。

（`m_num_signals_passed` 在 `yapf_costrail.hpp:227` 递增，`:160` 从父节点继承。R3R 用的 JGRPP 树里同名字段改叫 `num_signals_passed`，语义相同。）

没有 `platform_leap = false`，没有"库格视为死胡同"。站台照样整段跳格。

### 2.4 回溯与预留：`FindNearestCoupleTrain`（yapf_rail.cpp:510-534）

```cpp
Trackdir FindNearestCoupleTrain(const Train *v, bool dont_reserve)
{
    PBSTileInfo origin = FollowTrainReservation(v);       // 原生起点：我预留的末端
    Yapf().SetOrigin(origin.tile, origin.trackdir);
    Yapf().SetDestination(v);

    bool path_found = Yapf().FindPath(v);
    if (!path_found) return INVALID_TRACKDIR;

    Node *pNode = Yapf().GetBestNode();
    this->SetReservationTarget(pNode, pNode->GetLastTile(), pNode->GetLastTrackdir());

    Trackdir next_trackdir = INVALID_TRACKDIR;
    Node *pPrev = NULL;
    while (pNode->m_parent != NULL) {
        pPrev = pNode;
        pNode = pNode->m_parent;
        if (!this->CheckSafePositionOnNode(pPrev)) return INVALID_TRACKDIR;   // 全有或全无
    }

    next_trackdir = pPrev->GetTrackdir();
    if (!dont_reserve) {
        return this->TryReservePath(NULL, pNode->GetLastTile(), true) ? next_trackdir : INVALID_TRACKDIR;
    }
    return next_trackdir;
}
```

四个关键选择：

| 选择 | YPS 做法 | 相对原生 |
|---|---|---|
| 起点 | `FollowTrainReservation(v)`（现有预留末端） | **与原生完全相同**，不改成自身格 |
| 终点 | `pNode->GetLastTile()`（车底自己压着的那一格） | 没有"会合点"、没有"近端"、没有"同排" |
| 回溯判据 | 每个节点 `CheckSafePositionOnNode`，**任一失败整条路作废** | 与原生"找到第一个安全位就停"相反 |
| 预留 | `TryReservePath(NULL, 根节点格, /*unsafe_pos*/ true)` | 跳过终点空闲检查 + 跳过失败回滚 |

#### `CheckSafePositionOnNode`（yapf_rail.cpp:224-235）

```cpp
inline bool CheckSafePositionOnNode(Node *node)
{
    assert(node->m_parent != NULL);
    /* We will never pass more than two signals, no need to check for a safe tile. */
    if (node->m_parent->m_num_signals_passed >= 2) return false;
    if (!node->IterateTiles(..., &CYapfReserveTrack<Types>::FindSafeCouplePositionProc)) return false;
    return true;
}
```

#### `FindSafeCouplePositionProc`（yapf_rail.cpp:107-140）

```cpp
bool FindSafeCouplePositionProc(TileIndex tile, Trackdir td)
{
    if (IsRailDepotTile(tile)) return false;
    TrackBits tracks = TrackdirBitsToTrackBits(TrackdirToTrackdirBits(td));
    if (HasReservedTracks(tile, tracks)) {
        FindTrainOnTrackInfo ftoti; ftoti.res = td;
        if (IsRailStationTile(tile)) {         // 站台上沿轴整段扫
            for (st_tile = tile + diff; IsCompatibleTrainStationTile(st_tile, tile); st_tile += diff)
                FindVehicleOnPos(st_tile, &ftoti, FindTrainOnTrackEnum);
        }
        FindVehicleOnPos(tile, &ftoti, FindTrainOnTrackEnum);
        if (ftoti.best != NULL) {
            Train *t = ftoti.best;
            if (!t->current_order.IsType(OT_WAIT_COUPLE)) return false;
            if (ftoti.second_best != NULL) return false;             // 两个链头 → 否决
            Vehicle *other_train = NULL;
            FollowTrainReservation(t, tile, td, &other_train);       // 身后还有别的车？
            if (other_train != NULL) return false;
        }
    } else if (GetReservedTrackbits(tile) != TRACK_BIT_NONE) {
        if (!TryReserveRailTrack(tile, TrackdirToTrack(td))) return false;  // 试着订一下
        UnreserveRailTrack(tile, TrackdirToTrack(td));                      // 立刻撤销
    }
    return true;
}
```

语义：**"这一格上停的车是不是我要挂的那列"**，而不是原生那种"这一格适不适合停车"。
- 有车且是 `OT_WAIT_COUPLE` → 放行（哪怕车就压在这一格上）；
- 两个链头 → 否决；
- 车底预留身后还有别的车 → 否决；
- 无车但有别人的预留位 → **试订一次再撤销**，当作"能不能过"的探测。

注意：它**没有**"占位者是我自己 → 放行"的豁免，也没有"自锁"识别。

#### `TryReservePath` 的 `unsafe_pos`（yapf_rail.cpp:238-270）

YPS 给 `TryReservePath` 加了第三个参数，一次性关掉两件事：

```cpp
if (!unsafe_pos && !IsWaitingPositionFree(...)) return false;   // ① 不检查终点是否空闲
...
if (!unsafe_pos && m_res_fail_tile != INVALID_TILE) { /* 回滚 */ }  // ② 失败不回滚
```

挂接调用时传 `true`：**"尽力铺，铺到哪算哪，不撤"**。这就是 R3R 第 503 轮把它拆成 `atomic` / `check_target_free` / `record_answer` 三个 flag 的那个布尔。

---

## 3. 物理挂接不在寻路里（重要边界）

寻路只负责"把车开到能判定挂接的距离"。真正的合链在 `TrainController` 之后每步调用：

**`train_cmd.cpp:4414`（TrainLocoHandler 的移动循环内）**

```cpp
TrainController(v, NULL);
/* Couple now? */
if (v->current_order.IsType(OT_GOTO_COUPLE)) {
    if (TrainCoupleHandler(v)) { v->cur_speed = 0; v->progress = 0; break; }
}
if (CheckTrainCollision(v)) break;
```

**`GetCouplePosition`（:4247-4280）** 判定：

1. `FollowTrainReservation(v, v->tile, v->GetVehicleTrackdir(), &other_vehicle)` 找到前方那台车；
2. 不能是自己（`other_vehicle->First()->index == v->index` → NULL）；
3. 必须是 `OT_WAIT_COUPLE`；
4. `TrainFitStation(u)`；
5. **朝向差**决定用 `u` 的头还是尾当耦合端（`DirDifference` ∈ {SAME, 45RIGHT, 45LEFT} → 反向）；
6. **像素距离** `max(|Δx|,|Δy|) == (v_len+1)/2 + (u_len+1)/2` —— 即两车钩头正好贴合。

**`Couple`（:4192-4245）**：`IncrementImplicitOrderIndex` + `ProcessOrders` + `ReverseTrainDirection(v)` → `ArrangeTrains` → `CheckTrainAttachment` → `ConsistChanged(CCF_ARRANGE_CHECK)`；失败则 `RestoreTrainBackup` 并发 `STR_NEWS_ORDER_COUPLE_FAILED`。

**所以 YPS 的"挂接寻路"不保证真的挂上**：寻路只要找到 `OT_WAIT_COUPLE` 的预留格就算成功，能不能贴合由像素判据决定。挂不上就每 tick 重试 —— 这正是 R3R 里 `CPL-SAFE-FAIL` / `COUPLE-FAIL` 那一大堆探针要观测的东西。

---

## 4. YPS 对 pbs.cpp 的两处必要改动

1. **`FollowTrainReservation` 加起点参数 + self 排除**（`pbs.cpp:307-320`、`:334`）：

```cpp
PBSTileInfo FollowTrainReservation(const Train *v, TileIndex tile = INVALID_TILE,
        Trackdir trackdir = INVALID_TRACKDIR, Vehicle **train_on_res = NULL);
...
if (info->self != NULL && t->index == info->self->index) return NULL;  // 不找自己
```

为什么要：挂接机车的预留会盖住车底所在的站台格，`GetTrainForReservation` 于是返回**自己**，目的地判定会把"自己脚下"当车底。

2. **`ReserveRailStationPlatform` 补 `return false`**（`yapf_rail.cpp` diff 内）：原版平台整段订不上时只记 `m_res_fail_*` 却不返回失败，导致挂接路径"订失败也当成功"。

---

## 5. YPS 版的六个简化（这就是它只有 280 行的原因）

| # | 简化 | 成立的前提 | 在 R3R 场景为何失效 |
|---|---|---|---|
| 1 | **h ≡ 0**（`estimate = cost`），无启发 | 搜索空间被信号切小 | R3R 现场是长站台 + 216 节车底 + 多岔口，无启发会扩散到节点上限；R3R 必须把 `dest_tile` 钉到会合点做 `OctileDistanceCost` |
| 2 | **只扩展 `signals_passed == 0` 的节点** | 目标总在同一信号区间内 | R3R 的挂接链路经常跨信号（站台外会合点 + 岔口），这条直接把路剪没 |
| 3 | **终点 = 车底自己压着的那格** | 车底会给自己留一块站台预留 | 路径终点落在车底内部，回溯/预留必须穿过车底；R3R 因此引入"会合点 = 近端预留边界再往外一格" |
| 4 | **不区分排号** | 一个站台只有一排到发线（或不在意走错排） | `GetTrainForReservation` 站台整板扫描 ⇒ 平行排的预留格也返回同一台车 ⇒ 判到达落在 y=1875/1876；R3R 加 `R3RSameParkingLine` |
| 5 | **全有或全无的回溯** | 挡路只是偶发 | 任一格失败整条路作废 ⇒ 原地不动；R3R 改成"截断到最后一个安全位、已订保留"（KI-690/691） |
| 6 | **单一失败处置**（撤预留 + stuck） | 没有"暂时不可达"与"真没目标"的区分 | R3R 必须区分六种 `INVALID_TRACK`，否则节流跳过会每 8 tick 清一次 95 格预留（KI-271） |

---

## 6. 与 R3R 的逐项对照

| 维度 | YPS（`origin/Decouple`） | R3R（当前工作区） |
|---|---|---|
| 本体行数 | ≈ 280 行（destrail +80 / rail.cpp +203） | destrail 855 行、rail.cpp 2632 行（大量为探针与注释） |
| 起点 | `FollowTrainReservation(v)`（预留末端） | 非车库挂接改成 `v->tile`（`yapf_rail.cpp:2111-2119`） |
| 终点 | 车底占位格（`HasReservedTracks` + 主人是 WAIT_COUPLE） | 会合点唯一判据 + 静态快照 + 同排谓词 + 动态回退 |
| 启发 | 无（h=0） | `OctileDistanceCost` 到会合点 |
| 节点扩展 | `signals_passed == 0` 才扩 | 无信号限制，但 `platform_leap=false` 逐格走站台 |
| 回溯 | 每节点判，任一失败作废 | `FindSafeCouplePositionProc` + 截断到最后一格已验证位 + 只判到会合点 |
| 预留 | `unsafe_pos=true`（不查终点、不回滚） | 两遍法 + 部分预留保留 + 站台硬边界 + 无主位回收 + 首段补脚下格 |
| 失败语义 | 一种 | 六种，靠 static 标志区分，真失败才降级原生寻路 |
| 节流 / 答案本 | 无 | 8 tick 空搜索节流 + 答案本（联机禁用） |
| 物理耦合 | 像素距离判据 + `ArrangeTrains` | 同源（R3R 在此基础上加了 `R3RCouplePairMatches` 配对锁等） |

**一句话**：YPS 给的是"**在理想的单排站台、近距离、无信号阻隔场景下能工作的挂接寻路**"；R3R 把场景放宽到"长站台、多排、多岔口、超长车底、联机"，于是每一处简化都变成了一个必须显式处理的维度。

---

## 7. 值得注意的实现细节（R3R 里已继承或已改写）

1. **`FindTrainOnTrackEnum` 的"最小 index"**（`yapf_rail.cpp:54-76`）—— `ALWAYS return the lowest ID (anti-desync!)`。R3R 在 `FindSafeCouplePositionProc` 里保留了同一约定（`:306`）。
2. **`second_best` 只记一个** —— 只能发现"恰好两列车"，三列以上时行为未定义。R3R 改成 `VehiclesOnTile` 全扫 + `MAX_TILE_HEADS = 4`（`:276-299`）。
3. **`pf1.DisableCache(true)`** —— 每次挂接寻路都禁用段缓存。R3R 保留了这个做法（`yapf_rail.cpp:1405-1411`），因为它要保证"同 tick 重算得到同一结果"。
4. **NPF 版存在但被注释掉**（`train_cmd.cpp:2697`）—— YPS 只实现并启用了 YAPF 版。
5. **`ExtendTrainReservation` 失败时对 `OT_GOTO_COUPLE` 放行**（`:2928`）—— R3R 里对应的是 `train_cmd.cpp:15742` 起的整段挂接分支 + 各种失败分级。

---

## 8. 未确认项

- **U-527b-1**：YPS 里 `OT_WAIT_COUPLE` 车底那块"可被探测到的预留"到底由谁铺。`OT_WAIT_COUPLE` 在 `TrainLocoHandler` 里直接 return，不会主动铺；推测来自"到站时留下的站台整格预留"与解挂流程的 `CreateWaitForCoupleOrder`，**本轮未逐行验证**。
- **U-527b-2**：`TryReservePath(unsafe_pos=true)` 不回滚时，失败格之前的格是否可能泄漏（预留挂了但车不走）。本轮只读到语义，未验证上层是否有 `FreeTrainTrackReservation` 兜住。
- **U-527b-3**：`Decouple-wip` 分支相对 `Decouple` 的差异（`git log` 显示有 "Fix: wrong reservation when reversing during coupling" 等修复），本轮只看了 `Decouple`。
- **U-527b-4**：YPS 版 `PfDetectDestination` 要求 `HasReservedTracks`，读档后车底若无预留会永久 `found=0` 的可能性，未验证。

---

## 9. 取证命令（可复现）

```bash
cd /d/OpenTTD-YPS
git log --oneline origin/Decouple -12
git diff --stat master...origin/Decouple
git diff master...origin/Decouple -- src/pathfinder/yapf/yapf_destrail.hpp
git diff master...origin/Decouple -- src/pathfinder/yapf/yapf_rail.cpp
git diff master...origin/Decouple -- src/pbs.cpp src/pbs.h
git show origin/Decouple:src/pathfinder/yapf/yapf_rail.cpp | sed -n '505,540p'
git show origin/Decouple:src/train_cmd.cpp | sed -n '4190,4300p'
```

行号索引（`origin/Decouple`）：

| 文件:行 | 内容 |
|---|---|
| `yapf_destrail.hpp:240-288` | `CYapfDestinationTrainRailT`（终点判据 + 无启发） |
| `yapf_rail.cpp:54-76` | `FindTrainOnTrackEnum`（最小 index 防 desync） |
| `yapf_rail.cpp:107-140` | `FindSafeCouplePositionProc` |
| `yapf_rail.cpp:224-235` | `CheckSafePositionOnNode`（信号闸 + 全有或全无） |
| `yapf_rail.cpp:238-270` | `TryReservePath(..., unsafe_pos)` |
| `yapf_rail.cpp:300-306` | 挂接 `PfFollowNode`（`signals_passed == 0`） |
| `yapf_rail.cpp:488-534` | `stFindNearestCoupleTrain` / `FindNearestCoupleTrain` |
| `pbs.cpp:95-113` | `IsRailStationPlatformFree` |
| `pbs.cpp:307-366` | `FollowTrainReservation` 起点参数 + self 排除 |
| `pbs.cpp:380-420` | `GetTrainForReservation`（站台整板扫描、不分排） |
| `train_cmd.cpp:2695-2701` | `DoTrainCouplePathfind` |
| `train_cmd.cpp:2967-2986` | `ChooseTrainTrack` 挂接分支 |
| `train_cmd.cpp:4192-4245` | `Couple` |
| `train_cmd.cpp:4247-4280` | `GetCouplePosition`（像素贴合判据） |
| `train_cmd.cpp:4282-4287` | `TrainCoupleHandler` |
| `train_cmd.cpp:4339-4344` | `OT_WAIT_COUPLE` early return |
| `train_cmd.cpp:4411-4420` | `TrainController` 后每步尝试耦合 |
