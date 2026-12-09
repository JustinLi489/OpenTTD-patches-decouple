# R3R 第 568 轮：普通寻路预留"越过安全位 + 清掉别人预留"取证备忘

日期：2026-12-09（v1.1.0 发布当日）
状态：**已定性为 R3R 回归（非原生）→ 第 569 轮已整删修复（见
`R3R_orphan_reap_removal_round569_memo.md`）。本文件保留第 568 轮的取证与根因链。**

## §0 玩家补充事实（2026-12-09，逐字要点）

> 版本号为 v1.1.0 发行版，现场不存在移动闭塞，但真实制动模型开启。我观察到的"普通寻路"的列车，
> 一例订单里存在"前往挂接"但绝对不在执行，另一例不存在"前往挂接"。两个例子执行的就是普通正常的寻路。
> 两个例子里面，其实有一例并不是预留被清除，而是一列车的预留尝试铺设进入已经被预留独占的路径。
> 但两个例子都是尝试进入别人独占的路径然后自己跟别人的预留都紊乱了。

由此**排除了两条嫌疑**、**锁定一条**：

- **排除 R-2 移动闭塞**：现场无移动闭塞 ⇒ `r3r_mb_capable`（`train_cmd.cpp:15530`）恒假，
  `train_cmd.cpp:15508-15985` 整块不参与。P-1 不能归因于它。
- **排除 R-3 挂接豁免**：两条豁免（`pbs.cpp:459-474` partner-air、`:466-474/533-535` self-air）
  的闸门都是 `Train::From(actor)->First()->current_order.IsType(OT_GOTO_COUPLE)`
  （`pbs.cpp:336` / `:2193`）。两例都不是在执行挂接订单（有订单的那例订单未被执行 ⇒
  `current_order` 不是 `OT_GOTO_COUPLE`）⇒ 豁免不可能命中。
- **锁定 R-1 孤儿位回收**（`pbs.cpp:638` + `yapf_rail.cpp:673-681`）。这是普通 YAPF 订路
  唯一会**主动清掉别人位**的入口，且与订单类型无关。证据与机理见 §8。

## §1 玩家报告（原文要点）

> openTTD R3R 补丁包有列车解挂和连挂功能。最近，我注意到列车普通寻路的铺设预留竟然也偏离了
> "安全位"准则，冲进了别人的预留里面，把别人的预留清了。这造成了不好的后果，影响了游玩体验。
> 这是否是 R3R 引入的回归？或是原生的问题？

拆成两条可独立判定的现象：

- **P-1 越界**：普通（非挂接）列车的预留终点/路径越过"安全等待位"（`IsSafeWaitingPosition`），
  伸到本不该停的位置（岔道/别人预留里）。
- **P-2 清位**：该列车铺路时把**另一列车**脚下的活预留（PBS 位）清掉了，对方预留随即消失。
- **P-3 纠缠（玩家第二次补充新增）**：不是"A 被清"，而是"B 的预留铺进 A 已独占的路径"，
  之后**双方**的预留都紊乱。⇒ 需要一个"写入已占位"或"清后重订"的原子动作，见 §8。

## §2 结论摘要（当前证据能确定的部分）

1. **"订路时清掉别人位再订进来"这一形态，原生不存在。** 上游 JGRPP（`upstream/master`）源码里：
   - `git grep -i orphan upstream/master -- src` 只命中 `ini_load.cpp` 的一条注释，**没有任何孤儿预留回收**；
   - 上游 `CYapfReserveTrack::ReserveSingleTrack()` 在订不上时只记 `res_fail_tile` 并返回 false，
     **不会清任何已有的位**；
   - 上游 `TryReserveTrack()`（`rail_map.h:255-265`）对已订/交叉的位一律返回 false，
     ⇒ 原生预留**不可能铺进另一列车已占的位**。
   （保留的余地：原生 `FreeTrainTrackReservation` 的释放是"沿预留往前走"，理论上在
   本车预订断掉、恰与邻车预订首尾相接时也可能顺带清到邻车位；但它不会产生"新预留占据
   别人位"的结果，与本次现象不符。R3R 反而在 `train_cmd.cpp:15126-15131` 加了归属检查。）
   ⇒ P-2/P-3 只能来自 R3R 自己新增的代码。
