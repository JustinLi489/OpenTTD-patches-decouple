# R3R 第 541 轮：挂接寻路 vs 原生寻路的差异清单（只读分析，零代码改动）

日期：2026-12-06
性质：纯取证 / 差异登记。**本轮不改任何源码**。
文档对读：`R3R_KNOWN_ISSUES.md`「第 541 轮 · KI-762」。
前情：玩家 2026-12-06 确认 U-540-1 / U-540-7 已生效，随后要求「分析挂接寻路与原生寻路的不同处」。

## 零、一句话结论

自第 531 轮（R-531-A）起，两者**共用同一条 YAPF 管线**：同一 follower（`CYapfFollowRailT`）、
同一 TrackFollower、同一段缓存、同一回溯与预留代码，**唯一的分叉点是目的地类 `TdestinationT`**。
真正的差异全部从这里派生：目的地是"一格"，而且这一格由"另一列车的状态"快照而来，
并按定义不安全（贴着别人的车尾）。原生则是"目的地是一个集合（订单目的地格 / 该站任意站台格），
安全位是推进单位"。

## 一、结构层：一条管线，两套目的地

`src/pathfinder/yapf/yapf_rail.cpp:2157-2170`（第 531 轮注释原文）：

```
CYapfRail       : CYapfDestinationTileOrStationRailT   ← 原生
CYapfCoupleRail : CYapfDestinationTrainRailT           ← 挂接（目的地 = 会合点单格）
两者 TfollowT 都是 CYapfFollowRailT
```

⇒ 起点（`FollowTrainReservation`）、邻居展开、段缓存、答案本钩子、回溯
（`FindSafePositionOnSafePositionNodes`）、预留（`TryReservePath` 家族）逐字共用。
旧的自带 follower `CYapfFollowCoupleRailT` 仍在源码里，只用于回退（换回 `TfollowT` 即可）。

调用链对比：

| | 原生 | 挂接 |
|---|---|---|
| 入口 | `DoTrainPathfind()` → `YapfTrainChooseTrack()` → `CYapfRail` | `DoTrainCouplePathfind()`（`train_cmd.cpp:15109`）→ `YapfTrainCoupleChooseTrack()`（`yapf_rail.cpp:2500`）→ `CYapfCoupleRail` |
| 触发条件 | 任意订单（到站/到库/路点） | 仅 `OT_GOTO_COUPLE && !GetCoupleIsDepot()`（`train_cmd.cpp:16632`） |
| 车库型挂接 | — | **根本不走挂接寻路**（KI-320/213）：用普通寻路开到库，库内 `TrainCoupleHandler` 吸附挂接 |

## 二、差异逐条（每条都带锚点）

### D1 目的地：集合 vs 单格

- **原生**：`CYapfDestinationTileOrStationRailT`。目的地是订单给出的格/站；对该站的**任意**
  站台格都判到达，A* 找到"到站"即可。
- **挂接**：`CYapfDestinationTrainRailT`（`yapf_destrail.hpp:304`）。目的地是**会合点单格**
  = 车底近端车格沿站台轴**向外一格**（`R3RComputeMeetTile()`，`:598`；第 518 轮 KI-687
  把"站台外第一格"改成"紧贴车尾那一格"，因为隔一格挂钩距一格永远挂不上）。
  除该格（及其"同排兜底"）之外，**一切格都 reject**。
- 后果：挂接寻路有"唯一解"，原生有"多个同样好的解"。这决定了后面所有差异。

### D2 目的地从哪来：静态快照（挂接独有）

`R3RTakeStaticTargetSnapshot()`（`yapf_destrail.hpp:376`）在 `SetDestination()` 里**一次**算出：

1. 主动方链头的配对锁 `r3r_couple_target` 必须有效、双向匹配（`R3RCouplePairMatches`）；
2. 对端 `OT_WAIT_COUPLE` 且停在站台格；
3. 记下 `snap_veh / snap_tile / snap_stn / snap_axis / snap_row / snap_car_only / snap_meet_tile`；
4. 四条订单闸一次性评估成 `snap_rej`（见 D3）。

之后每个节点只做 O(1) 比较（`R3RStaticIsSameLine()`，`:477`；`R3RStaticTargetValid()`，`:464`）。
车底被移走（`t->tile != snap_tile`）、订单不再是 WAIT_COUPLE、配对锁失效 ⇒ 快照失效。

**第 528 轮已删除动态回退链**（`:728-746` 注释）：快照失效 ⇒ 直接 `return false`（不可达）
⇒ `found=0` ⇒ 机车原地等。原生没有"目标快照"这个概念，也就没有这个失败面。

