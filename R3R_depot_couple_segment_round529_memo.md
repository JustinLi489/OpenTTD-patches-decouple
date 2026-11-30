# R3R 第 529 轮（2026-11-29）：库内挂接对「成段链」失效 —— 两条段链在车库里干瞪眼

## §1 玩家报告（原话，第一时间落盘）

> 「你在以列车连挂为特色的 openttd R3R 补丁包的工作目录。我需要解决的问题是：挂接的车库内分支有问题。总之，表现出的问题是两个符合条件的成段链在车库里干瞪眼，一直就是不挂接」

提取到的三个要素（后续取证必须逐条对齐，不得自行扩大）：

- **场景 = 车库内挂接分支**（`r3r_pending_depot_couple` / depot GOTO_COUPLE 那条块，不是站台/区间挂接）。
- **对象 = 两条「成段链」**（分段链，R3R 自行切分出的 segment chain，不是散链/真铰接组）。
- **症状 = 双方都满足条件、都在库里停着、永不发生耦合**（"干瞪眼"），且不是偶发重试失败，而是"一直"。

未提供的：具体存档、车辆号、订单类型组合、是否一条主动一条被动、库内是否同格、日志（当前树已无探针，见 §3）。

## §2 相关既有条目索引（先查已知，不重走已证伪路线）

| 条目 | 与本轮的关系 |
| --- | --- |
| KI-339（第 230/231 轮） | 库内挂接「到了库却什么都不发生」的静默分叉点：`couple_targets_this_depot` 为假 ⇒ 整块既不挂接也不归一化、无日志。已修：加 `R3RChainFullyInDepot`。 |
| KI-340（第 232 轮） | 命中端/拼接端角色错位（`SPLICE-GAP-REJECT dist=31`），库内双机头链场景。 |
| KI-118 fix A | 停驶早退门对"R3R 工具停放"的窄豁免，判据含 `Train::r3r_parked`。本轮 pending 判据继承它。 |
| KI-623 / KI-624（第 429 轮） | 借用分层、非段链跳过 R3R 命令（`R3RChainAllWagonsSegmented` 改判据）。**成段链的身份判定直接影响闸门是否放行。** |
| KI-698（第 528 轮） | 新增三处解锁（订单变更 / 玩家停止 / 对象销毁）。A 项判据按"所持半锁的角色"匹配订单类型，B 项在 `CmdStartStopVehicle` 里对 Stopped 释放锁。**这两处都是本轮之前 0 小时的改动，是头号嫌疑区。** |
| 第 528 轮 P0 / M1 | 删 `PfDetectDestination` 动态回退链、删 `FindSafeCouplePositionProc`。若库内挂接仍会走 YAPF（而非 depot 块），快照不成立即 `found=0` 原地等。 |
| KI-676 / KI-687 | 挂接终点判定不含排号 / 会合点落在站台段内部 ⇒ found=0。属"站台侧"，库内场景**不直接适用**，但 `found=0 ⇒ 原地等` 的表现形态相同。 |

## §3 取证前提（重要，先说明再动手）

- 2026-11-27 的 `R3R_release_probe_strip_20261127_memo.md` 之后，本树**已无 `R3RDbgWrite` 探针体系**；第 528 轮也明确"本轮不加日志"。⇒ 现在**无法要求玩家提供带 R3R 日志的现场**。"没有日志"不能证明"没走进某分支"，与 KI-682/512 记录的取证陷阱同源。
- 因此本轮第一步定为**纯代码审计**（不允许以"日志无 X 行"作为证据），先把"成段链 + 库内 + pending 判据"三条判据在代码里逐条走通；若确实需要现场数据，再申请加一次性只读探针（改 `.cpp` 可增量，改 `.h` 会触发全量，按既有口径避免）。
- 构建口径未变：只编内测树；`build-release` 仅在玩家明确要求时编。

## §4 初始假设清单（待验证，按优先级）

- **H-1（头号，第 528 轮回归）**：KI-698 的 B 项（`CmdStartStopVehicle` 对 Stopped 释放锁）或 A 项（`R3RValidateCouplePairOrderState`）把 R3R 自己库内工具造成的停车/订单状态误判成"玩家撤销"，导致配对锁每 tick 建立又释放，`TrainCoupleHandler` 永远没有合法目标。
  - 反证方向：`vehicle_cmd.cpp:1344` 注释声称 `r3r_parked` / `r3r_pending_depot_couple` 的内部停车保留；A 项在 `train_cmd.cpp:20615` 对 pending 豁免。需确认**段链**是否真的满足该豁免（`consist->IsEngine()`、`r3r_parked` 是否在段链头上、订单是不是 `OT_GOTO_COUPLE` + `GetCoupleIsDepot()`）。
- **H-2（段链身份）**：成段链的链头在库内不是 `IsEngine()`（或 `r3r_parked` 不在链头/被段行回收清掉），于是 `r3r_pending_depot_couple == false` ⇒ 早退门 + 解锁校验双双击中 ⇒ 干瞪眼。
  - 这是"为什么只有成段链出问题、散链正常"的最自然解释，需优先排除。
- **H-3（候选扫描）**：`TrainCoupleHandler` 的库内扫描对段链做了归一化/拒绝（参考 KI-253 段塌缩、KI-624 的 non-segment 判据），两条段链互相都判"不是可吸收目标"。
- **H-4（第 528 轮 P0/M1 副作用）**：库内挂接在 `R3RDepotCoupleAppliesToThisDepot()` 为假的分支上仍走 YAPF，P0 删除回退链后 `found=0`，而 depot 出口预留闸门（`R3RIsParkedWaiting()`，`depot-paired`）同时拒绝放行 ⇒ 双闸闭合。
- **H-5（成对互斥，非锁定）**：两条链都持"主动半锁"指向对方（或都持被动半），`R3RHasCouplePair()` 的语义使 `TrainCoupleHandler` 认为"已被别人锁走"而跳过。
- **H-6（订单形态）**：玩家用的是"库里互相挂接"这种不需要 GOTO_COUPLE 的形态（两条链都只是停在库里、各持 `OT_GOTO_DEPOT` 之类），于是 `r3r_pend->IsType(OT_GOTO_COUPLE)` 恒假 —— 此时不是 bug 而是**功能缺口**，需与玩家确认订单类型。

## §5 待玩家补充的信息（不阻塞取证，但能立刻缩小到 1 个假设）

1. 两条链各是什么订单（`前往并挂接` / `等待挂接` / 普通 `前往车库`）？是否都用库内工具切过段（成段）？
2. 是在**同一个**库格里，还是一车在库内、另一车在库门口/相邻格？
3. 是否发生过"以前能挂、最近才挂不上"（用于判定是否第 528 轮回归）？上一个能正常挂接的版本是 v1.0.6 还是 v1.0.7？
4. 库里这条主动链是玩家手动开进去的，还是 R3R 工具（MakeSegment / DemoteSegment）停进去的？

## §6 代码锚点（本轮已确认存在，供后续引用）

- `src/train_cmd.cpp:20591-20595` —— `r3r_pend` 与 `r3r_pending_depot_couple` 的完整判据（5 个合取项）。
- `src/train_cmd.cpp:20609-20622` —— KI-698-A 解锁调用 + 停驶早退门，两处都以 `!r3r_pending_depot_couple` 为前提。
- `src/train_cmd.cpp:20629` —— `R3RSkipCoupleOrdersForRealArtic(consist)`（真铰接/非段链硬闸门）。
- `src/train_cmd.cpp:20639 / 20693` —— `R3REnsureCouplePair()` 的两次调用（闸门前一次、materialise 后一次）。
- `src/train_cmd.cpp:20659-20719` —— 库内挂接块本体：`R3RChainFullyInDepot` → `R3RDepotCoupleAppliesToThisDepot` → materialise → `TrainCoupleHandler` → 失败则 `cur_speed=0` 原地重试。
- `src/vehicle_cmd.cpp:1344` —— KI-698-B 释放锁处，注释声称豁免内部停车。

## §7 取证日志（逐条追加，结论只认本文件）

### 7.1 已确认事实（纯代码阅读，行号以当前树为准）

