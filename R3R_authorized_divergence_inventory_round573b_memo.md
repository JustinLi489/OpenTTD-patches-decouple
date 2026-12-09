# R3R 第 573 轮续：分叉点清单（普通寻路 vs 原生）+ 两项授权落地

日期：2026-12-09
状态：两项授权**已实现并编译**；分叉点清单为**只读调查**，未改行为。

## §1 玩家指令（原话，2026-12-09）

> 现象1已经被修复，此外，我为你授权：1，普通寻路可以走答案本。2，移动闭塞可以影响原生寻路，
> 因为移动闭塞本身就是相对于原生固定闭塞，即我授权移动闭塞。按你推荐的2执行。
> 此外，关于现象2，由于我们的挂接寻路已经变为原生寻路加特殊判据，
> 因此一切不必要的与原生寻路的分叉点都应该被找出来

三项要点：
1. **现象 1 已修复**（玩家实测确认）⇒ KI-791/KI-799 的现象 1 部分可结案（原生自愈生效）。
2. 授权 A：普通寻路可用答案本。
3. 授权 B：移动闭塞可影响原生寻路，且按"仅区间内走 R3R 延伸"的门控方式实现。
4. 任务：列出**一切不必要的**与原生寻路的分叉点。

## §2 两项授权的落地（已编译）

### 2.1 授权 A：答案本

`src/pathfinder/yapf/yapf_rail.cpp`：
```cpp
static constexpr bool R3R_ANSWER_BOOK_ENABLED = true;   // 玩家 2026-12-09 授权
...
if (R3R_ANSWER_BOOK_ENABLED && Yapf().R3RMeetTile() == INVALID_TILE && this->R3RAnswerReplay(...))
```
（原先在 `R3R_PATHFINDING_NATIVE` 门控下被关闭，现独立成单独常量。）

### 2.2 授权 B：移动闭塞（按"仅区间内"门控）

`src/train_cmd.cpp` 新增 `R3RMovingBlockActive(v)`，任一成立即为真：
1. 本车**已在**区间里（`_r3r_moving_block` 存行）；
2. 行进前端**就站在**区间入口灯上（进区间同一 tick）；
3. 行进前端**下一格**是区间入口灯。

分发点：
```cpp
if (R3RMustUseNativePathfinding(v) && !R3RMovingBlockActive(v)) { 走原生 }
```
⇒ 普通列车绝大多数走原生；只有真正处于/即将进入移动闭塞区间的车走 R3R 版延伸。

## §3 分叉点清单（普通寻路，按"是否必要"分类）

基准：JGRPP 0.73.5。✅=必要（挂接/解挂专用且已门控，或已授权）；❌=不必要，建议回退或加阀。

### 3.1 已授权或已等价（无需处理）

| # | 位置 | 结论 |
|---|---|---|
| A1 | 答案本 `R3RAnswerReplay()` | ✅ 玩家授权 A |
| A2 | 移动闭塞 `r3r_mb_*` | ✅ 玩家授权 B，且已按"区间内"门控 |
| A3 | `ExtendTrainReservation()` | ✅ 普通订单走 0.73.5 原文副本 |
| A4 | `FollowReservation()` | ✅ 与原生**逐字相同**（305 行 vs 305 行，diff 为空） |
| A5 | `GetTrainForReservation()` | ✅ 行为等价（原生 `continue` 下一方向 ≡ R3R 返回 nullptr 后循环继续） |
| A6 | `TryReserveRailTrack()` 4 处 air 豁免 | ✅ 门控 `OT_GOTO_COUPLE` + 活配对锁 |
| A7 | `IsWaitingPositionFree()` 2 处伙伴豁免 | ✅ 同一门控 |
| A8 | `TryReserveRailTrackdir()` | ✅ 对普通列车无行为差异（语义变化全部来自被门控的豁免） |
| A9 | `ReserveRailStationPlatform()` | ✅ 等价（Station 分支 `HasStationRail && !HasStationReservation` 与原生同义） |
| A10 | `CFollowTrackT::platform_leap` | ✅ 默认 `true`（原生），仅挂接搜索关闭 |
| A11 | `yapf_costrail.hpp` 3 处 | ✅ 全部 `R3RMeetActive()` 门控 |
| A12 | `yapf_destrail.hpp` yard 过滤 | ✅ 门控 `GetR3RYard() != R3R_YARD_NONE`（默认 NONE） |