### D3 接受前的闸门（原生没有）

| 闸 | 位置 | 内容 |
|---|---|---|
| `R3RCoupleAllowed` | `snap_rej = 0` | 目的地/公司边界 |
| `TrainFitStation` | `snap_rej = 1` | 车底整列是否装得进站台 |
| `R3RIsCoupleTarget` | `snap_rej = 2` | ★段头 + WAIT_COUPLE |
| `CheckOrderLoad/CargoType/NumberOfWagons` | `snap_rej = 3` | GOTO_COUPLE 三条命令属性 |

原生没有任何"对端合法性"判据 —— 它只有"这个格是不是目的地"。

### D4 启发锚：订单目的地 vs 会合点

- 原生：`dest_tile = v->dest_tile`（`CalcClosestStationTile()` 的近似落点）。
- 挂接：`SetDestination()` 末尾把 `dest_tile` **钉到会合点**（`:362-368`），因为
  "接受格 / A* 启发锚 / 预留截断点"必须三源合一；钉在链头格会把 A* 拉向背离机车的一端
  （第 503 轮现场 20/23 停在远端 1424）。

### D5 预留边界：`min(安全位, 会合点)`

共享函数 `FindSafePositionOnSafePositionNodes()`（`yapf_rail.cpp:688`）里有一个钩子：

- **原生**：沿 `safe_position_nodes` 找第一个"含不安全格"的节点，预留停在它 ——
  "铺到下一个安全位 → 开过去 → 再续铺"。
- **挂接**：先看 `R3RMeetTile()`（`:702`，仅挂接目的地类非 INVALID），沿同一顺序逐格走，
  **谁先出现就停在谁**：先遇到会合点 ⇒ 停在会合点（终点按定义不安全，必须允许冲进去）；
  先遇到不安全格 ⇒ 走原生逻辑；都不出现 ⇒ 不截断。这就是第 531 轮"修法 C"。

### D6 预留的执行粒度与两遍法（挂接独有）

- 原生：`TryReservePath()`（`yapf_rail.cpp:753`）按节点/段一次性订，`atomic` 语义。
- 挂接：单段分支走"两遍法" —— 第一遍只读摸路收集 `r3r_resv_path`（逐格 + trackdir），
  第二遍 `R3RReservePathSequence()`（`:418`）**逐格** `TryReserveRailTrackdir`：
  - 订到第一个失败格即停、保留已订格（KI-563 的"部分预留"口径）；
  - 一格都没订上 ⇒ `_r3r_couple_path_blocked = true`（`:1735`）⇒ 上层判"被挡"；
  - 还额外把机车脚下那一格先订一次（KI-692，第 525 轮），否则首段预留会少一格。
  - 另有"预留边界收到最后一格已订"的收紧（`:1739-1742`）。
- 答案本：挂接 `record_answer=false`（`:1780` / `:2049` 的 `!r3r_is_couple`）——
  答案本的键是 `v->dest_tile`（订单车站），挂接目的地是会合点，照抄会拿错路径。
  段缓存**照常启用**（第 531 轮取消了旧的 `DisableCache`）。

### D7 失败与重试语义（差异最大的一块）

| 情形 | 原生 | 挂接 |
|---|---|---|
| 空搜索 | 每 tick 重算（受 path_backoff 影响） | **8 tick 节流**（`R3RCoupleScanHold()`，`yapf_rail.cpp:2429`），并通过 `R3RCoupleSearchSkipped()`（`:2466`）告诉上层"这是跳过、不是没目标"，**不得撤预留/标 stuck** |
| 被第三方预留挡住 | 走普通失败处置 | `R3RCouplePathBlockedByThirdParty()` ⇒ **原地等**（玩家 2026-10-28 原话「它自己的路径被挡住了那就等待啊」），不降级 |
| 真失败 | `MarkTrainAsStuck`（KI-316） | 先**兜底一次普通寻路** `DoTrainPathfind()`（`train_cmd.cpp:16701`），至少开到最近安全位 |
| 兜底也失败 + 链为空 | — | `FreeTrainTrackReservation` + `MarkTrainAsStuck`（`train_cmd.cpp:16724` 段，KI-717 步 2「链断时必须停住」） |
| `res_dest == INVALID_TILE` | 原生不会把无效格送进安全位循环 | 第 539 轮 KI-757 补的守卫 `train_cmd.cpp:17156`（防 `pbs.cpp:2571` 崩溃，对所有订单生效） |