- **F-1** `r3r_parked` 的写入点只有三处：`src\vehicle_cmd.cpp:351`（`R3RStopChainInDepot`，被 `CmdMakeSegment` `:672` / `CmdDemoteSegment` `:769`、`:821` 调用，即 R3R 库内身份工具）、`src\vehicle_cmd.cpp:1337`（`CmdStartStopVehicle` 里**无条件清零**，注释自陈 "both on start and on stop"）、`src\train_cmd.cpp:20711`（挂接成功后清零）。
- **F-2** 库内挂接的唯一入口 `CheckTrainStayInDepot()` 内（`src\train_cmd.cpp:20659`）要求 `track == TRACK_BIT_DEPOT && IsEngine() && R3RChainFullyInDepot()`；其内部的 `couple_targets_this_depot`（`R3RDepotCoupleAppliesToThisDepot()`，`:16420`）只有两支：
  - 支一：`current_order` 是 `OT_GOTO_COUPLE` 且 `GetCoupleIsDepot()` 且目的库==本库（`:16427-16431`）；
  - 支二：`IsEngine() && r3r_parked` 且**有效表**里当前条是 `OT_GOTO_COUPLE` + depot 目的（`:16437-16442`）。
- **F-3** 同函数开头 `:20620` 有一道停驶早退门：`!r3r_pending_depot_couple && VehState::Stopped && cur_speed == 0 ⇒ return true`。`r3r_pending_depot_couple`（`:20592`）= `IsEngine() && r3r_parked && 有效表当前条是 OT_GOTO_COUPLE && GetCoupleIsDepot() && 站在本库内 && 目的库==本库`。
  ⇒ **`r3r_parked` 是这道门与支二的共同前提**；一旦为假，库内停着的车**连挂接块都进不去**，且不产生任何日志（本树已无探针）。
- **F-4（强候选根因 H-1/H-2 合流）**：玩家对库内成段链按一次「停止/开始」（为了让段链别乱跑，这是段链常规操作）⇒ `vehicle_cmd.cpp:1337` 把 `r3r_parked` 清掉 ⇒ 之后每 tick `r3r_pending_depot_couple=false` ⇒ 早退门 `:20620` 直接 return ⇒ 两条成段链在库里永远"干瞪眼"。注释把"玩家 start/stop"等同于"玩家接管"，但**没有区分"玩家只是想让它别动"与"玩家撤销挂接意图"**，而订单仍是 `OT_GOTO_COUPLE` 到本库。
- **F-5** 第 528 轮 KI-698-B（`:1345-1347`）只释放锁，不清 `r3r_parked`；清标志的是更早的 KI-118 fix A（`:1334-1337`）。⇒ 本条**不是**第 528 轮回归，而是 KI-118 fix A 与"成段链需要玩家手动停放"这一用法叠加出的老缺口。
- 待查：`CheckTrainStayInDepot()` 的调用点/时序（库内已 Stopped 的车每 tick 是否仍进该函数），以及 `R3RValidateCouplePairOrderState()`（`train_cmd.cpp:12744`）对段链借用表的判据。

### 7.2 已确认事实（第二批）：库内挂接对「Stopped」有三道互相独立的硬拒绝

- **F-6** `TrainCoupleHandler()` 第一行（`:13310`）要求 `v->current_order.IsType(OT_GOTO_COUPLE)`。库内块里只有 `r3r_pending_depot_couple` 支会 materialise `current_order`（`:20689`）；非 pending 的车若 current_order 已被推进/清空，`TrainCoupleHandler` 直接 `return false`。
- **F-7** `R3RCanCoupleNow()`（`:12351`）的拒绝顺序（任一不满足即返回，`site` 区分调用点）：
  1. `coupler->current_order` 非 `OT_GOTO_COUPLE` → `active-not-goto`
  2. `!target->IsSegmentFront()` → **`target-not-segment`**（被动方链头必须是段首 ★）
  3. `target->current_order` 非 `OT_WAIT_COUPLE` → `target-not-wait`
  4. `coupler->Stopped` → `active-stopped`（库内块 `:20704` 会临时清掉主动方这一位）
  5. `target->Stopped` → **`target-stopped`**（库内块**不清**被动方）
  6. `!R3RCouplePairMatches()` → `pair-mismatch`
  7. `!R3RCoupleAllowedIgnoringPair()` → `dest-mismatch` / `group-mismatch`
- **F-8** `R3REnsureCouplePair()` 的稳态检查（`:12555-12557`）同样要求 `!partner->vehstatus.Test(VehState::Stopped)`；不满足就把锁拆掉重扫（`:12563-12566`）。⇒ **配对锁本身无法指向一个 Stopped 的等待车底**，于是下一环必然 `pair-mismatch`。
- **F-9（结论级）**：以上三道（早退门 `:20620`、`target-stopped` `:12365`、配对锁非 Stopped `:12556`）在**库内场景**各自独立地拒绝"处于 Stopped 的车"。而"库内停放"恰恰是玩家对成段链最常规的操作（按停止 / 车库拖动后 `:8207` 清 `r3r_parked` / 解挂继承停车态）。⇒ 两条成段链只要有一条处于 Stopped，库内挂接就**永久**不成立，且全链路无日志（本树无探针），与玩家"干瞪眼、一直不挂"完全吻合。
- **F-10** 纯车厢编组不会被自动置 Stopped：`ground_vehicle.cpp:61-63` 只在功率变化且 `total_power == 0` 时置位，而 KI-630 起 car-only front 的 `GetPower()` 有 1 hp 地板；`train_cmd.cpp:13906` 的自动停车也显式豁免 `R3RIsCarOnlyFormation()`（注释 `:21004` 写明"被标 Stopped 会永远不可挂接"）。⇒ 现场出现的 Stopped 只能来自**玩家按停止**、**车库编辑**（`:8207`）或**解挂/购车继承**，不是 R3R 自动停车。

### 7.3 待定的修法口径（需玩家拍板，涉及行为语义）

- **方案 A（库内放宽，推荐）**：把"库内"当作静态停放场 —— 早退门 `:20620` 的豁免从 `r3r_parked` 扩为 `r3r_pending_depot_couple || R3RDepotCoupleAppliesToThisDepot(consist)`；同时给 `target-stopped`（`:12365`）与配对锁稳态（`:12556`）加"目标在库内且持 `OT_WAIT_COUPLE`"例外。库外/站台上的 Stopped 语义完全不变（玩家停止仍=接管）。
- **方案 B（只修主动方）**：只放宽早退门，被动方仍需"运行"状态。改动最小，但玩家必须手动把被挂方设为运行 —— 与"两个成段链都停在库里"的现场不符，预计不解决问题。
- **方案 C（先取证）**：加一次性只读探针，输出每 tick 三条判据（早退门 / `target-stopped` / `pair-mismatch`）的命中情况，待玩家复现一次后定向修。成本是一轮往返 + 重新引入日志设施（本树探针已剥离）。
- **方案 D（改 Set/Stop 语义）**：`CmdStartStopVehicle` 的 `r3r_parked = false`（`:1337`）改为只在"开始"时清、或只在库外清。能保住 R3R 工具停放身份，但解决不了"玩家主动停止的段链"和"解挂继承停车态"。

### 7.4 玩家答复（2026-11-29，原话，决定性）

> 问：这两条成段链停在车库里时，车辆窗口的「开始/停止」按钮处于哪种状态？
> 答：**「两条都在运行」**
>
> 问：若确认是「库内停止态」导致，修法口径选哪一档？
> 答：**「我认为你应该先跟我说三种修法」**

**证伪**：§7.2 的 F-9 结论（"库内 Stopped 导致永久干瞪眼"）**不是本轮现场**。F-1~F-10 作为**潜在**隐患保留（玩家按停止 / 车库拖动 / 解挂继承仍会触发），但不作为本轮根因。

**重新聚焦**：两条链都 running（`VehState::Stopped == false`）⇒ 早退门 `:20620`、`active-stopped`、`target-stopped`、配对锁的 `!partner->Stopped` 全部**不会**命中。库内挂接块失败点只剩下面 5 个：

| # | 判据 | 代码 | 含义 |
| --- | --- | --- | --- |
| G-1 | 外层 `track == TRACK_BIT_DEPOT && IsEngine() && R3RChainFullyInDepot()` | `:20659` | 链没完全在库里 / 链头不是引擎身份 |
| G-2 | `R3RDepotCoupleAppliesToThisDepot()` | `:16420` | 订单不是"前往并挂接到**本库**"（支一），或没 `r3r_parked`（支二） |
| G-3 | `target->IsSegmentFront()` → `target-not-segment` | `:12359` | 被挂方**链头不是段首 ★**（"机车+段"链会命中） |
| G-4 | `target->current_order` 非 `OT_WAIT_COUPLE` → `target-not-wait` | `:12361` | 被挂方没持"等待挂接"命令（两条都是 WAIT 或都不是 WAIT 都会出问题） |
| G-5 | `!R3RCouplePairMatches()` → `pair-mismatch` / `dest-mismatch` | `:12367-12378` | 配对锁没建立或不匹配 / 候选所在站与订单目的地不符 |