2. **P-1 已定因（第 568 轮末，玩家补充事实之后）**：现场无移动闭塞，故唯一解释是
   "别的位被清掉/被判成空气之后，本车的 `IsSafeWaitingPosition()`/`IsWaitingPositionFree()`
   看到一格空轨 ⇒ 正常地订了进去" —— 即 P-1 是 P-2/P-3 的**下游症状**，不是独立缺陷。
   原生"try any position"兜底（`train_cmd.cpp:17894`）仍在，但它只在整段都找不到安全位时触发，
   不解释"冲进别人预留"。

## §3 R3R 独有、能在普通寻路里清掉别人预留的路径（按嫌疑排序）

### R-1（首要嫌疑）`CYapfReserveTrack::ReserveSingleTrack()` 的孤儿位回收

- 锚点：`src/pathfinder/yapf/yapf_rail.cpp:663-697`，关键三行在 `:673-681`：

```text
bool r3r_track_reserved = TryReserveRailTrackdir(veh, tile, td);
if (!r3r_track_reserved) {
    if (R3RReapOrphanReservationBits(tile) > 0) {
        r3r_track_reserved = TryReserveRailTrackdir(veh, tile, td);
    }
}
```

- 这是**普通寻路（`TryReservePath`，`:2199` / `:2107`）和挂接寻路共用的同一入口**，
  没有 `OT_GOTO_COUPLE` 闸门 ⇒ 任何列车订不上时都会尝试"回收孤儿位"。
- 回收器：`src/pbs.cpp:638-689`（`R3RReapOrphanReservationBits`），四条判据：
  ①plain rail；②`GetTrainForReservation(tile,t)==nullptr`；③`TrainReservationPassesThroughTile()`
  对所有链头全 false；④该格没有车节压在这根轨上。再加"跨 tick 陈旧"（KI-692）。
- 一旦四条的**归属推断**错一位，就是把别人的活位当孤儿：先 `UnreserveRailTrack(tile,t)`，
  紧接着**同一个 YAPF 调用**重订成功 ⇒ 玩家看到"预留冲进别人预留里，别人的预留没了"，
  两步在同一 tick、同一函数内完成，与报告形态完全一致。
- 该回收器**已有一次误清活位的实绩**：KI-692 的注释（`pbs.cpp:668-675`）自陈
  `build\R3R_debug.log:3232-3242` 一次清掉机车刚铺的 9 格活位。
- **已发现的具体薄弱点**（待验证）：`r3r_orphan_seen` 的时间戳只在"被回收"时 `erase`
  （`:684`），当该位后来变成**有主**时不会删除记录（`:661` 直接 `continue`）。
  ⇒ 一个位只要曾被观测为孤儿一次，以后任何一次再被判孤儿都会**立即**满足 `>=2`
  （`:683`），KI-692 的"必须跨 tick 确认"保护对它形同失效。

### R-2（若现场确实有移动闭塞区间）移动闭塞 walk

- 锚点：`src/train_cmd.cpp:15508-15985`；闸门 `:15530-15531`：
  `TBM_REALISTIC && lookahead != nullptr && !dry_run && !OT_GOTO_COUPLE`。
- 进入区间靠 trace-restrict 动作 `TRPRF_MOVING_BLOCK`（`:15314-15337`），
  状态表 `_r3r_moving_block`（`:15248-15253`）。
- 它确实**不看安全位**：预算到了就订当前格并返回 `okay=true`（`:15873-15898`）；
  只在"被前车预留挡住"时退自己最后一格（`:15644-15657` `r3r_mb_gap_decide`）。
- 注意：它退的是 `r3r_mb_last_tile`（自己刚订的格），**没有清别人位的设计**。
  若现场能证明"别人预留消失"，仍应回到 R-1，而不是移动闭塞。

### R-3（只在挂接车上生效，普通车排除）`TryReserveRailTrack` 的两条豁免

- `src/pbs.cpp:459-474`（伙伴位当空气）、`:466-474`（自己的位当空气）、
  `:511-535`、`:549-565`（道口/站台/桥隧同规则）。
- 两条豁免的闸门都要求 `r3r_resv_actor` 的链头 `current_order.IsType(OT_GOTO_COUPLE)`
  （`pbs.cpp:336` / `:2193`）且有活配对锁 ⇒ **纯普通订单的列车不会命中**。
- 但若玩家描述的车其实带着"前往挂接"订单（行驶阶段也是普通寻路），则必须重新纳入嫌疑。

## §4 仍然逐字保留的原生部分（排除项）

- 安全位循环本体仍在：`train_cmd.cpp:17810`
  `while (!IsSafeWaitingPosition(consist, res_dest.tile, res_dest.trackdir, true, ...))`。