### D8 走行时的早退豁免（挂接订单专属）

`ChooseTrainTrack()` 里原生有三条"沿已有预留/沿链直接走"的捷径，挂接订单分别豁免：

1. **"下一格已有我的预留"早退**：停住的挂接车（`cur_speed == 0`）不吃
   （`r3r_couple_stuck_retry`，`train_cmd.cpp:16244`），转去
   `ExtendTrainReservation()` + `DoTrainCouplePathfind()` 重算。
2. **"订到一个安全位就收工"quick exit**：非车库型挂接不吃，必须一路铺到会合点
   （`r3r_couple_want_full_path`，`:16265`，KI-710）。
3. **预留归属判据**：`res_tracks` 里必须有一根轨的预留主人是本车，否则不吃捷径
   （`r3r_couple_foreign_res`，`:16299`；别人的一格预留曾让挂接车"零预留裸奔"）。
   —— 第 531 轮 KI-718 已把"岔道格上取最低位"这条**恢复成原生行为**（那是上游本来的写法）。

## 三、为什么会有这些差异（语义层）

1. **目的地的性质不同**：原生的目的地是地图上的一个位置；挂接的目的地是**另一列车**，
   它的位置/资格随对端状态变化 ⇒ 必须先把对端冻结成快照（D2），否则一个 tick 内
   不同节点会看到不同答案（KI-432 / KI-676 S2b 的"判据漂移"）。
2. **终点的安全性不同**：原生终点按定义是安全位；挂接终点按定义**不安全**（贴着车尾）
   ⇒ 必须让最后一段越过 `IsSafeWaitingPosition()`（D5），否则永远贴不上。
3. **失败的含义不同**：原生失败 = "路不通"；挂接失败有三种完全不同的含义
   （没目标 / 被挡 / 真没路），混为一谈就会撤掉已经铺好的预留（D7）。
4. **每 tick 重算的成本不同**：挂接的目标是动态的，每 tick 都要重判；原生在预留有效时
   几乎不寻路 ⇒ 挂接需要节流（D7）。

## 四、相同的部分（避免误判为差异）

- follower / TrackFollower / 90 度设置（`forbid_90_deg`）/ 段缓存 / PBS 信号与预留规则；
- 起点：`FollowTrainReservation()`（挂接不再自己从 `v->tile` 推起点，第 531 轮改的）；
- 邻居展开与代价函数（信号惩罚、曲线惩罚、倒车惩罚 `YapfTrainCheckReverse` 全部共用）；
- 回溯结构 `FindSafePositionOnSafePositionNodes()`（只有 D5 那一个钩子不同）；
- 失败后 `MarkTrainAsStuck` 的惩罚机制（stuck 重试、`path_backoff_interval`、反向）。

## 五、调试判读速查（日志）

| 现象 | 对应差异 | 关键日志 |
|---|---|---|
| `found=0` 但车不动、也谈不上被挡 | D2 快照失效 | `CPL-SCAN`/`CPL-PAIRLOCK` 缺失或不匹配 |
| `found=0` 且疑似有路 | D3 订单闸 | `snap_rej` 0..3（`CPL-SCAN rej=a/b/c/d`） |
| 停在会合点前一格 | D5/D6 | `CPL-RESV-END`（`resvEnd` 与 `front` 同格 = 一格没订） |
| 停在别的股道/平行线 | D2 排号判据 | `CPL-SNAP meet=...` 与 `PFX-GEO` 的 `stn=` |
| 每 8 tick 刷一次、预留被清 | D7 节流误判 | `CPL-SKIP ... retryIn=` + `RESV-GC why=free-path` |
| 零预留高速前进 | D7 兜底误判 | `CPL-RESV-END resvEnd == front`（KI-713 现场） |

## 六、未确认 / 待办

- U-541-1：D6 的"两遍法"只在单段分支（`r3r_single_seg`）生效；节点链分支仍是
  `TryReservePath(atomic=true)`。两条分支的边界条件是否在所有地形下都覆盖，本轮未逐场景核对。
- U-541-2：D7 的"兜底一次普通寻路"会给出到最近安全位的一段路，但**不保证朝会合点**；
  若现场出现"兜底把它开到反方向"，需要在兜底前加方向判据（目前只在被第三方挡住时跳过兜底）。
- U-541-3：快照的时间粒度是"每次 `SetDestination()`"，而 `SetDestination()` 每次寻路调用都会跑
  （不是每 tick 一次）⇒ 同 tick 多次寻路时快照会重算；是否需要在 tick 级别缓存，未验证。