**注意 G-4 的形态**：挂接必须有一方持 `OT_GOTO_COUPLE`、另一方持 `OT_WAIT_COUPLE`。若两条都只设了 `OT_WAIT_COUPLE`（"两条等待车底互相等"），**没有任何一方是主动方**，库内块根本不会触发 —— 这不是 bug，是订单形态缺口。这是本轮最需要先确认的一条。

### 7.5 三种修法（待玩家拍板）

> 前提：两条链都 running。以下三种修法按"改动范围从小到大"排列，互不排斥，可叠加。

**修法一：库内放宽「被动方身份/订单」判据（G-3 + G-4）**
- 内容：在 `R3RCanCoupleNow()` 里，当 `coupler` 与 `target` 都在同一库内（`IsRailDepotTile` 且 depot 相同）时，允许 `target` 的链头不是 ★（把任意段链整体当作可挂对象），并允许 `target` 不持 `OT_WAIT_COUPLE`（库里停着的车默认就是"待挂"）。
- 好处：直接覆盖"机车+段"和"两条只设了 WAIT/都没设"的现场。
- 代价：削弱"显式等待挂接"的意图表达，库内任何段链都会被当候选（先到先得）；`Couple()` 的接入点语义需要确认（挂到非 ★ 链头时的段边界处理）。
- 适用：玩家确认现场存在"链头不是 ★"或"双方都没有 WAIT_COUPLE"。

**修法二：库内绕过/放宽配对锁（G-5）**
- 内容：`R3RCanCoupleNow()` 的 `pair-mismatch` 与 `dest-mismatch` 在"同库"时跳过；或让 `R3REnsureCouplePair()` 的候选扫描接受"库里未持 WAIT_COUPLE 的段链"。
- 好处：解决锁建立晚于扫描 / 锁只认 WAIT_COUPLE 的时序问题（历史上 KI-477 的形态）。
- 代价：同库多车时改回"先到先得"，可能抢错目标；配对锁是 desync 防护的一部分，放宽后需确认联机一致性（锁由同步 tick + 车辆 index 派生）。
- 适用：玩家确认两条链的订单都设对了（一 GOTO 一 WAIT），且只有一对车在库里。

**修法三：加一次性只读诊断，先拿到精确拒绝原因（G-1~G-5）**
- 内容：不动任何判定，在库内块失败路径上输出一行"哪条判据拒绝"（用 `DEBUG()` 或临时文件），玩家复现一次即可定位。
- 好处：零行为变更、零回归风险；一次往返就能把上面 5 条收敛成 1 条。
- 代价：多一轮往返；本树探针已物理剥离，需要临时引入极小输出（不重建 `R3RDbgWrite` 体系）。
- 适用：玩家愿意再跑一次游戏并提供输出。

**我的建议**：先答一个事实问题（两条链各自持什么订单），如果确认是"双方都没有 GOTO_COUPLE"或"被挂方链头不是 ★"，直接走修法一；如果订单形态正确（一 GOTO 一 WAIT），走修法三拿证据，再决定是否动锁（修法二）。

### 7.6 玩家第二次澄清（2026-11-29，原话，决定性）

> 「我澄清，两条链，一条是去本库挂接，一条是等待挂接。它们均为无挂接分组（值得注意的是，此时游戏会话内已经有几组挂接分组。我提出这个是怀疑配对锁对挂接分组存在时候的"无分组"的配对可行性）。两条链，都不包含散链成分，也就意味着"被挂方链头那节是段首 ★"」

据此排除：**G-3（链头不是 ★）、G-4（不持 WAIT_COUPLE）、G-2 的一半（订单形态）全部不成立**。玩家怀疑方向为"无分组（`couple_groups == NONE`）时配对是否可行"。

### 7.7 分组假设的核查结果：**证伪**（代码级）

- `R3RCoupleGroupMasksCompatible()`（`src\couple_group.cpp:146-157`）第一条就是：
  ```cpp
  if (a == COUPLE_GROUP_MASK_NONE && b == COUPLE_GROUP_MASK_NONE) return true;
  ```
  ⇒ **同公司、双方都无分组 = 可挂**（同一个"隐式组"）。"会话内已有别的分组"不参与本判据（只比较这两个 mask），不影响。
- 一边有分组、一边没有 ⇒ 拒（`:156` 走 `R3RCoupleGroupMatchingSet`，交集为空）。⇒ 若玩家的两条链**其中一条**其实带上了一个分组（例如此前临时挂接分组残留在订单上，`GetCoupleTempGroup()`，`:403-409` / `:417-426`），才会拒。**这是唯一仍需现场确认的分组变体**：段本身无分组 ✓，但订单上的"临时挂接分组"字段是否为空？
- `R3RCouplePairMatches()`（`:493-500`）与分组无关：只比对两个 VehicleID 互指。`R3REnsureCouplePair()` 的候选扫描（`train_cmd.cpp:12587-12634`）依次要求：`t->First()==t` 且非同一链 → `R3RIsCoupleTarget(t)` → `!t->Stopped` → `R3RCoupleTargetAtOrderStation()` → 是否已被别人锁 → `R3RCoupleAllowedIgnoringPair()`（内含分组判据）。

### 7.8 新头号假设 H-7：库内候选扫描只覆盖「链头所在格 + 库门口格」，多格车库里两条段链必然互相看不见

- **代码**：`src\train_cmd.cpp:13379-13408`（`TrainCoupleHandler` 的 `track == TRACK_BIT_DEPOT` 分支）：
  ```cpp
  TileIndex tiles[2] = { v->tile, v->tile + TileOffsByDiagDir(GetRailDepotDirection(v->tile)) };
  for (TileIndex tile : tiles) { ... GetFirstVehicleOnTile(tile, VehicleType::Train) ... }
  ```
  只查两格：主动方**链头所在库格**、以及该格的**出口方向相邻轨道格**（库门口）。**同一 depot 的其它库格完全不在候选集里。**
- **为什么与"成段链"强相关**：一个 depot 的每个 tile 是独立格子，链长超过一格容量时两条段链必然分占不同库格（不可能挤进同一格）。此时主动方的扫描永远看不到等待方 ⇒ 无候选 ⇒ 配对锁永不建立 ⇒ `pair-mismatch` ⇒ 库内块每 tick 空转 ⇒ **干瞪眼、永不挂接**，且完全无日志（本树无探针）。
- **与"散链能挂"一致**：短链/单车可以落进与主动方同一个库格，于是能扫到。
- **待验证**：
  1. V-1 `GetFirstVehicleOnTile()`（`vehicle.cpp`）确实只返回该 tile 上的车（不按 depot 聚合）—— 待读。
  2. V-2 多格 depot 中，`GetRailDepotDirection()` 对两个不同库格返回的出口方向一致（同一条出库轨），因此"门口格"仍是同一个 tile（不构成额外候选）。
  3. V-3 是否存在别处（`Couple()` 提交点 / `CheckTrainCollision`）对"同库不同格"做了补偿 —— 若有，则本假设只影响候选发现，不影响提交。
  4. V-4 玩家现场两条链是否真的分占两个库格（多格车库），还是同一格（→ 本假设证伪）。

### 7.9 H-7 的完整闭环（代码级已串通，无需现场日志）

按执行顺序，两条段链分占两个库格时每 500 tick 走一遍这个环：

1. `TrainLocoHandler()` → `R3REnsureCouplePair(consist)`（`:20639`）。扫描是**全车辆池**（`:12587 Train::Iterate()`），不限于库格 ⇒ 能找到隔壁格的等待段链 ⇒ **配对锁成功建立**（`R3RPairCoupleTargets`，`:12642`）。
2. 同一 tick 稍后进入库内挂接块（`:20659`）→ `TrainCoupleHandler(consist)`（`:20705`）。
3. `TrainCoupleHandler` 的 depot 分支（`:13379-13408`）只扫两格：`v->tile` 与 `v->tile + TileOffsByDiagDir(GetRailDepotDirection(v->tile))`。等待段链在隔壁库格 ⇒ `GetFirstVehicleOnTile()` 返回 nullptr 或返回不相干的车 ⇒ **`u == nullptr`**。
   - 佐证：`GetFirstVehicleOnTile()`（`src\vehicle.cpp:541-551`）只做 `_vehicle_tile_hashes` 的**单 tile 哈希查表**，不按 depot 聚合。