- 原生兜底"try any position"仍在：`train_cmd.cpp:17894`（`r3r_unsafe_tail` 只是观测标记）。
- 本车释放只清"看起来仍归本链"的位：`train_cmd.cpp:15126-15131`（KI-479 口径）。
- `FreeTrainTrackReservation` 的 `TracksOverlap(...) return;` 与上游同形
  （上游 `git show upstream/master:src/train_cmd.cpp`）。

## §5 判别方案（无需改码也能问出来的事实）

**先问现场四件事**（决定嫌疑排序）：

- C-1 版本号：v1.1.0 / v1.0.9delta / 更早？（v1.0.7 起才有 R-1；v1.1.0 才有移动闭塞）
- C-2 现场是否用了"移动闭塞区间开始"trace-restrict 动作？是否开着真实制动模型？
- C-3 那列"普通寻路"的车订单里有没有"前往挂接（GOTO_COUPLE）"？
- C-4 被清预留的那列车当时在做什么：停着/等挂/刚起步/在站台？

**确定性取证（需要新探针，当前源码已无任何 R3R 日志）**：

- 事实：2026-11-27 的 release 准备提交（`f264b614b0`）已把 R3R 调试探针**全部从源码删除**；
  现在 `grep R3RDbgWrite/R3R_PROBES` 在 `src` 下为 0 命中，只剩 `Debug(desync, 2, "MB-STATE ...")`
  （`train_cmd.cpp:15368`）。因此不能再用旧日志字面量复测，必须加只读探针重编。
- 建议最小探针（只读，不改判定）：
  1. `REAP-HIT tile=x,y track=t owner=<GetTrainForReservation> age=<tick差> seen=<有无旧记录>`，
     打在 `pbs.cpp:685` 的 `UnreserveRailTrack()` 之前；
  2. `REAP-SKIP tile= track= why=occupied|owner|reached`（可选，用来数"差点误清"）；
  3. 移动闭塞侧：`MB-SET/MB-UNSET tile= td= booked= budget=`，打在 `:15883`、`:15949`、
     `r3r_mb_gap_decide` 的 `UnreserveRailTrackdir()` 前后。

**复测判据**：

1. 若 `REAP-HIT` 出现在"被清方仍活着、且其链头可达该格"的现场 ⇒ R-1 成立（R3R 回归）。
2. 若被清方的位在 `REAP-SKIP why=owner|reached` 里被正确保护，且仍有预留消失 ⇒ 转 R-3/释放路径。
3. 若现场无移动闭塞区间（C-2 = 否），P-1 的"越过安全位"只剩原生 `try any position` 兜底，
   不属于回归。

## §6 未确认项

- U-1 `R3RReapOrphanReservationBits()` 的四条判据在哪些几何下会漏掉活主人
  （站台整格位截断、信号前后、桥隧、库门外 >1 格）—— 需构造或日志。
- U-2 `r3r_orphan_seen` 不随"位变有主"失效，是否已在现场造成"首次探测即回收"。
- U-3 `TrainReservationPassesThroughTile()`（`pbs.cpp:2560-2572`）的枚举边界是否会在
  站台/信号处提前停止，导致 ③ 误判。
- U-4 玩家看到的"偏离安全位"是否就是移动闭塞（C-2）。
- U-5 R-3 的挂接豁免是否被"挂接订单车的普通行驶段"触发（C-3）。

## §7 下一步

1. 等玩家回答 C-1~C-4（已同步进 KI-786）。
2. 按答案二选一：先查 R-1（加 §5 探针）或先查移动闭塞（MB-SET/UNSET）。
3. 修复方向（未拍板，勿先改码）：
   - R-1：把"回收"限制为"本 tick 起草的位绝不回收 + seen 记录在位变有主时清除"，
     或干脆只在 `r3r_resv_purge` 手工命令里回收（回到第 304 轮口径）；
   - R-2：移动闭塞只影响"预算终点"，不参与"是否越过安全位"的判定，或按玩家口径另定。

---

## §8 第 568 轮末：根因链（玩家补充事实之后）

### 8.1 R-1 是普通寻路唯一的"清别人位"入口

```663:697:src/pathfinder/yapf/yapf_rail.cpp
	bool ReserveSingleTrack(TileIndex tile, Trackdir td, const Train *reserver = nullptr)
	...
			bool r3r_track_reserved = TryReserveRailTrackdir(veh, tile, td);
			if (!r3r_track_reserved) {
				if (R3RReapOrphanReservationBits(tile) > 0) {
					r3r_track_reserved = TryReserveRailTrackdir(veh, tile, td);
				}
			}
			if (!r3r_track_reserved) { ... return false; }
```