### 3.2 ❌ 不必要的分叉（普通列车也会走到，建议回退/加阀）

| # | 位置 | 原生 | R3R | 为什么算"不必要" |
|---|---|---|---|---|
| **B1** | `R3RTryPathReserveCore()` 的 depot 分支 | 库被占用（或库外一格已被预留）⇒ `mark_as_stuck` + `TPRRF_NONE` | 新增 `r3r_depot_resv && R3RDepotSelfReleased()` 与 `R3RCouplePartialReserved()` 两条豁免，**普通列车也走这条判断** | 两条豁免都是为挂接/解挂现场加的，但对普通列车同样生效 ⇒ 普通车在库口的行为被改变 |
| **B2** | `R3RTryPathReserveCore()` 的 one-shot 强制预留 | 无此机制 | `R3ROneShotReserveGuard` + `SetForceReserveOnce()` + `force_proceed = TFP_SIGNAL` | R3R 新增的状态机；普通列车掉头后会被临时置成 `TFP_SIGNAL`，改变信号语义 |
| **B3** | `R3RMarkForceReplan()`（`ReverseTrainDirection` 内） | 掉头后照常走 `origin.okay && first_tile_okay` 早退 | 置一次性标记 ⇒ 早退被跳过 ⇒ 每次都强制重算 | 对**所有**列车生效；原生认为"掉头后脚下是安全位就算完成" |
| **B4** | `r3r_zero_reach`（KI-336/523） | 早退只看 `origin.okay && (mf != origin || first_tile_okay)` | 额外要求"预留不能止于车头脚下"（否则边走边铺） | 对**所有**行驶中的列车生效，改变"何时算已订好一条路" |
| ~~B5~~ | `R3RIsParkedWaiting()` / `R3RShouldActAsWaitingForCouple()` / `R3RShouldHoldForCouple()` | 无 | 三条门直接 `return TPRRF_NONE` | **已核实为 ✅ 门控**：前两条首行即 `IsType(OT_GOTO_COUPLE)`；`R3RIsParkedWaiting` 的三个分支分别是「GOTO_COUPLE 无配对」「`OT_WAIT_COUPLE`」「纯车厢无牵引（R3R 独有编组）」，普通订单都不命中 |
| **B6** | `r3r_couple_foreign_res`（`ChooseTrainTrack`） | 早退用「本格任何人有的预留」 | 改成「只保留本车拥有的位」，并改用 `GetTrainForReservationArbitrated()` | 已有 `OT_GOTO_COUPLE && !GetCoupleIsDepot()` 门控 ✅，但**仲裁版归属推断**本身不可靠（KI-210/330/350） |
| **B7** | `R3RIsCarOnlyFormation()` / `R3RChainHasRealTraction()` 停驶门 | 无（原生没有"纯车厢编组"概念） | 无牵引就 `cur_speed=0` 并 return | R3R 新功能所需（假引擎头），但它在 `TrainLocoHandler` 里对所有列车求值 |

### 3.3 建议处理顺序

1. **B3 / B4 优先**：它们直接决定"什么时候算已经订好一条路"，是现象 1 那条
   "停住 ⇒ 早退清 Stuck ⇒ 不再重试"链条的直接参与者。建议给它们加
   `OT_GOTO_COUPLE` 门控，或把 `r3r_zero_reach` 限制为"挂接订单 + 行驶中"。
2. **B1 / B2 次之**：都在 `R3RTryPathReserveCore()` 的 depot/one-shot 分支，
   影响普通列车出库与掉头后的信号状态。
3. ~~B5~~ 已核实为门控齐全，无需处理。
4. **B7 保留**：是"纯车厢编组"这一 R3R 新功能的前提，无法回避。

## §4 本轮未做的事

- 未改 B1~B7 的任何行为（本轮只调查 + 落地两项授权）。
- 按铁律 §3「授权才可改」：B1~B7 的回退/加阀需要玩家逐条授权或整体授权后再动。

## §5 构建自证

- `ninja -C build -j 2 openttd`：`[4/4] Linking CXX executable openttd.exe`，exit 0。
- `src/train_cmd.cpp` 20:38:25、`src/pathfinder/yapf/yapf_rail.cpp` 20:38:31。
- `build\openttd.exe` **2026-12-09 20:40:28，53 447 680 B**。
- `read_lints` 0 诊断。