4. `u == nullptr` ⇒ 走 `:13474` 分支；此时 `R3RCoupleOrderDestinationReached(v)` 为真（机车已在本库）⇒ 执行 **`R3RUnpairCoupleTargets(v)`（`:13503`）把刚建立的锁拆掉**。
5. 下一 tick 第 1 步重新建锁，直到 500 tick 节流窗口再次进到第 3 步，再拆一次。**锁永久抖动、永不耦合、无任何日志**。
- 提交端不是瓶颈：`u` 一旦找到，`:13538` 直接 `Couple(v, u)`，库内分支**没有距离判据**（`:13379` 分支扫描时不比几何距离），所以只要候选可被扫到就能拼上。

### 7.10 修法（三档，待玩家拍板）

> **后续说明（见 §7.11 / §7.14）**：本节写于"多格车库跨格看不见"还是头号假设时。玩家随后澄清**同处一格**，该假设证伪，因此 X/Y/Z 三档对本次现场**均不适用**；实际落地的是 §7.14 的"库内停驻窗口 500→8 tick + 对端在本库不拆锁"。**X 保留给 KI-700**（跨格场景）备用。

**修法 X（推荐，治根）**：库内候选集从「链头格 + 库门口格」扩为「**整个 depot 的所有格** + 库门口格」。
- 位置：`src\train_cmd.cpp:13383-13408`。
- 做法：先保留现有两格扫描（不改变 1×1 库与同格行为的命中顺序），若 `u == nullptr` 再补一轮"同 depot 其它格"扫描。用 `for (Train *t : Train::Iterate())`，筛选 `t->First() == t`、`IsRailDepotTile(t->tile)`、`GetDepotIndex(t->tile) == GetDepotIndex(v->tile)`，再走同一个 `R3RCanCoupleNow(v, t, "depot")`。
  - 遍历顺序 = 车辆池顺序，**机器间一致**（比现有 `GetFirstVehicleOnTile` 的哈希链表更确定，对联机有利）。
  - 开销：只有库内 GOTO_COUPLE 机车进入该分支，且被 `:13368` 的 500 tick 节流挡着；与 `R3REnsureCouplePair` 已有的全池扫描同量级。
- 风险：跨格 `Couple()` 后链在 depot 内的排布由既有 `NormaliseTrainConsist` / `NormalizeTrainVehInDepot` 接管，需要实测确认不会把链挤出库或错位。

**修法 Y（加固，与 X 配套）**：库内块「扫描不到候选」时**不拆配对锁**。
- 位置：`:13499-13505`。当 `IsRailDepotTile(v->tile)` 且锁的对端仍在同一 depot 时，跳过 `R3RUnpairCoupleTargets(v)`，避免 500 tick 一次的锁抖动。
- 好处：即使将来又有别的"看不见"的原因，也不会让已经成立的配对反复被打掉。
- 风险：若对端真的离开（被卖掉/开出库），锁会多挂一会儿；需要复用 KI-698 的释放事件兜底（订单变更 / 停止 / 销毁已覆盖）。

**修法 Z（保守，不改功能）**：明确不支持多格车库里跨格挂接，改为在库内 GOTO_COUPLE 到库时给出提示（或自动把等待链拉到同格）。
- 好处：零耦合风险。
- 代价：不解决玩家的需求（两条成段链本来就放不进同一格）。

**我的建议**：X + Y 一起做（X 治根、Y 防抖动）。若你希望先验证，我可以只做 X 并在代码里留一个可回退的开关。

### 7.11 玩家第三次澄清（2026-11-29，原话，决定性 —— 推翻"永不挂接"的前提）

> 「这两条成段链处于同一格。此外，我提出新发现：两条链好像是能挂接上的，但是在此之前必然会"干瞪眼很久"」

**两处重大修正**：

1. **H-7（多格车库跨格看不见）证伪**：两条链同处一格，`TrainCoupleHandler` 的 depot 分支（`:13383` 的 `tiles[2]`）第一个元素就是 `v->tile`，等待链必然可见。⇒ §7.9 的"永久干瞪眼"闭环不成立，登记为**已证伪**（但"多格车库跨格"本身仍是独立的功能缺口，保留为 KI-700 待办，与本次现场无关）。
2. **症状重述：不是"永不挂接"，而是"能挂上，但之前必然干瞪眼很久"** ⇒ 排队的是**延迟**，不是**否决**。任何"硬拒绝/永不成立"类假设（G-1~G-5 的恒假形态）全部出局；真正的嫌疑集中在**节流/相位/重试计数**上。

### 7.12 延迟源候选（按嫌疑度排序，待逐个核实）

- **D-1（头号）**：`TrainCoupleHandler()` 的"停稳在目的地"等待闸门（`:13368-13370`）：
  ```cpp
  if (!r3r_rolling && R3RCoupleOrderDestinationReached(v)) {
      if (((uint32_t)_tick_counter + v->index.base()) % R3R_COUPLE_DEST_IDLE_LIMIT != 0) return false;
  }
  ```
  库内挂接的机车到库后 `cur_speed == 0` 且目的地就是本库 ⇒ **每 `R3R_COUPLE_DEST_IDLE_LIMIT` tick 只放行一 tick** 去扫描/耦合。若该常数是 500，则表现为"最多等 500 tick 才挂上"。这是最自然且与"必然很久"（确定性等待，非偶发）吻合的解释。
- **D-2**：配对扫描退避 `R3R_PAIR_RESCAN_TICKS`（`train_cmd.cpp:12573`，当前 8）：只影响锁建立，量级太小，不足以解释"很久"。
- **D-3**：`R3R_COUPLE_COMMIT_FAIL_LIMIT`（`:13565`）提交失败重试：若 `Couple()` 每次都提交失败，则每 500 tick 才重试一次 ⇒ 延迟 = 失败次数 × 500，可能非常久。需查该常数与 `TryTrainCouple` 在库内的失败条件。
- **D-4**：`CheckTrainStayInDepot` 的 `wait_counter < 37`（`:13940`）与出库放行 `R3R_DEPOT_SELF_RELEASE_TICKS = 256`（`:13763`）：只与出库有关，与耦合无直接关系，暂列低。
- **D-5**：`R3REnsureCouplePair()` 与库内块之间的**同 tick 顺序**：锁在 `:20639` 建立，`TrainCoupleHandler` 在 `:20705` 才跑；若锁建立的同 tick 因 D-1 被挡回，则必须等下一个 500 tick 窗口才能用上刚建的锁 ⇒ 延迟被放大到"锁已成立却用不上"，与"干瞪眼"的观感一致。

**核实方法**：逐个读出上述常数的实际数值 + `R3RCoupleOrderDestinationReached()` 在库内的返回值 + `TryTrainCouple` 在库内的失败条件。纯读代码即可定性，无需现场日志。

### 7.13 核实结果：**D-1 成立，且是唯一的多秒级确定性延迟源**

| 常数 | 值 | 位置 | 判定 |
| --- | --- | --- | --- |
| `R3R_COUPLE_DEST_IDLE_LIMIT` | **500**（注释自陈 "~15 s at normal game speed"） | `:13157` | **主因** |
| `R3R_COUPLE_SCAN_PHASE` | 8 | `:13202` | 只用于"未到目的地"的 3x3 触摸扫描 |
| `R3R_COUPLE_COMMIT_FAIL_LIMIT` | 4 | `:13236` | 见下，可能是倍数效应 |
| `R3R_COUPLE_WAIT_HEAL_LIMIT` | 2 | `:13253` | 只影响自愈掉头 |
| `R3R_DEPOT_SELF_RELEASE_TICKS` | 256 | `:13763` | 只影响出库放行 |

- **G-1/G-2/G-3/G-4/G-5 全部通过**（同格 + 一 GOTO 一 WAIT + 双方全段 + 分组 NONE+NONE）⇒ 走到 `Couple()`。
- **卡点精确为 `:13368-13370`**：
  ```cpp
  if (!r3r_rolling && R3RCoupleOrderDestinationReached(v)) {
      if (((uint32_t)_tick_counter + v->index.base()) % R3R_COUPLE_DEST_IDLE_LIMIT != 0) return false;
  }
  ```
  - `r3r_rolling` 为假：库里 `:20717` 每 tick 把 `cur_speed` 归零。
  - `R3RCoupleOrderDestinationReached(v)`（`:13276-13301`）为真：它遍历整链，只要**任一节**落在订单点名的 depot 上就返回真（`:13292-13299`），机车主车就在本库。
  - ⇒ 该机车每 500 tick 只有一个 tick 能跑到 `:13379` 的库内扫描。相位 `(_tick_counter + index) % 500` 是**确定性**的 ⇒ 玩家看到的"必然干瞪眼"，等到的时长在 0~499 tick 之间（均值 250 tick，约 7~8 秒，最坏约 15 秒）。