- 调用者是 `TryReservePath()`（`:1081`）—— **原生与 R3R 的主寻路预留都在这里铺**，
  与订单类型、是否挂接完全无关（玩家两例正是这种普通寻路）。
- 回收器 `pbs.cpp:638-689` 的四条判据全部是**归属推断**，没有一条是"地图记录的主人"：
  ①`IsPlainRail`；②`GetTrainForReservation(tile,t)==nullptr`；③对**每个链头**
  `TrainReservationPassesThroughTile(tr,tile)` 全 false；④该轨无车节压着。
- 一旦推断错，动作是**同一个 tick 内** `UnreserveRailTrack()` → `TryReserveRailTrackdir()`
  成功 ⇒ 玩家看到的正是"预留冲进别人预留里 / 别人的预留同时没了"（P-2 与 P-3 两种表象
  取决于观察哪一侧）。

### 8.2 三条已知的推断漏洞（都在真实制动下被放大）

真实制动 ⇒ 预留是**长预留**，终点是列车前方很远的一个**未来安全位**，
终点格上永远没有车。原生只把"走到尽头有没有车"当作**显示/诊断**，R3R 却拿它当**清位的依据**。

- **H-1（可静态证明）链头过滤**：`TrainReservationPassesThroughTile()` 前的循环是
  `if (tr->First() != tr) continue;`（`pbs.cpp:2560-2572` 的调用点，见回收器 `:663-666`）。
  只有"链首"会被问一次。R3R 的耦合链/双机头链里，预留的持有者是链首**后面**的
  `IsFrontEngine()` 节（`FreeTrainTrackReservation` 的断言就是 `consist->IsFrontEngine()`，
  而不是 `consist->First() == consist`）⇒ 判据 ③ 对这一类活车**恒 false**，
  它的长预留对回收器完全不可见。
- **H-2（可静态证明）判据②的走法用查询格的轨型兼容表**：
  `R3RFollowReservationToOwner()`（`pbs.cpp:1887-1935`）用
  `GetRailTypeInfo(GetTileRailTypeByTrack(tile, track))->indirect_compatible_railtypes`
  走链。跨轨型（电气/非电气、不同速度等级）的长链可能在半途 `ft.Follow()` 失败 ⇒
  两端都答 "nullptr" ⇒ 判据②通过。真实制动下链更长，跨轨型概率更高。
- **H-3（可静态证明）`r3r_orphan_seen` 只会增不会失效**：
  `pbs.cpp:676-684` 只在**成功回收**时 `erase`；某位后来变成**有主**时走 `:661` 的
  `continue`，记录**留着**。于是"同一位必须连续 ≥2 tick 判无主"（KI-692）对该位永久失效：
  只要它曾在某个合法瞬时状态被判过一次无主（例如长预留刚起步、只铺了终点段的那一两 tick），
  之后任何一次推断失败都会**立即**被清。

### 8.3 为什么"双方都紊乱"（P-3）

清掉的是 A 的**中段**一格 ⇒ A 的预留链被切成两段：
A 的 `reservation_end_position`/前瞻下一 tick 重算时从断点向后收缩，
A 的 `ExtendTrainReservation()` 再从自己 origin 往前铺时，在断口处遇到 B 刚订下的位，
走 `choice-reserved` 退出（`train_cmd.cpp:15717`）⇒ 回滚 + `MarkTrainAsStuck`
（`:17860`/`:17895`）。B 这边则因为清掉了 A 的位，把 A 的走廊当成空轨继续铺。
下一 tick A 又清 B / B 又清 A ⇒ 玩家看到两边预留同时闪烁、都可能出现"预留伸进对方独占路径"
（P-1 的观感）与"自己的预留莫名其妙消失"。

### 8.4 与原生对照（回答"是不是回归"）

| 项目 | 原生 JGRPP | R3R v1.1.0 |
|---|---|---|
| 订路时遇到别人的位 | 立即失败、退回，绝不修改地图 | 先尝试"回收孤儿位"，**会清位并当场重订** |
| "孤儿位"概念 | 不存在（`git grep orphan upstream` 只命中 `ini_load.cpp`） | `R3RReapOrphanReservationBits`（第 525 轮 KI-690 引入） |
| 归属推断的用途 | 仅用于释放自己路径 / 显示 | 除上述外，还用于**决定能否清掉** |
| 谁会被清 | — | 判据 ③ 只看链首、判据②只看单格轨型 ⇒ 长预留（真实制动）最易中招 |