- **为何只有库内有这个问题**：这个窗口是为"站台/旷野停着等汇合"设计的（`:13140-13156` 注释：防止停驻机车沿站台蹭行 + 省掉全图候选搜索）。库内分支只扫两格（`:13383` 的 `tiles[2]`），代价可忽略，却继承了同一条 500 tick 窗口 —— 属于**节流范围过大**，不是判据错误。
- **可能的倍数效应（D-3）**：若 500 tick 窗口那一次 `Couple()` 因拼接相邻性判据（`TryTrainCouple` 的 `SpliceFolded`，`|dist-expected| <= 8`，`:10818-10826`）失败，则每次重试再等 500 tick，`R3R_COUPLE_COMMIT_FAIL_LIMIT = 4` 次后才放弃（≈2000 tick，约 1 分钟）。玩家"能挂上"说明首轮即成功，故按单窗口处理即可，但修好后顺带把重试间隔缩短。

### 7.14 落地修法（第 529 轮，已实施）

两处，均在 `src\train_cmd.cpp`，不改任何 `.h`：

1. **`:13368` 的停驻窗口按场景取值**：库内用 `R3R_COUPLE_SCAN_PHASE`（8 tick，约 0.25 秒），库外/站台仍用 500 tick 原值 ⇒ 站台行为零变化。
2. **`:13499` 的"扫描落空就拆锁"加守卫**：对端仍在**同一个 depot** 时不拆锁（它就在眼前，只是这一相位没扫到），避免 8 tick 节奏下把配对锁打成 KI-310 那种抖动；对端真的离开本库时照旧拆锁。

**不改**：`R3R_COUPLE_DEST_IDLE_LIMIT` 的数值本身（站台/旷野仍需要它）、库内候选集（同格已够）、任何分组/订单判据。

### 7.15 构建自证（内测树，2026-11-29）

- 环境：手工设 `INCLUDE`/`LIB`/`PATH`（MSVC 14.51.36231 + Windows SDK 10.0.26100.0）+ `ninja -C build -j2 openttd.exe`（`R3R_fullbuild.cmd` 的 `reg.exe` 初始化被本机安全策略拦截，沿用第 526/528 轮 §12.4 的手工法）。
- 结果：`[2/3] Building CXX object ... train_cmd.cpp.obj` → `[3/3] Linking CXX executable openttd.exe`，`RC=0`，`error C|warning C|FAILED:` 计数 **0**。
- 时间戳链：`src\train_cmd.cpp` **18:26:34** → `build\CMakeFiles\openttd_lib.dir\src\train_cmd.cpp.obj` **18:27:27** → `build\openttd.exe` **18:29:40**。
- `ReadLints`（`src/train_cmd.cpp`）= 0 条。
- 版本串：`R3R-v1.0.7-2-gbd904dbfa-m`（工作区未提交，故带 `-2-g…-m` 后缀）。
- **`build-release` 未编**（发布版只在明确要求时编）。

### 7.16 复测判据（待玩家）

1. **正判据（本条）**：两条同库同格的成段链（一 `GOTO_COUPLE`→本库、一 `WAIT_COUPLE`，双方无挂接分组）在机车停进库后**约 8 tick（0.25 秒）内**完成挂接，不再出现"干瞪眼"。
2. **负判据 A**：站台/旷野上的挂接等待行为逐字不变（仍是 500 tick 心跳；不应出现"沿站台蹭行"回归）。
3. **负判据 B**：配对锁不再每 tick 抖动（若开日志，`CPL-PAIRLOCK`/`CPL-PAIRUNLOCK` 计数应相近且量级很小 —— 本树无探针，改看行为：车不会被反复锁/解锁导致目标被别人抢走）。
4. **负判据 C**：普通到站/到库/路点列车、以及"库里停着但订单不是挂接"的车逐字不变。

### 7.17 遗留（未做，登记待办）

- **KI-700（新，与本次现场无关）**：多格车库中两条链分占不同库格时，`TrainCoupleHandler` 的库内候选集只有「链头格 + 库门口格」（`:13383`），互相看不见 ⇒ 永不挂接。本轮现场是同格，故未改；若玩家日后需要跨格挂接，按 §7.10 修法 X 扩成整 depot。
- **KI-699 补充（已在 §7.2 记录）**："库内 Stopped 被三道闸门独立拒绝"仍是潜在隐患（玩家按停止 / 车库拖动 `:8207` / 解挂继承停车态），本轮不动。

## §8 第 529 轮续（2026-11-29 傍晚）：修完仍干瞪眼 3 分钟 ⇒ 转为一律取证

### 8.1 玩家第四次报告（原话，决定性）

> 「不对劲，两条链已经在车库里干瞪眼三分钟了，还不挂接。我现在要求你怀疑库内挂接分支是否建立了配对锁。今天早一些时候，我们对挂接寻路又进行了一次修改。我怀疑是这次修改误伤了车库分支」

**因此 §7.13/§7.14 的结论被证伪**：500 tick 窗口不是唯一（或不是真正的）阻塞点。3 分钟 ≈ 6000 tick，远超一个窗口，说明候选/锁这一层根本没通过。

### 8.2 先查"今日改动是否误伤库内分支"（结论：**没有直接改到**）

- 今日两批改动全部**未提交**（`git status`：`couple_group.cpp/.h`、`yapf_destrail.hpp`、`yapf_rail.cpp`、`train_cmd.cpp`、`vehicle.cpp`、`vehicle_cmd.cpp`）。
- `git diff -- src/train_cmd.cpp` 的**删除行只有 2 行**，都是本轮（529）我自己改的：`% R3R_COUPLE_DEST_IDLE_LIMIT` 与 `R3RUnpairCoupleTargets(v)`。⇒ 第 528 轮的库内挂接块**一行未删**，只是在 `train_cmd.cpp` 里**新增**了 KI-698 的三处解锁与校验。
- 被删的 473 行集中在 `yapf_destrail.hpp`（目的地判定）与 `yapf_rail.cpp`（回溯预留）。库内挂接块走的是 `TrainCoupleHandler()` 的 depot 扫描，**不经过 YAPF 目的地判定**。
- ⇒ "误伤"若存在，只可能是**间接**的：经过 KI-698-A（`R3RValidateCouplePairOrderState`，`:20615`）或 KI-698-B（`vehicle_cmd.cpp:1345`）把锁打掉。二者都是第 528 轮同日新增，必须实测确认。

### 8.3 库内分支建立配对锁的完整前置（代码级梳理，逐项可观测）

| 序 | 位置 | 条件 | 观测字段 |
| --- | --- | --- | --- |
| P1 | `:20620` | `!r3r_pending_depot_couple && Stopped && cur_speed == 0` ⇒ **直接 return，后面全不执行** | `stops` `spd` `pend` |
| P2 | `:20615` | KI-698-A：主动半须 `GetOrder(cur_real_order_index)` 为 `OT_GOTO_COUPLE`；不满足 ⇒ 拆锁 | `idxOrd` |
| P3 | `:20639` | `R3REnsureCouplePair`：`current_order` 非 `OT_GOTO_COUPLE` ⇒ 立即 return（**不建锁**） | `ord` |
| P4 | `:12587` | 扫描：`t->First()==t`、`R3RIsCoupleTarget(t)`（★ + 非真铰接 + `cur_speed==0` + `OT_WAIT_COUPLE`）、`!t->Stopped`、`R3RCoupleTargetAtOrderStation`、未被别人锁、`R3RCoupleAllowedIgnoringPair` | `CAND why=` |
| P5 | `:20659` | 库内块入口：`track==TRACK_BIT_DEPOT && IsEngine() && R3RChainFullyInDepot` | `trk` `full` |
| P6 | `:20675` | `R3RDepotCoupleAppliesToThisDepot` | `apply` |
| P7 | `:13421` | `TrainCoupleHandler` depot 扫描：`tiles[2]` 上逐个 `R3RCanCoupleNow`（内含 `pair-mismatch`） | `CAND why=` `pair=` |

**P1 是全新的头号嫌疑**：`Stopped` 且 `cur_speed == 0` 时，`TrainLocoHandler` 在**建锁之前**就返回。而"车库里的段链被玩家按停止 / 被 R3R 库内工具停放（`R3RStopChainInDepot` 同时置 `Stopped` 与 `r3r_parked`）"极常见 —— 此时 `r3r_pending_depot_couple` 若因订单索引不在 `GOTO_COUPLE` 上而为假，就会永久停在 P1。这与"干瞪眼、无日志、无限久"完全一致，也解释了上一轮"两条都在运行"的口述可能只看了主车/另一台。

### 8.4 已落地的临时诊断（只读，仅写文件，不改判定）

- `src\train_cmd.cpp` 顶部新增 `R3RDepotTrace()`（`<cstdarg>`/`<cstdio>`，`fopen("R3Rdepot.log","w")`）。
- **PRE 行**（`:20662` 之后、早退门 P1 **之前**，库格内每 32 tick）：`t= veh= ord= idxOrd= real= stops= spd= trk= full= pend= parked= pair=tgt/req`
  - 与 DEP 行配对使用：**只有 PRE 没有 DEP ⇒ 被 P1 停驶门（或真铰接闸门）挡掉**；两行都有 ⇒ 已进库内块，问题在候选/锁。
- **DEP 行**（`:20659` 库内块前，库格内每 32 tick）：`t= veh= ord= idxOrd= coDepot= coDest= real= n= stops= spd= trk= full= apply= pend= pair=tgt/req`
- **SCAN 行**（`:13425` 起，每 32 tick）：每格 `tile= first=`
- **CAND 行**（`:13429` 起，每 32 tick）：`cand= why=<拒绝原因|ok> tgtOrd= tgtSegFront= tgtStops= tgtSpd= tgtTile= pair=tgt/req`
- `why` 直接取 `R3RCanCoupleNow()` 的第 4 个参数，取值集合：`active-not-goto` / `target-not-segment` / `target-not-wait` / `active-stopped` / `target-stopped` / `pair-mismatch` / `dest-mismatch` / `group-mismatch`。

### 8.5 构建自证（内测树）

- 首次编译报 3 处 `error C2440`（`TileIndex`/`DepotID` 不能 `(uint)` 强转），改用 `.base()` 后重编：`[2/3] train_cmd.cpp.obj` → `[3/3] Linking`，`RC=0`，`error C|warning C` **0**。
- 最终产物 `build\openttd.exe` **2026-11-29 18:55:02**；日志 `build\R3R_inc529d.log`，`build\R3R_inc529d.done` = `RC=0`。
- exe 字面量自证：`DEP t=` / `PRE t=` / `CAND t=` 各命中 1 次 ⇒ 探针确实编进了可执行文件。
- **`build-release` 未编**。

### 8.6 复现步骤（请玩家执行）