⇒ **结论：这是 R3R 引入的回归，不是原生问题。** 触发条件是"真实制动（长预留）+ 两列车路径
在中段相交"，与是否使用挂接功能无关；玩家两例（一例订单里有未执行的"前往挂接"、一例完全没有）
都落在"普通寻路"范围内，正好对应 `ReserveSingleTrack()` 这条无订单闸门的入口。

## §9 修法选项（待玩家拍板）

- **F1（推荐，最小风险）**：把孤儿回收**只留给挂接寻路**。
  在 `yapf_rail.cpp:673-681` 加闸门：只有"本次寻路的车是挂接寻路器
  （`R3RResvActorID` 的链头 `current_order.IsType(OT_GOTO_COUPLE)` 或 `dry_run`/
  `r3r_couple_want_full_path` 为真）"时才允许 `R3RReapOrphanReservationBits()`；
  普通行驶一律回到原生语义（订不上就失败，绝不清位）。
  真实孤儿位仍可手工 `r3r_resv_purge` 清理（第 238 轮命令仍在）。
  风险：普通列车遇到真孤儿位会像原生一样停住，需要玩家手工清——但这正是原生行为。
- **F2（保守加固，保功能）**：保留回收，但把三条判据补成"看不见活车就不清"：
  ①链头过滤改成 `R3RFollowReservationToNearbyTrain()` 双向问"沿链第一个车体"，
     任一端命中任何车（含非链首节）即放弃；
  ②判据②的走法改用 `v->GetIndirectCompatibleRailTypes()` 的全集（对所有链重算一次），
     任何链能走到该格即放弃；
  ③`r3r_orphan_seen` 在"该位被任何链覆盖/被任何车压着"时立即 erase。
  风险：仍有推断不准的几何，只是概率大幅降低；且回收器的语义仍是"猜"。
- **F3（最彻底）**：给普通轨预留加**真正的归属账本**（第 303 轮曾删过，因跨存档/校验和代价），
  回收只看账本。代价最大，不建议现在做。

建议：**先 F1 止血（行为回到原生，零风险），需要时再做 F2 的加固版作为可选项。**

## §10 复测判据（F1 落地后）

1. 两列车路径中段相交时，双方预留**都不会**被对方清除；后车停在安全位/信号前等待。
2. 不再出现"预留伸进对方独占路径"（P-1 消失）。
3. 挂接流程不回退：`CPL-*` 相关场景（含 KI-690 原本要解决的"无主位挡路"）仍能挂上。
4. 真实制动下长预留完整（终点仍在安全位，中途无洞）。

## §11 引入时间线（回答"什么时候引入的回归"）

- **2026-11-27 02:10 提交 `519dc83366`「R3R: rounds 523-525」**（第 525 轮，KI-690）新增
  `R3RReapOrphanReservationBits()`，并把调用点放在 `CYapfReserveTrack::ReserveSingleTrack()`
  ——**主寻路与挂接寻路共用的订路函数**。该提交的说明原文即
  "`pbs.cpp: new R3RReapOrphanReservationBits() -- an ownerless plain-rail bit is ...`"。
- 同日第 525 轮续（KI-692）加"跨 tick 确认"护栏，因为上线当天它就误清过一次活位
  （`pbs.cpp:668-675` 自陈：一次清掉机车刚铺的 9 格）。**危险当时已被看见，但只打了补丁，没有拆掉。**
- 在它之前，**第 304 轮（2026-10-22 前后）曾把周期性孤儿审计整个删除**，源码注释至今写着
  "引擎不再自己回收"（`train_cmd.cpp:15122-15125`、`pbs.cpp:627`）。
  ⇒ 这是"删过一次又为了挂接加回来，并且加进了共用入口"的典型回潮。
- **受影响版本**：v1.0.7（2026-11-27 夜间打包，已含当日 02:10 的提交）、v1.0.8（12-02）、
  v1.0.9delta（12-08）、v1.1.0（12-09）。**v1.0.6（2026-11-13）确定不含**。
- 为什么"现在才炸"：第 523–525 轮同时上线了**真实制动保持**，长预留成为常态；
  回收器"走到链尽头看有没有车"的判据在长预留上最容易落空（终点是未来安全位，天然无车）。