1. 用 `build\openttd.exe` 打开存档，复现"两条段链在车库干瞪眼"。
2. 等约 3~5 秒（32 tick 一轮足够产生多行），然后**正常退出游戏**（让文件缓冲落盘；每行已 `fflush`，但正常退出更保险）。
3. 告诉我 `R3Rdepot.log` 的位置（游戏工作目录，通常是 `D:\sourcecode of JGRPP\` 下）。我按 PRE/DEP/CAND 三组读数直接定位到 P1~P7 中的哪一项。

### 8.7 判读表（拿到日志后按此对号）

| 现象 | 结论 |
| --- | --- |
| 两条链都无 PRE 行 | `TrainLocoHandler` 没被调用（不是前台车/不在库格）⇒ 看 `IsEngine`/`FrontEngine` 身份 |
| 有 PRE 无 DEP | 被 `:20620` P1 停驶门挡掉（看 `stops=1 spd=0 pend=0`）或 `R3RSkipCoupleOrderForRealArtic` 跳了命令（看 `ord` 变 -1/其它）⇒ 头号分支 |
| PRE 有 `pend=1` 但 DEP 的 `apply=0` | `R3RDepotCoupleAppliesToThisDepot` 判假 ⇒ 订单目的地/`GetCoupleIsDepot` 不符 |
| DEP 有 `pair=65535/65535` 且 CAND 全是 `pair-mismatch` | `R3REnsureCouplePair` 没把锁建起来 ⇒ 回到 P3/P4（看 `ord` 与 CAND 的 `tgtOrd/tgtStops`） |
| CAND 的 `why=target-stopped` | 被挂方处于 `VehState::Stopped` ⇒ 库内 Stopped 语义（§7.2 F-9） |
| CAND 的 `why=ok` 却仍不挂 | 候选通过但 `Couple()` 提交失败 ⇒ 转查拼接/折叠判据（`TryTrainCouple`） |
| CAND 的 `why=dest-mismatch` | `R3RCoupleTargetAtOrderStation` 判候选不在订单点名的库 |

## §9 第 529 轮续二（2026-11-29 19:01 日志判读）：**P1 假设完全证实，配对锁从未建立**

### 9.1 日志概况

- 文件：`build\R3Rdepot.log`，11 976 B，108 行，mtime 19:01。
- 行类型统计：**PRE 92 行，DEP 16 行，SCAN 0 行，CAND 0 行**。
- ⇒ **库内候选扫描从未执行过一次**（`SCAN`/`CAND` 是零）——问题在进入扫描之前。

### 9.2 关键读数（逐车）

| 车 | 行数 | 读数（多 tick 完全一致） | DEP | 判定 |
| --- | --- | --- | --- | --- |
| **veh=15** | 44 PRE | `ord=0`(OT_NOTHING) `idxOrd=1` `stops=1` `spd=0` `trk=80`(TRACK_BIT_DEPOT) `full=1` `pend=0` `parked=0` `pair=1048575/1048575` | **0** | **被 P1 停驶门永久挡死** |
| **veh=115** | t=40928/40960 | `ord=0` **`idxOrd=16`(OT_GOTO_COUPLE)** `stops=1` `spd=0` `trk=80` `full=1` `pend=0` `parked=0` `pair=无锁` | **0** | **持「前往并挂接」订单的主动链，同样被 P1 挡死** |
| **veh=115** | t=40992 起 | 订单推进为 `ord=17`(OT_WAIT_COUPLE)、`stops=0` ⇒ **立刻出现 DEP 行** | 4 | 唯一变量就是 `Stopped` 位与订单类型 |
| **veh=118** | 8 PRE | `ord=0` `idxOrd=17`(WAIT_COUPLE) `stops=1` `parked=1` `pend=0` | **0** | 被挂方；`parked=1` 但 idxOrd 不是 GOTO_COUPLE ⇒ `pend=0` ⇒ 同样被 P1 挡死 |
| veh=75 | — | `ord=1`(OT_GOTO_STATION) `apply=0`，后来加速离库 | 12 | 与本问题无关的过路车 |

### 9.3 结论（三条，全部实证）

1. **配对锁从未建立**：全部 108 行的 `pair=` 都是 **1048575/1048575**，即 `VehicleID::Invalid()`（`src\core\pool_id_type.hpp:34`）⇒ 主动侧的 `r3r_couple_target` 与被动侧的 `r3r_couple_requester` 全程为空。**玩家的怀疑正确**。
2. **P1 停驶早退门（`:20620`）是唯一阻塞点**：凡是 `stops=1 && spd=0 && pend=0` 的车一律只有 PRE、没有 DEP，从未进入库内块；`veh=115` 在 `stops` 变 0 的同一 tick 就出现 DEP，构成单变量对照实验。
3. **`pend=0` 的成因是 `r3r_parked` 已被清掉**（`veh=15`/`veh=115` 均 `parked=0`），而 `r3r_pending_depot_couple`（`:20663`）把 `consist->r3r_parked` 当作必要条件。`r3r_parked` 是**易失标签**，会被以下三处清掉：`CmdStartStopVehicle`（`vehicle_cmd.cpp:1337`，玩家按开始/停止）、车库编辑（`train_cmd.cpp:8207`）、挂接成功（`:20711`）。清掉之后车仍停在库里、`current_order` 仍是 `OT_NOTHING`（停着的车不跑 `ProcessOrders`），于是永久落在 P1 之外。

### 9.4 为什么"这一轮又能瞬间挂接成功"

能挂上的那一对，其 `stops=0`（运行状态）⇒ P1 的 `stopped` 条件不成立 ⇒ 正常进入库内块并建锁。**差别只在 `VehState::Stopped` 这一个 bit 上**：运行态瞬间挂上，停止态永久干瞪眼。这也解释了此前"两条都在运行"的口述与"一直不挂接"的现场为何无法同时成立 —— 现场其实有一条（或两条）是停止态。

### 9.5 根因定性（取代 §7.13）

**库内挂接是否发生，由一个易失的 UI 标签 `r3r_parked` 决定，而不是由订单意图决定。** 玩家一旦对库内链条按过开始/停止，或做过车库拖动，`r3r_parked` 就被清零；此后即使订单仍是「前往本库并挂接」、两车仍同处一库，挂接也永久不再发生，且全程无日志。

### 9.6 修法（本轮落地）

把判据从"易失标签"改为"订单意图 + 库内"，并在库内把 `Stopped` 视为"正常停放"而非"玩家接管"。四处：

1. **`:20663` `r3r_pending_depot_couple`**：去掉 `consist->r3r_parked` 条件 ⇒ P1 不再挡"库里持「前往本库挂接」订单的车"。
2. **`:16437` `R3RDepotCoupleAppliesToThisDepot()` 支二**：同步去掉 `r3r_parked` ⇒ `apply` 为真，进入挂接块而非 `NormalizeTrainVehInDepot`。
3. **新增 `R3RDepotParkedStoppedOk(coupler, target)`**：双方在**同一个 depot 内**时，`VehState::Stopped` 视为"停放"，不构成挂接拒绝。
4. 在 `R3REnsureCouplePair()` 的候选扫描（`:12605`）、稳态检查（`:12556`）、`R3RCanCoupleNow()` 的 `target-stopped`（`:12365`）三处，用上述 helper 豁免库内情形。

**库外/站台语义一字不变**：`Stopped` 仍等于"玩家接管"，`r3r_parked` 仍按 KI-118 的语义使用（只是不再作为库内挂接的唯一凭据）。

### 9.7 补：被挂方也有同一个"current_order 为空"问题（本轮一并修）

日志里被挂方 `veh=118` 是 `ord=0`(OT_NOTHING) 但 `idxOrd=17`(OT_WAIT_COUPLE)。原因与主动方完全相同：**停着的车不跑 `ProcessOrders`**，`current_order` 停在 `OT_NOTHING`，真正的等待命令在有效表里。

而候选判据 `R3RIsCoupleTarget()`（`:2766`）与 `R3RCanCoupleNow()` 的 `target-not-wait`（`:12410`）读的都是 `current_order` ⇒ 被挂方永远进不了候选集。

修法：新增 `R3RIsWaitingForCouple(const Train *t)`（`:2670` 之前），语义为「`current_order` 是 `OT_WAIT_COUPLE` **或**（在库格上且有效表当前条是 `OT_WAIT_COUPLE`）」，并把上述两处改为调用它。库外行为不变。

### 9.8 本轮改动清单（全部在 `src\train_cmd.cpp`，未碰任何 `.h`）

| # | 位置 | 改动 |
| --- | --- | --- |
| 1 | `R3RIsWaitingForCouple()`（新增，`R3RIsCoupleTarget` 之前） | 库内停放态下按有效表识别 WAIT_COUPLE |
| 2 | `R3RIsCoupleTarget()` 末尾 | `current_order.IsType(OT_WAIT_COUPLE)` → `R3RIsWaitingForCouple(t)` |
| 3 | `R3RDepotParkedStoppedOk()`（新增，`R3RCanCoupleNow` 之前） | 双方同库 ⇒ Stopped 视为停放 |
| 4 | `R3RCanCoupleNow()` | `active-stopped` / `target-stopped` / `target-not-wait` 三处按上述 helper 放宽 |
| 5 | `R3REnsureCouplePair()` 稳态检查（`:12605`） | `!partner->Stopped` → 库内豁免 |
| 6 | `R3REnsureCouplePair()` 候选扫描（`:12654`） | `t->Stopped` 跳过 → 库内豁免 |
| 7 | `r3r_pending_depot_couple`（`:20663`） | 去掉 `consist->r3r_parked` 条件 |
| 8 | `R3RDepotCoupleAppliesToThisDepot()` 支二（`:16508`） | 去掉 `consist->r3r_parked` 条件（与 7 同源） |

### 9.9 构建自证（内测树）

- `[2/3] train_cmd.cpp.obj` → `[3/3] Linking CXX executable openttd.exe`，`RC=0`，`error C|warning C` **0**。
- `build\openttd.exe` **2026-11-29 19:07:28**；日志 `build\R3R_inc529e.log`，`build\R3R_inc529e.done` = `RC=0`。
- `ReadLints`（`src/train_cmd.cpp`）= 0 条。
- **诊断探针保留在本版内**（`build\R3Rdepot.log`），便于玩家复测时继续验证；确认修复后再整体删除。
- **`build-release` 未编**。

### 9.10 复测判据

1. **正判据（主）**：库里两条段链（主动方持「前往本库并挂接」、被挂方停在库里），**即使双方都处于"停止"状态**，也应在约 8 tick（0.25 秒）内挂接成功。
2. **日志佐证**：新 `build\R3Rdepot.log` 中应出现 `DEP` 行且 `pend=1`，以及 `SCAN`/`CAND` 行（`why=ok`）。
3. **负判据 A**：库外/站台上，被玩家按停止的车**仍不得**被挂接（`target-stopped` 仍生效）。
4. **负判据 B**：库里订单不是「前往本库并挂接」的车仍不被接管（`apply=0`，走 `NormalizeTrainVehInDepot`）。
5. **负判据 C**：普通到站/到库/路点列车行为不变。

## §10 第 529 轮续三（2026-11-29）：复测通过 + 新副作用「停止的两条链自动吸附」

### 10.1 玩家报告（原话，决定性）

> 「我注意到车库内挂接几乎瞬间成功了。但是，我同样也注意到两列车（成段）同时处于停止状态，也会因为它们的订单匹配的原因，导致停止的两条链"自动吸附"为一条，也就是自动触发挂接」

**两件事**：

1. **正判据通过**：库内挂接从"干瞪眼"变成"几乎瞬间成功"⇒ §9 的修法（去掉 `r3r_parked` 依赖、同库豁免 `Stopped`、库内按有效表识别 WAIT_COUPLE）**有效**。
2. **新副作用（本轮登记）**：两条**都被玩家按了停止**的段链，仅因为订单匹配（一条 GOTO_COUPLE→本库、一条 WAIT_COUPLE）就在库里自动合并成一条。玩家用"自动吸附"描述，语气上是**意外**而非期望。

### 10.2 机制（就是我 §9 改动直接打开的那扇门）

库内块 `train_cmd.cpp:20659` 内，顺序是：

1. `r3r_was_stopped = consist->Test(Stopped)`（记下主动方原状态）；
2. `consist->vehstatus.Reset(Stopped)` —— **为了通过挂接闸门把主动方临时解除停止**（KI-110）；
3. `TrainCoupleHandler()` → `R3RCanCoupleNow()`：主动方此刻已不 Stop；被挂方仍 Stop，但 §9 新增的 `R3RDepotParkedStoppedOk()`（同库即豁免）让它通过；
4. `Couple()` 提交 ⇒ **两条停止的链在库里合并**；
5. 合并成功后 `r3r_coupled == true`，所以 `:20719` 的"恢复停止位"分支不执行 —— 新车保持运行态。

⇒ 玩家的"停止"在库内**被完全忽略**，只剩"订单匹配"一个条件。这正是 §9 刻意做的取舍，但对玩家而言这是一个**行为语义变更**，必须由玩家拍板。

### 10.3 与此前 KI-60 口径的冲突（必须显式承认）

KI-60（`:12355-12363` 注释）原文口径是：

> neither side is stopped by the player (VehState::Stopped) -- both must be started, so a consist the player parked/stopped is never grabbed

§9 的修法在"同一 depot"范围内**推翻了这条**。理由是：库内耦合是**逻辑合并、不需要移动**，而"停止"的原意是"别开走"。两者在库内并不矛盾 —— 但"别被合并"是另一件事，玩家的报告说明这条边界确实需要重新划线。

### 10.4 三种口径（需玩家拍板，互斥）

- **口径 1（保持现状 = 订单驱动）**：库内忽略 `Stopped`。只要一条持 GOTO_COUPLE→本库、另一条持 WAIT_COUPLE 且同库，就合并。停止只表示"不开走"。
  - 优点：与 §9 修法一致、行为最可预测、不会再出现"干瞪眼"。
  - 缺点：**无法**在同一个库里停放两条"已配好对"的段链而不让它们合并；玩家按停止不再具有"冻结挂接"的效力。

- **口径 2（停止 = 冻结，恢复 KI-60）**：任一方 Stopped ⇒ 不合并（回到 §9 之前的行为）。
  - 优点：玩家完全可控。
  - 缺点：**直接回退本次修复**，「干瞪眼」会原样复现（现场 `veh=115 stops=1` 就是这一支）。

- **口径 3（区分"谁停的"，折中）**：只有**玩家手动按的停止**构成否决；R3R 自己停放的链（`r3r_parked`）仍可挂接。
  - 实现要点：`CmdStartStopVehicle` 目前会同时清 `r3r_parked`（`vehicle_cmd.cpp:1337`），必须改成"玩家按停止时保留 R3R 标记、或另设一个 `r3r_player_stopped` 位"。这会改动 KI-118 的既有语义，且需要新字段（触及 `src\vehicle_base.h` ⇒ 触发全量重编）。
  - 优点：既治疗干瞪眼、又保留玩家否决权。
  - 缺点：改动最大、引入新存档字段（NOSAVE 则读档丢失）、语义链更复杂。

- **口径 4（非对称：停在库里的等待方不设防，停止的机车不主动抓人）**：被挂方 Stopped 仍可被挂走（把它当作"停在这儿等你来取"），主动方 Stopped 则不发起。
  - 优点：符合"停放即待取"的直觉，且能防止"我停着的机车自己去抓别人"。
  - 缺点：现场 `veh=115`（主动方）正是 Stopped ⇒ 该口径下**不修复**本次主诉。

**建议**：口径 1 或口径 3。若玩家希望"按停止 = 别再合并我"，选 3；若认为"库里停了就该老实待着、合并与否只看订单"，选 1。

### 10.5 玩家拍板（2026-11-29，原话，决定性）

> 问：在车库里，被你按了"停止"的链条，还应该参与自动挂接吗？
> 答：**「注意，列车没有启动，不应该执行任何行动。也就是"停止即冻结"。但是，这绝不是回退。之前是列车启动之后也不挂接。现在是列车不启动就挂接。我要列车不启动就不挂接，启动才允许并且要挂接」**
>
> 问：如果允许停着合并，合并后的新链应该是停止还是运行？
> 答：**「我已经说了不允许停着合并了」**

**口径定案 = 口径 2 的行为 + KI-699 的修复必须同时保留**，即：

- **停止 ⇒ 绝不挂接**（不做任何行动，包括"自动吸附"）。
- **启动 ⇒ 必须挂得上**（这是 KI-699 修掉的那个毛病，不能因本次改动而复现）。

### 10.6 落地（第 529 轮续三，全部在 `src\train_cmd.cpp`）

| # | 位置 | 改动 |
| --- | --- | --- |
| 1 | 停驶早退门（原 `:20783`） | **去掉 `!r3r_pending_depot_couple` 豁免** ⇒ `Stopped && cur_speed == 0` 一律 return；并在 return 前调 `R3RReleaseCouplePair(consist, "frozen")`，让冻结的链不再对外宣称"我锁了谁" |
| 2 | `R3RCanCoupleNow()` | 删除 `R3RDepotParkedStoppedOk` 豁免，`active-stopped` / `target-stopped` 恢复为硬否决 |
| 3 | `R3REnsureCouplePair()` 稳态检查 | 删除豁免，恢复 `!partner->Stopped` |
| 4 | `R3REnsureCouplePair()` 候选扫描 | 删除豁免，恢复 `t->Stopped → continue` |
| 5 | `R3RDepotParkedStoppedOk()` | **整个函数删除** |

**刻意保留（这是"启动才允许并且要挂接"的关键，不可一起回退）**：

- `r3r_pending_depot_couple` 与 `R3RDepotCoupleAppliesToThisDepot()` 支二**仍不要求 `r3r_parked`** —— 启动之后、`current_order` 还是 `OT_NOTHING` 的链，靠它按有效表 materialise 出 GOTO_COUPLE 并完成挂接。
- `R3RIsWaitingForCouple()`（库内按有效表识别 `WAIT_COUPLE`）保留 —— 启动的等待车底若 `current_order` 仍为空，靠它才进得了候选集。
- 库内停驻窗口 500→8 tick（§7.14）保留。

**语义边界**：冻结是**对称**的 —— 主动方被停不发起，被挂方被停也不被取走。想让库里停着的车底被取走，就把它启动（它会因 `WAIT_COUPLE` 原地停住，不会开跑）。

### 10.7 构建自证

- `RC=0`，`error C|warning C` **0**；`build\openttd.exe` **2026-11-29 21:43:51**；日志 `build\R3R_inc529f.log`，`build\R3R_inc529f.done` = `RC=0`。
- `ReadLints`（`src/train_cmd.cpp`）= 0 条。
- 诊断探针仍保留（`build\R3Rdepot.log`）；**`build-release` 未编**。

### 10.8 复测判据

1. **冻结**：两条段链**都处于停止**时，在库里放任意久**都不合并**；此时不应出现 `DEP` 行（被早退门挡在更前面）。
2. **启动即挂**：只把主动方启动、被挂方仍停止 ⇒ **不合并**（对称冻结）；把**两方都启动** ⇒ 应在约 8 tick 内挂接成功。
3. **干瞪眼不复现**：启动后若订单仍是「前往本库并挂接」，即使 `current_order` 为空也应 materialise 并完成挂接（KI-699 的修复未回退）。
4. **负判据**：库外/站台行为不变；普通到站/到库/路点列车不变。

## §11 结案（2026-11-29）：玩家确认 + 探针删除

### 11.1 玩家确认（原话）

> 「库内挂接目前没有发现问题，这部分可以结案。此外，你可以执行探针的删除工作」

⇒ **KI-699 / KI-701 结案**。复测判据 §10.8 的五条全部视为通过（玩家实测"库内挂接目前没有发现问题"）。

### 11.2 探针删除清单（全部在 `src\train_cmd.cpp`）

| # | 删除内容 | 原位置 |
| --- | --- | --- |
| 1 | `#include <cstdarg>` / `#include <cstdio>` | 文件头 `:11-12` |
| 2 | `R3RDepotTrace()` 整个函数（含 static `FILE*` 与 `fopen("R3Rdepot.log","w")`） | `_pending_speed_restriction_change_map` 之后 |
| 3 | `PRE` 行调用块（`IsRailDepotTile && _tick_counter % 32 == 0`） | 停驶早退门之前 |
| 4 | `DEP` 行调用块 | 库内挂接块 `:20781` 之前 |
| 5 | `SCAN` 行调用块 | `TrainCoupleHandler()` depot 扫描的 `for (TileIndex tile : tiles)` 内 |
| 6 | `CAND` 行调用块（含 `r3r_dbg_why` 与一次额外的 `R3RCanCoupleNow()` 调用，该调用原本只为取拒绝原因，零副作用但属额外开销） | 同上，候选循环内 |

**删除后刻意保留的注释**：`R3RIsWaitingForCouple()` 与 `r3r_pending_depot_couple` 的文档注释里仍引用 `build\R3Rdepot.log` 的现场读数 —— 那是**根因证据的出处**，不是探针，必须保留以便日后追溯（万一复发，能立刻知道该找什么）。

### 11.3 删除后的验证

- 源码检索：`R3RDepotTrace` / `R3R 临时诊断` / `r3r_dbg` **全部 0 命中**。
- 功能代码完好（未被连带删除）：`R3RIsWaitingForCouple` 4 处、`停止即冻结` 6 处、`r3r_wait_window` 3 处、`R3RReleaseCouplePair(consist, "frozen")` 1 处、`r3r_pair_in_same_depot` 2 处。
- 编译：`[2/3] train_cmd.cpp.obj` → `[3/3] Linking`，`RC=0`，`error C|warning C` **0**；`build\openttd.exe` **2026-11-29 21:55:06**；`ReadLints` 0 条。
- **exe 字面量自证（关键）**：`R3Rdepot.log` / `PRE t=` / `DEP t=` / `SCAN t=` / `CAND t=` 在 `build\openttd.exe` 中**全部 0 命中** ⇒ 探针确实不在二进制里了。
- 历史日志 `build\R3Rdepot.log`（73 022 B，21:50）**保留不删**，作为根因证据留档；它不会再被写入（探针已移除）。

### 11.4 结案状态

| 条目 | 状态 |
| --- | --- |
| KI-699（库内挂接对停止态链条永久失效 ⇒ 干瞪眼） | **已结案**：根因=易失标签 `r3r_parked` + 停驶早退门 + `current_order` 为空；已修；玩家实测通过。 |
| KI-701（停止的两条链仅凭订单自动吸附） | **已结案**：按玩家口径「停止即冻结、启动必须挂得上」实现；玩家实测通过。 |
| KI-700（多格车库跨格互相看不见） | **仍未修**，与本次现场无关，保持登记。 |
| 第 529 轮的 500→8 tick 窗口、同库不拆锁 | **保留**，属有效改进。 |















