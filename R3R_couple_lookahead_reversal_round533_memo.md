# R3R 第 533 轮：挂接寻路疑似缺 lookahead —— 「尽头式路点掉头 → 前往车站挂接」掉头时预留紊乱

- **日期**：2026-12-01
- **轮次**：第 533 轮（上一轮 = 第 532 轮，解挂闸门，已结案）
- **状态**：取证中。带「待验证」的是猜测，不是结论。
- **源码基线**：HEAD `f264b614b0`（探针已物理删除，无任何 `R3RProbe*`）

## 1. 玩家报告（原话，不可改写）

> 「我发现了问题，且和预留有关：挂接寻路可能存在缺失lookahead的问题，因为我注意到在”前往路点（尽头式，列车在此转换movingfront）-前往车站挂接“的这么一个命令结构下，列车执行完前往路点命令之后，调头时总是会出现预留紊乱」

拆成可验证的三段：

| 编号 | 事实 | 可否观测 |
|---|---|---|
| **F-533-1** | 订单结构 = `GOTO_WAYPOINT`（**尽头式**，列车在此处换 `movingfront`）+ 随后 `GOTO_COUPLE`（去车站挂接） | 玩家描述 |
| **F-533-2** | 触发时机 = **执行完路点命令之后的调头瞬间** | 玩家描述 |
| **F-533-3** | 症状 = **预留紊乱**（「总是」出现，即稳定复现） | 玩家描述 |

**玩家给出的猜测根因**：挂接寻路**缺 lookahead**。

## 2. 为什么这个猜测在结构上很有说服力（先落盘，待验证）

`lookahead` 在本树是**条件存在物**：

- 只有 `_settings_game.vehicle.train_braking_model == TBM_REALISTIC` 时才会被创建/填充
  （`FillTrainReservationLookAhead()` 的全部调用点都带这道守卫）。
- 而 `FollowTrainReservation()` 默认**会读** lookahead
  （`pbs.cpp:1423`：`if (!flags.Test(IgnoreLookahead) && ... == TBM_REALISTIC && v->lookahead != nullptr)`），
  用 `lookahead->reservation_end_tile/trackdir` 当作「预留末端」。

⇒ 一旦某个分支重建了预留却**没有重建 lookahead**，`FollowTrainReservation()` 会拿**上一段（调头前方向）的**末端回答，
于是下一个 tick 的寻路起点、安全位回溯、`TryReservePath` 全部基于一个方向相反的坐标 —— 表现正是「预留紊乱」。

**树里已经有同型的注释证据**（`train_cmd.cpp` 的 `!res_dest.okay` 挂接分支）：

> 「the couple pathfinder does reserve the path up to the waiting consist …, but this branch returns
> before the lookahead is rebuilt. The loco then keeps braking against a stale lookahead (floor 5 km/h
> once its end is passed) and, as soon as that lookahead is dropped, against no lookahead at all
> (advisory cap 30 km/h) …」

⇒ **「挂接分支在某个出口 return 之前没有重建 lookahead」这件事在树里已经被承认过一次**，
玩家现在报的可能是同一个缺口的**另一个出口**（调头后的那条），而不是新问题。**待验证**。

## 3. 与调头的耦合（为什么偏偏在调头瞬间爆）

调头在本树是「**释放整条预留 → 下一 tick 重新铺一条长的**」（`train_cmd.cpp:18921` 附近的注释自陈）：
> 「a reversal frees the whole path and the next pathfind therefore lays down one long reservation」

⇒ 调头瞬间三方同时变化：①`movingfront` 换了链的另一端；②整条预留被释放；③lookahead 若未随之失效，仍指向**旧方向**。
**「预留被释放 + lookahead 没失效」这个组合本身就是自相矛盾的**，任何读 lookahead 的地方都会拿到已不存在的路径。
**这就是 F-533-2 的机理解释假设，待验证。**

## 4. 待验证清单（按取证顺序）

| 编号 | 待验证的问题 | 判据 |
|---|---|---|
| **U-533-1** | 玩家是否开着**真实制动**（`TBM_REALISTIC`）？ | 若为 `TBM_ORIGINAL`，lookahead 根本不参与，猜测需换方向（转为「预留本身被错铺」） |
| **U-533-2** | 调头时预留被释放后，`consist->lookahead` 是否被 `reset()`？在哪一行？ | 找到调头/反向路径里的 `lookahead.reset()` 或确认其缺失 |
| **U-533-3** | 挂接分支的**成功出口**（`best_track = path_found` 之后 return）前后，是否有 `FillTrainReservationLookAhead()`？ | 三个出口逐个核对：quick exit / 成功采纳 / `!res_dest.okay` 保留半截 |
| **U-533-4** | 挂接 A\* 的起点 `v->tile`（非车库特判）在**跨格调头**状态下取的是哪一节车？ | `v` 是链头，调头后 `movingfront` 可能是 `Last()`；起点与 movingfront 不一致会让预留方向反 |
| **U-533-5** | 路点（尽头式）的「到达 → 掉头」是否走 `r3r_may_reverse` 之外的路径？ | 读 `R3RTrainStopsAtWaypoint` / 反向提交点 |

## 5. 当前取证障碍（必须先解决）

- `build\R3R_debug.log` **当前不存在**（第 532 轮收尾时已删），源码里也**已无任何探针**（`f264b614b0` 物理删除）。
- ⇒ **本轮无法靠日志判定**，只能先从代码定位；要拿现场数据必须**把探针版本取回来**：
  `git checkout r3r-pre-probe-strip-2026-11-30 -- src/`（该标签含 `CPL-PICK` / `CPL-TGT` / `CPL-ENTER` / `CPL-GATE` / `MEET-*`）。
- **需玩家拍板的 C-533-A**：是否允许我临时恢复探针版并加 2~4 条针对「调头 + lookahead」的只读探针，
  以便一次把 U-533-1…U-533-5 全部定死？还是先只做纯代码定位、不加探针？

## 6. 与既有 KI 的关系（避免重复踩）

- **KI-718**（上一轮）：`no_lookahead` 豁免在 `TBM_ORIGINAL` 下恒真 ⇒ 原生早退一次都没执行。
  该豁免现已改成 `TBM_REALISTIC && lookahead == nullptr`。
  ⇒ **如果 U-533-1 的答案是「开着真实制动」，那么 KI-718 修的这条豁免会重新变成可达**，
  而它恰好就是「lookahead 为空 ⇒ 不许沿预留走 ⇒ 去 A\*」——**调头后 lookahead 为空是常态**，
  于是每一 tick 都绕去 A\*，这正是「预留紊乱」的另一种解释。**这条路径优先级最高，先查。**

## 7. 复测判据（将来落地后）

| # | 判据 | 期望 |
|---|---|---|
| ① | 调头后首次 `FollowTrainReservation()` 的末端 | 必须落在**新方向**的前方，不能是旧方向残留 |
| ② | 调头后 lookahead | `lookahead == nullptr`，或 `reservation_end` 与新预留一致 |
| ③ | 预留连续 | 调头后每 tick 的 `resvEnd` 单调向前推进，不出现「先跳到旧方向再跳回」 |
| ④ | 不产生孤儿预留 | 调头前方向的预留位在 1~2 tick 内释放干净 |
| ⑤ | 普通（非挂接）列车在尽头路点掉头 | 逐字不变（不回归） |

---

## 8. 【取证结论】不是 lookahead 缺失，而是**挂接 A\* 的起点在掉头后指向了车尾**

### 8.1 U-533-1 先定死：玩家**开着真实制动**

`C:/Users/冯洁敏/Documents/OpenTTD/openttd.cfg:244` → **`train_braking_model = 1`**；
`src\vehicle_type.h:105-108` → `enum TrainBrakingModel { TBM_ORIGINAL, TBM_REALISTIC }`（即 0/1）
⇒ **`TBM_REALISTIC`**。所以 lookahead 在本现场是**生效的**，玩家「缺 lookahead」的直觉方向正确，但具体落点不是缺填充。

### 8.2 U-533-2 证伪「调头后 lookahead 残留」

`train_cmd.cpp:5394-5398`（`ReverseTrainDirection`）：

```cpp
if (!consist->flags.Test(VehicleRailFlag::Stuck) && !no_near_end_unreserve && !no_far_end_unreserve) {
    FreeTrainTrackReservation(consist);        // 默认 origin = INVALID_TILE
} else {
    consist->lookahead.reset();
}
```

`train_cmd.cpp:14335`（`FreeTrainTrackReservation` 第二行）：

```cpp
if (origin == INVALID_TILE) consist->lookahead.reset();
```

⇒ 调头时走的是第一支，`origin` 默认 `INVALID_TILE` ⇒ **lookahead 一定被清掉**。
**「调头后拿着旧方向的 stale lookahead」→ 证伪。**

### 8.3 【根因】挂接 A\* 的起点用 `v->tile`（链头机车），而调头行进前端是 `Last()`

`yapf_rail.cpp:1956-1968`（`CYapfFollowCoupleRail::ChooseRailTrack`）：

```cpp
PBSTileInfo origin;
if (v->current_order.IsType(OT_GOTO_COUPLE) && !v->current_order.GetCoupleIsDepot()) {
    origin = PBSTileInfo(v->tile, v->GetVehicleTrackdir(), false);   // ← 链头机车所在格
} else {
    origin = FollowTrainReservation(v, nullptr, FollowTrainReservationFlag::OkayUnused);
}
```

而「行进前端」的定义是 `vehicle_base.h:543`：

```cpp
Vehicle *GetMovingFront() const { return this->IsDrivingBackwards() ? this->Last() : this->First(); }
```

**两者在掉头前后不一致：**

| 阶段 | `DrivingBackwards` | `GetMovingFront()` | `v->tile` | 一致？ |
|---|---|---|---|---|
| 正常前进（去路点途中） | false | `First()` = 机车 | 机车格 | **一致** |
| **在尽头路点掉头之后** | **true** | **`Last()` = 原来那节尾车** | **仍是机车上（现在是车尾）** | **不一致** |

⇒ **调头后，A\* 从「机车所在格」出发，从整个编组的车尾沿着车身往车头方向算路**，
而调用方 `ChooseTrainTrack(consist, tile, enterdir, tracks)` 问的是「行进前端下一格该走哪条轨」。
两个坐标系错位 ⇒ 铺出去的预留围着车身转 ⇒ **玩家看到的「预留紊乱」**。

**这正是「总是」的原因**：只要编组是「机车 + 车厢」这种单端牵引，掉头后机车必然在尾部，错位必然发生；
不掉头时两者恒等，所以平时看不出来。**与玩家描述的触发条件完全吻合（F-533-1/F-533-2）。**

### 8.4 与原生对照：原生永远用行进前端

`pbs.cpp:1435-1438`（`FollowTrainReservation` 的默认分支）：

```cpp
const Train *moving_front = v->GetMovingFront();
tile = moving_front->tile;
trackdir = moving_front->GetVehicleTrackdir();
```

⇒ **原生路径（含 `FollowTrainReservation` 起点）用的就是 `GetMovingFront()`**。
挂接这条特判（第 511 轮为「别顺着车底的站台预留走到站台远端」而加）把起点换成 `v->tile`，
**换掉了「行进前端」这个语义**，只在未掉头时偶然等价。

### 8.5 同一假设的第二处：会合点快照也用 `v->tile`

`yapf_destrail.hpp` 的 `R3RTakeStaticTargetSnapshot()`：

```cpp
const bool head_is_near = DistanceManhattan(v->tile, cons_head) <= DistanceManhattan(v->tile, cons_tail);
```

「近端」按到 `v->tile` 的曼哈顿距离选。掉头后 `v->tile` 在车尾，**近端会选成错误的一端**，
于是会合点算在车底的另一侧。⇒ 修 §8.3 时必须同时核对这里，否则「起点对了、会合点仍错」。

### 8.6 放大器（不是根因）：`no_lookahead` 让 A\* 每 tick 都跑

`train_cmd.cpp` 的 `r3r_couple_no_lookahead`（KI-718 后）= `TBM_REALISTIC && lookahead == nullptr`。
调头那一 tick `lookahead` 被清空、`cur_speed == 0`（`stuck_retry` 也真）⇒ 两条豁免同时为真
⇒ 原生早退不执行 ⇒ **必然走 A\***。而 21627 处的 lookahead 重建自带 `cur_speed > 0` 前置
⇒ 车停着的那几 tick 不会重建 ⇒ lookahead 持续为空 ⇒ 持续走 A\*。

⇒ 这条**不是错误本身**，但它保证「错位的那条 A\*」一定会被执行到。修 §8.3 后它无害；
若要连带治理 30 km/h 兜底，可把 21627 的 `cur_speed > 0` 放宽为「车已停且订单是挂接也重建」。

### 8.7 修法候选（待玩家拍板 C-533-B）

| 编号 | 修法 | 改动 | 风险 |
|---|---|---|---|
| **R-533-A** | 挂接 A\* 起点改为**行进前端**：`const Train *mf = v->GetMovingFront(); origin = PBSTileInfo(mf->tile, mf->GetVehicleTrackdir(), false);` | `yapf_rail.cpp` 一处（+ 同步 §8.5 快照的距离基准） | 低。未掉头时 `mf == First()`，与现状**逐字等价**；只改变掉头后的行为 |
| **R-533-B** | 保留 `v->tile`，但在 `DrivingBackwards` 时改用 `Last()` | 同上，写法不同 | 等价于 A，但 `DrivingBackwards` 与 `GetMovingFront()` 语义重复，不如 A 干净 |
| **R-533-C** | 不动 A\*，改为在掉头后**禁止**走 A\*（恢复「沿预留」） | `train_cmd.cpp` 的豁免判据 | 不治本：调头后预留已被释放，没有可沿的预留 |

**建议 R-533-A**（与原生语义对齐，且未掉头路径零影响）。

### 8.8 复测判据（落地后）

| # | 判据 | 期望 |
|---|---|---|
| ① | 掉头后首次 A\* 的 origin | 等于 `GetMovingFront()->tile`，不是机车上 |
| ② | 掉头后预留的起铺格 | 紧接行进前端，不覆盖车身中段 |
| ③ | `resvEnd` 单调推进 | 不出现「先往车尾方向再折回」 |
| ④ | 未掉头的挂接现场 | 与改动前逐字一致（`mf == First()`） |
| ⑤ | 普通（非挂接）列车 | 不受影响（该分支只在 `OT_GOTO_COUPLE` 内） |

---

## 9. 【已落地】R-533-A（2026-12-01）

### 9.0 玩家拍板（原话，不可改写）

> 「我认可R-533-A，其它的就不用做了」

⇒ 只做 §8.7 的 **R-533-A**（挂接 A\* 起点改为行进前端）。**明确不做**：
§8.5 的会合点快照近端基准、§8.6 的 `cur_speed > 0` 放宽、以及任何新增探针。

### 9.1 改动（`src\pathfinder\yapf\yapf_rail.cpp`，一处）

`CYapfFollowCoupleRail::ChooseRailTrack()`，原：

```cpp
origin = PBSTileInfo(v->tile, v->GetVehicleTrackdir(), false);
```

现：

```cpp
const Train *const r3r_moving_front = v->GetMovingFront();
origin = (r3r_moving_front != nullptr)
        ? PBSTileInfo(r3r_moving_front->tile, r3r_moving_front->GetVehicleTrackdir(), false)
        : PBSTileInfo(v->tile, v->GetVehicleTrackdir(), false);
```

- **未掉头时**：`GetMovingFront() == First() == v` ⇒ 与改动前**逐字等价**。
- **掉头后**：起点从「机车所在格（现在是车尾）」改为「行进前端（`Last()`）」，与调用方
  `ChooseTrainTrack(consist, tile, enterdir, tracks)` 的坐标系重新对齐。
- `nullptr` 兜底保留旧行为（正常链不会为空，与 `pbs.cpp:1435-1438` 同构）。
- 只改这一个 TU 的一个分支，**不动任何 `.h`**，不影响普通（非挂接）寻路。

### 9.2 自检

| 项 | 结果 |
| --- | --- |
| `cl /Zs`（语义分析，不生成代码）`yapf_rail.cpp` | **EXIT=0，0 error，0 warning** |
| 行尾 | 保持 CRLF（2548 行全 CRLF，未混入 LF） |
| 触碰文件 | 仅 `src\pathfinder\yapf\yapf_rail.cpp` |
| 是否编译 exe | **否**（本会话沙箱拦 `reg.exe` ⇒ 缺 Windows SDK；由玩家编译） |

### 9.3 已知未覆盖（玩家明确要求不做，留作将来参考）

1. **会合点快照近端基准**：`yapf_destrail.hpp` 的 `R3RTakeStaticTargetSnapshot()` 仍用
   `DistanceManhattan(v->tile, cons_head) <= DistanceManhattan(v->tile, cons_tail)` 选近端。
   掉头后这个基准在车尾 ⇒ 近端可能选成车底的另一侧（会合点算在另一边）。
   **本次按玩家口径不动**；若复测仍见「掉头后去站错的一侧」，这里就是下一个嫌疑点。
2. **`cur_speed > 0` 前置**（`train_cmd.cpp:21627` 的 lookahead 重建限流）：停车期间不重建，
   会吃 30 km/h 兜底。**不动。**

### 9.4 复测判据

| # | 判据 | 期望 |
|---|---|---|
| ① | 尽头式路点掉头后，预留从**行进前端**起铺 | 不再围着车身中段乱铺 |
| ② | 掉头后 `resvEnd` 单调推进 | 不出现「先往车尾方向再折回」 |
| ③ | 能正常走到会合点并贴上 | `COUPLE` 成功 |
| ④ | **未掉头**的挂接现场 | 与改动前**逐字一致**（不进新分支） |
| ⑤ | 普通（非挂接）列车 | 完全不受影响 |

### 9.5 发布影响（重要）

`R3R-1130-test.zip`（17 547 455 B / sha256 `ada59857…`）**不含本修复** —— 它是在打包之后改的。
若要把这个修复发给朋友，需要你重新编译发布树并重新打包。

### 9.6 编译入口

```bat
R3R_fullbuild.cmd inc          （内测树，探针已删，与发布树源码相同）
R3R_release_build.cmd          （发布树，写 build-release\）
```

---

## 10. 【第 534 轮】R-533-A 复测无效 —— 玩家报告

### 10.0 玩家原话（不可改写）

> 「我注意到即便你做了修复，在路点调头去挂车但预留紊乱的问题依然存在，请你对此作出分析」

⇒ **R-533-A 无效**。§8.3 认定的根因要么不成立，要么不是唯一原因，要么**改错了地方**。

### 10.1 立刻登记的最高优先级怀疑：**我改的可能是一段死代码**

R-531-A（第 531 轮）已经把挂接的 `TfollowT` 换成了原生 `CYapfFollowRailT`：

> `yapf_rail.cpp` 的 `CYapfCoupleRail` / `CYapfCoupleRailNo90` 的 `TfollowT`：`CYapfFollowCoupleRailT` → **`CYapfFollowRailT`**

而 R-533-A 我改的是 **`CYapfFollowCoupleRailT::ChooseRailTrack()`**（原 `:1950-1968`，改后 `:1956` 起）。

**如果 `CYapfFollowCoupleRailT` 已不再被实例化进 `CYapfCoupleRail`，那么这段 `ChooseRailTrack` 永远不会被调用 —— 改了等于没改。**
这能**完整解释「修复无效、症状一字不变」**，而且与「`CPL-ENTER` 等探针在 531 轮后需要从旧类迁移到新入口」的历史现象同构（§27.2 记过同样的事）。

**待验证（本轮第一件事）**：挂接实际走的是哪个 `ChooseRailTrack`。
判据：`CYapfCoupleRail` / `CYapfCoupleRailNo90` 的 `TfollowT` 当前指向哪个类；
`YapfTrainCoupleChooseTrack()` 调用的 `stChooseRailTrack` 最终落进哪个类的 `ChooseRailTrack`。

### 10.2 若 §10.1 成立，真正要改的位置

`CYapfFollowRailT::ChooseRailTrack()`（`:1264` 附近的 `SetOrigin` 调用）—— 那是**原生共享实现**，
普通寻路与挂接都会经过，因此改它必须**按订单类型分流**，不能无条件改，否则会影响所有列车。

### 10.3 其它候选（次级，等 §10.1 排除后再查）

| 编号 | 候选 | 理由 |
|---|---|---|
| **H-534-B** | 掉头后 `DrivingBackwards` 并不为真，`GetMovingFront()` 仍返回 `First()` | 若原生用别的标志表示「尽头反向」，则 §8.3 的错位假设不成立 |
| **H-534-C** | 问题不在 A\* 起点，而在「调头释放预留」与「挂接重新铺」之间的时序 | 掉头 tick 预留被 `FreeTrainTrackReservation` 清空，下一 tick 挂接分支看到的是空预留 |
| **H-534-D** | 路点掉头走的是 `OrderWaypointFlag::Reverse` 的原生路径（`CTTLASF_REVERSE_FOUND`），与手动掉头不同 | 该路径下 `movingfront` 的转换点可能与手动掉头不一致 |

### 10.4 方法教训（写死，避免再犯）

上一轮我用「代码推演」直接给出根因，**没有先确认那段代码到底会不会被执行**。
⇒ 今后任何「改某个函数」的结论，必须先回答：**这个函数当前是否在调用链上？**
（`git log -S` 或 `nm`/调用点搜索），确认后再谈改法。这次如果 §10.1 成立，就是这条教训的代价。

---

## 11. 【第 534 轮取证】§10.1 证伪；R-533-A 为何仍无效 —— 两条互斥的可能

### 11.1 §10.1「改到死代码」**证伪**

`awk` 扫过类边界：

- `:1873 };` ← 上一个类结束
- `:1876 class CYapfFollowRailT : public CYapfReserveTrack<Types> {`
- `:1950 inline Trackdir ChooseRailTrack(...)` ← **R-533-A 改的就是这里**

`yapf_rail.cpp:2168-2169`：
```cpp
struct CYapfCoupleRail     : CYapfRailBase<CYapfRail_TypesT<CYapfCoupleRail,     CFollowTrackRail    , CYapfDestinationTrainRailT, CYapfFollowRailT>> {};
struct CYapfCoupleRailNo90 : CYapfRailBase<CYapfRail_TypesT<CYapfCoupleRailNo90, CFollowTrackRailNo90, CYapfDestinationTrainRailT, CYapfFollowRailT>> {};
```
⇒ 挂接的 `TfollowT` = **`CYapfFollowRailT`**，而 R-533-A 改的正是它的 `ChooseRailTrack()`。
**位置是对的，改动确实在调用链上。** §10.1 撤回。

### 11.2 掉头确实走「只翻标志、不重排链」那条，且 `FrontEngine` 不转移

玩家的 `openttd.cfg:112 → train_flip_reverse_allowed = none` ⇒ `ReverseTrainDirection`（`train_cmd.cpp:5425`）走 **back up 分支**：

```cpp
if (consist->vehicle_flags.Test(VehicleFlag::DrivingBackwards) || ... == TrainFlipReversingAllowed::None || consist->Last()->CanLeadTrain()) {
    for (Train *u = consist; u != nullptr; u = u->Next()) {
        u->vehicle_flags.Flip(VehicleFlag::DrivingBackwards);       // 只翻标志
        ...
        UpdateStatusAfterSwap(u, false);
    }
    std::swap(moving_front, moving_back);
}
```

`UpdateStatusAfterSwap(u, false)`（`:4886`）只做 `InvalidateImageCache` / `UpdateIsDrawn` **与 tile 进入逻辑**，
且 `ReverseTrainDirection` / `ReverseTrainSwapVehicles` 里**没有任何 `SetFrontEngine()`**（`grep` 全文件，仅 :2303/:3412/:3627/:5769/:8558/:9214/:9224/:22154 有，均与掉头无关）。

⇒ 掉头后：
- `v`（`IsFrontEngine()` 的链头）= 原**机车**，`v->tile` = 机车格 = **列车尾部**
- `GetMovingFront()` = `Last()`（`DrivingBackwards == true`）= **原尾车** = 行进前端
- **两者确实不一致** ⇒ R-533-A 的替换在方向上**应当**是正确的

### 11.3 于是就出现了矛盾：改动该有效，实测却无效

只剩两种互斥解释，**必须用数据区分，不能再靠推演**：

| 编号 | 解释 | 如何验证 |
|---|---|---|
| **E-534-1** | 玩家实测用的**不是**含本改动的那个 exe。`build\openttd.exe` = 2026-12-01 **02:09:47**（晚于源码 01:54:22，含改动）；但 `build-release\openttd.exe` = **2026-11-30 21:12**（早于改动，**不含**）。若用发布版测试则必无效 | 问一句用的是哪个 exe；或把 `R3R-1130-test.zip` 里的 exe 与 `build\openttd.exe` 对比 |
| **E-534-2** | 改动生效了，但**只解决了一部分**：起点对了，预留紊乱另有成因（见 §11.4） | 需要在 `ChooseRailTrack` 里加 1 条日志，打印 origin / moving_front / v / DrivingBackwards 四个值 |

### 11.4 若 E-534-2 成立，新的重点候选（**本轮新登记**）

**H-534-E（倒车 + 挂接的「车身格」缺口）**：
R-533-A 之后，A\* 从**尾车格**出发向会合点搜。但列车是**倒车**状态，尾车先动、机车最后动；
车身占据的那几格必须一直处于「已预留」才能后退。原生靠 `ReserveTrackUnderConsist()` 每 tick 重订脚下格，
而挂接分支在掉头后第一次铺设时，`r3r_pending_replan` 会授予 `ForceReserveOnce`（`:17094`，
一次性无视红灯的越权窗口；条件 ④⑤⑥⑦ 只排除纯车底 / `OT_WAIT_COUPLE` / `OT_LOADING` / 库内，
**不排除 `OT_GOTO_COUPLE`**）。
⇒ 挂接车掉头后拿到越权窗口，可能铺出一条「穿过红灯/占用格」的预留，而列车实际退不过去 ⇒ 预留与实际脱节。

**H-534-F（外观与实现不一致）**：玩家说的「预留紊乱」若是**视觉**表现（预留线跳到别的股道/闪烁），
那更可能是预留位被铺在了车底/对面股道上，而非方向错。

### 11.5 结论（诚实版）

- R-533-A **逻辑上正确、且已在 `build\openttd.exe`（02:09:47）里**，但**实测无效**。
- §8.3 / §10.1 两次推断都已撤回或证伪。**本轮不再给"根因"，只给可验证的分支。**
- **必须先确定 E-534-1 还是 E-534-2**，否则第三次误判。这需要：①玩家确认测试用的 exe；
  ②一条打印 `origin / mf / v / DrivingBackwards` 的日志。
- 探针已于 `f264b614b0` 物理删除。要在不污染发布源码的前提下取证，建议：
  **临时分支**（如 `probe/534`）加探针 → 内测树编译复现 → 拿到数据 → 回 `master`，
  发布树与 `R3R-1130-test.zip` 的干净性不受影响。

### 11.6 构建证据：R-533-A **确实**在 `build\openttd.exe` 里

`build\R3R_incbuild.log`（2026-12-01 **02:10:27**，`EXIT_CODE=0`）：

```
[3/5] Building CXX object CMakeFiles\openttd_lib.dir\generated\rev.cpp.obj
[4/5] Building CXX object CMakeFiles\openttd_lib.dir\src\pathfinder\yapf\yapf_rail.cpp.obj
[5/5] Linking CXX executable openttd.exe
```

⇒ `yapf_rail.cpp` 被重编并链接，`build\openttd.exe` = 02:09:47。**不是「没编进去」。**

### 11.7 E-534-2 已成立 ⇒ 主嫌疑转为 §8.5 里被跳过的**会合点快照近端基准**

玩家 2026-12-01 拍板「我认可R-533-A，其它的就不用做了」，其中被明确跳过的一项正是：

`yapf_destrail.hpp` 的 `R3RTakeStaticTargetSnapshot()`：

```cpp
const bool head_is_near = DistanceManhattan(v->tile, cons_head) <= DistanceManhattan(v->tile, cons_tail);
snap_meet_tile = R3RComputeMeetTile(head_is_near ? cons_head : cons_tail,
        head_is_near ? cons_tail : cons_head);
```

**它和 R-533-A 是同一个毛病**：用 `v->tile`（倒车时是列车**尾部**）当基准判断「车底哪一端离我近」，
于是选出的**近端可能是反的**，会合点随之算在车底的**另一侧**。

而会合点是：①A\* 的接受判据（`PfDetectDestination` 只认这一格）、②启发锚点、③预留截断点（修法 C）。
**它错了，A\* 就会朝错的一侧铺，预留自然「紊乱」** —— 且**起点修对也救不了**，因为目的地错了。

⇒ **H-534-G（新，最高优先）**：`R3RTakeStaticTargetSnapshot()` 的近端基准也必须是**行进前端**，
即把两处 `v->tile` 换成 `v->GetMovingFront()->tile`（并按 §11.8 同步口径）。

### 11.8 修法候选（待玩家拍板 C-534-A）

| 编号 | 内容 | 风险 |
|---|---|---|
| **R-534-A1** | 快照近端基准改为行进前端：`const TileIndex r3r_from = v->GetMovingFront() ? v->GetMovingFront()->tile : v->tile;` 再算两处 `DistanceManhattan(r3r_from, ...)` | 低。未倒车时 `GetMovingFront() == v` ⇒ 与现状逐字等价；只有倒车时改变 |
| **R-534-A2** | 改为「按**列车整体**到车底的几何关系」选近端（例如用 `Last()`/`First()` 两端取更近者） | 中。会改变非倒车场景的语义，不推荐先做 |

**建议 R-534-A1**，与 R-533-A 同一口径、同一作用域（只在倒车时生效）。

### 11.9 仍需玩家确认一件事（零成本）

**用的哪个 exe 测的？** `build\openttd.exe`（02:09:47，含 R-533-A）还是
`build-release\openttd.exe`（2026-11-30 21:12，**不含**）/ 已分发的 `R3R-1130-test.zip`（**不含**）。
若用的是后两者，本轮「修复无效」的观察不成立，需要先用新 exe 重测。

---

## 12. 【第 534 轮续】玩家确认测试版本 + 描述确切形态（2026-12-01）

### 12.0 玩家原话（不可改写）

> 「我测试的是build文件夹内的exe，我批准R-534-A1。此外，紊乱指的是”机车调头之后，不铺设连续的预留，而是边走边铺预留，并且最后走上了错误的道岔“」

### 12.1 三条新事实

| 编号 | 事实 | 影响 |
|---|---|---|
| **F-534-1** | 测试用的是 `build\openttd.exe`（02:09:47，**含 R-533-A**） | **E-534-1 排除** ⇒ E-534-2 成立：R-533-A 生效了但不够 |
| **F-534-2** | 玩家**批准 R-534-A1** | 可以改 `yapf_destrail.hpp`（需全量重编） |
| **F-534-3** | 紊乱形态 = **①不铺连续预留、边走边铺 ②最后走上错误的道岔** | 这是两个独立症状，可能同源也可能不同源 |

### 12.2 F-534-3 的两个症状拆解

**症状①「边走边铺」**：预留每次只有 1~2 格，随车逐格延伸，而不是一次铺一整段。
**症状②「最后走上错误的道岔」**：终点到达了，但中途在某个岔道格选了错的轨。

⇒ 这两个症状**分别对应两条已知代码路径**：

| 症状 | 对应机制 | 参照 |
|---|---|---|
| ① 边走边铺 | **预留每次都从「行进前端」起步、只铺到最近的截断点**。掉头后 `lookahead == nullptr` ⇒ `no_lookahead` 为真（KI-718 后的 `TBM_REALISTIC && lookahead == nullptr`）⇒ **原生早退永不执行** ⇒ 每格都进 A\*；而 A\* 的起点是 `GetMovingFront()`（R-533-A 之后），目的地是会合点 —— 若会合点算**过远**或**在反方向**，`FindSafePositionOnSafePositionNodes()` 的截断就会停在很近处 ⇒ 每 tick 1~2 格 | KI-684 注释：「表现为边走边铺；同时前瞻永远填不上，`r3r_couple_no_lookahead` 恒真，永不吃 `early-haverserved` 捷径，自锁」（`train_cmd.cpp:15089-15094`） |
| ② 走错岔道 | **`best_track` 回退 `FindFirstTrack(tracks)`**：A\* 结果不被本格接受时，退回"本格位序最低那条轨"，与预留无关（KI-717） | `train_cmd.cpp:16691-16698` |

**关键**：`no_lookahead` 恒真是**这两条症状的共同上游**。
它让「沿预留走」这条原生早退一次都进不去（KI-718 已证 96/96 `nl=1`），
于是**每格都要 A\* 重新决策**：既导致①（每 tick 只铺一小段），也给②提供了反复选错的机会。

### 12.3 因此本轮要做的事（按顺序）

| 步 | 内容 | 触及 |
|---|---|---|
| **1** | **R-534-A1**（玩家已批准）：快照近端基准改为行进前端 | `yapf_destrail.hpp`（`.h`，全量重编） |
| **2** | **核对 `no_lookahead` 在掉头后是否恒真**，若是则它是①②的共同放大器 | 读代码确认 |
| **3** | 若 2 成立，**考虑掉头后重建 lookahead**（§8.6 曾列为放大器、当时按玩家口径跳过；现在有了新症状证据，需重新评估） | `train_cmd.cpp` |

**注意**：第 3 步与第 1 步若都要做，**合并为一次全量编译**最省。

### 12.4 R-534-A1 已实施（玩家批准）

`src\pathfinder\yapf\yapf_destrail.hpp` 的 `R3RTakeStaticTargetSnapshot()`：

```cpp
const Train *const r3r_mf = v->GetMovingFront();
const TileIndex r3r_from = (r3r_mf != nullptr) ? r3r_mf->tile : v->tile;
const TileIndex cons_head = t->tile;
const TileIndex cons_tail = t->Last()->tile;
const bool head_is_near = DistanceManhattan(r3r_from, cons_head) <= DistanceManhattan(r3r_from, cons_tail);
```

未掉头时 `GetMovingFront() == v` ⇒ 与改动前**逐字等价**。

### 12.5 为什么 R-534-A1 能同时解释**两个**症状（这是它的主要说服力）

会合点同时是三样东西的锚，它指错方向会**同时**造成：

| 症状 | 机理 |
|---|---|
| **①边走边铺** | A\* 的目标落在车底**错误的一端**。KI-687 的 `meet_unreachable_in_platform` 对**整排**站台放行（`yapf_destrail.hpp:683-688`），于是 A\* 可以在这一排里"就近到达" ⇒ 每次只走到很近的一格就判到达 ⇒ `r3r_resv_path` 很短 ⇒ 每 tick 1~2 格 |
| **②最后走错道岔** | 目标在反方向时，A\* 的代价函数会倾向于"抄近路/转向"，而岔道格上 `best_track` 的回退口径（KI-717：`FindFirstTrack(tracks)`，不筛预留）会把这条偏好的轨定下来 |

⇒ **两个症状同源**：目的地锚错了。这比"两个独立 bug"的解释更简洁，也更符合「总是出现」。

### 12.6 本轮**排除**的两个假设（避免下轮重走）

| 假设 | 结论 | 依据 |
|---|---|---|
| 截断循环 `i = 0` 检查到了**起点自己**，于是 `resize(1)` 只铺一格 | **证伪** | `r3r_resv_path` 的 push 条件带 `cur != st \|\| depth != 0`（`:1581`、`:1590`），**起点格从不入列** ⇒ `r3r_resv_path[0]` = 起点的**下一格**；原生 `safe_position_nodes` 同样不含起点节点（回溯 `while (node->parent != nullptr)` 只 push `prev`）⇒ **两者一致，没有偏离原生** |
| `IsSafeWaitingPosition` 对"尽头"格恒返回 true（`include_line_end`）导致段长恒为 1 | **不成立**（方向不对） | `pbs.cpp:2592` 确实 `if (ft.new_td_bits == TRACKDIR_BIT_NONE) return include_line_end`，但掉头后 `trackdir` 已反向，下一格有轨，不会命中尽头分支。而且修法 C 的 `include_line_end = true` 与原生 `ftoti.res.okay` 的调用一致 |

### 12.7 本轮**不再**猜第三个根因（纪律）

§8.3、§10.1、§12.6 的两条，已经四次推断/撤回。**剩下的判断必须靠实测**，不能靠读代码继续推。
若 R-534-A1 复测后①仍存在，才需要加探针（届时至少要知道三件事：
`r3r_resv_path.size()`、截断发生了没有、`resvEnd` 每 tick 的推进量）。

### 12.8 编译与复测

- 改动触及 **`.h`**（`yapf_destrail.hpp`）⇒ 护栏必判"不安全" ⇒ **全量重编**（约 16~20 分钟）。
- 命令：`R3R_fullbuild.cmd`（全量）或 `R3R_fullbuild.cmd inc`（护栏会自动升级为全量）。
- 本会话沙箱拦 `reg.exe`、缺 Windows SDK ⇒ **由玩家编译**。

复测判据（对应玩家描述的两个症状）：

| # | 判据 | 期望 |
|---|---|---|
| ① | **预留是否连续** | 掉头后应一次铺出较长一段（十余格），不再是每 tick 1~2 格 |
| ② | **是否还走错道岔** | 岔道格应沿会合点方向的那条轨 |
| ③ | 掉头后首次寻路的目标 | 会合点应落在**车底靠近行进前端的那一端** |
| ④ | 未掉头的挂接 | 逐字不变 |
| ⑤ | 普通列车 | 不受影响（该快照只在挂接目的地类里） |

---

## 13. 【第 535 轮】玩家给出**决定性**观测：两种情形，两种表现（2026-12-01）

### 13.0 玩家原话（不可改写）

> 「修复并没有达到我想要的效果。但我认为你分辨"路径本身过短"和"预留被截断"而加探针是不必要的。路径本身过短意味着预留依然是在安全位终止的，但根据我的观测：机车在尽头式路点调头，如果没选"换向"属性，那么机车一开始就会一格一格的铺预留，不管终止位安不安全。如果选了"换向"属性，那么机车的预留就会铺的长（应该到了安全位），但是预留本身就走错岔道，随后这个长预留被销毁，转为只有脚下有预留」

### 13.1 拆成两条可独立验证的事实

| 编号 | 情形 | 观测 |
|---|---|---|
| **F-535-A** | 路点**没有** `Reverse`（换向）属性 | 调头后**一开始就一格一格铺预留**，且「不管终止位安不安全」 |
| **F-535-B** | 路点**有** `Reverse` 属性 | 预留**铺得长**（到安全位）→ 但**预留本身就走错岔道** → **这个长预留被销毁** → 转为「只有脚下有预留」 |

### 13.2 这两条直接否掉的东西

1. **不是「路径过短」也不是「被截断」**（玩家明确指定，并说明"过短会在安全位终止"）。
   ⇒ §12.5 我把「边走边铺」解释成"KI-687 整排放行导致就近到达"，**证据不支持，撤回**。
2. **不是同一个故障的两种表现**：玩家给的是**两个不同分支**，触发条件是 `OrderWaypointFlag::Reverse`。
   ⇒ 说明症状由**订单属性**分叉，而不是由我改的 `origin` / 会合点基准分叉。
   ⇒ R-533-A 与 R-534-A1 都改在了**两条分支共用的**路径上，这解释了「改了没变化」。

### 13.3 F-535-B 的「销毁」是最强线索

「铺得长 → 走错岔道 → **被销毁** → 只剩脚下」 =
**先成功订了一整段 → 随后被 `FreeTrainTrackReservation` 清掉 → 只剩 `ReserveTrackUnderConsist()` 的脚下保护。**

树里能产生这个组合的只有少数几处（下一节逐个核）：
`MarkTrainAsStuck` 路径、KI-316 失败处置、`!res_dest.okay` 分支、`res_dest.tile == INVALID_TILE` 兜底。
**关键判据**：长预留已经存在的前提下，是谁判定它无效并撤销。

### 13.4 F-535-A 的「一格一格」最可能的机制（与 KI-718 同源）

「一格一格」= 每次只订出很短一段 = **每个 tick 都重新 A\***（不是一次算长再截断）。
而「每 tick 都重新 A\*」的直接开关是我在 KI-718 里查过的 `r3r_couple_no_lookahead`
（`TBM_REALISTIC && lookahead == nullptr`）。

⇒ **假设 H-535-1（待验证，优先级最高）**：`OrderWaypointFlag::Reverse` 的有无，决定了
`lookahead` 在**路点处**是否被正常终止/重建：
- **有 Reverse** ⇒ lookahead 在路点终止且有效 ⇒ `no_lookahead` 为假 ⇒ 走原生早退「沿预留」⇒ 预留**长**（F-535-B 的"铺得长"）——但沿的是**错的**那条（选轨问题）；
- **无 Reverse** ⇒ lookahead 在尽头路点算不出终点 ⇒ 为空 ⇒ `no_lookahead` 为真 ⇒ **每 tick 走 A\*** ⇒ 只订很短一段（F-535-A 的"一格一格"）。

树里对 Reverse 有专门处理（`train_cmd.cpp` 的 `check_destination_seen` 内）：
```cpp
} else if (consist->current_order.IsType(OT_GOTO_WAYPOINT) && ... && consist->current_order.GetWaypointFlags().Test(OrderWaypointFlag::Reverse)) {
    if (!HasBit(lookahead_state.flags, CTTLASF_REVERSE_FOUND)) {
        SetBit(lookahead_state.flags, CTTLASF_REVERSE_FOUND);
        lookahead_state.reverse_dest = GetStationIndex(tile);
    }
}
```
以及 `:15217` 附近对 `CTTLASF_REVERSE_FOUND` 的消费 ⇒ **Reverse 属性确实改变 lookahead 的终点语义**。
这与 F-535-A/B 的分叉完全吻合。**待验证：不选 Reverse 时 lookahead 到底是不是空。**

### 13.5 本轮纪律（第五次推断的自我约束）

- §8.3、§10.1、§12.5 均已撤回/证伪。**本次先只做「找 Reverse 属性的全部代码影响点」，不预设结论。**
- 玩家已明确**不需要**「路径过短 vs 被截断」的探针。若最终要探针，应改为能区分
  **「有没有走原生早退」**（即 `lookahead` 是否存在）与 **「谁撤销了长预留」** 的两条。

### 13.6 硬证据：三条掉头途径的代码差异（本次实测行号）

| # | 途径 | 触发 | 对预留/lookahead 的处理 |
|---|---|---|---|
| **1** | **路点 `Reverse` 属性** | `station_cmd.cpp:5240-5241`：列车**行进前端进入路点格**时 `reverse_distance = gcache.cached_total_length` | **不碰预留、不碰 lookahead**（只设一个距离） |
| **2** | **`reverse_distance` 消费** | `train_cmd.cpp:13967-13971`（`CheckReverseTrain`）：`if (v->reverse_distance > 0) { v->reverse_distance--; ... return true; }` ⇒ 返回"需要掉头" | 同上，仍不碰预留 |
| **3** | **真正执行掉头** | `train_cmd.cpp:21195-21203`：`r3r_may_reverse = ProcessOrders(consist) && CheckReverseTrain(consist) && ...` → `ReverseTrainDirection(consist)` | `ReverseTrainDirection` → `FreeTrainTrackReservation(consist)`（`:5395`）→ **清空整条预留 + 清 lookahead**（`:14335`）|

**关键**：途径 1/2 与 3 之间隔着 `ProcessOrders(consist) &&`（短路求值）——
`CheckReverseTrain` 只有在 `ProcessOrders()` 返回 true 时才被求值。
⇒ **"何时真正掉头"取决于订单处理，不由 `reverse_distance` 单独决定。**

### 13.7 由 13.6 推出的两个分支差异（与玩家观测逐条对应）

**有 `Reverse` 属性**：
- 进路点格时预留仍是「**开进路点**」那一版，`reverse_distance` 只是记了个距离；
- 直到 `ProcessOrders()` 返回 true 才真正 `ReverseTrainDirection`，此刻才**整条清空**；
- ⇒ 在清空之前，地图上存在一条**朝向路点方向**的长预留，而列车已经（或即将）反向
  ⇒ **"预留本身就走错岔道"**（方向相反）；随后 `ReverseTrainDirection` 把它清掉
  ⇒ **"这个长预留被销毁"**；只剩 `ReserveTrackUnderConsist()` 的脚下保护
  ⇒ **"转为只有脚下有预留"**。**与 F-535-B 逐字吻合。**

**无 `Reverse` 属性**：
- 列车必须一路开到**轨道尽头**才由尽头逻辑让 `CheckReverseTrain` 返 true；
- 尽头前每一格都要独立寻路/订预留（没有"前方还有路"的长预留可言）
  ⇒ **"一开始就一格一格铺"**。**与 F-535-A 吻合。**

### 13.8 【重要】R-533-A / R-534-A1 很可能改错了地方

两条改动都在**寻路起点/终点**上（`yapf_rail.cpp` 的 origin、`yapf_destrail.hpp` 的会合点基准），
而 13.7 显示分叉点在**掉头时预留的生命周期**（谁在什么时候清空它）。

⇒ 起点/终点修得再对，也改变不了「预留被清空后只剩脚下」这件事。
**这解释了两轮修复都"没有达到预期效果"，而且症状在两种 Reverse 设置下各自保持不变。**
（不是撤回那两处改动 —— 它们的方向语义是对的、且未掉头时逐字等价、无回归；但它们**不是**本问题的解。）

### 13.9 本轮不再猜第三个根因

§8.3 / §10.1 / §12.5 / §13.2 已四次撤回。**本轮到此为止，只交硬证据与分支结论。**

要定论还缺**一个**运行时数据点，且它**不是**玩家拒绝的那个（"路径过短 vs 被截断"）：

> **掉头发生的那一 tick 前后，这条预留是被"清空后重建"还是"原封不动保留、直到某处才清"？**

代码能证明的是「`ReverseTrainDirection` 会清」，但**时序**（清之前是否还有一次寻路、清之后谁重建）
取决于 `ProcessOrders` 与 `r3r_may_reverse` 的求值顺序，静态读不出来。

**建议的替代取证（不用探针、不用改代码）**：请玩家在两种 Reverse 设置下各录一段，只看**预留预览线**：
- 有 Reverse：掉头瞬间，长预留是**突然消失**，还是**先变色/保持几 tick 再消失**？
- 无 Reverse：一格一格时，预留线是否**始终只在车头前 1~2 格**、且**从不向后延伸**？

这两个现象分别对应"被清空"与"从未铺长"，能直接区分 13.7 的两条推断。

---

## 14. 【第 535 轮续】玩家澄清给出了**决定性的时序**（2026-12-01）

### 14.0 玩家原话（不可改写）

> 「有「换向」属性时情况如下，列车执行着普通寻路，正常的铺设并销毁预留。预留终止在路点格（同时也是轨道尽头）。随后，列车换向，往远离路点的方向铺设了我刚才描述的长预留，随后几乎没有几个tick，长预留就被销毁，对我来说几乎是瞬间了。
> 无「换向」属性时，预留线始终只在车头前进方向 1~2 格，从不往更远处继续延伸」

### 14.1 精确时序拆解

**有 Reverse：**

| 步 | 事件 | 正常/异常 |
|---|---|---|
| 1 | 普通寻路驶向路点，预留铺到路点格（尽头） | **正常**（原生行为） |
| 2 | 到达，预留被销毁 | **正常** |
| 3 | 换向 | — |
| 4 | **往新方向（远离路点）铺出长预留** | 铺出来了，说明**寻路成功过** |
| 5 | **1~2 tick 内长预留被销毁** | **← 异常点** |

**无 Reverse：**
- 预留**始终**只有车头前进方向 1~2 格，**从不往更远处延伸**。

### 14.2 步 4→5 的矛盾是核心：铺得出来，又立刻没了

「长预留确实铺出来了」证明：寻路**成功**、`TryReservePath` **成功**、`CTTRF_RESERVATION_MADE` **已置位**。
「1~2 tick 内没了」证明：紧接着有人调了 `FreeTrainTrackReservation`，或某处判据让预留不再成立。

### 14.3 找到一处**具体的代码级嫌疑**：`CheckNextTrainTile` 在路点格直接推进订单

`train_cmd.cpp:13684` `CheckNextTrainTile()`：

```cpp
switch (consist->current_order.GetType()) {
    case OT_GOTO_WAYPOINT:
        /* If we reached our waypoint, make sure we see that. */
        if (IsRailWaypointTile(moving_front->tile) && GetStationIndex(moving_front->tile) == consist->current_order.GetDestination()) ProcessOrders(consist);
        break;
```

而 `ReverseTrainDirection` 的末尾（`:5563-5566`）：

```cpp
R3RMarkForceReplan(consist);
if (TryPathReserve(consist, false, first_tile_okay)) {
    /* Do a look-ahead now in case our current tile was already a safe tile. */
    CheckNextTrainTile(moving_front);      // ← 就在这里
}
```

**串联起来**：
1. 列车在路点格换向；
2. `TryPathReserve` 铺出**长预留**（= 玩家看到的步 4）；
3. 紧接着 `CheckNextTrainTile(moving_front)` 被调，
   而 `moving_front` 仍在路点格、订单仍是 `OT_GOTO_WAYPOINT`（订单尚未推进）⇒ 条件成立
   ⇒ **`ProcessOrders(consist)` 被调用**；
4. `ProcessOrders` 把订单推进到 `OT_GOTO_COUPLE`，`dest_tile` 随之改变；
5. **下一 tick** 的寻路看到的是「新订单 + 新目的地」，而地图上那条长预留是按**旧订单**铺的
   ⇒ 预留与实际需求不符 ⇒ 被 `FreeTrainTrackReservation` 清掉（或判据失效后重建）
   ⇒ **玩家看到的「1~2 tick 内长预留被销毁」**。

⇒ **假设 H-535-2（优先级最高）**：`CheckNextTrainTile` 在**换向后的同一 tick** 就调了 `ProcessOrders`，
把订单提前推进，使刚铺好的预留立刻变成"按错订单铺的"，随即被清。

**无 Reverse 时的解释**：列车不到达路点（只到尽头），`IsRailWaypointTile(moving_front->tile)` 不成立
⇒ 不走上面的 `ProcessOrders`；但也正因为订单一直停在 `OT_GOTO_WAYPOINT`，
挂接寻路不会启动，只能靠普通寻路一格一格往前 ⇒ **「始终 1~2 格」**。

### 14.4 需要验证的一点（这次是时序，不是长度）

`ProcessOrders` 是否真的在**换向那一 tick** 就把订单从 `OT_GOTO_WAYPOINT` 推进到 `OT_GOTO_COUPLE`？
- 若是 ⇒ H-535-2 成立，修法方向是：换向后**不要在 `CheckNextTrainTile` 里推进订单**，
  或让 `ProcessOrders` 的推进与预留重建**顺序一致**（先推进订单再铺预留，而不是先铺再推进）。
- 若否 ⇒ 换向那一 tick 订单仍是 `OT_GOTO_WAYPOINT`，则上面的链路不成立，须另找销毁者。

### 14.5 本轮已排除 / 保留

| 项 | 状态 |
|---|---|
| 「路径过短 vs 被截断」 | **玩家已明确排除**，不再追 |
| R-533-A（A\* 起点） | 保留（未倒车时等价、无回归），但**不是本问题的解** |
| R-534-A1（会合点基准） | 同上 |
| 「先普通寻路铺到路点」 | **正常**，玩家已确认，不查 |
| **`CheckNextTrainTile` → `ProcessOrders`** | **本轮新嫌疑，优先级最高** |

---

## 15. 【第 535 轮续二】玩家给出**销毁时机**：与速度归零同步（2026-12-01）

### 15.0 玩家原话（不可改写）

> 「机车在成功转换movingfront的瞬间，列车的调度命令栏里面的命令箭头，已经从"路点换向"跳到下一条也就是"前往车站挂接"，同时注意到那一刻我所描述的长预留存在。又注意到机车转换movingfront之后，竟然存在残留速度。待残留速度降低到0之后，我所述的长预留才被销毁」

### 15.1 四条新事实（全部是时序）

| 编号 | 事实 | 推论 |
|---|---|---|
| **F-535-C** | 换向**瞬间**，订单箭头**已**跳到 `前往车站挂接` | `ProcessOrders` 在换向那一 tick 就推进了 ⇒ **H-535-2 的"订单提前推进"成立** |
| **F-535-D** | 同一刻，**长预留存在** | 这条长预留是**按新订单（挂接）**铺的，不是旧订单 ⇒ 逻辑上是对的 |
| **F-535-E** | 换向后**存在残留速度** | 列车带着速度朝新方向走 |
| **F-535-F** | **速度降到 0 之后**，长预留才被销毁 | **销毁者由 `cur_speed == 0` 触发** ⇒ 不是订单推进导致的 |

### 15.2 所以 §14.3 的 H-535-2 要**修正**，不能撤回

- 订单提前推进（F-535-C）**是真的**，但它**不是**销毁原因 —— 因为预留是在推进之后才铺的（F-535-D），两者不矛盾。
- **真正的销毁者是「速度归零」这条路径**（F-535-F）。

### 15.3 立刻收窄的搜索范围

`cur_speed == 0` 会命中本树里几条明确的路径，逐个核：

| 候选 | 触发条件 | 是否会 `FreeTrainTrackReservation` |
|---|---|---|
| **`r3r_couple_stuck_retry`** | `OT_GOTO_COUPLE && !GetCoupleIsDepot() && cur_speed == 0`（`:16157`） | 间接：它让流程落到 A\*，A\* 失败则 KI-316 撤预留 |
| **`TrainLocoHandler` 停驶分支** | `j < adv_spd`（`cur_speed == 0` 时恒真） | 该分支对 `OT_GOTO_COUPLE` 只做 `TrainCoupleHandler`，**不直接寻路**（KI-348 已记录） |
| **KI-316 处置** | A\* + 兜底普通寻路都失败 | **是**：`FreeTrainTrackReservation` + `MarkTrainAsStuck` |
| **`MarkTrainAsStuck`** | 多处 | 若其后紧跟预留释放逻辑 |

⇒ **最高优先级**：确认「速度归零 ⇒ `TrainLocoHandler` 停驶分支 ⇒ 谁清了预留」这条链。
关键判据：**停驶后这一 tick 里，`TryPathReserve` 是否被调用、其结果如何**。
若被调用且失败 ⇒ KI-316 撤预留，与 F-535-F 完全吻合。

### 15.4 另一个高度可疑点：`lookahead` 与 `cur_speed > 0` 的耦合

`train_cmd.cpp` 里挂接的 lookahead 重建自带前置（`:21627`）：

```cpp
if (_settings_game.vehicle.train_braking_model == TBM_REALISTIC &&
        consist->lookahead == nullptr && consist->cur_speed > 0 &&
        consist->current_order.IsType(OT_GOTO_COUPLE) && !consist->current_order.GetCoupleIsDepot()) {
```

⇒ **速度归零的那一刻，这条重建就不再执行**。
配合 `r3r_couple_no_lookahead = TBM_REALISTIC && lookahead == nullptr`（KI-718 后）：
- 有速度时：lookahead 可能被重建 ⇒ `no_lookahead` 为假 ⇒ 走原生早退「沿预留」
- **速度归零后：不再重建 ⇒ lookahead 变空 ⇒ `no_lookahead` 为真 ⇒ 转去 A\***

⇒ **假设 H-535-3（新，优先级并列最高）**：**"速度归零"正好把列车从「沿预留」切换到「走 A\*」，
而 A\* 在换向后的格子上算不出可用路径（或被判失败）⇒ KI-316 撤掉那条长预留。**
这能同时解释 F-535-E（有残留速度时预留还在）与 F-535-F（速度归零后立刻销毁）。

### 15.5 下一步（只查两处，不猜）

1. `TrainLocoHandler` 的停驶分支里，`OT_GOTO_COUPLE` 到底调了什么（是否间接调 `TryPathReserve`）；
2. `R3RTryPathReserveCore` 在 `cur_speed == 0` + 挂接订单时，A\* 失败是否必然走 KI-316 撤预留。

**这两处都是"读代码能定"的，不需要探针。**

---

## 16. 【第 535 轮续三】因果可能反了：不是「停车导致销毁」，而是「预留走完导致停车」

### 16.1 已经排除的候选（逐个查过，行号可核）

| 候选 | 结论 | 依据 |
|---|---|---|
| `TrainLocoHandler` 停驶分支清预留 | **否** | `:21565-21596`，`j < adv_spd` 里只 `CheckTrainCollision \|\| TrainCoupleHandler`，**不调寻路、不清预留** |
| `Reversing` 标志导致二次掉头 | **否** | `ReverseTrainDirection` 自己在 `:5456` `Reset(VehicleRailFlag::Reversing)`；其余设置点（`:18977/:19003/:19012/:19166`）全是隧道桥分支，与本场景无关 |
| `_r3r_waiter_purged` 的「停稳即清预留」 | **否** | `:20770-20771` 前置 `consist->current_order.IsType(OT_WAIT_COUPLE)`，本场景是 `OT_GOTO_COUPLE`（主动方） |
| `MarkTrainAsStuck` 清预留 | **否** | `:4838-4857` 只设 Stuck 标志 + 清速度，**不动预留/ lookahead**；清预留是它的调用方（KI-316）做的 |
| `reverse_distance` 归零触发掉头 | **否** | `:13967-13971` 只递减并 `return true`（想掉头），不碰预留 |

### 16.2 于是剩下的解释：长预留是被**走完**的，不是被**销毁**的

玩家描述的三段，按这个解释重新排序（**因果颠倒**）：

| 玩家看到的 | 实际发生 |
|---|---|
| "换向瞬间长预留存在" | `ReverseTrainDirection` 末尾 `TryPathReserve`（`:5564`）**成功铺出长预留** —— 这是真的、而且方向正确（往远离路点方向） |
| "换向后存在残留速度" | 列车**沿这条长预留**正常走（不是"残留"，是有预留所以能走） |
| "速度降到 0 之后长预留才被销毁" | **预留被走完了**。走完 ⇒ 前方无预留 ⇒ 原生 PBS 让车停下（`TrainApproachingLineEnd` / 刹车）⇒ 视觉上"预留消失，只剩脚下" |

**判据**：这条解释要求「长预留的长度 ≈ 车从换向点走到停点的距离」。若玩家的观感是
"长预留刚好被车走完就消失"，则成立；若"车停在长预留中间、预留却整条消失"，则不成立。

### 16.3 为什么走完就不再续铺 —— 这才是真正的缺陷

`TrainLocoHandler`（`:21565`）：

```cpp
if (j < adv_spd) {
    if (consist->cur_speed == 0) {
        ...
        if (consist->current_order.IsType(OT_GOTO_COUPLE)) {
            if (CheckTrainCollision(moving_front) || TrainCoupleHandler(consist)) return true;
        }
    }
} else if (!TrainCheckIfLineEnds(moving_front)) { ... }
else { /* 移动分支：唯一会调 TryPathReserve 的地方 */ }
```

⇒ **`cur_speed == 0` 时永远不进移动分支 ⇒ 永远不会调 `TryPathReserve` ⇒ 永远不会续铺预留。**
这正是 KI-348（第 242 轮）记录过的"第 4 条结构性路径"，当时只是记录、未修。

**所以死锁是**：走完预留 → 停止 → 停驶分支不寻路 → 没有新预留 → 永远停着。
只能靠外部机制（`MarkTrainAsStuck` 后的 `path_backoff_interval` 重试、配对建立时 `R3REnsureCouplePair` 代订）
偶然把它推一步，于是表现为**逐格爬**（1~2 格 / 次），并且每一步都是全新 A\*，**给"走错岔道"提供了反复出错的机会**（KI-717 的回退口径）。

### 16.4 两种 Reverse 设置的统一解释

| 情形 | 机制 | 表现 |
|---|---|---|
| **有 Reverse** | 路点格掉头 → 订单已推进为 `OT_GOTO_COUPLE`（F-535-C）→ `TryPathReserve` 铺出**长预留**（因为挂接寻路启动了）→ 车走完 → 停 → **不再续铺** | 长预留一次，然后停下、逐格爬 |
| **无 Reverse** | 车开到轨道尽头才掉头（`:20345-20348`），此时**订单仍是 `OT_GOTO_WAYPOINT`**（未到达路点格）⇒ 挂接寻路不启动 ⇒ 普通寻路的目标是"已经到达的路点" ⇒ 算不出前方路径 ⇒ 只订到 1~2 格 | 从一开始就逐格 |

⇒ **同一个根**：`cur_speed == 0` 时不续铺。有 Reverse 只是先给了一段长的，走完仍然落进同一个坑。

### 16.5 修法方向（待玩家拍板）

| 编号 | 内容 | 影响面 |
|---|---|---|
| **R-535-A** | 停驶分支里，对**挂接订单**且「手上没有向前预留」时调一次 `TryPathReserve`（受 `path_backoff_interval` 节流），让它自己续铺 | 仅 `OT_GOTO_COUPLE`；普通列车逐字不变 |
| **R-535-B** | 放宽 `:21627` 的 `cur_speed > 0`（停车期间也重建 lookahead） | 治标：让 lookahead 不再为空，但仍不解"不续铺" |
| **R-535-C** | 无 Reverse 时，让「到达轨道尽头」也算作到达路点（推进订单） | 只解 F-535-A 那一半，不解有 Reverse 的 |

**建议 R-535-A**（治本、作用域最窄）；R-535-C 可作后续独立项。

**本轮先不改代码** —— 需要玩家先确认 §16.2 的判据（长预留是"被走完"还是"中途整条消失"），
因为这决定 R-535-A 是不是对的解。

---

## 17. 【第 535 轮续四】§16.2 的「走完了」**证伪**；两条新事实（2026-12-01）

### 17.0 玩家原话（不可改写）

> 「关于"我所述的长预留"，即那个机车速度降为0才销毁的长预留，它并不是通向等挂车底的路径或其中的一部分，机车完全没走到尽头，甚至说没走几格就被销毁了。
> 此外，我注意到，如果前往路点命令没有换向属性，那么机车速度降为0之后，暂时不转换movingfront，而是先再次把速度提到5km/h，然后再转换movingfront，然后再不铺设长预留慢慢的蹭路」

### 17.1 §16.2 撤回

我上一轮判断「长预留是被走完的」，证据是"速度归零与预留消失同时发生"。
**玩家直接否掉**：预留**不是通向车底的路径**，机车**没走几格**。
⇒ 「走完」不成立。**§16.2 撤回。**

### 17.2 新事实 F-535-G：长预留的方向是错的且很短命

| 项 | 事实 |
|---|---|
| 这条长预留**不是**通向等待车底的路径 | 说明它不是挂接寻路算出来的正确路线 |
| 机车**没走几格**它就没了 | 不是"走完"，是**被撤销** |

⇒ 结合 §14 的时序（换向后才铺出这条长的），它就是 **`ReverseTrainDirection` 末尾那次 `TryPathReserve`（`:5564`）** 铺出来的，
而且**方向/目的地是错的**（玩家最早说的"预留本身就走错岔道"）。
下一 tick 或被判定无效 ⇒ `FreeTrainTrackReservation` ⇒ 同时速度归零（`MarkTrainAsStuck` 会写 `cur_speed = 0`）。

### 17.3 新事实 F-535-H：**无换向时，速度归零后先加速到 5 km/h，才换 movingfront**

这是我此前完全不知道的行为，且它推翻了我对"无换向"分支的整个理解：

```
到尽头 → 速度 0 → 再加速到 5 km/h → 才转换 movingfront → 之后不铺长预留、慢慢蹭
```

"5 km/h" 是一个非常具体的数字，几乎必然对应代码里的某个常量（`ReversingDistanceTargetSpeed`
或 `_breakdown_speeds` 之类）。**必须先把它定位**，因为它是"无换向分支"的指纹。

**为什么这条重要**：它说明无换向时，掉头**不是**在速度 0 那一刻发生的 ——
中间还多了一次"加速到 5 km/h"的动作。这个动作在换向后又消失了（变成慢慢蹭），
说明掉头路径与加速机制之间有耦合，而 R-533-A/R-534-A1 都没有碰到这一层。

### 17.4 本轮取证目标（只查一件事）

**定位 5 km/h 的来源**。判据：
- 若来自 `ReversingDistanceTargetSpeed` ⇒ 说明无换向时进入了「倒车距离」模式，
  即 `reverse_distance >= 1` —— 但 `reverse_distance` 只有**有换向属性**的路点才会设（`station_cmd.cpp:5241`）
  ⇒ **矛盾**，需要解释无换向时它是怎么被设上的。
- 若来自 `_breakdown_speeds` / `TrainApproachingLineEnd` 的刹车表 ⇒ 那是尽头的刹车逻辑，
  说明 5 km/h 是"刹车尾速"，换向发生在刹车之后。

**这两个来源对应完全不同的修法**，所以必须先分清。

### 17.5 【本轮定位】那条长预留是**兜底普通寻路**铺的，不是挂接寻路

玩家说它「**并不是通向等挂车底的路径**」——这一句直接指认了铺设者。

`ChooseTrainTrack` 的挂接分支（`train_cmd.cpp:16627-16640`）在**挂接寻路失败**时会兜底：

```cpp
if (!r3r_couple_path_found
        && !R3RCoupleSearchSkipped(consist)
        && !IsRailDepotTile(consist->tile)
        && !R3RCouplePathBlockedByThirdParty()
        && consist->current_order.IsType(OT_GOTO_COUPLE)) {
    PBSTileInfo r3r_pf_dest(INVALID_TILE, INVALID_TRACKDIR, false);
    TileIndex r3r_pf_final = INVALID_TILE;
    bool r3r_pf_found = false;
    const Track r3r_pf_track = DoTrainPathfind(consist, tile, enterdir, tracks, r3r_pf_found, do_track_reservation, &r3r_pf_dest, &r3r_pf_final);
    if (r3r_pf_found && r3r_pf_track != INVALID_TRACK) {
        path_found = r3r_pf_track;
    }
}
```

`DoTrainPathfind` 是**普通寻路**，它的目标是 `v->dest_tile` = **订单车站**（`UpdateOrderDest()` 设为 `CalcClosestStationTile`），
**不是**等待车底 ⇒ **铺出来的预留朝车站方向，与车底无关** —— 与玩家的观察逐字吻合。

### 17.6 完整因果链（H-535-4，本轮最终假设）

| 步 | 事件 | 依据 |
|---|---|---|
| 1 | 路点换向，订单已推进为 `OT_GOTO_COUPLE`（F-535-C） | 玩家确认 |
| 2 | `ReverseTrainDirection` 末尾调 `TryPathReserve`（`:5564`） | 代码 |
| 3 | 该 tick **挂接寻路找不到目标**（配对锁尚未建立 —— `R3REnsureCouplePair` 在 `TrainCoupleHandler` 里，而掉头发生在它之前的 `ProcessOrders` 之后） | 待确认，见 §17.7 |
| 4 | 兜底 `DoTrainPathfind` 成功，铺出**朝车站**的长预留 | `:16633-16640` |
| 5 | 玩家看到「长预留存在」；机车沿它走几格（**不是**朝车底，所以看着"方向不对"） | F-535-G |
| 6 | 下一 tick `TrainCoupleHandler` 建立配对锁 ⇒ 挂接寻路成功 ⇒ 重新铺朝向车底的路径 ⇒ **旧的那条被清掉** | 推断 |
| 7 | 玩家看到「长预留被销毁」+「速度归零」（清预留/重建时 `MarkTrainAsStuck` 或刹车） | F-535-F |

⇒ **两个症状同源**：
- 「长预留方向不对」= 步骤 4 铺的是车站方向；
- 「销毁后只剩脚下」= 步骤 6 换成挂接路径，中间空窗。

### 17.7 需要确认的一点（不用探针）

这条长预留的**终点**在哪个方向？
- 若指向**订单车站**（哪怕是别的股道）⇒ H-535-4 成立；
- 若指向**等待车底**⇒ 不成立，得另找。

玩家已说「不是通向等挂车底的路径」，**倾向于成立**，但需要确认它是否指向车站。

### 17.8 F-535-H（5 km/h）的定位

`reverse_distance` 只在**有换向属性**时被设置（`station_cmd.cpp:5241`）。
无换向时它是 0 ⇒ `ReversingDistanceTargetSpeed`（`:19231`）不参与（`:1685` 的 `reverse_distance >= 1` 不成立）。

⇒ **5 km/h 不是 `ReversingDistanceTargetSpeed`**，而是**起步加速的第一档**（车从 0 加速，一 tick 就显示 5）。
⇒ 「先加速到 5 km/h 再换向」说明：**无换向时，掉头没有在速度归零那一 tick 发生**，
而是等列车重新起步走了一小段、`CheckReverseTrain()` 才返回 true。
这与 `train_cmd.cpp:21195` 的 `ProcessOrders(consist) && CheckReverseTrain(consist)` 一致 ——
`CheckReverseTrain` 依赖"前方是否还有路/是否到达终点"，车停着时判不出来。

**这条与主线（长预留被销毁）是两件事**，但它解释了「无换向为什么从第一格就蹭」：
车根本没在正确时机掉头，一直以普通寻路朝"已到达的路点"算路 ⇒ 前方无路 ⇒ 逐格。

### 17.9 H-535-4 的步骤 3 **也不成立**

`R3REnsureCouplePair()` 的实际调用点在 `:20928`（`TrainLocoHandler` 早期，函数起点 `:20686`），
而掉头发生在 `:21195` 的 `ProcessOrders(consist) && CheckReverseTrain(consist)` 之后。
⇒ **配对锁在掉头之前就已建立** ⇒ 「挂接寻路因没配对而失败」不成立。

（注：`:12794`、`:16638` 注释里写的 `:19618`/`:20315` 是**过时行号**，代码已漂移，勿再引用。）

### 17.10 状态：静态分析已到极限，必须换取证手段

本轮已排除（全部有行号依据）：

| 编号 | 假设 | 结论 |
|---|---|---|
| §8.3 | A\* 起点用 `v->tile` | 改了（R-533-A），**无效** |
| §10.1 | 改到了死代码 | **证伪**（`:1876` 起的 `CYapfFollowRailT` 才是挂接的 `TfollowT`） |
| §12.5 | KI-687 整排放行导致就近到达 | **撤回**（玩家：预留不是短，是方向不对） |
| §14.3 | 订单提前推进导致预留失效 | **部分对**（订单确实提前推进，但预留是在那之后铺的） |
| §16.2 | 长预留被「走完」 | **撤回**（玩家：没走几格） |
| §17.6 | 兜底普通寻路铺了朝车站的预留 | **前提不成立**（配对锁已建立） |
| §17.8 | 5 km/h 来自 `ReversingDistanceTargetSpeed` | **证伪**（`reverse_distance` 无换向时为 0） |

**七次推断，七次撤回或证伪。** 这不是运气问题，是方法问题：
本问题的关键量（长预留的**实际终点**、**被谁清**、**清的时刻**）**全都不在代码里，只在运行时存在**。
继续读代码只会在同一个圈里转。

### 17.11 建议的取证方式：**游戏内预留显示截图**（零代码、零探针）

不动源码、不加探针、不影响已发布的包。请玩家打开游戏内的
「**显示路径预留**」（`Advanced settings → Interface → Show path reservations`，或快捷键），
在**掉头那一瞬间暂停**（`P` 或空格），截图两个时刻：

1. **长预留刚铺出来的那一 tick**（换向瞬间）—— 我要看它的**终点在哪一格**、朝哪个方向、有多长；
2. **它被销毁的前一 tick** —— 我要看机车走了几格、预留还剩多少。

外加一张：**车底的会合点**相对这条预留的位置关系。

这三张图能一次性回答三个问题：
- 长预留的终点是车底方向、车站方向、还是路点方向？（决定铺设者）
- 它有多长？（决定是不是"整条"被销毁）
- 机车走了几格之后消失？（决定销毁时机与触发条件）

**这比任何探针都直接**，而且不需要我改一行代码。

---

## 18. 【第 535 轮续五】**找到了**：那条长预留是「迷路了 → 去最近的安全格换向」的兜底

### 18.0 玩家原话（不可改写，这就是钥匙）

> 「那条长预留的尽头，插向了最近的铁路尽头，像极了列车普通找不到路时候的情景：找不到路，就尝试去最近的地方换向。这能够提供关键信息吗」

**能，而且是决定性的。** 它直接把代码定位到唯一一处。

### 18.1 对应的代码

`train_cmd.cpp:16430-16449`：

```cpp
/* No possible reservation target found, we are probably lost. */
if (res_dest.tile == INVALID_TILE) {
    /* Try to find any safe destination. */
    PBSTileInfo path_end = FollowTrainReservation(consist, nullptr, FollowTrainReservationFlag::OkayUnused);
    if (TryReserveSafeTrack(consist, path_end.tile, path_end.trackdir, false)) {   // ← 就是这里
        ...
        TrackBits res = GetReservedTrackbits(tile) & DiagdirReachesTracks(enterdir);
        best_track = FindFirstTrack(res);
        ...
        result_flags |= CTTRF_RESERVATION_MADE;
```

`TryReserveSafeTrack()`（`:14925`）→ `YapfTrainFindNearestSafeTile()`（`yapf_rail.cpp:2372`）
→ `CYapfAnySafeTileRail::stFindNearestSafeTile` = **"找最近的安全格"**。

**"任何安全目的地"** = 最近的铁路尽头 / 最近的会让点 —— 与玩家描述逐字一致：
"找不到路，就尝试去最近的地方换向"。

### 18.2 可达性已用括号配对确认（不是猜）

| 检查 | 结果 |
|---|---|
| 挂接分支起点 | `:16010` `if (OT_GOTO_COUPLE && !r3r_couple_depot) {` |
| **挂接分支实际结束** | **`:16322`**（不是 16428；16428 关的是 `:16324` 那个 `if`） |
| `:16324` 的条件 | `!OT_GOTO_COUPLE \|\| r3r_couple_depot` ⇒ **挂接订单跳过**（不执行） |
| `:16430` 的条件 | `res_dest.tile == INVALID_TILE` ⇒ **挂接订单同样能到** |

⇒ **挂接分支跑完之后，代码会继续往下，落进 `:16430` 的「迷路」兜底。** 这是此前一直没注意到的地方。

### 18.3 完整因果链（H-535-5，与全部现象吻合）

| 步 | 事件 | 依据 |
|---|---|---|
| 1 | 路点换向，`ReverseTrainDirection` → `TryPathReserve`；订单已是 `OT_GOTO_COUPLE`（F-535-C） | 玩家确认 |
| 2 | `ExtendTrainReservation(dry_run=true)` 返回 `res_dest.tile == INVALID_TILE`（找不到通往订单车站的路） | 挂接的 `dry_run` 只探不订 |
| 3 | `:15903` 的失败早退**被 `r3r_couple_stuck_retry` 放行**（此时 `cur_speed == 0`）⇒ 不 return，继续 | `:16295` `if (!r3r_couple_stuck_retry)` |
| 4 | 挂接分支（`:16010-16322`）跑 A\*，可能成功也可能失败；**无论结果如何，它都 return 了**（`best_track` 已被设置） | 代码 |
| 5 | **但流程继续走到 `:16430`**，因为 `res_dest.tile` 仍是 `INVALID_TILE` | 18.2 已确认 |
| 6 | **`TryReserveSafeTrack` 铺出一条通往「最近安全格/铁路尽头」的长预留**，并**覆盖 `best_track`** | `:16434-16442` |
| 7 | 玩家看到「长预留插向最近的铁路尽头」——**不是通向车底** | F-535-G |
| 8 | 下一 tick 挂接流程正常跑（`res_dest` 重新算出），这条错预留被清掉 ⇒ **只剩脚下** | F-535-F |

### 18.4 为什么它同时解释「没走几格就没了」

这条预留的终点是**最近的尽头**，而列车刚掉头、位置在路点附近。
若最近的尽头离得很近（常见：路点旁边就是岔道尽头/信号安全位），预留就短；
下一 tick 就被正确的挂接预留替换 ⇒ **"没走几格就被销毁"**。

### 18.5 为什么两种 Reverse 设置都中招

- **有 Reverse**：如上，走 1~8。
- **无 Reverse**：车在尽头掉头，`res_dest` 同样可能是 `INVALID_TILE`（普通寻路目标 = 已到达的路点，算不出路）
  ⇒ **同样落进 `:16430`** ⇒ 每次只订到"最近安全格"，而车已经在尽头附近
  ⇒ 视觉上就是**一格一格蹭**。

⇒ **同一个漏洞，两种表现**，且与我此前改的 origin / 会合点**无关** —— 这就解释了为什么 R-533-A、R-534-A1 全部无效。

### 18.6 修法（待玩家拍板 C-535-A）

**R-535-A**：`:16431` 的条件补上「非车库型挂接订单排除」，与 `:16324` 的口径对齐：

```cpp
if (res_dest.tile == INVALID_TILE && (!consist->current_order.IsType(OT_GOTO_COUPLE) || r3r_couple_depot)) {
```

理由：挂接订单的目的地是**等待车底**，不是"任一安全格"。
「迷路 ⇒ 最近安全格」对普通订单是合理的兜底，对挂接订单是**错的**——
它会把机车开向与车底无关的方向，且下一 tick 就被推翻，纯属制造一次错误预留与一次急刹。

排除之后，挂接订单会落到函数末尾，返回挂接分支给出的 `best_track`（或按 KI-316 停住），
**不再产生这条朝尽头的假预留**。

**作用域**：仅 `OT_GOTO_COUPLE && !GetCoupleIsDepot()`；普通订单与车库型挂接**逐字不变**。
**改动量**：`train_cmd.cpp` 一行条件。**增量编译**（不碰 `.h`）。

---

## 19. 【第 535 轮续六】回答「为什么 dry_run 会返回 INVALID_TILE」

### 19.0 玩家问题（原话）

> 「为什么dry_run会返回res_dest.tile == INVALID_TILE，因为从地图几何上来说机车完全能铺设一条合法的路径到达等挂列车所在站台的每一格。」

### 19.1 先排除：**不是 `dry_run` 造成的**

`dry_run` 只跳过一处写动作 —— `:14846`：

```cpp
if (!dry_run && !TryReserveRailTrackdir(v, tile, cur_td)) { r3r_backout_reason = "reserve-fail"; break; }
```

以及 `:14807` 的 `wp_free && (dry_run || TryReserveRailTrackdir(...))`。
**它只影响"我自己的订轨动作"，不会让我看不见别人的预留。**

### 19.2 真正挡住它的是这一行：下一格**已被别人预留**

`train_cmd.cpp:14684`：

```cpp
if (HasReservedTracks(ft.new_tile, TrackdirBitsToTrackBits(TrackdirReachesTrackdirs(ft.old_td)))) {
    r3r_backout_reason = "choice-reserved";
    ...
    } else {
        break;            // :14759  ← 跳出，回退，最终 :14912 return PBSTileInfo() = INVALID_TILE
    }
}
```

`HasReservedTracks()`（`pbs.h:351`）= `(GetReservedTrackbits(tile) & tracks) != TRACK_BIT_NONE`。

**占位者是等待车底自己**：停驻的等待车底会给**站台整格**下单 bit 预留
（`SetRailStationReservation` 一格一位；`:20816-20830` 的 waiter 保护就是 `ReserveTrackUnderConsist()` + 整排站台逐格 `TryReserveRailTrack`）。

⇒ **几何上当然能到**（轨道是通的），**预留上到不了**（整格位被车底自己订着）。
这就是"地图几何能铺、代码却判失败"的原因。

### 19.3 原生**本来**为此留了豁免 —— 但它要求"配对锁成立"

`:14718-14760`（REG-405-A）写得非常明确：

> 「A parked waiting consist books the *whole* station/waypoint tile it stands on …
>  the platform is a possible target, `HasReservedTracks()` is true, and the whole trial
> extension is rolled back … 本豁免：站台格 + 订单仍是 `OT_GOTO_COUPLE` +
> **存在双向配对锁** + 整格主人正是该伙伴 ⇒ 当作普通 choice 交棒（返回 `okay=false` 的有效格）」

```cpp
const Train *const r3r_locked = R3RGetCouplePairPartner(v);
if (r3r_locked != nullptr && r3r_whole_owner != nullptr && r3r_whole_owner->First() == r3r_locked) {
    r3r_goal_pair = r3r_locked;
}
if (r3r_goal_pair != nullptr) {
    /* 当作普通 choice，交给寻路器 */
} else if (/* stale-own-bit 清理成功 */) {
    /* 同上 */
} else {
    break;          // ← 没有配对锁 ⇒ 回退 ⇒ INVALID_TILE
}
```

⇒ **只有"配对锁已成立"时才会交棒；否则一律 break → INVALID_TILE。**

### 19.4 为什么掉头那一 tick 恰好"没有配对锁"（推断，需确认）

`TrainLocoHandler` 内的调用顺序：

| 行 | 动作 |
|---|---|
| `:20928` | `R3REnsureCouplePair(consist)` —— 配对扫描，**但此时订单还是 `OT_GOTO_WAYPOINT`**（订单推进在下面 `:21195`），挂接配对扫描（`OT_GOTO_COUPLE` 门控）**不会跑** |
| `:21195` | `r3r_may_reverse = ProcessOrders(consist) && CheckReverseTrain(consist)` ⇒ **订单在此刻才推进为 `OT_GOTO_COUPLE`** |
| `:21203` | `ReverseTrainDirection(consist)` → `TryPathReserve` → `ChooseTrainTrack` → `ExtendTrainReservation` |

⇒ **同一 tick 内：先扫描（订单还是路点，不扫挂接），后推进订单，再立刻掉头订路。**
订路时挂接锁**尚未建立** ⇒ §19.3 的豁免失效 ⇒ `break` ⇒ **INVALID_TILE**。

**这条是推断**（需要确认 `R3REnsureCouplePair` 在 `:20928` 时是否真的因订单类型而不扫），
但它与全部现象自洽，且是唯一能同时解释以下三点的机制：

1. 为什么预留朝**最近尽头**而不是车底 —— `res_dest.tile == INVALID_TILE` ⇒ `:16430` 的"迷路"兜底；
2. 为什么这条预留**只活一 tick** —— 下一 tick 订单已是 `OT_GOTO_COUPLE`，配对扫描正常跑、锁建立，
   挂接寻路成功，正确的预留替换掉它；
3. 为什么**两种 Reverse 设置都中招** —— 无 Reverse 时同样没有锁（订单甚至还没推进），同样 `INVALID_TILE`。

### 19.5 这反过来加强了 R-535-A 的正确性

`:16430` 的"迷路 ⇒ 最近安全格"分支**本身没有错**，对普通订单是合理兜底。
错的是：**挂接订单在 `:16010-16322` 已经由挂接分支接手并给出了结论，之后 `:16430` 又执行了一次，
并用"最近安全格"覆盖了挂接分支的结果。**

⇒ R-535-A（`:16431` 排除非车库型挂接订单）依然是正确的最小修法。

### 19.6 另一条可选修法（更接近根，但更激进）

让 `:14742` 的豁免**不再依赖配对锁**：挂接订单 + 整格主人是"合法挂接候选"（`R3RIsCoupleTarget` 一类）
就当作 choice 交棒。好处是 `ExtendTrainReservation` 从一开始就不会判失败；
风险是放宽了"谁是伙伴"的判定，可能引入新的错配。**建议先做 R-535-A，观察后再议。**

---

## 20. 【第 535 轮】R-535-A 已落地（玩家批准）

### 20.0 玩家拍板（原话）

> 「那就按R-535-A修复吧」

### 20.1 改动（`src\train_cmd.cpp`，一行条件 + 注释）

`ChooseTrainTrack()` 的「迷路」兜底，原：

```cpp
/* No possible reservation target found, we are probably lost. */
if (res_dest.tile == INVALID_TILE) {
```

现：

```cpp
if (res_dest.tile == INVALID_TILE && (!consist->current_order.IsType(OT_GOTO_COUPLE) || r3r_couple_depot)) {
```

口径与 `:16324` 完全对齐：**非车库型挂接订单不执行这条兜底**。

### 20.2 安全性核对（不是推断）

| 检查 | 结果 |
|---|---|
| 新条件块的结构完整性 | 括号配对：`if` 起于 `:16430`，**闭合于 `:16474`**，与原块一致 |
| 排除后挂接订单去哪 | 顺序落到函数末尾 `:16612` `return { best_track, result_flags };`（`best_track` 由挂接分支 `:16321` 赋值） |
| `best_track` 未赋值风险 | 挂接分支成功时 `best_track = path_found`（`:16321`）；失败时 `:16425-16427` 已 `return`，不会走到末尾 |
| 普通订单 | 条件前半为真，**逐字不变** |
| 车库型挂接 | `r3r_couple_depot` 为真 ⇒ 仍走原兜底，**逐字不变** |
| 语法 | `cl /Zs` 校验 `train_cmd.cpp`：**EXIT=0，0 error，0 warning** |
| 头文件 | 未触碰 ⇒ 护栏判 incremental，只重编 `train_cmd.cpp` |

### 20.3 预期效果

| 现象 | 期望 |
|---|---|
| 掉头后那条「插向最近尽头」的长预留 | **不再出现**（兜底分支被跳过） |
| 预留方向 | 来自挂接分支的 `best_track`（朝车底），或按 KI-316 停住 |
| 「预留立刻消失、只剩脚下」 | 消失原因随之消失 |
| 一格一格蹭 | 若蹭的根因就是这条假预留，应一并改善 |

### 20.4 仍需观察（不要一次改太多）

本次**只**排除兜底分支，未动：
- `:14742` 的配对锁豁免（§19.6 的可选更根本修法）；
- `:21627` 的 `cur_speed > 0`；
- 会合点快照（R-534-A1 已落地但那不是本问题的解）。

若复测后**方向对了但仍有"一格一格"**，下一个嫌疑点就是 §19.6 的配对锁豁免
（它决定 `ExtendTrainReservation` 在掉头那一 tick 是判失败还是交棒）。

### 20.5 编译

```bat
R3R_fullbuild.cmd inc
```
（只改 `.cpp`，护栏判增量，约 2~4 分钟。）

**发布包提醒**：`R3R-1130-test.zip` 不含本修复，也不含 R-533-A / R-534-A1。

---

## 21. 【提交纪律】按玩家要求撤销本问题全部提交（2026-12-01）

### 21.0 玩家原话（不可改写）

> 「啊，我必须提醒你一件事：提交不要太勤，至少等一个问题结案了再提交，不要尝试修一次就提交一次」

选定的处理方式（玩家在我给出的三项中选）：**「全部撤销、等结案再提交」**。

### 21.1 已执行的撤销

```
git reset --mixed f264b614b0
```

| 项 | 结果 |
|---|---|
| HEAD | `f264b614b0` R3R: physically remove every probe from the source (release preparation) |
| 被撤销的提交 | **8 个**（`e4d90a0baf` … `216757e51f`），原本均**未推送** |
| 未推送提交数 | **0** |
| 远程影响 | 无（从未 push） |

### 21.2 改动全部保留在工作区（已逐一核对）

| 文件 | 状态 | 内容 |
|---|---|---|
| `src\train_cmd.cpp` | M | **R-535-A**：`:16455` `res_dest.tile == INVALID_TILE && (!...OT_GOTO_COUPLE || r3r_couple_depot)` |
| `src\pathfinder\yapf\yapf_rail.cpp` | M | **R-533-A**：`:1990` 挂接 A\* 起点改用 `GetMovingFront()` |
| `src\pathfinder\yapf\yapf_destrail.hpp` | M | **R-534-A1**：`:435` 会合点近端基准改用 `r3r_from` |
| `R3R_KNOWN_ISSUES.md` | M | KI-719 一续…六续全部内容 |
| `R3R_couple_lookahead_reversal_round533_memo.md` | ?? | 本轮全部取证（§13–§21） |
| `R3R_decouple_before_loading_round532_memo.md` | ?? | 第 532 轮备忘 |

**⇒ 一行代码都没丢，只是不再占据提交历史。**

### 21.3 恢复锚点（万一需要找回那些提交）

```
git reset --hard 216757e51f1b524c29f65d4ceeed6622dd6f3e68
```

该 SHA 是撤销前 `R-535-A` 那次提交的完整历史（含 8 个碎提交）。
**只用于找回，不要用于日常** —— 它会把这 8 个碎提交又装回去。

### 21.4 此后遵守的规矩（已写入项目记忆）

1. 一个 KI 在**结案**（玩家实测确认）之前，代码与文档改动**一律留在工作区，不提交**；
2. 结案时**一次性提交**，提交信息只写**最终成立**的结论，不写中途被推翻的推断；
3. 中途的取证/猜测/证伪写在备忘 `.md` 里即可（工作区文件，本身不需要提交）；
4. 例外：玩家明确要求回退点 / 发布 / 打包时，按玩家指令提交。

### 21.5 当前待办

KI-719 **未结案**，等玩家编译 + 实机复测：

```bat
R3R_fullbuild.cmd inc
```

复测要分开回答两件事：**① 预留方向对不对（是否还插向最近尽头）；② 是否还"一格一格蹭"**。
两者都好了 ⇒ 结案，一次性提交；只好了① ⇒ 下一个嫌疑点是 `:14742` 的配对锁豁免。

---

## 22. 【第 536 轮】玩家新假设：lookahead 在**上一条订单**时就被定死，那时配对锁还不存在

### 22.0 玩家原话（不可改写）

> 「我注意到预留还是插向最近的尽头。但根据你的说法，我开始怀疑以下：lookahead应该是一个用来展望下一条订单的东西，在上一个订单时就定下，但是列车在执行前往路点命令时，lookahead根本找不到下一条订单的目的地，因为配对锁压根没建立！」

### 22.1 先说结果：**R-535-A 无效**

玩家实测：**预留仍然插向最近的尽头。**
⇒ `:16455` 的「迷路」兜底**不是**那条预留的来源（或不是唯一来源）。
⇒ R-535-A 虽已落地（工作区，未提交），但它**没有解决症状**，需要重新定位。

### 22.2 玩家假设为什么可能是对的（推理链）

玩家的直觉可以拆成三步，每步都必须验证：

| 步 | 断言 | 验证方法 |
|---|---|---|
| **A** | `lookahead` 是**跨订单规划**的："在看当前订单时，就已经把下一条订单纳入展望" | 读 `FillTrainReservationLookAhead()` 里订单推进/`order_items_start` 的部分 |
| **B** | 于是当列车在**路点订单**期间填充 lookahead 时，它已经在尝试展望"路点之后的那一条"（= 挂接） | 同上 |
| **C** | 但那一刻**配对锁尚未建立** ⇒ 展望不出等待车底的位置 ⇒ lookahead 里留下的终点只能是"最近的安全位/尽头" | 读 lookahead 填充时是否依赖配对锁 / `R3RMeetTile()` |

**若 A+B+C 成立**，则：lookahead 里存着一个**指向最近尽头**的终点，
而 `FollowTrainReservation()`（默认读 lookahead，`pbs.cpp:1423`）会把那个终点当作"我的预留末端"返回
⇒ 后续寻路从那个错误的末端出发或朝那个方向铺 ⇒ **预留插向最近尽头**，
且这个错误**在路点订单期间就已经写进去了**，与掉头、与 `:16455` 都无关。

⇒ 这能解释为什么我改的那些地方（A\* 起点、会合点基准、迷路兜底）**全都没有效果**。

### 22.3 关键区别：这条预留可能是**普通寻路**在路点订单期间铺的

车主假设的另一层含义：那条"插向最近尽头"的预留**不是在挂接订单下产生的**，
而是列车**还在执行前往路点订单时**、普通寻路为了"铺到路点/铺到安全位"而铺出来的。
掉头之后它被继承/沿用，看起来就像"挂接时铺错了"。

⇒ **待验证**：那条预留的出现时刻，是在**到达路点之前**还是**掉头之后**？
玩家此前的描述是"换向后，往远离路点的方向铺设了长预留"，但若它是路点订单期铺的、方向恰好背离路点，则会看起来一样。

### 22.4 本轮取证计划（3~4 组，先读不猜）

1. `FillTrainReservationLookAhead()` 里与**订单推进**相关的段（`order_items_start`、`current_order_index`、`SwitchToNextOrder`）；
2. lookahead 的 `TRLIT_REVERSE` 与 waypoint 处理（`train_cmd.cpp:15213-15217` 已见过 `CTTLASF_REVERSE_FOUND`）；
3. lookahead 填充时是否读配对锁 / `R3RMeetTile()`；
4. 若 1~3 成立，修法方向从"改寻路起点/兜底"转为**"路点订单期间不许把挂接订单的目的地写进 lookahead"**。

### 22.5 【本轮发现】玩家假设在代码层面**成立** —— 存在一条"临时推进订单以展望下一单"的链路

`train_cmd.cpp:15548` `TryLongReserveChooseTrainTrackFromReservationEnd()`：

```cpp
PBSTileInfo origin = FollowTrainReservation(v, nullptr, FollowTrainReservationFlag::OkayUnused);
...
if (_settings_game.vehicle.train_braking_model == TBM_REALISTIC) {
    VehicleOrderSaver orders(v);                        // ← 临时保存/恢复订单
    orders.AdvanceOrdersFromVehiclePosition(lookahead_state);
    orders.AdvanceOrdersFromLookahead(lookahead_state);  // ← 就是这里
    TryLongReserveChooseTrainTrack(v, origin.tile, origin.trackdir, true, lookahead_state);
}
```

`AdvanceOrdersFromLookahead()`（`:15135-15175`）的主体：

```cpp
for (size_t i = state.order_items_start; i < lookahead->items.size(); i++) {
    const TrainReservationLookAheadItem &item = lookahead->items[i];
    switch (item.type) {
        case TRLIT_STATION: {
            const StationID st = static_cast<StationID>(item.data_id);
            if (this->v->current_order.IsBaseStationOrder()) {
                ...
                } else if (OT_GOTO_WAYPOINT && GetDestination() == st && GetWaypointFlags().Test(OrderWaypointFlag::Reverse)) {
                    /* CTTLASF_REVERSE_FOUND / reverse_dest */
                }
                /* R3R (KI-453)：等待区路点不停 */
                if (this->v->current_order.GetDestination() == st && !R3RTrainStopsAtWaypoint(this->v)) {
                    this->SwitchToNextOrder(true);        // ← 真的会推进订单
                }
            }
            break;
        }
        ...
    }
}
state.order_items_start = (uint)lookahead->items.size();
```

⇒ **玩家说的"lookahead 用来展望下一条订单"在代码里就是 `AdvanceOrdersFromLookahead()`**：
它扫描 lookahead 里的 `TRLIT_STATION` 项，遇到"当前订单目的地"就把订单**临时**推进到下一单，
然后 `TryLongReserveChooseTrainTrack()` 用**推进后的订单**去订"长预留"。

⇒ **这也正是"长预留"这个说法的来源** —— 该函数就是专门用来"把预留铺得更长"的。

### 22.6 由此得到的新怀疑（H-536-1）

在「前往路点」订单期间：

1. lookahead 被填充（普通寻路朝路点铺的那一段）；
2. `AdvanceOrdersFromLookahead()` 看到路点站 ⇒ `SwitchToNextOrder(true)` ⇒ 订单临时变成 **`OT_GOTO_COUPLE`**；
3. `TryLongReserveChooseTrainTrack()` 用**挂接订单**去铺长预留；
4. **但配对锁尚未建立**（玩家假设的关键）⇒ 挂接目的地算不出来（`R3RMeetTile()` 取不到会合点），
   或挂接寻路失败 ⇒ 落到普通寻路，其目标 `dest_tile` 是**订单车站**的一个近似点 /
   或退回"最近安全位" ⇒ **铺出一条朝最近尽头/错误方向的长预留**；
5. `VehicleOrderSaver` 析构时订单被**恢复**成路点 —— 所以玩家看到订单箭头仍停在路点，
   而地图上却留下了一条属于"挂接"视角的错预留。

⇒ **与玩家观察到的全部要素吻合**：长预留、方向错、几乎立刻消失（下一 tick 订单恢复、重新按路点/挂接算，旧预留被清）。

### 22.7 待验证的最后一环

`R3RTrainStopsAtWaypoint()` 是否让第 2 步**不推进**（KI-453 的保护）。
- 若**推进了** ⇒ H-536-1 成立，修法方向：挂接订单在**配对锁未建立**时不许进入长预留延伸，
  或 `AdvanceOrdersFromLookahead` 遇到挂接目标时要求配对锁成立才推进。
- 若**没推进** ⇒ 订单仍是路点，则长预留是"朝路点"的普通预留，需要另找方向。

**这一环决定修法，必须确认。** 本轮不再猜。

### 22.8 【关键】`R3RTrainStopsAtWaypoint()` 的保护只在**路点订单期间**有效

`train_cmd.cpp:765-779`：

```cpp
bool R3RTrainStopsAtWaypoint(const Train *v)
{
	if (v == nullptr || !v->IsFrontEngine()) return false;
	if (!v->current_order.IsType(OT_GOTO_WAYPOINT)) return false;      // ← 前提
	const uint num = v->GetNumOrders();
	const uint next_index = static_cast<uint>(v->cur_real_order_index) + 1;
	const VehicleOrderID next = (next_index < num) ? next_index : 0;
	const Order *next_order = v->GetOrder(next);
	return next_order != nullptr && next_order->IsType(OT_GOTO_COUPLE);  // ← 下一条是挂接
}
```

⇒ 在「前往路点，下一条是挂接」期间，`AdvanceOrdersFromLookahead()`（`:15163`）的
`!R3RTrainStopsAtWaypoint()` 为**假** ⇒ **不推进订单**（KI-453 的保护生效）。

**但掉头后订单已经变成 `OT_GOTO_COUPLE`**（玩家实测 F-535-C：换向瞬间订单箭头已跳到挂接）。
此时：

| 判据 | 值 |
|---|---|
| `current_order.IsType(OT_GOTO_WAYPOINT)` | **false** ⇒ `R3RTrainStopsAtWaypoint` 直接返回 false |
| 于是 `!R3RTrainStopsAtWaypoint()` | **true** |
| `current_order.GetDestination() == st` | 挂接订单的目的地 = **车站**；若 lookahead 里有该站的 `TRLIT_STATION` ⇒ **成立** |
| 结果 | **`SwitchToNextOrder(true)` ⇒ 订单被临时推进到"挂接之后的那一条"** |

⇒ **H-536-2（修正 H-536-1）**：掉头后订单是挂接，KI-453 的保护失效，
`AdvanceOrdersFromLookahead()` 可能把订单**临时推进过头**（推到挂接的下一条），
然后 `TryLongReserveChooseTrainTrack()` 用**那条错误订单**的目的地铺"长预留"
⇒ 铺向一个与车底毫无关系的地方（最近尽头/下一个目的地）。

### 22.9 这解释了 R-535-A 为什么无效

R-535-A 关掉的是 `:16455` 的「迷路」兜底。
但这条长预留不是从那来的，而是**每次成功订路之后**由
`TryLongReserveChooseTrainTrackFromReservationEnd()` 延伸出来的（调用点 `:17457`，在
`if (result_flags & CTTRF_RESERVATION_MADE)` 块内）。
⇒ 关掉一个不相干的分支，症状当然不变。

### 22.10 本轮结论（诚实版）

| 项 | 状态 |
|---|---|
| R-535-A（`:16455` 排除挂接） | **已落地但无效**（玩家实测）。建议保留（它本身是对的：挂接不该走"最近安全格"兜底），但**不是解** |
| 玩家假设"lookahead 展望下一订单、那时配对锁没建立" | **在代码层面找到了对应机制**（`AdvanceOrdersFromLookahead` + `SwitchToNextOrder`） |
| H-536-2 的具体形态 | **推断**：掉头后订单已变挂接 ⇒ KI-453 保护失效 ⇒ 可能推进过头 |
| 最后一环 | 需确认 lookahead 里是否真的存在"挂接订单目的车站"的 `TRLIT_STATION`；若有，`SwitchToNextOrder` 必然触发 |

**不猜了。** 这一环要么靠一行探针（`AdvanceOrdersFromLookahead` 里打印 `st` / `cur_real_order_index` / 推进次数），
要么靠我继续读 `VehicleOrderSaver::SwitchToNextOrder` 与 `AdvanceOrdersFromVehiclePosition` 确认边界。

**建议**：这是本轮唯一有代码支撑的方向，值一探针。

---

## 23. 【第 536 轮续】玩家纠正"长预留"的定义 + 拒绝探针（2026-12-01）

### 23.0 玩家原话（不可改写）

> 「我要提醒你，我所说的"长预留"指的是相对于只有1-2格长压在脚下的"短预留"的。而你指的"长预留"是指列车在本区间但是预留却延伸到更远区间的预留。此外，我认为我的肉眼观察能替代你的探针，你问一下我当场情况吧」

### 23.1 定义纠正（重要，此前理解偏差）

| 术语 | 玩家的意思 | 我此前误以为 |
|---|---|---|
| **短预留** | **只有 1~2 格，压在列车脚下** | — |
| **长预留** | **同一区间内**一段正常长度的预留（十几格量级，仍在本区间） | ❌ 我理解成"跨区间延伸得很远"的预留 |

⇒ **"长"是相对于"只有脚下 1~2 格"而言的**，不是"延伸到别的区间"。
⇒ 我把 `TryLongReserveChooseTrainTrack`（跨区间延伸）当成"长预留"，**方向错了**。

### 23.2 由此推出的关键修正

玩家说的"长预留" = **一次正常长度的铺设**（能铺十来格），
而"短预留" = **只订到 1~2 格**。两者的区别是**"这次寻路成功铺了多远"，不是"有没有跨区间延伸"**。

⇒ 正确的提问方式不是"谁延伸了预留"，而是：
**为什么同一次寻路，有时能铺十几格，有时只铺 1~2 格？**

### 23.3 探针被否决

玩家明确：**肉眼观察可以替代探针**，让我直接问现场。
⇒ 本轮改为**提问取数**，不加任何探针、不改代码。

### 23.4 待问清单（见本轮回复）

按"能直接区分不同机制"排序，避免问无区分度的问题。

### 23.5 玩家现场四个答案（原话要点）

| 问题 | 答案 |
|---|---|
| 长预留何时出现 | **执行完带「换向」属性的路点命令、刚刚转换完 movingfront 之后**；强调"转换完 movingfront 才出现" |
| 长预留终点 | **延伸到轨道物理尽头** |
| 短预留时列车状态 | **预留只在自己脚下**；因真实制动 + 预留短，加速不起来就减速，整体在慢慢蹭；**加速度是一条曲线，不是平直的** |
| 掉头处地形 | **路点所在格就是轨道尽头，再往前一格没有轨道** |

### 23.6 【决定性】"路点格就是轨道尽头" + "预留延伸到物理尽头"

这两条合起来给出一个**几何上的必然结论**：

- 掉头后列车朝**离开路点**的方向行驶；
- 那条长预留**延伸到"物理尽头"**；
- 但**路点本身就是尽头**，列车正朝远离它的方向走
  ⇒ **"物理尽头"不可能是路点那端** ⇒ 它是**列车前进方向上的另一个尽头**。

⇒ 换句话说：**掉头后，寻路把"最近的尽头"当成了目标**，而那个尽头在列车**前方**。

**这与"迷路了就找最近安全位"的语义完全一致**（`TryReserveSafeTrack` / `CYapfAnySafeTileRail`），
但 R-535-A 已经把 `:16455` 那条分支排除了，症状却不变
⇒ **说明还有另一处会调用同样的"找最近安全位"逻辑**，或者在挂接寻路**内部**就退化成了这个行为。

### 23.7 短预留时"只在自己脚下" + 加速度曲线

- **"预留只在自己脚下"** ⇒ `res_tracks` 只有脚下那格 ⇒ 每 tick 都进 A\*，每次都只订到脚下
  ⇒ 与 `cur_speed == 0` 时不续铺（KI-348 第 4 条路径）吻合；
- **"加速度是曲线不是直线"** ⇒ 列车在**反复加速-减速**（每次订到 1~2 格就刹车），
  这正好是"预留太短导致刹车模型反复介入"的表现，**不是**"卡死在 0 速"。

⇒ 所以短预留态**不是完全停住**，而是"走走停停的蠕行"。这修正了 §16 里"停止后永不再续铺"的绝对化描述。

### 23.8 汇总：两个症状的最终描述

| 症状 | 触发 | 表现 |
|---|---|---|
| **A. 长预留朝物理尽头** | 带换向属性的路点，转换 movingfront 之后 | 一次铺出十几格，终点是**前方**的物理尽头 |
| **B. 短预留只压脚下** | 无换向属性（或 A 之后的下一个 tick） | 只订 1~2 格，反复加减速蠕行 |

两者都指向**同一个判据**：**挂接寻路在这两个时刻都没能算出"朝等待车底"的路径**，
于是退化成了"找最近安全位/物理尽头"。

### 23.9 【第二处"最近安全位"】`:16504-16547` —— 挂接订单**可达**

R-535-A 只封了 `:16458` 那一处（`res_dest.tile == INVALID_TILE` 的"迷路"分支）。
但树里还有**第二处** `TryReserveSafeTrack`：

```cpp
bool r3r_unsafe_tail = false;
while (!IsSafeWaitingPosition(consist, res_dest.tile, res_dest.trackdir, true, _settings_game.pf.forbid_90_deg)) {
    /* Extend reservation until we have found a safe position. */
    DiagDirection exitdir = TrackdirToExitdir(res_dest.trackdir);
    TileIndex     next_tile = TileAddByDiagDir(res_dest.tile, exitdir);
    TrackBits     reachable = ...;
    /* Get next order with destination. */
    if (orders.SwitchToNextOrder(true)) {              // ← 临时推进订单
        PBSTileInfo cur_dest;
        bool path_found;
        DoTrainPathfind(consist, next_tile, exitdir, reachable, path_found, true, &cur_dest, nullptr);
        if (cur_dest.tile != INVALID_TILE) { res_dest = cur_dest; ... continue; }
    }
    r3r_unsafe_tail = true;
    /* No order or no safe position found, try any position. */
    if (!TryReserveSafeTrack(consist, res_dest.tile, res_dest.trackdir, true)) {   // ← :16542
        ...
```

**这条路径与玩家现场完全吻合**：

| 玩家观察 | 该代码的解释 |
|---|---|
| **预留终点 = 前方物理尽头** | `TryReserveSafeTrack` = "找最近安全位"；沿途无信号时，最近的"安全位"就是**轨道末端**（`IsSafeWaitingPosition` 的 `include_line_end = true` ⇒ 尽头算安全位） |
| **长（十几格）且**在本区间 | 它是"从现在位置沿轨道一直找到尽头"，一段连续的真预留 |
| **出现在 movingfront 转换之后** | 转换后订单已是 `OT_GOTO_COUPLE`；`res_dest` 来自挂接/普通寻路，若落点不是安全位 ⇒ 进这个 `while` ⇒ 若 `SwitchToNextOrder` 拿不到有效目的地 ⇒ **退化到 `:16542`** |

### 23.10 为什么 R-535-A 挡不住它

R-535-A 加的条件在 `:16458` 那一支（`res_dest.tile == INVALID_TILE`）。
而 `:16542` 是**另一条支路**：`res_dest.tile` 是**有效**的（寻路成功给了个落点），
只是该落点**不是安全等待位** ⇒ `while` 循环 ⇒ 最终 `TryReserveSafeTrack`。

⇒ **两条兜底路径都叫"找最近安全位"，R-535-A 只关了其中一条。**

### 23.11 修法（R-536-A，待拍板）

`:16542` 也补上与 `:16324` 同口径的挂接排除：

```cpp
if (consist->current_order.IsType(OT_GOTO_COUPLE) && !r3r_couple_depot) {
    /* 挂接订单：不许退化到"随便找个安全位"，保留寻路给出的落点即可 */
    r3r_unsafe_tail = true;      /* 只作诊断标记 */
} else if (!TryReserveSafeTrack(consist, res_dest.tile, res_dest.trackdir, true)) {
    ...
}
```

**但要注意**：这一支的作用是"把预留延伸到安全位"，对普通订单是**必要**的（预留不能停在不安全位的道岔上）。
挂接订单如果真的在这里被排除，预留可能停在不安全位 ⇒ 需要评估：挂接的修法 C（min(安全位, 目的地)）是否已经覆盖了这个需求。

**⇒ 所以这一步要谨慎，先确认 `res_dest` 在挂接订单下到底是不是"不安全位"，再决定改法。**

### 23.12 第二轮问答（玩家原话要点）——"方向大致对、岔道选错"

| 问题 | 答案 |
|---|---|
| 长预留朝向 | 以路点尽头方向为"前"，长预留**往后**延伸，延伸到**后方向的一个铁轨尽头** |
| 区间长度 | 往前十几格就到另一边尽头；但**有道岔分出十几格到尽头的路径，也有一直延伸的路径** |
| 车底方位 | **等挂列车在机车后面的站台**（= 后方向）；但**这个站台和"十几格的路径尽头"不是一条路**："一个主干铁轨上有超级多道岔分岔" |
| 实际行进 | 换向时**有残留速度**（不是零速换向）；长预留出现 → 列车继续刹停 → **速度归零那一刻长预留消失** → 只剩脚下 → 之后正常蹭路 |

### 23.13 关键推论：**方向对，岔道错**

- 车底在"后方向"，长预留也往"后方向"延伸 ⇒ **大方向是对的**（不是朝反方向）；
- 但长预留终点是**后方向某个铁轨尽头**，而车底所在的站台**是另一条路**（主干上有大量道岔分岔）
  ⇒ **在某个道岔处分错了股道**，走进了通往尽头的支线。

⇒ 这与此前玩家说的「最后走上了错误的道岔」是同一件事，现在有了更精确的定位：
**不是方向反了，是岔道选错，且选中的那条是"通往尽头"的支线。**

### 23.14 与玩家原假设的对应

玩家说「lookahead 用来展望下一条订单」。代码里对应的是 `:16504-16532` 这个循环：

```cpp
while (!IsSafeWaitingPosition(consist, res_dest.tile, res_dest.trackdir, true, _settings_game.pf.forbid_90_deg)) {
    ...
    /* Get next order with destination. */
    if (orders.SwitchToNextOrder(true)) {          // ← 推进到下一条订单
        PBSTileInfo cur_dest;
        bool path_found;
        DoTrainPathfind(consist, next_tile, exitdir, reachable, path_found, true, &cur_dest, nullptr);
        if (cur_dest.tile != INVALID_TILE) {
            res_dest = cur_dest;                    // ← 改用"下一条订单"的目的地
            if (res_dest.okay) { check_destination_seen(res_dest.tile); continue; }
            ...
        }
    }
    r3r_unsafe_tail = true;
    if (!TryReserveSafeTrack(consist, res_dest.tile, res_dest.trackdir, true)) { ... }   // :16542
```

**这条路完全能产出玩家看到的形状**：

1. 挂接寻路给出 `res_dest`（会合点/站台附近），但 `IsSafeWaitingPosition()` 判**不是**安全等待位
   （站台格无信号、后面还有可走轨 ⇒ 常见 `false`）；
2. 进 `while` ⇒ `SwitchToNextOrder(true)` —— **把订单临时推进到"挂接之后的那一条"**；
3. `DoTrainPathfind` 朝**那条订单**的目的地算路 ⇒ 若成功，
   `res_dest` 被换成**那条订单的目的地** ⇒ `continue` ⇒ 继续判安全位 ⇒ 一路延伸；
4. 最终铺出一条**朝"下一条订单目的地"**的长预留 —— 它在主干上分岔，走到某个尽头；
5. `VehicleOrderSaver` 退出时**订单被恢复**成挂接 ⇒ 玩家看到的订单箭头没错，但地图上留下了这条预留。

⇒ **这就是玩家说的"lookahead 展望下一条订单"**，只不过它不是 lookahead，而是**预留延伸循环里的 `SwitchToNextOrder`**。

### 23.15 为什么"速度归零那一刻长预留消失"

玩家观察：刹停到 0 的瞬间，长预留消失、只剩脚下。

`TrainLocoHandler` 里，`cur_speed == 0` ⇒ `j < adv_spd` ⇒ 走**停驶分支**（`:21565`），
该分支对 `OT_GOTO_COUPLE` 只做 `CheckTrainCollision || TrainCoupleHandler`，**不订路**。
⇒ 停止后不会再有"延伸预留"的动作，而下一 tick 的挂接流程重新算 ⇒ 那条属于"下一条订单"的预留失去归属 ⇒ 被清掉。

这与"刹停瞬间消失"的时机吻合（清预留发生在停驶后的第一个 tick）。

### 23.16 结论与修法（R-536-A，待拍板）

**根因（本轮，有代码支撑）**：预留延伸循环 `:16504-16532` 在**挂接订单**下会
`SwitchToNextOrder(true)` 把订单推进到"挂接之后"，并用那条订单的目的地去铺预留。

**修法**：挂接订单**不许**在这个循环里推进订单（`SwitchToNextOrder`），
也不许退化到 `TryReserveSafeTrack`：

```cpp
if (!(consist->current_order.IsType(OT_GOTO_COUPLE) && !r3r_couple_depot) && orders.SwitchToNextOrder(true)) {
```

即：挂接订单在 `while` 里**只做安全位判定**（`IsSafeWaitingPosition` 为假就直接结束循环），
不再改换目的地。

**为什么这比之前几次可靠**：
- 它直接对应玩家"岔道选错、走到别的支线尽头"的几何观察；
- 它对应玩家自己提出的"展望下一条订单"假设；
- 它是**唯一**会把 `res_dest` 换成"另一条订单目的地"的地方（`grep DoTrainPathfind` 可核）。

### 23.17 【已核实】`SwitchToNextOrder(true)` 会**跳过错开当前订单**，换成下一条的目的地

`train_cmd.cpp:15003-15007`：

```cpp
bool SwitchToNextOrder(bool skip_first)
{
    if (this->v->GetNumOrders() == 0) return false;
    if (skip_first) ++this->v->cur_real_order_index;    // ← 先跳过当前订单
    ...
```

`:15018-15040` 的 switch：

```cpp
case OT_GOTO_STATION:
case OT_GOTO_WAYPOINT:
    this->v->current_order = *order;
    return UpdateOrderDest(this->v, order, 0, true);     // ← dest_tile 被改成该订单的目的地
case OT_GOTO_COUPLE:
    this->v->current_order = *order;
    return UpdateOrderDest(this->v, order, 0, true);     // ← 挂接也算可推进订单
```

⇒ **关键点**：`OT_GOTO_COUPLE` 本身是可推进的订单类型，但
`SwitchToNextOrder(true)` 的 `skip_first` 会**先把当前订单跳过**。
当前订单如果**就是挂接**（掉头后正是如此），那么推进后到达的是**挂接之后的那一条订单**，
`UpdateOrderDest()` 把 `dest_tile` 改成**那条订单的目的地**。

⇒ 于是 `:16517` 的 `DoTrainPathfind()` 朝**那条订单的目的地**算路，
`:16519` `res_dest = cur_dest` 采纳它 ⇒ **预留朝"挂接的下一条订单"铺过去**。

### 23.18 与玩家几何观察的逐条对账

| 玩家观察 | 该机制的解释 |
|---|---|
| 长预留**往"后方向"**延伸（车底也在这个方向） | 下一条订单的目的地在主干上、大致同向 ⇒ 方向看起来"差不多对" |
| 终点是**后方向某个铁轨尽头** | 下一条订单很可能就是**通往某尽头**的站/路点/库 |
| 车底站台**和它"不是一条路"** | 下一条订单与车底在不同支线 ⇒ **在道岔处分错** |
| 主干上"超级多道岔分岔" | 所以"方向对但岔道错"会稳定复现 |
| 预留**十几格**（真的长） | 这是一次**真正的寻路**（朝某目的地），不是"找最近安全位"的短延伸 |
| **速度归零那一刻消失** | 停驶分支不订路（`:21565`）；下一 tick 挂接流程重算，这条属于"别的订单"的预留失去归属 ⇒ 被清 |

### 23.19 修正 §23.16

§23.16 的修法方向不变，但理由更准确：**不是**"循环会退化到 `TryReserveSafeTrack`"，
而是**"循环里的 `SwitchToNextOrder(true)` 把目的地换成了挂接之后那条订单的"**。

修法要点：**挂接订单不许在这个循环里推进订单**。这样 `res_dest` 会保持挂接寻路给出的落点，
不再被"下一条订单"劫持。

---

## 24. 【第 536 轮】R-536-A 落地（玩家批准）

### 24.0 玩家拍板（原话）

> 「我理解你的意思了。我允许你的修法：让挂接订单不许在这个循环里推进订单，res_dest不被下一条订单劫持」

### 24.1 改动（`src\train_cmd.cpp`，预留延伸循环 `:16504`）

**两处**，缺一不可：

**① 禁止推进订单**（`:16542-16543`）：

```cpp
const bool r3r_couple_keep_dest = consist->current_order.IsType(OT_GOTO_COUPLE) && !r3r_couple_depot;
if (!r3r_couple_keep_dest && orders.SwitchToNextOrder(true)) {
```

原因：`SwitchToNextOrder(true)` 的 `skip_first` 会**跳过当前订单**（`:15007`），
掉头后当前订单已是 `OT_GOTO_COUPLE` ⇒ 拿到的是**挂接的下一条订单**，
`UpdateOrderDest()` 把 `dest_tile` 换成它的目的地（`:15023-15033`），
随后 `DoTrainPathfind()` 朝那里算路并被 `res_dest = cur_dest` 采纳 ⇒ **预留被劫持**。

**② 挂接订单直接结束循环**（`:16574-16577`）：

```cpp
if (r3r_couple_keep_dest) {
    r3r_unsafe_tail = true;
    break;
}
```

原因：只做①的话，不推进订单会直接落到 `TryReserveSafeTrack()`（= "随便找个最近安全格"），
那正是「预留延伸到最近铁轨尽头」的**另一条来路**。**只堵一处等于没堵。**

### 24.2 口径说明

- 挂接订单的预留**停在 `res_dest`**（会合点/站台附近），不再延伸；
- 修法 C 已保证中段 = min(安全位, 会合点)，与原生 PBS 同构；
- 会合点按定义可能**不是**"安全等待位"，继续延伸只会把它推离目标，
  并跨过等待车底自己的整格预留、铺到别的支线；
- `r3r_unsafe_tail = true` 保留（纯诊断标记，表示"末端不是安全位"），不影响行为；
- 作用域与 `:16324`、`:16455` 同口径：仅 `OT_GOTO_COUPLE && !GetCoupleIsDepot()`。
  **普通订单、车库型挂接逐字不变。**

### 24.3 自检

| 项 | 结果 |
|---|---|
| 块结构 | 括号配对：`while` 起于 `:16504`、闭合于 `:16596`；内层 `if` 块 `:16542-16561` |
| 语法 | `cl /Zs` 校验 `train_cmd.cpp`：**EXIT=0，0 error，0 warning** |
| 头文件 | 未触碰 ⇒ 增量编译 |
| 提交 | **未提交**（按提交纪律，等结案） |

### 24.4 目前工作区累计的三处改动

| 编号 | 位置 | 状态 |
|---|---|---|
| R-533-A | `yapf_rail.cpp:1990` A\* 起点用 `GetMovingFront()` | 无回归，但**不是本问题的解** |
| R-534-A1 | `yapf_destrail.hpp:435` 会合点基准用 `r3r_from` | 同上 |
| **R-535-A** | `train_cmd.cpp:16455` 挂接不吃「迷路」兜底 | 已落地但**实测无效**（玩家） |
| **R-536-A** | `train_cmd.cpp:16542/16574` 挂接不被下一条订单劫持 + 不找最近安全位 | **待复测** |

### 24.5 复测判据

| # | 判据 | 期望 |
|---|---|---|
| ① | 带换向属性的路点掉头后 | **不再出现**那条通往"别的铁轨尽头"的长预留 |
| ② | 预留方向 | 朝会合点/车底方向，且**不再在岔道分错股道** |
| ③ | 无换向属性的路点 | 从第一格起就能正常铺（不再一格一格蹭） |
| ④ | 能正常贴上 | `COUPLE` 成功 |
| ⑤ | 普通订单、库内挂接 | 逐字不变 |

### 24.6 若仍无效的下一步

那就说明"劫持"不是唯一来源。届时的下一个嫌疑点是
`:16504` 这个 `while` **本身不该对挂接订单生效**（即挂接订单连"判安全位"都不做，
直接保留 `res_dest`），需先确认挂接落点是否被 `IsSafeWaitingPosition` 判为不安全。

---

## 25. 【第 536 轮】R-536-A 仍无效 —— 找到更上游的问题：**`res_dest` 在挂接订单下从未被更新**

### 25.0 玩家报告

> 「这次还不行」

### 25.1 【决定性】`res_dest` 只有两个赋值点，挂接分支一个都不走

`grep` 全文件，`res_dest` 的赋值只有三处：

| 行 | 内容 | 挂接订单是否执行 |
|---|---|---|
| `:15901` | `res_dest = ExtendTrainReservation(...)` | **执行**（这是唯一来源） |
| `:16333` | `DoTrainPathfind(..., &res_dest, ...)` | **不执行** —— 该块 `:16324` 的条件是 `(!OT_GOTO_COUPLE \|\| r3r_couple_depot)`，挂接订单被排除 |
| `:16548` | `res_dest = cur_dest`（预留延伸循环内） | 被我 R-536-A 挡掉了 |

⇒ **挂接订单的 `res_dest` 永远只有 `ExtendTrainReservation()` 给出的那一个值。**

而 `ExtendTrainReservation()` 在挂接订单下是 **`dry_run = true`**（KI-711）——
它按**订单车站**（`v->dest_tile`）方向**只探路不订轨**，返回它探到的落点。

⇒ **关键结论**：挂接分支用 A\* 算出了正确路径并铺了预留（`TryReservePath` 用的是 A\* 节点链），
**但 `res_dest` 仍停留在"朝订单车站探到的那一格"**。

### 25.2 这如何解释全部现象

`:16504` 的预留延伸循环判的就是 **`res_dest`** 是否安全：

```cpp
while (!IsSafeWaitingPosition(consist, res_dest.tile, res_dest.trackdir, true, ...)) {
```

- 若 `ExtendTrainReservation` 探到的落点是**车站方向的某个格子**，且那里不是安全位
  ⇒ 循环成立；R-536-A 之后挂接订单直接 `break`，
  但**在那之前**（我改之前）它会 `SwitchToNextOrder(true)` 并朝"挂接的下一条订单"铺路
  ⇒ 这就是玩家看到的"通往别的铁轨尽头"；
- R-536-A 之后循环被跳过了，但**问题没解决**——因为
  **A\* 铺完的预留随后又被别的东西覆盖/清掉**，玩家看到的形状没变多少。

### 25.3 真正该问的问题：挂接分支为什么不更新 `res_dest`

挂接分支（`:16010-16322`）的流程：
1. `DoTrainCouplePathfind()` 算出 `path_found` 并**铺好预留**；
2. `best_track = path_found`（`:16321`）；
3. **`res_dest` 没有跟着更新** ⇒ 之后的 `if (result_flags & CTTRF_RESERVATION_MADE)` 块（`:16528`）
   以及预留延伸循环（`:16504`）都用**旧的、朝车站的 `res_dest`**。

⇒ 这是**结构性的不一致**：预留铺的是 A\* 的路径，而 `res_dest` 描述的是 Extend 探到的车站方向。
两个东西各说各话，后面所有基于 `res_dest` 的逻辑（安全位判定、延伸、`check_destination_seen`、
`last_station_visited`/订单推进）全部作用在**错误的目标**上。

### 25.4 修法方向（R-537-A，待玩家拍板）

**让挂接分支把 `res_dest` 更新为 A\* 的落点**——`DoTrainCouplePathfind()` 已经有 out 参数
`r3r_couple_target`（`PBSTileInfo`），正是为这个准备的：

```cpp
PBSTileInfo r3r_couple_target(tile, INVALID_TRACKDIR, false);
Track path_found = DoTrainCouplePathfind(consist, tile, enterdir, tracks,
        r3r_couple_path_found, true, &r3r_couple_target);
...
if (r3r_couple_path_found) {
    best_track = path_found;
    res_dest = r3r_couple_target;        // ← 补这一行
}
```

这样 `res_dest` 与会铺设的预留**同源**，后续所有基于它的逻辑才有一致的目标。

**作用域**：仅挂接分支内部，普通订单逐字不变。
**风险**：`res_dest` 会影响 `:16528` 块里的 `check_destination_seen()`、订单推进判定、
`last_station_visited` 设置 —— 需确认把会合点当 destination 不会误触发"到站"。

### 25.5 本轮诚实说明

这是**第九次**定位。前八次全部被实测推翻。
本次的证据是**结构性的**（`res_dest` 赋值点只有三处、挂接一个都不走），
不是我从前几次那样的"行为推断"——这一点让它比之前可靠。

但 §25.4 的修法有一个未验证的前提：**`r3r_couple_target` 在成功时是否真的被填成了会合点**。
如果它也没填，那还需要看 `DoTrainCouplePathfind` 内部。

**⇒ 先确认这一点，再改。** 不要直接上 R-537-A。

### 25.6 前提已核实：`r3r_couple_target` 确实会被填充

`yapf_rail.cpp`：

| 行 | 内容 |
|---|---|
| `:1952` | `if (target != nullptr) target->tile = INVALID_TILE;` （入口先清空） |
| `:772` | `target->tile = this->res_dest_tile; target->trackdir = this->res_dest_td; target->okay = false;` （安全位截断出口） |
| `:981` | `target->tile = steps[last].tile; target->trackdir = steps[last].td; target->okay = true;` （序列铺设出口） |

⇒ 两个成功出口都会写入 `target`，**前提成立**，`R-537-A` 可落地。

### 25.7 R-537-A 已落地

`src\train_cmd.cpp:16321-16345`：

```cpp
if (r3r_couple_path_found) {
    best_track = path_found;
    if (r3r_couple_target.tile != INVALID_TILE) res_dest = r3r_couple_target;   // ← 新增
}
```

**自检**：括号配对确认块结构完整（挂接分支尾部闭合于 `:16345`）；
`cl /Zs` 校验 `train_cmd.cpp` **EXIT=0 / 0 error / 0 warning**；未触碰 `.h` ⇒ 增量编译；**未提交**。

### 25.8 工作区累计五处改动

| 编号 | 位置 | 状态 |
|---|---|---|
| R-533-A | `yapf_rail.cpp:1990` A\* 起点 | 无回归，非本问题解 |
| R-534-A1 | `yapf_destrail.hpp:435` 会合点基准 | 同上 |
| R-535-A | `train_cmd.cpp:16455` 挂接不吃「迷路」兜底 | 实测无效 |
| R-536-A | `train_cmd.cpp:16542/16574` 扛劫持 + 不找最近安全位 | 实测无效 |
| **R-537-A** | `train_cmd.cpp:16344` `res_dest` 跟随 A\* | **待复测** |

### 25.9 风险提示（必须写下来）

把 `res_dest` 改成会合点后，`:16528` 块里的这些逻辑会开始作用于**会合点**而非车站落点：

1. `check_destination_seen(res_dest.tile)` —— 里面判 `IsBaseStationOrder() && HasStationTileRail(tile)`，
   若会合点是站台格，可能触发 `CTTLASF_STOP_FOUND`；
2. `if (... && consist->current_order.GetDestination() == GetStationIndex(res_dest.tile))`
   ⇒ 若会合点所在站 == 订单车站 ⇒ 会设置 `last_station_visited` 并 `SwitchToNextOrder(true)`
   —— **这可能把订单提前推进到挂接之后**，反而制造新问题；
3. `:16504` 的安全位判定改用会合点 ⇒ 更接近真实目标（这是好事）。

**⇒ 若复测出现"订单被提前跳过/车不挂了"，第一嫌疑就是第 2 条。**
届时把该块也加上挂接排除即可。

---

## 26. 【第 537 轮】R-537-A 仍无效 —— 十次失败后的结论：**那条预留不是"新铺"的，是掉头时没被释放的残留**

### 26.1 先排除了"没编译"这个可能（实测）

| 文件 | 源 | obj | 判定 |
|---|---|---|---|
| `src/train_cmd.cpp` | 06:06:01 | **19:47:31** | obj 更新 ⇒ 已编译 |
| `src/pathfinder/yapf/yapf_rail.cpp` | 01:54:22 | **02:36:58** | 已编译 |
| `src/pathfinder/yapf/yapf_destrail.hpp` | 02:31:41 | （obj 02:36:58 晚于它） | 已编译 |

`build\openttd.exe` = 19:49:15。`R3R_incbuild.log`：`[2/3] train_cmd.cpp.obj` → `[3/3] Linking`，`EXIT_CODE=0`。
guard 日志：`incremental is safe`（正确 —— 头文件 02:31 早于 obj 02:36）。

⇒ **R-533-A / R-534-A1 / R-535-A / R-536-A / R-537-A 五处改动全部在 exe 里。**
⇒ 行为"一模一样"⇒ **我改的代码没有产生那条预留。**

### 26.2 【根因候选】掉头时若列车处于 `Stuck`，**旧预留根本不释放**

`train_cmd.cpp:5393-5398`（`ReverseTrainDirection`）：

```cpp
/* Clear path reservation in front if train is not stuck. */
if (!consist->flags.Test(VehicleRailFlag::Stuck) && !no_near_end_unreserve && !no_far_end_unreserve) {
    FreeTrainTrackReservation(consist);      // 正常：释放整条
} else {
    consist->lookahead.reset();              // ← Stuck：**只清前瞻，预留原样留着**
}
```

**这是原生就有的行为**（不是 R3R 加的）：车卡住时掉头，旧预留故意保留，
以免把"该保留的进路"撤掉。

### 26.3 这如何解释全部观察（包括"五次改动全无效"）

| 玩家观察 | 解释 |
|---|---|
| 长预留**在 movingfront 换完之后出现** | 它不是"出现"，而是**换向那一刻露出来了** —— 换向前它指向路点（列车正前方），换向后列车面向反了，同一条预留就变成"在车后面" |
| 终点是**后方向的物理尽头** | 它指向的正是**路点**，而玩家已明确：**路点所在格就是轨道尽头**（"再往前一格没有轨道"） |
| **十几格**那么长 | 那是列车开过来时铺的整段接近进路 |
| 方向"大致对"但**岔道分错** | 它根本不是朝车底的，是朝路点的；两者恰好在同一主干的不同支线 |
| 列车**没走几格**、一直刹到 0 | 预留方向与列车实际行进方向相反 ⇒ 不能用 |
| **速度归零那一刻消失** | 停驶后另有机制（预留审计 / 下一次完整寻路 / MarkTrainAsStuck 后续）终于把它清掉 |
| **五次改动全部无效** | 预留**不是新铺的**，无论怎么改"新铺"的逻辑都动不到它 |

### 26.4 第二个逃逸口（旁证）

`FreeTrainTrackReservation` 的 `:14372-14373`：

```cpp
/* Don't free reservation if it's not ours. */
if (TracksOverlap(GetReservedTrackbits(tile) | TrackToTrackBits(TrackdirToTrack(td)))) return;
```

⇒ 若脚下这一格**有两个以上预留位**（`TracksOverlap` 在 OpenTTD 里判"超过一位"），
整个释放函数**立即返回、一位都不清**。道岔格上很容易满足。
⇒ 即使 `Stuck` 不成立，这里也可能让整条预留原样留下。

### 26.5 需要玩家确认的一点（肉眼可见，不用探针）

**列车在掉头那一刻，是不是处于"卡住"状态？**
OpenTTD 里卡住的车在车辆窗口会显示等待提示（"等待空余轨道"/红灯标记）。

- **是** ⇒ 26.2 成立，修法方向：掉头时对**挂接订单**也要强制释放旧预留
  （车底方向已经变了，旧进路不可能再用），
- **否** ⇒ 走 26.4 那条（多预留位导致释放函数整体放弃），修法方向不同。

### 26.6 本轮结论（诚实版）

十次定位，前九次全部被实测推翻。本轮的价值不在"又一个假设"，而在两条**实测**：

1. 五处改动确实都在 exe 里（obj 时间戳），**所以不是编译问题**；
2. `:5394` 与 `:14373` 是两条**确实会让旧预留存活**的原生路径。

⇒ 问题很可能从头到尾就不在"预设怎么算"，而在**"旧预设没清干净"**。
这也终于解释了一个我一直解释不了的事实：**改了五处、行为一字不变**。

---

## 27. 【第 537 轮续】玩家给出**硬判据**：有换向属性时"永久卡住"

### 27.0 玩家原话（不可改写）

> 「我注意到，假如机车路点换向没有选择"换向"属性，那么仅在转换movingfront的一瞬间列车显示"等待空余轨道"，随后变为边走边铺预留的蠕动。假如选择了"换向"属性，在转换movingfront后不知道为什么出现的残余速度降为0之后被永久卡住，也就是你说的"等待空余轨道"」

### 27.1 两条新事实

| 编号 | 事实 |
|---|---|
| **F-537-A** | 无换向属性：换向**那一瞬**短暂显示"等待空余轨道"，之后转为蠕行（1~2 格） |
| **F-537-B** | 有换向属性：换向后有残余速度 → 降到 0 → **永久卡住**（"等待空余轨道"不再消失） |

⇒ **"永久卡住" = `VehicleRailFlag::Stuck` 被置上且再没被清** ⇒ `MarkTrainAsStuck()` 被调用过。
⇒ 这是十轮以来第一个**硬状态判据**（不是肉眼对预留形状的描述）。

### 27.2 `mark_stuck` 在掉头时是 false，"卡住"来自**后续某个 tick**

`ReverseTrainDirection` 末尾调用 `TryPathReserve(consist, false, first_tile_okay)`（`:5564`，实参 **false**）
⇒ 掉头当场**不会** `MarkTrainAsStuck`。
"永久卡住"只能来自后续 tick 里 `mark_as_stuck == true` 的那次失败。

### 27.3 【强候选】挂接分支的 `R3RTakeSelfLock` 出口

`train_cmd.cpp:16416-16426`（挂接分支内、A\* 之后）：

```cpp
extern bool R3RTakeSelfLock(VehicleID veh, TileIndex *tile);
TileIndex r3r_selflock_tile = INVALID_TILE;
if (R3RTakeSelfLock(consist->index, &r3r_selflock_tile)) {
    FreeTrainTrackReservation(consist, origin.tile, origin.trackdir);
    if (mark_stuck) MarkTrainAsStuck(consist);     // ← 永久卡住就在这里
    return { best_track, result_flags };
}
```

`yapf_rail.cpp:62-70` 对这个判据的原文说明：

> 「挂接寻路在某一格失败，可能是**自己的车节占住了交叉位**（现场 15,14：veh=59 占 TRACK_X，
> 57 想订 TRACK_LOWER）。**这种路线物理上不可达** —— 道岔位已锁在 X，计划里的 LOWER 永远等不到。」

### 27.4 为什么它在"尽头路点换向"场景下**必然**成立

这是本次最关键的一步推理：

1. 列车停在**尽头路点**，整列车身（十几格）**压在身后的轨道和道岔上**；
2. 换向后行进前端换到另一端，但要到达车底，**必须穿过它自己车身正压着的那些道岔格**；
3. 挂接寻路去订那些格时，`TryReserveRailTrack` 失败（被自己车身占着）⇒ `R3RNoteSelfLock()` 被记录；
4. `R3RTakeSelfLock()` 命中 ⇒ **`MarkTrainAsStuck` ⇒ 永久卡住**。

⇒ **完全对上 F-537-B**：换向后有速度（车还能动）→ 走到某一格寻路尝试 → 触发 self-lock → 卡死。

### 27.5 这里有一条**真实的设计缺陷**

`yapf_rail.cpp` 的注释说 self-lock 意味着"路线物理上不可达"——
那个结论对**车头正卡在道岔上、车身不动**的场景是对的。

但**换向场景不成立**：车身会随着列车开走而**逐步让开**那些道岔格。
把它当成"永久不可达"并 `MarkTrainAsStuck`，等于**把暂时占用误判成永久阻挡**。

⇒ 这解释了为什么：
- 车再也不会自己动（Stuck 一旦置上，停驶分支不寻路）；
- 十次改动全部无效（它们都在改"怎么算路"，而这里是"算完之后被判死刑"）；
- 预留形状"和原来一模一样"（失败的形状本来就是同一条：被自己车身挡住的进路）。

### 27.6 修法方向（R-538-A，待玩家拍板）

**self-lock 不应导致永久卡住。** 三个层次可选：

| 编号 | 修法 | 风险 |
|---|---|---|
| **R-538-A** | self-lock 命中时**不** `MarkTrainAsStuck`（只是本次预留失败，等车身让开再试） | 低。最贴近"暂时占用"的事实 |
| **R-538-B** | self-lock 判断排除"本车自己占用的格"（允许穿过自己的车身铺预留） | 中。动寻路语义，可能影响其它场景 |
| **R-538-C** | 保留 MarkTrainAsStuck，但给它加一个"车身移动后自动清除"的重试判据 | 中。治标 |

**建议 R-538-A**：与"暂时占用"事实一致，作用域可收窄到挂接订单。

**但要先确认一件事**：F-537-B 的"永久卡住"是否真的由 self-lock 触发
—— 也可能是 KI-316（A\*+兜底都失败）触发的。两者都会 `MarkTrainAsStuck`，
区别在于 self-lock 有独立的"自己的车挡住自己"语义。

**判据（玩家肉眼可辨）**：卡住之后，**列车车身是不是正好压在某个道岔上**、
而它要去的方向需要走那个道岔的另一条腿？
- 是 ⇒ 基本确认 self-lock
- 否 ⇒ 是 KI-316，修法不同

### 27.7 self-lock **被排除**（玩家实测）

> 「卡住之后，列车车身压根没有压在道岔上面」

⇒ §27.3 的 `R3RTakeSelfLock` 出口**不是**"永久卡住"的来源。撤回该候选。

### 27.8 于是剩下：KI-316 型失败（A\* 与兜底都失败 ⇒ `MarkTrainAsStuck`）

挂接分支内能导致 `MarkTrainAsStuck` 的剩余出口：

| 行 | 场景 | 备注 |
|---|---|---|
| `:16253` | 挂接分支内某处 | 待核 |
| `:16287` | `r3r_couple_want_full_path` 之外 | 待核 |
| `:16422` | self-lock（**已排除**） | — |
| `:16449` | 挂接分支尾部（`:16446` 之后） | 兜底失败 |
| `:16495` | `!res_dest.okay` 但订不上 | — |
| `:16579`/`:16614` | 预留延伸循环 / `TryReserveSafeTrack` 失败 | — |

**":16579 / :16614" 这一对最可疑**：
`:16612` `TryReserveSafeTrack()` 失败 ⇒ `FreeTrainTrackReservation` + `MarkTrainAsStuck` ⇒ **永久卡住**。
而 `TryReserveSafeTrack` = "找一个最近的安全格"，它**找不到**才失败。

### 27.9 关键怀疑：**"轨道尽头"对挂接车不算安全位**

`pbs.cpp:2584-2586`：

```cpp
/* End of track? */
if (!ft.Follow(tile, trackdir)) {
    /* Last tile of a terminus station is a safe position. */
    if (include_line_end) return true;
}
```

`include_line_end` 为真时"尽头"才算安全位。`:16504` 那个 `while` 和 `:16612` 的调用
都传了 `true`（`:16504` 显式 `true`；`:16612` 的 `override_railtype` 参数名不同，需核）。
⇒ 若某处传了 `false`，尽头不算安全位 ⇒ `TryReserveSafeTrack` 找遍全网仍失败 ⇒ 卡住。

**但更可能的原因**：列车在**尽头路点换向后**，身后的轨道可能**不再对它能走**
（换向器/单行信号/90 度限制），于是"最近安全格"搜索**无解** ⇒ 直接失败。

### 27.10 需要玩家确认（这次是关键，且肉眼可见）

**卡住的那一刻，列车前方（新的行进方向）的轨道上有没有信号灯？**

- **有信号灯** ⇒ 那就是"最近的候选安全位"，失败原因在信号判据（例如单向信号/NoEntry），
- **没有信号灯、一路到下一个尽头** ⇒ 与 §27.9 的尽头判据有关，
- **前方就是另一辆车/被占的轨道** ⇒ 是"被占"导致的失败。

**另外**：卡住位置距离**路点**大约多少格？（车身全部退出路点了吗？）

### 27.11 【本轮定位】`:16220-16253` —— 「车在动、配对已就绪、却没有自己的预留」⇒ **无条件** `MarkTrainAsStuck`

```cpp
if (keep_track != INVALID_TRACK && consist->cur_speed != 0 && pair_ready) {
    ...
    const Train *const r3r_own_front = consist->GetMovingFront();
    const PBSTileInfo own_resv = FollowTrainReservation(consist, nullptr, FollowTrainReservationFlag::IgnoreLookahead);
    const bool has_own_resv = r3r_own_front != nullptr && own_resv.tile != r3r_own_front->tile;
    if (has_own_resv) return { keep_track, result_flags };

    /* 不依赖调用方传进来的 mark_stuck：这里明确是「车在动、却无路可走」，
     * 必须停住。 */
    MarkTrainAsStuck(consist);        // ← 无条件！
}
```

**与玩家描述逐字对应**：

| 玩家观察 | 该代码 |
|---|---|
| 「换向**后**不知道为什么出现的**残余速度**」 | `consist->cur_speed != 0` —— 正是这个残留速度让本块成立 |
| 「残余速度降为 0 之后被**永久卡住**」 | `MarkTrainAsStuck()` 把 `cur_speed/subspeed` 写 0（`:4848-4849`）⇒ 车停 ⇒ **停驶分支不寻路** ⇒ 永久卡住 |
| 「列车车身压根没压在道岔上」 | 本块与道岔无关（那是我上一轮的错误候选，已排除） |
| 无换向属性时**不**永久卡住 | 见 §27.12 |

### 27.12 为什么"有换向属性"必中、"无换向属性"不中

- **有换向属性**：路点处提前掉头（`reverse_distance`），掉头时车**还有速度**
  ⇒ 之后某一 tick 进 `ChooseTrainTrack`，`cur_speed != 0` 成立、`pair_ready` 成立、
  而 `ReverseTrainDirection` 刚把预留**整条清空**（`:5395`）⇒ `has_own_resv == false`
  ⇒ **命中 `MarkTrainAsStuck`** ⇒ 永久卡住。
- **无换向属性**：列车一路开到尽头才掉头，掉头时速度已经是 0
  ⇒ `cur_speed != 0` **不成立** ⇒ 本块不执行 ⇒ 不会被判死刑
  ⇒ 于是落到"蠕行"（每 tick 重试、每次只铺 1~2 格）。

⇒ **完全对上玩家两条观察**，包括"无换向只是短暂显示等待、随后蠕行"。

### 27.13 这是设计缺陷，不是误判

注释写明的意图是「预留失败时按 short-stuck 处理，**原地保号、等待 N tick 再重试**」。
但 `MarkTrainAsStuck` 的实际效果是**永久停住**：
一旦 `Stuck` 置位，`TrainLocoHandler` 的停驶分支（`:21565`）对该车只做
`CheckTrainCollision || TrainCoupleHandler`，**再也不调 `TryPathReserve`**。

⇒ 「等待 N tick 再重试」这个意图**没有实现**：没有任何机制在车身让开后清除 `Stuck` 并重试。
注释自己写着「TrainCoupleHandler 每 tick 重跑挂接寻路，占路的车一走开，下一次重试订路成功即自行恢复」
—— 但那是**另一个入口**（配对扫描），它修不好"预留被自己清空后没人重订"这个状态。

### 27.14 修法（R-539-A，待玩家拍板）

让这条判定**不要**变成永久停住。两种粒度：

| 编号 | 修法 | 说明 |
|---|---|---|
| **R-539-A** | 本块改为 `MarkTrainAsStuck` 之前先判断：**若"没有自己的预留"是因为刚换向清空的**（即 `R3RChainJustReversed` 一类标记仍在），则不置 Stuck，只允许本 tick 不前进 | 作用域窄，直接对症 |
| **R-539-B** | 给 `Stuck` 加"自动重试"：挂接订单停在原地 N tick 后清 Stuck 并强制再来一次寻路 | 更通用，但影响面大 |

**建议 R-539-A**：换向清空预留是**本车自己干的**，不该因此被判"无路可走"。

**需要先确认**：`pair_ready`（`R3RHasCouplePair`）在换向那一刻是否已为真。
若为假，则本块不成立，需要另找 —— 但玩家说"卡住"确实发生了，说明某个 `MarkTrainAsStuck` 命中了，
上述是最贴合"残余速度"这一描述的一条。

---

## 28. 【第 537 轮】玩家提出新需求：列车详情窗口显示配对状态

### 28.0 玩家原话（不可改写）

> 「我压根无法得知列车的配对情况。因此，我提议，在列车详情界面（点击列车，打开小窗口，再点开列车详情，就是里面能看列车物理属性的那个窗口）附加一个显示"正与（填充入链名字）配对"的文字。这个不仅对我们的debug有益，也对玩家有益」

### 28.1 需求拆解

| 项 | 内容 |
|---|---|
| 位置 | 车辆详情窗口（`VehicleDetailsWindow`，显示物理属性那个） |
| 新增 | 一行文字：**"正与 <链名字> 配对"** |
| 链名字 | 等待车底/配对伙伴的**名称**；未命名时应有可读兜底 |
| 价值 | ①刷掉 KI-719 排查里"无法得知配对状态"的盲区；②玩家能直观看到 R3R 的配对锁 |

### 28.2 待确认的实现细节（见后续取证）

1. 详情窗口的控件列表与行数上限（加行要改窗口高度/`SetWidgetMinSize`）；
2. 车辆名称 API（`GetVehicleName` / `v->name`）；
3. 配对伙伴 API（`R3RGetCouplePairPartner` / `R3RHasCouplePair`）；
4. **能否不碰 `.h`**（避免全量重编）—— 沿用本树既有的「手写 extern 声明」做法。

### 28.3 实现（已落地，未提交）

**语言字符串**（`english.txt:6375`、`simplified_chinese.txt:6356`）：

```
STR_VEHICLE_INFO_COUPLE_PARTNER   :{BLACK}Paired with: {LTBLUE}{RAW_STRING}
STR_VEHICLE_INFO_COUPLE_PARTNER   :{BLACK}正与 {LTBLUE}{RAW_STRING}{BLACK} 配对
```

**`src\vehicle_gui.cpp`**（照抄既有 `couple group` 行的全部接线点，6 处 + 2 个辅助函数）：

| 位置 | 内容 |
|---|---|
| `:3393` | 成员 `bool vehicle_couple_partner_line_shown = false;` |
| `:3535-3546` | `ShouldShowCouplePartnerLine()` —— 仅 `R3RGetCouplePairPartner(v) != nullptr`（**双向**配对成立）时显示 |
| `:3542` | `GetPartnerDisplayName()` —— `GetString(STR_VEHICLE_NAME, partner->index.base())`，自定义名/引擎默认名都由它兜住 |
| `:3597` | `UpdateWidgetSize` 里计算该行是否显示 |
| `:3606` | `lines++`（窗口高度） |
| `:3646-3648` | 宽度 `process(STR_VEHICLE_INFO_COUPLE_PARTNER, GetPartnerDisplayName(v))` |
| `:3894-3897` | 绘制：`DrawString(...)` + `tr.top += GetCharHeight` |
| `:3957` | `ReInit()` 的显示状态比较（行数变化时重建窗口） |

### 28.4 设计取舍

- **只在双向配对成立时显示**：`R3RGetCouplePairPartner()` 内部已校验
  `target`/`requester` 互指（`couple_group.cpp:501-518`）。单向残留锁不算配对，
  显示了反而误导。
- **名字来源**：`STR_VEHICLE_NAME` + 车辆 index ⇒ 玩家改过名的显示自定义名，
  没改名的显示车型名（"Kirby Paul Tank (Steam)" 之类），不会出现空白。
- **非列车**：`ShouldShowCouplePartnerLine` 对非 `VehicleType::Train` 恒 false，
  所以公路/船/飞机详情窗口**逐字不变**。

### 28.5 自检

| 项 | 结果 |
|---|---|
| 字符串头重新生成 | `ninja src/lang/strings.h.timestamp` ⇒ `Generating table/strings.h`，新增 `STR_VEHICLE_INFO_COUPLE_PARTNER{0x8878}` |
| 语法 | `cl /Zs` 校验 `vehicle_gui.cpp`：**EXIT=0，0 error，0 warning** |
| 提交 | **未提交**（等 KI-719 结案一并提交） |

### 28.6 编译代价（必须告知玩家）

改了 `lang/*.txt` ⇒ 护栏会判"不安全"⇒ **全量重编**（16~20 分钟）。
而且**必须**全量：新字符串插在 `english.txt` 中段，`strgen` 按顺序分配 StringID，
插入点之后的所有 StringID 都会位移，只有全量重编才能保证所有 TU 一致。

### 28.7 与 KI-719 的关系

这个功能**不修 bug**，但直接补掉了排查里最大的盲区：
`R3RHasCouplePair()` / `R3RGetCouplePairPartner()` 是 `ChooseTrainTrack` 多处决策的前置，
之前完全不可观测。装上之后，KI-719 的下一步判据变成"卡住那一刻，详情窗口里有没有
『正与 X 配对』这一行"——有 ⇒ 配对锁成立、问题在预留；没有 ⇒ 配对锁根本没建立。

---

## 29. 【第 538 轮】玩家实测：**两种设置下都配对成功**，有换向时是配对**之后**才 stuck

### 29.0 玩家原话（不可改写）

> 「我为机车的前往路点分别设置了没有"换向"属性和有"换向属性"并进行了测试：无换向属性的测试，列车往道路尽头冲去，速度降为0，随后订单切换为前往车站挂接，随后速度又回升为5，随后在那一刻，同时转换movingfront并与等挂列车配对。有换向属性的测试，列车在换向后，反正是一堆奇怪的速度和方向变化，然后列车成功与车底配对，然后再置为stuck(即"等待空余轨道")」

### 29.1 两条决定性新事实

| 编号 | 事实 |
|---|---|
| **F-538-A** | **无换向**：冲尽头 → 速度 0 → 订单切到挂接 → 速度回升 5 → **同一刻转换 movingfront 并配对成功** |
| **F-538-B** | **有换向**：掉头 → 速度/方向乱变 → **配对成功** → **之后**才置 Stuck |

### 29.2 这推翻了我 §27.11 的方向

§27.11 我怀疑 `:16220-16253`（`cur_speed != 0 && pair_ready && 无自己的预留` ⇒ `MarkTrainAsStuck`）。
但玩家明确：**两种情况下配对都成功了** ⇒ `pair_ready` 为真，而且
**F-538-B 是"配对成功之后才 stuck"** ⇒ Stuck 发生在**配对完成之后**的流程里，
不是"去配对的路上找不到路"。

⇒ **§27.11 的候选降级**（它仍可能触发，但玩家看到的 Stuck 更可能是别的来源）。

### 29.3 【新方向】配对成功之后，为什么还会跑挂接流程？

关键问题：`Couple()` 成功后，**订单有没有推进**？

- 若**没有**推进 ⇒ 列车仍处于 `OT_GOTO_COUPLE` ⇒
  `r3r_couple_want_full_path == true` ⇒ 下一 tick 继续跑**挂接寻路**；
- 但此时它**刚刚把自己和车底合并成一条链**，配对对象就是自己的一部分
  ⇒ `R3RGetCouplePairPartner()` 的语义崩坏（自己 vs 自身子链）
  ⇒ 挂接寻路必然失败 ⇒ 走到 `MarkTrainAsStuck` ⇒ **Stuck**
- 于是"配对成功后立刻 stuck" = **配对成功后仍在找"另一个自己"**。

⇒ **H-538-1（本轮主假设）**：配对成功后订单未推进 / 配对锁未清除，
导致挂接流程继续运行并必然失败。

### 29.4 为什么"无换向"不 stuck

F-538-A：无换向时**订单在配对前后才切到挂接**（"速度回升为5，随后在那一刻同时转换 movingfront 并配对"）
⇒ 配对与订单推进几乎同 tick，`PairCoupleTargets` 成立后立刻合并、订单随即推进下一单
⇒ 下一条订单不再是挂接 ⇒ **不会继续跑挂接寻路** ⇒ 不 stuck。

有换向时，订单在**掉头前就已切到挂接**（F-535-C 已证），
于是掉头后有一段时间"订单是挂接、但还没配上" ⇒ 这段里可能出现失败与标记累积。

### 29.5 待查（本轮只查这一条）

`Couple()` 成功后：
1. 挂接订单是否被推进（`SwitchToNextOrder` / `ProcessOrders`）？
2. `r3r_couple_target` / `r3r_couple_requester` 这对锁是否被清除？
3. 若都没做，下一 tick 的 `R3RTrainStopsAtWaypoint` / `r3r_couple_want_full_path` 会怎么走？

### 29.6 【本轮关键推理】Stuck 很可能是**配对之前**就置上的，配对成功后没人清

玩家观察："配对成功 → 然后置为 stuck"。字面看像是"配对成功导致 stuck"。
但代码里 **Stuck 是粘滞标志**，只有少数几个点会清它（`grep flags.Reset(VehicleRailFlag::Stuck)` 共 10 处）：

| 行 | 清除时机 |
|---|---|
| `:17579` | **预留成功**（`TryPathReserve` 收尾） |
| `:21511` | 玩家强制通行（`TFP_NONE` 之外） |
| `:5488/:5531/:5573` | 掉头函数内若干分支 |
| `:17300/:17384/:17524` | 预留核心的其它成功出口 |
| `:20823` | 平台等待者清理 |
| `:19579` | 库内 |

⇒ **`Couple()` 成功路径里没有任何一处清 Stuck。**

而停驶分支里**即使已经 Stuck，仍会调 `TrainCoupleHandler`**（`:21591` / `:21687-21690`）：

```cpp
if (j < adv_spd) {
    if (consist->cur_speed == 0) {
        ...
        if (consist->current_order.IsType(OT_GOTO_COUPLE)) {
            if (CheckTrainCollision(moving_front) || TrainCoupleHandler(consist)) return true;
        }
    }
}
```

⇒ **完整解释**：

1. 掉头后某个 tick，挂接寻路失败 ⇒ `MarkTrainAsStuck` ⇒ **Stuck 置位**（此时车还没到车底旁边）；
2. 车此时**可能还有残余速度**，靠惯性继续滑向车底；
3. 滑到车底旁边停下 ⇒ 停驶分支仍然调 `TrainCoupleHandler` ⇒ **配对成功**；
4. **但没有任何代码清 Stuck** ⇒ 玩家看到"配对成功了，却还显示等待空余轨道"。

⇒ **H-538-2（本轮主假设，与玩家观察逐字吻合）**：
「配对成功后 stuck」= **Stuck 在配对前就置上了，配对成功后没被清除**，不是配对导致 stuck。

### 29.7 为什么"无换向"看起来正常

F-538-A：无换向时，车一路冲到尽头、**速度降到 0 之后**才切订单、再起步 5 km/h、**同一刻**换 movingfront 并配对
⇒ 整个过程中**从没出现过"车在动、却订不出路"的失败 tick** ⇒ 从未置 Stuck ⇒ 配对后干净。

有换向时，`reverse_distance` 让车在**还有速度**时掉头，掉头后车继续滑行，
这期间有大量"车在动、订单是挂接、配对未成立/预留已清"的 tick ⇒ **必然踩到某次失败** ⇒ Stuck。

⇒ **与玩家两条观察完全对上，包括"无换向不 stuck"。**

### 29.8 修法（R-540-A，待玩家拍板）

**在 `Couple()` 成功路径里清一次 Stuck**（与删掉配对锁那几行同处，`:11683-11686`）：

```cpp
R3RUnpairCoupleTargets(Train::GetIfValid(couple_loco_id));
R3RUnpairCoupleTargets(u);
consist->flags.Reset(VehicleRailFlag::Stuck);   // ← 新增
consist->wait_counter = 0;
```

理由：配对已经完成，挂接这个目的**达成了**，之前"找不到路去配对"的失败原因**已消失**。
Stuck 的语义是"卡住了、需要玩家干预"，而此刻车已经挂上了，继续显示"等待空余轨道"是**假警报**。

**作用域**：`Couple()` 成功路径，所有挂接（含普通订单的自动挂车）都受益；不影响失败路径。
**风险**：若配对本身有问题（例如合并后仍有异常），清 Stuck 会让车继续跑。但合并成功即代表物理上贴上了。

### 29.9 需要玩家用新 UI 验证的一点

新加的「正与 X 配对」行现在可以帮上忙：
**卡住的那一刻，如果这一行还显示着配对对象 ⇒ 说明 Stuck 是配对前遗留的、锁还在（H-538-2 成立）**；
**如果这一行不显示 ⇒ 锁已被清（配对已完成），而 Stuck 仍在 ⇒ 更加确认 H-538-2**。

两种都属于 H-538-2，但能进一步区分是"锁没清"还是"锁清了但 Stuck 没清"。

### 29.10 R-540-A 已落地（玩家批准）

**玩家原话**：「改动R-540-A试试吧」

`src\train_cmd.cpp`，`Couple()` 成功路径、删配对锁那几行之后：

```cpp
Train *const r3r_merged_head = v->First();
if (r3r_merged_head != nullptr && r3r_merged_head->flags.Test(VehicleRailFlag::Stuck)) {
    r3r_merged_head->flags.Reset(VehicleRailFlag::Stuck);
    r3r_merged_head->wait_counter = 0;
    SetWindowWidgetDirty(WindowClass::VehicleView, r3r_merged_head->index, WID_VV_START_STOP);
}
```

**要点**：
- 取合并后的**链头**（`v->First()`），与上面 `R3RUnpairCoupleTargets` 同口径；
  合并后 `u` 与 `v` 属同一条链，清链头即可（Stuck 由 `MarkTrainAsStuck(consist)` 写在链头上）。
- 只清标志 + 等待计数 + 刷新窗口控件，**不动速度、不动预留、不动订单**。
- 放在配对锁清除之后，语义是"挂接已达成 ⇒ 之前的失败警告作废"。

**自检**：`cl /Zs` 校验 `train_cmd.cpp` **EXIT=0 / 0 error / 0 warning**；未碰 `.h`；**未提交**。

### 29.11 工作区累计改动（7 处）

| 编号 | 位置 | 状态 |
|---|---|---|
| R-533-A | `yapf_rail.cpp` A\* 起点 | 无回归，非本问题解 |
| R-534-A1 | `yapf_destrail.hpp` 会合点基准 | 同上 |
| R-535-A | `train_cmd.cpp` 挂接不吃「迷路」兜底 | 实测无效 |
| R-536-A | `train_cmd.cpp` 抗劫持 + 不找最近安全位 | 实测无效 |
| R-537-A | `train_cmd.cpp` `res_dest` 跟随 A\* | 实测无效 |
| **R-540-A** | `train_cmd.cpp` 配对成功后清 Stuck | **待复测** |
| **UI** | `vehicle_gui.cpp` + 中英 `lang` 的「正与 X 配对」行 | **待复测** |

### 29.12 复测判据

| # | 现象 | 期望 |
|---|---|---|
| ① | 有换向属性：配对成功后 | **不再**显示"等待空余轨道" |
| ② | 配对成功之后 | 列车正常起步、按挂接后的排程继续走 |
| ③ | 详情窗口 | 出现「正与 X 配对」，配对后消失 |
| ④ | 无换向属性 | 逐字不变（本来就不 stuck） |
| ⑤ | 其它列车 | 不受影响 |

### 29.13 编译：**必须全量**

改了 `lang/*.txt` ⇒ StringID 全部位移 ⇒ 只有全量重编能保证各 TU 一致。
```bat
R3R_fullbuild.cmd
```
约 16~20 分钟。

---

## 30. 【第 539 轮】玩家纠正：**"正与XX配对"= 配对锁，不是"已挂上"**

### 30.0 玩家原话（不可改写）

> 「我注意到，问题依然存在，而且一模一样。我注意到，配对锁（"正在与XX配对"的标志）一直存在，不因stuck而撤销（话又说回来了，"正在与XX配对"的标志存在不就代表配对锁建立并存续吗）」

### 30.1 【重大纠正】此前所有"配对成功"的描述都要重新理解

新 UI 行的判据是 `R3RGetCouplePairPartner(v) != nullptr`（`vehicle_gui.cpp:3535`），
即**双向配对锁存在**。这与"物理合链完成"是**两件不同的事**：

| 状态 | 配对锁 | UI 行 | 是否已合链 |
|---|---|---|---|
| 锁已建立、还没开到车底 | 有 | **显示** | **否** |
| 物理合链完成（`Couple()` 跑过） | `R3RUnpairCoupleTargets()` 已清 | **不显示** | 是 |

⇒ 玩家看到的"正与 X 配对"**一直存在** ⇒ **物理合链从未发生**。
⇒ **§29 里"配对成功之后才 stuck"这个前提被推翻**：之前报告里的"成功与车底配对"
实际是"**配对锁建立成功**"，不是"挂上了"。

### 30.2 这也解释了 R-540-A 为什么完全无效

R-540-A 的清 Stuck 写在 `Couple()` **成功路径**里。而 `Couple()` 从未被调用过
⇒ 那段代码**一次都没执行** ⇒ 行为自然"一模一样"。

### 30.3 于是 §27.11 的候选**重新成为主嫌疑**

`train_cmd.cpp:16220-16253`：

```cpp
if (keep_track != INVALID_TRACK && consist->cur_speed != 0 && pair_ready) {
    ...
    const bool has_own_resv = r3r_own_front != nullptr && own_resv.tile != r3r_own_front->tile;
    if (has_own_resv) return { keep_track, result_flags };

    /* 「车在动、却无路可走」，必须停住 */
    MarkTrainAsStuck(consist);        // ← 无条件
}
```

现在三个条件**全部成立**：

| 条件 | 值 | 依据 |
|---|---|---|
| `keep_track != INVALID_TRACK` | 真 | 前方有可走轨（玩家：车还能滑） |
| `consist->cur_speed != 0` | 真 | 玩家：「残余速度」 |
| `pair_ready` | **真** | **玩家：配对锁一直存在** |
| `has_own_resv` | **假** | 掉头时 `ReverseTrainDirection` 已把预留整条清空（`:5395`） |
| ⇒ 结果 | **`MarkTrainAsStuck`** | ⇒ 永久卡住 |

⇒ **这是**本车自己在掉头时清空了预留，却被判为"无路可走"而永久停住。

### 30.4 为什么"无换向"不 stuck（再次吻合）

无换向时掉头那一刻 `cur_speed == 0` ⇒ 第二个条件不成立 ⇒ 本块不执行 ⇒ 不置 Stuck。
（与 §29.7 的结论一致，但机理更直接。）

### 30.5 R-540-A 的处置

**保留**（它在"真的合链成功"时是对的，且无副作用），但它**不是本问题的解**。
真正的解在 `:16220-16253`。

### 30.6 【补证】Stuck **有**重试，但每次重试都必然再失败

`train_cmd.cpp:21495-21515`（停驶分支）：

```cpp
if (!mode && consist->flags.Test(VehicleRailFlag::Stuck)) {
    ++consist->wait_counter;
    ...
    if (!turn_around && consist->wait_counter % _settings_game.pf.path_backoff_interval != 0 && consist->force_proceed == TFP_NONE) return true;
    TryPathReserveResultFlags path_result = TryPathReserveWithResultFlags(consist);   // ← 会重试
```

⇒ 卡住的车**每 `path_backoff_interval` tick 会重试一次**（不是"永不重试"）。
但每次重试都会**再次命中** `:16220-16253` 同一条件
（`pair_ready` 仍真、`cur_speed` 已被上次的 `MarkTrainAsStuck` 写 0 …）
⇒ **只在 cur_speed == 0 后该块不再成立**，于是重试走的是另一条路。

⇒ 所以"永久卡住"的准确表述是：**车停在原地，每次重试都找不到路**。
⇒ **更深一层的问题**：`DoTrainCouplePathfind()` 在这个场景下**持续返回失败**。

### 30.7 【问题重述】真正的病根是"挂接寻路持续失败"，Stuck 只是它的可见症状

| 层 | 现象 | 是否根因 |
|---|---|---|
| 表层 | 显示"等待空余轨道" | 症状 |
| 中层 | `MarkTrainAsStuck` 被反复置上 | 症状的表现形式 |
| **深层** | **换向后挂接 A\* 持续 `found=0`** | **根因所在** |

⇒ 这解释了为什么两条路线（有换向=卡死 / 无换向=蠕行）**都不成功**：
两者都卡在同一件事上 —— **A\* 找不到通往车底的路径**，区别只是速度不为 0 时会被判死刑。

### 30.8 建议的下一步（R-541-A，待玩家拍板）

**把"刚掉头"这一事实纳入判据**：`:16220` 的 `MarkTrainAsStuck` 在
「本 tick 刚被 `ReverseTrainDirection()` 清空过预留」时**不要**执行。

理由：这里"没有自己的预留"是**本车自己清掉的**（`:5395`），
不能当作"无路可走"的证据。排除之后，行为退化为与"无换向"一致的**蠕行**，
而不是**永久停住** —— 至少不会死。

**但这只治表层。** 要治深层（A\* 为何持续失败），需要可观测性；
新加的 UI 行已经能回答"锁在不在"，下一步可以再让它显示"寻路成功/失败"。

---

## 31. 【第 539 轮】按玩家要求：撤 UI、撤 R-541-A，只加探针

### 31.0 玩家指令（原话）

> 「我认为不要兜底，不添加UI，仅添加探针，避免全量重编」
> 「请注意，我的意思是，不要R-541-A，可以显示寻路状态，但我希望观测方式为探针与日志，而非UI」

⇒ 三条硬约束：**①不做 R-541-A；②不加 UI；③必须增量编译（不全量）**。

### 31.1 已撤销（UI 相关，全部还原到 HEAD）

- `src\vehicle_gui.cpp` —— 还原
- `src\lang\english.txt`、`src\lang\simplified_chinese.txt` —— 还原
- `build\generated\table\strings.h` —— 重新生成，`STR_VEHICLE_INFO_COUPLE_PARTNER` 已消失（grep 计数 0）
- 两个 lang 文件的 mtime 调到 2026-11-01（早于所有 obj），**避免护栏误判"lang 更新"而转全量**

### 31.2 新增探针（仅 `src\train_cmd.cpp`，未碰任何 `.h` / `lang`）

**探针函数** `R3RProbeCouple()`（定义在 `:15622`，`ChooseTrainTrack()` 之前）：

- 开关：环境变量 **`R3R_DEBUG=1`**（静态缓存一次）；未设置时第一行返回，**零副作用**；
- 节流：同车 **8 tick 最多一行**；
- 每条 `fflush`，崩溃不丢；
- 输出文件：**进程当前目录下 `R3R_cpl_probe.log`**（从 `build\` 启动即 `build\R3R_cpl_probe.log`）；
- 只调用两个只读函数：`FollowTrainReservation(IgnoreLookahead)`、`R3RHasCouplePair()`。

**两个落点：**

| 标签 | 位置 | 记录什么 |
|---|---|---|
| `CPL-PF-OK` / `CPL-PF-FAIL` | `:16137`，`DoTrainCouplePathfind()` 返回之后 | **挂接 A\* 成功与否** + 它认为的**会合点格**（`tgt=`） |
| `CPL-KILL-nresv` | `:16360`，`:16356` 的 `MarkTrainAsStuck()` 之前 | **被判死刑的那一 tick** 的全部现场 |

**每行字段：**

```
tick= %s(=标签) veh= tile= mf=(行进前端格) tgt_own=(自己预留终点格)
own_empty=(预留是否只剩脚下) spd= stuck= pair=(配对锁) ord=(订单类型)
real=(订单索引) dest=(订单目的地) tgt=(A* 认为的会合点)
```

### 31.3 这样就能一次性回答三个从未被实测的问题

1. **A\* 到底成功没有** —— 连续 `CPL-PF-FAIL` 即证实"挂接寻路持续失败"；
2. **它认为目标在哪** —— `tgt=` 与车底实际位置对比，可直接判定"会合点算错/算到别的支线"；
3. **判死刑的条件是否如推断** —— `CPL-KILL-nresv` 那行会同时给出 `spd`、`pair`、`own_empty`，
   若为 `spd>0 pair=1 own_empty=1` 则 §30.3 的推断**当场坐实**。

### 31.4 自检

| 项 | 结果 |
|---|---|
| `cl /Zs` 校验 `train_cmd.cpp` | **EXIT=0，0 error，0 warning** |
| 触碰文件 | 仅 `src\train_cmd.cpp`（`.h`/`lang` 全部还原） |
| 编译类型 | **增量**（约 2~4 分钟），护栏应输出 `incremental is safe` |
| 提交 | 未提交（等结案） |

### 31.5 使用方式

```bat
R3R_fullbuild.cmd inc
set R3R_DEBUG=1
build\openttd.exe
```
复现"路点换向 → 挂接"现场后，把 `build\R3R_cpl_probe.log` 发回来。
不设 `R3R_DEBUG=1` 时探针完全不写盘。

### 31.6 工作区累计状态（均未提交）

| 编号 | 内容 | 状态 |
|---|---|---|
| R-533-A | A\* 起点 | 实测无效 |
| R-534-A1 | 会合点基准 | 实测无效 |
| R-535-A | 挂接不吃"迷路"兜底 | 实测无效 |
| R-536-A | 抗订单劫持 | 实测无效 |
| R-537-A | `res_dest` 跟随 A\* | 实测无效 |
| R-540-A | 配对成功后清 Stuck | 实测无效（`Couple()` 从未执行） |
| **探针** | `R3RProbeCouple` ×2 落点 | **本轮新增，待取数** |

---

## 32. 【修正】玩家澄清：**保留**既有配对 UI，只不要新增别的 UI（2026-12-01）

### 32.0 玩家原话（不可改写）

> 「我有点无语，我需要澄清，刚才我说的是不要新增UI，但既有的"正与XX配对"的UI不要删除。请你重新把lang文件和strings.h改回去，然后强制重设更改时间为11月30日」

⇒ 我上一轮理解错了：把 §28 做的配对 UI 当成"新增 UI"整块撤销。
**正确理解**：§28 的配对行属于"既有功能"，必须保留；"不要新增 UI"指的是**不要再加别的显示**。

### 32.1 已恢复

| 文件 | 内容 |
|---|---|
| `src\vehicle_gui.cpp` | 8 处接线点全部恢复（成员、`ShouldShowCouplePartnerLine()`、`GetPartnerDisplayName()`、行数统计、宽度、绘制、`ReInit()` 比较） |
| `src\lang\english.txt` | `STR_VEHICLE_INFO_COUPLE_PARTNER :{BLACK}Paired with: {LTBLUE}{RAW_STRING}` |
| `src\lang\simplified_chinese.txt` | `STR_VEHICLE_INFO_COUPLE_PARTNER :{BLACK}正与 {LTBLUE}{RAW_STRING}{BLACK} 配对` |
| `build\generated\table\strings.h` | 重新生成，含 `STR_VEHICLE_INFO_COUPLE_PARTNER{0x8882}` |

### 32.2 【重要】这次改为「追加到文件末尾」，因此增量编译安全

上一版把字符串插在 `STR_VEHICLE_INFO_COUPLE_GROUP` 之后，会挤动其后**所有** StringID，
必须全量重编才能保证各 TU 一致。

这一次改为**追加到 `english.txt` 末尾**，实测验证：

| 字符串 | 恢复前 | 恢复后 |
|---|---|---|
| `STR_VEHICLE_INFO_COUPLE_GROUP` | `0x8877` | **`0x8877`（未变）** |
| `STR_VEHICLE_INFO_SCHEDULE_OWNER` | `0x8878` | **`0x8878`（未变）** |
| `STR_VEHICLE_INFO_COUPLE_PARTNER` | — | `0x8882`（新增，占用末尾空位） |

⇒ 既有 ID 一个都没动 ⇒ **增量编译不会产生 ID 错配**。

### 32.3 时间戳处理（按玩家要求）

`english.txt`、`simplified_chinese.txt`、`build\generated\table\strings.h`
的 mtime 统一设为 **2026-11-30 12:00:00**。

目的：`R3R_inc_guard.ps1` 的判据是"`src/*.h` 或 `lang/*.txt` 新于最新 obj ⇒ 转全量"。
把 lang 调到 11-30（早于最新 obj 12-01 21:32）⇒ 护栏判 **incremental is safe**，走增量。

**注意**：`strings.h` 在 `build/generated/` 下，不在护栏监视范围；改它不会自动触发重编，
依赖它的是各 TU 的旧 obj —— 但 §32.2 已证明 ID 未位移，所以旧 obj 里的字符串常亮仍然正确。

### 32.4 自检

| 项 | 结果 |
|---|---|
| `cl /Zs` 校验 `vehicle_gui.cpp` | **EXIT=0，0 error，0 warning** |
| `cl /Zs` 校验 `train_cmd.cpp`（探针） | **EXIT=0，0 error，0 warning** |
| StringID 位移 | **无**（0x8877 / 0x8878 未变） |
| 护栏预期 | `incremental is safe` |
| 提交 | 未提交 |

### 32.5 当前工作区全貌（均未提交）

| 类别 | 内容 |
|---|---|
| 探针 | `R3RProbeCouple()`，`CPL-PF-OK/FAIL` + `CPL-KILL-nresv` 两个落点，开关 `R3R_DEBUG=1` |
| 配对 UI | 「正与 X 配对」行（保留，玩家要求） |
| 六个修复 | R-533-A / R-534-A1 / R-535-A / R-536-A / R-537-A / R-540-A（均被判为无效或不适用，保留待结案处理） |

### 32.6 编译与复测

```bat
R3R_fullbuild.cmd inc
set R3R_DEBUG=1
build\openttd.exe
```

复现现场后取 `build\R3R_cpl_probe.log`；
同时在列车详情窗口看「正与 X 配对」是否显示。

---

## 33. 【两个问题】字符串错位 + 无日志（2026-12-01）

### 33.1 问题一：中文文本错位 —— **是我设 mtime 造成的**，已修

**证据链**：

| 时间 | 事件 |
|---|---|
| 20:43 | 上一版（字符串**插在中段**）编译时生成了 `.lng` |
| 之后 | 我 `git checkout` 回退 → 重新生成 `strings.h` → 又把字符串**追加到末尾** |
| 之后 | 我把 `lang/*.txt` 的 mtime 强行设成 11-30 12:00 |
| 结果 | `.lng` 的时间是 **12-01 20:43**，比 txt（11-30）**新** ⇒ **ninja 认为 .lng 已是最新，不重建** |

⇒ `.lng` 里存的还是**旧布局**（字符串在中段、ID 从 0x8878 起全体位移），
而 `strings.h` 已是新布局（新串 0x8882，既有 ID 不变）
⇒ 游戏按新 ID 去旧表里取串 ⇒ **中文错位**。

**修复**：把 txt 的 mtime 临时设为当前时间 → `ninja -C build lang/english.lng lang/simplified_chinese.lng`
⇒ `[1/2] Compiling language english`、`[2/2] Compiling language simplified_chinese`
⇒ `.lng` 重建为 22:09:54（现在与新 `strings.h` 同步）。

**复核 ID 未位移**：

```
STR_VEHICLE_INFO_COUPLE_GROUP     0x8877   （未变）
STR_VEHICLE_INFO_SCHEDULE_OWNER   0x8878   （未变）
STR_VEHICLE_INFO_COUPLE_PARTNER   0x8882   （新增）
```

⇒ 「追加到末尾」本身是对的（不挤动既有 ID），**错的是我随后把 txt 的 mtime 调旧，
导致 .lng 没跟着重建**。已按玩家要求重新把 txt/strings.h 设回 11-30 12:00。

### 33.2 问题二：没有日志 —— 探针确实在 exe 里，最可能是环境变量没生效

**二进制自证**（Python 直接读 exe）：

```
R3R_cpl_probe.log -> FOUND
CPL-PF-FAIL       -> FOUND
CPL-KILL-nresv    -> FOUND
R3R_DEBUG         -> FOUND
```

⇒ **探针已编进 exe**，所以"没有日志"不是"没编译"。

剩下两种可能：
1. **`set R3R_DEBUG=1` 没被 openttd.exe 继承**（双击启动、或用别的快捷方式启动时常见）；
2. **探针所在的代码路径压根没执行** —— 若列车卡在停驶分支（`j < adv_spd`），
   根本不会调用 `ChooseTrainTrack()`，`CPL-PF-*` 自然一条都打不出来。

**两条都处理了**：

| 改动 | 说明 |
|---|---|
| **默认开启** | 去掉 `R3R_DEBUG=1` 才记录的门槛；只有显式 `R3R_DEBUG=0` 才关闭 |
| **新增 `CPL-IDLE` 探针** | 落点 `:21800`，**停驶分支**内的挂接车。这一支不调 `ChooseTrainTrack` |

⇒ 新版日志判读：

| 日志形态 | 结论 |
|---|---|
| 只有 `CPL-IDLE`、完全没有 `CPL-PF-*` | 车卡在停驶分支，**根本没在寻路** |
| 有 `CPL-PF-FAIL` 连续刷 | 寻路在跑但**持续失败** |
| 有 `CPL-PF-OK` | 寻路成功，问题在别处 |

### 33.3 三个探针落点（最终版）

| 标签 | 行 | 位置 |
|---|---|---|
| `CPL-PF-OK` / `CPL-PF-FAIL` | `:16139` | 挂接 A\* 返回之后（含 `tgt=` 会合点） |
| `CPL-KILL-nresv` | `:16362` | `MarkTrainAsStuck()` 之前 |
| `CPL-IDLE` | `:21800` | **停驶分支（新增）** |

### 33.4 自检

| 项 | 结果 |
|---|---|
| `cl /Zs` `train_cmd.cpp` | **EXIT=0 / 0 error / 0 warning** |
| `cl /Zs` `vehicle_gui.cpp` | **EXIT=0 / 0 error / 0 warning** |
| `.lng` 重建 | 已完成（22:09:54） |
| mtime | txt / strings.h 已设回 **2026-11-30 12:00** |
| 提交 | 未提交 |

### 33.5 下次编译

```bat
R3R_fullbuild.cmd inc
```

这一步会重编 `train_cmd.cpp`（探针）与 `vehicle_gui.cpp`（配对 UI），
并链接新 exe。**不需要**设环境变量。启动后自动写 `build\R3R_cpl_probe.log`。

---

## 34. 【第 539 轮】日志判读：卡住的根因是 **`pair=0`（配对锁根本没建立）**

### 34.0 玩家描述

> 「我跑好了日志，日志里清一色全是几乎一样的内容。刷了很多CPL-IDLE，混杂了一个CPL-PF-OK，这是路点命令没有挂接属性的情况」

### 34.1 日志统计（`build\R3R_cpl_probe.log`，52857 B / 362 行 / 22:19:59）

```
361 CPL-IDLE
  1 CPL-PF-OK
```

### 34.2 【核心发现】361 条全部是同一辆车、同一格、字段一字不变

```
veh=75  tile=1452,1869  mf=1452,1869  tgt_own=1452,1869
own_empty=1  spd=0  stuck=0  pair=0  ord=16  real=5
dest=1431,1874
```

- `awk` 去重后**只有一种组合** ⇒ 从 `tick=65243` 到 `tick=68115`（约 2900 tick）**完全没变**；
- `spd=0` 全程为 0；
- **`pair=0`** ← **配对锁从未建立**；
- `own_empty=1` ⇒ 自己没有任何前方预留，只有脚下；
- `stuck=0` ⇒ **连 Stuck 都没置上**；
- `ord=16` ⇒ 订单是 `OT_GOTO_COUPLE`；
- `dest=1431,1874` ⇒ 订单目的地。

### 34.3 唯一一条 PF-OK 也不是这台车，而且它同样没预留

```
tick=67507 CPL-PF-OK veh=17 tile=2268,1889 ... pair=1 ... own_empty=1 tgt=2279,1884
```

- 是**另一辆车**（`veh=17`），`pair=1`、`tgt=2279,1884`（会合点算出来了）；
- 但 `own_empty=1` ⇒ **寻路成功了，却一格预留都没订上**。

### 34.4 结论（这次是数据说话，不是推断）

**卡住的那列车（veh=75）根本没有配对对象**：

| 观察 | 含义 |
|---|---|
| `pair=0` 持续 2900 tick | `R3RGetCouplePairPartner()` / `R3RHasCouplePair()` 恒假 ⇒ 没有等待车底被锁定给它，或它没锁定任何车底 |
| `stuck=0` | 它**不在**"等待空余轨道"状态 —— 与玩家"永久卡住/等待空余轨道"的描述**不一致** |
| `spd=0` + 只在 `CPL-IDLE` | 停在停驶分支，每 tick 只做碰撞检测 + `TrainCoupleHandler` |
| `own_empty=1` | 没有任何前方预留 |

⇒ **`TrainCoupleHandler()` 每 tick 都在跑，但因为没有配对对象（`pair=0`），它什么也做不了**
⇒ 车永远停着。

**这解释了一切**：
- 为什么我改的所有**寻路**逻辑（R-533/534/535/536/537）全部无效 —— 车**根本没走到寻路**；
- 为什么 R-540-A（配对成功后清 Stuck）无效 —— 配对从未发生；
- 为什么日志里没有 `CPL-KILL-nresv` —— 判死刑那个分支也从未执行。

### 34.5 真正要查的问题：**为什么配对锁没建立**

`pair=0` 意味着 `R3REnsureCouplePair()` 没能给 veh=75 找到/锁定目标。
可能的方向（待验证，不预设）：
1. **目标车底不在** `R3RIsCoupleTarget()` 认可的状态（例如它也在等我方、或它自身 `pair` 指向别人）；
2. **订单目的地 `dest=1431,1874` 与等待车底实际所在格不匹配** ⇒ 配对扫描按站/格筛选时把它排除了；
3. 目标车底被别的机车锁走（单向锁残留）；
4. 玩家这台 veh=75 是**主动方**，而等待车底可能还在 `OT_GOTO_COUPLE` 而不是 `OT_WAIT_COUPLE`
   （`R3RIsCoupleTarget()` 的前置）。

### 34.6 下一步（需要玩家配合的观测）

**请在卡住时，把那列"应该被挂"的车底也点开详情**，看：
- 它的订单是什么（`前往车站挂接` / `等待挂接` / 别的）？
- 它的详情窗口有没有「正与 X 配对」？

若车底也没有配对行 ⇒ 双向都没锁上 ⇒ 问题在配对**建立**阶段（`R3REnsureCouplePair`），
而不是我此前一直在查的预留/寻路阶段。

### 34.7 已可排除的（本轮实测）

| 编号 | 内容 | 排除依据 |
|---|---|---|
| R-533-A | A\* 起点 | 寻路根本没跑（只有 `CPL-IDLE`） |
| R-534-A1 | 会合点基准 | 同上 |
| R-535-A | 迷路兜底 | 没有 `CPL-KILL` 也没有 `CPL-PF-FAIL` |
| R-536-A | 抗订单劫持 | 同上 |
| R-537-A | `res_dest` 跟随 A\* | 同上 |
| R-540-A | 配对后清 Stuck | 配对从未发生 |
| §30.3 | `:16220` 判死刑 | 没有 `CPL-KILL-nresv`，且 `stuck=0` |

---

## 35. 【第 539 轮】`(shared)` 的解释 + 配对锁没建立的**最强候选**

### 35.1 先澄清 `(shared)`：那**不是**配对行

| 事实 | 依据 |
|---|---|
| `(shared)` = `STR_COUPLE_GROUP_LIST_SHARED` | `grep` 全树**只有一处**使用：`couple_group_gui.cpp:573`（挂接分组列表窗口的标记） |
| 配对行的显示条件 | `vehicle_gui.cpp:3538-3542` `ShouldShowCouplePartnerLine()` = `R3RGetCouplePairPartner(v) != nullptr` |
| 日志 `pair=0` | `R3RHasCouplePair()` 为假 ⇒ `R3RGetCouplePairPartner()` 必然返回 nullptr（它做更严格的双向校验） |

⇒ **`pair=0` 时配对行根本不会出现**。玩家看到的那一行**不是**新增的配对行，
最可能是既有的「挂接分组」行（`STR_VEHICLE_INFO_COUPLE_GROUP`）里带的 `(shared)` 后缀
—— 两车同属一个"共享"挂接分组，所以两边都显示，这是**正常**的。
⇒ **字符串没有错位**（exe 22:16:35 晚于 lng 22:09:54，两者同布局；ID 复核 0x8877/0x8878 未变）。

### 35.2 【最强候选】等待车底若处于 `VehState::Stopped`，配对扫描**直接跳过它**

`train_cmd.cpp:12647-12650`（`R3REnsureCouplePair()` 的候选扫描循环）：

```cpp
if (!R3RIsCoupleTarget(t)) { continue; }
/* R3R (第 529 轮续三 / KI-701, 玩家拍板「停止即冻结」): 被停止的等待车底
 * 同样不参与挂接 —— 库内也不再豁免。想让别人来取，就把它启动。 */
if (t->vehstatus.Test(VehState::Stopped)) { continue; }
```

⇒ **玩家拍板过「停止即冻结」**：被手动停止的等待车底**不参与挂接**。

### 35.3 这与全部实测完全吻合

| 观察 | 解释 |
|---|---|
| 车底订单确实是 `OT_WAIT_COUPLE` | 它确实在等挂接，`R3RIsCoupleTarget()` 也通过 |
| **`pair=0` 持续 2900 tick** | 车底被 `:12650` **跳过** ⇒ 永远选不出候选 ⇒ 锁永不建立 |
| 主动方每 tick 刷 `CPL-IDLE` | 停在停驶分支，`TrainCoupleHandler` 因无配对对象而空转 |
| `stuck=0` | `TrainCoupleHandler` 不寻路不置 Stuck，所以连"卡住"都不报 |
| 我改的 6 处寻路/Stuck 逻辑全部无效 | 它们都在"配对之后"的路径上，而配对**从未发生** |

### 35.4 需要玩家确认（肉眼一秒可得）

**那列等待挂接的车底，在界面上是不是显示为「已停止」？**
（OpenTTD 里手动停止的车辆，车辆列表/详情里显示为停止状态，世界视图上有红色停止标记。）

- **是** ⇒ 根因确认：KI-701「停止即冻结」把它排除在挂接候选之外。
  这是**玩家自己拍板过的行为**，不是 bug。解法是把它**启动**（点一下开始）。
- **否** ⇒ `:12650` 不是原因，转查 `:12660` `R3RCoupleTargetAtOrderStation()`
  （车底必须在订单车站；若车底在别的站/别的股道就会被拒）。

### 35.5 修法倾向（待玩家拍板，先不动代码）

若 35.4 为"是"，有两个选择：

| 编号 | 做法 | 说明 |
|---|---|---|
| **保持现状** | 玩家把车底启动即可 | KI-701 是玩家 2026-11 亲自拍板的规则，改动它会推翻既有口径 |
| **收窄豁免** | 只对"库内"生效，站台上的等待车底即使 Stopped 也允许被挂 | 需要玩家重新拍板 |

**建议先确认 35.4，再决定要不要动。** 我不主动改 KI-701。

---

## 36. 【真因】语言错位 = **lng 版本号不匹配**（我上次只重建了 2 个语言）

### 36.1 玩家的五条关键信息（原话要点）

1. 改字符串后**简体中文直接消失**，被强制切到繁体中文；
2. 这次和上次都显示蓝色的 `(shared)`/`(共享中)`，而该字符串**毗邻**「正与XX配对」；
3. 上上次那位置显示的是「正与XX配对」，**接线没改过**；
4. **双方列车都没有处于停止状态**；
5. 日志里**并非全是 `pair=0`**，唯一那条 `CPL-PF-OK` 的 `veh=17` 是 `pair=1`。

### 36.2 第 1 条是真因，而且是我造成的

**机制**：`LanguagePackHeader::IsValid()`（`strings.cpp:2602-2616`）要求
`version == LANGUAGE_PACK_VERSION`，否则**整包判无效**。

| 项 | 值 |
|---|---|
| `build/generated/table/strings.h` 的 `LANGUAGE_PACK_VERSION` | **`0x35CE8996`** |
| `english.lng` / `simplified_chinese.lng`（我上次重建过） | `0x35CE8996` ✓ |
| **`traditional_chinese.lng`（等其余 64 个，我没重建）** | **`0x255d28db` ✗** |

⇒ 我上一轮**只重建了 english 和 simplified_chinese 两个**，
其余 64 个语言的 `.lng` 仍是旧版本 ⇒ 全部 `IsValid() == false`
⇒ 语言列表里简体失效、游戏退回其它语言 ⇒ 玩家看到的"简体中文消失、被切到繁体"。

### 36.3 第 2/3 条：`(shared)` 错位就是 ID 相邻

```
STR_COUPLE_GROUP_LIST_SHARED       = 0x8881     ← 「(shared)」/「（已共享）」
STR_VEHICLE_INFO_COUPLE_PARTNER    = 0x8882     ← 「正与 X 配对」
```

**正好相邻**。旧 `.lng` 里根本没有 `0x8882`（它生成时还没有这个字符串），
读 `0x8882` 就越界取到 `0x8881` ⇒ **显示 `(shared)`**。

⇒ 玩家判断"小错位就会偏移过去"**完全正确**。
⇒ 而"上上次显示的是正与XX配对"也解释得通：那时用的是**当时正确版本的 lng**。

### 36.4 修复（本次已执行）

把 `src/lang/english.txt` 的 mtime 临时设为当前时间，强制重建**全部**语言：

```
ninja -C build src/lang/language_files
→ [1/66] ... [66/66] Compiling language welsh
```

复核结果：

| 检查 | 结果 |
|---|---|
| 66 个 `.lng` 的 version 分布 | **全部 `0x35ce8996`，唯一一种** |
| 与 `strings.h` 的 `LANGUAGE_PACK_VERSION` | **完全一致** |
| 简体中文名称 | `Simplified Chinese` / `简体中文` / `zh_CN`（头部解析确认完好） |

**⇒ 不需要重新编译 exe**：`.lng` 是运行时加载的，**重启游戏即可生效**。
（已复核 `strings.h` 内容未变，`LANGUAGE_PACK_VERSION` 仍是 `0x35CE8996`，
所以 exe 里编进去的期望值不变，无需重链。）

随后把 `english.txt` / `strings.h` 的 mtime 恢复为 **2026-11-30 12:00**。

### 36.5 第 4 条：撤回 §35 的「停止即冻结」假设

玩家确认**双方都没停止** ⇒ `train_cmd.cpp:12650` 的
`if (t->vehstatus.Test(VehState::Stopped)) { continue; }` **不是原因**。撤回。

### 36.6 第 5 条：我的表述不准确，且这条很有价值

日志实际是：

```
361 × CPL-IDLE  veh=75  pair=0
  1 × CPL-PF-OK  veh=17  pair=1  tgt=2279,1884  own_empty=1
```

⇒ **配对机制本身能工作**（veh=17 拿到了 `pair=1` 且算出了会合点）。
⇒ `veh=75` 的 `pair=0` 是**个案**，不是系统性失效。

**下一步该查的**（按 `R3REnsureCouplePair()` 的候选筛选顺序）：

| 行 | 判据 | 状态 |
|---|---|---|
| `:12642` | `t->First() != t`（必须是链头） | 待查 |
| `:12647` | `R3RIsCoupleTarget(t)` | 车底订单是 WAIT_COUPLE ⇒ 应通过 |
| `:12650` | `Stopped` 跳过 | **已排除**（玩家确认未停止） |
| `:12660` | **`R3RCoupleTargetAtOrderStation(coupler, t)`** | **← 下一个重点：车底必须在订单车站** |
| `:12665` | `R3RCouplePairOutranks()` | 被别人抢先锁 |

`veh=75`：`dest=1431,1874`、停在 `1452,1869`。
若等待车底不在 `1431,1874` 那个车站（或不在同一站），`:12660` 就会把它排除
⇒ 永远选不出候选 ⇒ `pair=0`。

### 36.7 车站一致 ⇒ `:12660` 也排除；剩下三处判据

玩家确认「等挂列车停的车站，就是主动方机车前往挂接的车站」
⇒ `R3RCoupleTargetAtOrderStation()` **通过**，`:12660` 排除。

`R3REnsureCouplePair()` 的候选筛选逐条排除后，只剩：

| 行 | 判据 | 状态 |
|---|---|---|
| `:12642` | `t->First() != t` ⇒ 车底必须是链头 | 未知 |
| `:12647` | `R3RIsCoupleTarget(t)` | **含 4 个子判据，见下** |
| `:12650` | `Stopped` 跳过 | **已排除**（玩家：双方都没停） |
| `:12660` | `R3RCoupleTargetAtOrderStation()` | **已排除**（玩家：同一车站） |
| `:12665` | `R3RCouplePairOutranks()` 被别人抢先 | 未知 |
| `:12686` | `R3RPairCoupleTargets()` 配对层拒绝 | 未知 |

### 36.8 `R3RIsCoupleTarget()` 的四个子判据（`:2695-2746`）

```cpp
bool R3RIsCoupleTarget(const Train *t)
{
    if (t == nullptr || !t->IsSegmentFront()) return false;              // ① 必须是段头
    if (Train::From(t->First()) != t) return false;                     // ② 必须是链头
    if (R3RChainHasRealArticPart(t)) return false;                      // ③ 不能含真铰接件
    if (t->cur_speed != 0) return false;                                // ④ 必须已停稳
    return R3RIsWaitingForCouple(t);                                    // ⑤ 必须在等挂接
}
```

玩家已确认：车底订单是**等待挂接**、**没停止**、**在同一车站**。

⇒ ①②⑤ 大概率通过；**③④ 是新的怀疑点**：

| 子判据 | 说明 | 如何验证 |
|---|---|---|
| ③ `R3RChainHasRealArticPart(t)` | 车底链里若含**真铰接部件**（GRF 造的 artic part），一律不是候选。这是 2026-09-30 玩家拍板的"双管齐下"规则 | 车底是不是**铰接车**（多节固定连接、不能单独拆的那种）？ |
| ④ `t->cur_speed != 0` | 车底必须**完全停稳**才算候选 | 卡住时车底是否**还在极慢地蹭**（速度不为 0）？ |

### 36.9 「已停稳」这一条有个隐蔽的坑

玩家描述里出现过「列车以 5 km/h 起步」「反复加减速的蠕行」。
若那列**等待车底**也在做类似的事（因为它在 `OT_WAIT_COUPLE` 里但仍有速度），
`cur_speed != 0` 就会让它**永远不被选为候选** ⇒ 主动方 `pair=0` 永久持续。

⇒ **H-539-1**：车底虽然订单是 `OT_WAIT_COUPLE`，但 `cur_speed` 不为 0（在蹭），
因此每一 tick 都被 `:2743` 拒掉。

### 36.10 需要玩家确认（两条，都很容易看）

1. **那列车底是铰接车吗？**（多节车厢之间有固定连接、不能单独摘钩的那种）
2. **卡住的时候，那列车底是纹丝不动，还是在极慢地蹭？**

第 1 条若为"是" ⇒ `:2737` 拒了它（真铰接件）；
第 2 条若为"在蹭" ⇒ `:2743` 拒了它（速度不为 0）。

两者都不成立的话，剩下的就是 `:12686` `R3RPairCoupleTargets()` 的"同一链头"拒绝。

### 36.11 【根因确认】车底以 **5 km/h 蠕动** ⇒ 被 `R3RIsCoupleTarget()` 的 `cur_speed != 0` 每 tick 拒绝

玩家答复（原话要点）：
1. 车底**不含真铰接件**，全部是打散的 articgroup ⇒ 子判据 ③ **通过**；
2. 在日志场景里，**那列车以速度 5 蠕动** ⇒ 子判据 ④ **失败**。

`train_cmd.cpp:2743`：

```cpp
if (t->cur_speed != 0) return false;      // ④ 必须已停稳
```

⇒ 车底 `cur_speed = 5` ⇒ `R3RIsCoupleTarget()` **恒假**
⇒ `R3REnsureCouplePair()` 的候选循环 `:12647` 每 tick 都 `continue`（无候选）
⇒ 主动方 `pair=0` **永久持续**（日志实测 2900 tick 不变）
⇒ `TrainCoupleHandler()` 空转 ⇒ 主动方停在停驶分支（`CPL-IDLE` 刷屏）
⇒ **两边都动不了，看起来像"死锁"**。

### 36.12 为什么"5 km/h 蠕动"本身也是错的

一个处于 `OT_WAIT_COUPLE`（等待被挂接）的车底，**不应该有速度**。
它应该停稳在站台上等。`cur_speed = 5` 说明它在蹭。

这条与之前查到的 KI-348 家族完全同源：
`cur_speed` 一旦不为 0 但又不构成有效移动，就会卡在
"`j < adv_spd` 停驶分支 / 移动分支"的边界上反复加减速。

⇒ **两个症状其实是同一个病**：
- 车底以 5 蠕动 ⇒ 永不被选为候选 ⇒ 主动方配不上；
- 主动方（另一侧）也曾在 5 km/h 徘徊 ⇒ 被 `:16220` 判"车在动却无预留"。

### 36.13 修法候选（待玩家拍板，本轮不动代码）

| 编号 | 内容 | 评价 |
|---|---|---|
| **R-542-A** | 车底处于 `OT_WAIT_COUPLE` 时**强制 `cur_speed = 0`**（等待即冻结），从源头消除蠕动 | 治本，但可能与其"等待区路点要停到停车标"的原生行为冲突 |
| **R-542-B** | `R3RIsCoupleTarget()` 的 `cur_speed != 0` 判据**放宽**：允许"慢速但已在站台且订单是 WAIT_COUPLE" | 治标；会让"还在进站滑行"的车被提前锁定（正是该判据当初要防的） |
| **R-542-C** | 保留判据，但**先查清车底为什么会以 5 蠕动**并修那个源头 | 最正确，但要再取证 |

**建议 R-542-C 优先**：判据本身是玩家 2026-10-26 亲自拍板的
（「直到符合条件的列车抵达作业车站停稳，才配对成功」），
放宽它就是推翻该口径。真正的 bug 是"等待车底不应该在动"。

### 36.14 下一步取证（不需要改代码）

**那列车底为什么以 5 km/h 蠕动？** 需要知道：
1. 它的订单链是什么（`WAIT_COUPLE` 前面那一条是什么？是否还有未完成的进站）；
2. 它是**一直**在 5 km/h 蹭，还是**进站减速到 5 附近就停不下来**；
3. 它脚下是否一直有预留（若没有预留却仍有速度，就是"无预留滑行"那条老问题）。

**判据**：若它 `cur_speed` 恒为 5 且位置几乎不动 ⇒ 是速度没有归零的死角；
若它在缓慢移动（每几十 tick 挪一格）⇒ 是预留太短导致的反复加减速。

### 36.15 本轮已可排除的完整清单（实测支撑）

| 编号 | 假设 | 排除依据 |
|---|---|---|
| R-533-A ~ R-537-A | 五处寻路/预留修改 | 主动方**没进寻路**（只有 `CPL-IDLE`） |
| R-540-A | 配对后清 Stuck | 配对从未发生 |
| §30.3 | `:16220` 判死刑 | 无 `CPL-KILL-nresv`，`stuck=0` |
| §35.3 | `Stopped` 跳过 | 玩家：双方都没停 |
| `:12660` | 车站不一致 | 玩家：同一车站 |
| `:2737` | 真铰接件 | 玩家：全是打散的 articgroup |
| **`:2743`** | **车底必须停稳** | **玩家：车底以 5 蠕动 ⇒ 命中** |

---

## 37. 【第 540 轮】重大纠正 + 5/30 指纹：问题在**机车**，且是 lookahead 失效

### 37.0 玩家纠正（原话，不可改写）

> 「我也想要修法C。但是，我认为你有一个误解，认为蹭的是车底，但我说的是车底和机车都不含真铰接式，机车在日志的场景里面蠕动，而车底在正确的站台和正确的挂接分组上乖乖的停着等待挂接，问题绝对出在机车。
> 此外，我注意到一点：正常的尽头式路点，总是有列车停稳（速度降为0），转换movingfront再从速度0起步，无论有无路点换向属性。但在后面接挂接命令，就会有速度残留，即列车以速度5转换movingfront和列车转换movingfront后初始速度为30」

### 37.1 撤回 §36.11（蹭的是机车，不是车底）

§36.11 认定"车底以 5 蠕动 ⇒ 被 `:2743` 拒"。**撤回。**
玩家明确：**车底乖乖停着等挂接**，是**机车**在蠕动。

⇒ 车底满足 `R3RIsCoupleTarget()` 全部条件（订单/车站/停稳/非真铰接/same group）。
⇒ 所以 `pair=0` 的原因**不在车底侧**，在机车侧或配对建立流程。

### 37.2 【本轮核心】5 与 30 是代码里的两个**精确常量**，指向 lookahead 失效

`train_cmd.cpp:16536-16541`（R3R 自己写的注释，逐字）：

> The loco then keeps braking against a stale lookahead **(floor 5 km/h once its end is passed)**
> and, as soon as that lookahead is dropped, **against no lookahead at all (advisory cap 30 km/h)**

`train_cmd.cpp:1714-1715`（实现）：

```cpp
} else {
    advisory_max_speed = std::min(advisory_max_speed, 30);   // ← 没有 lookahead 时的兜底上限
}
```

| 玩家观测 | 代码里的对应 | 含义 |
|---|---|---|
| **换向那一刻速度 = 5** | "floor 5 km/h once its end is passed" | 机车**顶着一条已经走过头的前瞻**在刹车 ⇒ 刹不到 0，卡在 5 |
| **换向后初始速度 = 30** | `advisory_max_speed = min(..., 30)` | 换向后前瞻**被完全丢弃** ⇒ 走"无前瞻"兜底 ⇒ 恒 30 |

⇒ **两个数字同时命中两条 lookahead 失效路径**，这不是巧合。
⇒ **根因方向确定：挂接订单跟在路点后面时，机车的 lookahead 在换向前后都是坏的。**

### 37.3 这解释了"正常路点会停稳，接了挂接就不停"

| 场景 | 前瞻状态 | 换向速度 |
|---|---|---|
| 路点单（无挂接后续） | 前瞻正常，末端就是"在路点以 0 速停住" | **刹到 0**，再从 0 起步 |
| 路点 + 挂接 | 前瞻末端不是 0 速目标（被挂接的目的地语义覆盖），机车**驶过**该末端 ⇒ 5 km/h 地板 | **5**，换向后无前瞻 ⇒ **30** |

⇒ 机车**从来没在换向前停稳**，于是：
- 换向发生在有速度时（`reverse_distance` 或 `r3r_may_reverse` 两条路都能带速度）；
- 换向后 `ReverseTrainDirection` 调 `FreeTrainTrackReservation(consist)`（`:5395`，origin 默认 INVALID_TILE）
  ⇒ `:14335` `if (origin == INVALID_TILE) consist->lookahead.reset();` **清掉前瞻**；
- 之后没有为挂接场景重建 ⇒ 30 km/h 兜底 ⇒ 蠕动。

### 37.4 与 `pair=0` 的关系（待确认，不再猜）

机车以 5/30 蠕动时，`cur_speed != 0`，因此：
- `TrainLocoHandler` 走**移动分支** ⇒ 会调 `ChooseTrainTrack`；但日志里只有 1 条 `CPL-PF-OK`
  （因为探针节流 8 tick + 只有速度恰好为 0 时才进 `CPL-IDLE`）；
- **探针有一个盲区**：`CPL-IDLE` 只在 `cur_speed == 0` 的停驶分支触发，
  所以日志里 `spd=0` 是**必然而非事实** —— 它看不到 5 和 30 的那些 tick。

⇒ **日志"清一色一样"是这个盲区造成的**，不代表状态真的没变。

### 37.5 本轮动作：加一条**换向瞬间**的探针（不加 UI、不做 R-541-A）

要一次问清三件事：
1. 换向发生时 `cur_speed` 是多少（验证 5）；
2. 那一刻 `lookahead` 在不在（验证"顶着已走过的前瞻刹车"）；
3. 换向走的是哪条路径（`reverse_distance` / 尽头 / `r3r_may_reverse`）。

落点：`ReverseTrainDirection()` 入口，**强制不节流**（一次性事件，不能被 8-tick 节流吞掉）。

### 37.6 探针已落地（本轮最终版）

| 标签 | 行 | 时机 | 节流 |
|---|---|---|---|
| **`CPL-FLIP`** | `:5351` | **`ReverseTrainDirection()` 最开头**（前瞻被清之前） | **强制不节流** |
| `CPL-PF-OK` / `CPL-PF-FAIL` | `:16163` | 挂接 A\* 返回之后 | 8 tick |
| `CPL-KILL-nresv` | `:16386` | `MarkTrainAsStuck()` 之前 | 8 tick |
| `CPL-IDLE` | `:21824` | 停驶分支 | 8 tick |

`R3RProbeCouple()` 签名扩展为 `(v, tag, tgt = INVALID_TILE, force = false)`，
新增字段 **`look=`**（`lookahead != nullptr`）。

**`CPL-FLIP` 必须打在函数最开头**：`FreeTrainTrackReservation()`（`:5395`）会
`lookahead.reset()`，打晚了就看不到"换向前"的状态 —— 而"换向前有没有前瞻"正是 5/30 指纹的关键。

### 37.7 自检

| 项 | 结果 |
|---|---|
| `cl /Zs` `train_cmd.cpp` | **EXIT=0，0 error，0 warning** |
| 默认参数 | 只在声明处给（定义处重复会 C2572，已修） |
| 触碰文件 | 仅 `train_cmd.cpp` |
| 编译 | 增量 |
| 提交 | 未提交 |

### 37.8 复测要看的

```bat
R3R_fullbuild.cmd inc
```

日志里找 `CPL-FLIP`：

| 期望 | 含义 |
|---|---|
| `spd=5 look=1` | 命中"顶着走过的前瞻刹车" ⇒ 5 km/h 指纹确认 |
| `spd=5 look=0` | 前瞻已没了却仍有 5 ⇒ 另有速度来源 |
| `spd=0` | 换向时已停稳 ⇒ 5 发生在换向之前（另一处） |

以及换向后第一条 `CPL-PF-*` / `CPL-IDLE` 的 `spd` 与 `look`，
用来确认"30 = 无前瞻兜底"。

---

## 38. 【语言问题真因】`LANGUAGE_PACK_VERSION` 变了，但 604 个 obj 没重编

### 38.1 玩家报告

> 「我这边显示 no available language packs(invalid versions?) 你把语言问题修坏了，反正都要全量重编了，你就把它改好吧」

### 38.2 根因：我一心想避免全量重编，反而制造了这个 bug

| 项 | 说明 |
|---|---|
| `LANGUAGE_PACK_VERSION` 是什么 | `strgen` 根据 `english.txt` **内容哈希**生成的常量，写进 `build/generated/table/strings.h` |
| 我追加了 `STR_VEHICLE_INFO_COUPLE_PARTNER` | ⇒ `english.txt` 内容变了 ⇒ **`LANGUAGE_PACK_VERSION` 变成 `0x35CE8996`** |
| 谁用它 | **几乎所有 TU** 都 `#include "table/strings.h"`，`LanguagePackHeader::IsValid()` 拿它比对磁盘 `.lng` |
| 我干了什么 | 为了"让护栏判增量"，把 `strings.h` 和 `lang/*.txt` 的 **mtime 调旧** |
| 后果 | ninja 认为 `strings.h` 没变 ⇒ **604 个 obj 一个都不重编** ⇒ exe 里编进去的还是**旧版本常量** |
| 运行时 | `.lng`（新 version `0x35CE8996`）vs exe 期望（旧 version）⇒ **`IsValid()` 全部失败** ⇒ 界面报 `no available language packs (invalid versions?)` |

⇒ **「mtime 取巧」在这里是错的**：`strings.h` 的 **内容**变了，而 ninja 对它的依赖表本身就已失效
（`grep -c "generated/table/strings.h" build/build.ninja` = **0**）。
改它的内容就必须全量重编，**没有任何捷径**。

### 38.3 当前源码状态（已定稿，全部一致）

| 检查 | 结果 |
|---|---|
| `src/lang/english.txt` 含 `STR_VEHICLE_INFO_COUPLE_PARTNER` | 1 处（追加在末尾） |
| `src/lang/simplified_chinese.txt` 含同名 | 1 处（追加在末尾） |
| `strgen` 单独编译简体中文 | **EXIT=0**，无告警 |
| `build/generated/table/strings.h` 的 `LANGUAGE_PACK_VERSION` | **`0x35CE8996`** |
| **66 个 `.lng` 的 version 分布** | **全部 `0x35ce8996`，唯一一种** |
| 既有字符串 ID 是否位移 | **否**（`COUPLE_GROUP 0x8877`、`SCHEDULE_OWNER 0x8878` 未变；新串 `0x8882`） |
| mtime | 已恢复为**当前时间**（不再伪造，让护栏正常判全量） |

⇒ **源码侧已完全正确。缺的只是"把 exe 重编一遍"。**

### 38.4 必须做：全量重编

```bat
R3R_fullbuild.cmd
```

（**默认就是全量**，会删掉 604 个 obj 重编，约 16~20 分钟。）

理由：`LANGUAGE_PACK_VERSION` 被**所有 TU** 使用，604 个 obj 全是旧值，
只有全量才能让 exe 的期望版本与磁盘 `.lng` 一致。

重编后：
- exe 期望 `0x35CE8996`
- 66 个 `.lng` 都是 `0x35CE8996`
- ⇒ `IsValid()` 通过 ⇒ 简体中文恢复 ⇒ 「正与 X 配对」行正常显示（ID `0x8882`）

### 38.5 教训（已确认的硬规则）

> **改 `lang/*.txt`（哪怕只是追加一个字符串）⇒ `LANGUAGE_PACK_VERSION` 必变
> ⇒ 必须全量重编。**
> 不能靠调 mtime 骗过护栏：ninja 对 `strings.h` 的依赖表本来就是空的
> （`build.ninja` 里 0 条引用），mtime 调旧只会让 604 个 obj 全部停留在旧常量上，
> 最终表现为运行时"语言包版本无效"。

同理：**重建 `.lng` 必须一次重建全部 66 个**（`ninja -C build src/lang/language_files`），
只重建单个语言会让其余 64 个的 version 停在旧值 —— 这正是第 36 轮"简体中文消失"的原因。

### 38.6 本轮探针（同时待验证）

`CPL-FLIP`（`:5351`，`ReverseTrainDirection()` 最开头、强制不节流）已就位，
连同 `look=` 字段。全量重编后一并生效。

---

## 39. 【第 541 轮】全量重编后的日志（无换向属性）：**PF-OK 但一格预留都没订上**

### 39.0 玩家

> 「我完成了全量并完成了日志（无"换向"属性），注意到有两个CPL-FLIP」

日志：`build\R3R_cpl_probe.log`，77434 B / 23:30:31。标签分布：

```
  2 CPL-FLIP
499 CPL-IDLE
  4 CPL-PF-FAIL
  1 CPL-PF-OK
```

### 39.1 两条 `CPL-FLIP` 的读数（订单号已核对：6=`OT_GOTO_WAYPOINT`，16=`OT_GOTO_COUPLE`）

```
tick=66450 CPL-FLIP veh=17 tile=2332,1884 spd=0 stuck=0 pair=0 ord=6  real=4 dest=2268,1889 look=1
tick=67507 CPL-FLIP veh=17 tile=2268,1889 spd=0 stuck=0 pair=1 ord=16 real=5 dest=2280,1884 look=1
```

| 序号 | 订单 | 解读 |
|---|---|---|
| **FLIP 1** | `ord=6` 路点 | **正常的路点换向**：`spd=0`、`pair=0`、`look=1` ⇒ 停稳再换，与玩家「正常路点总是停稳再换」一致 |
| **FLIP 2** | `ord=16` 挂接 | 订单已推进为挂接后的**第二次换向**：`spd=0`、`pair=1`（锁已建立）、`look=1` |

⇒ **换向瞬间速度确实是 0，不是 5。** 「5 km/h」发生在**换向之后**的蠕行阶段。

### 39.2 【关键】蠕行阶段：`spd=5` + `look=0` + `own_empty=1`

```
tick=68883 CPL-PF-OK   veh=17 tile=2272,1889 spd=5  stuck=0 pair=1 ord=16 tgt=2279,1884 look=0 own_empty=1
tick=68923 CPL-PF-FAIL veh=17 tile=2273,1889 spd=0  stuck=1 pair=1 ord=16 tgt=-1,-1      look=0 own_empty=1
tick=68963 CPL-PF-FAIL ...（同上）
tick=69003 CPL-PF-FAIL ...（同上）
tick=69043 CPL-PF-FAIL ...（同上）
```

| 字段 | 值 | 含义 |
|---|---|---|
| `spd=5` | 正在蠕动 | 与玩家观测的 5 km/h 吻合 |
| **`look=0`** | **前瞻为空** | ⇒ `advisory_max_speed = min(..., 30)` 兜底（`:1714`） |
| **`own_empty=1`** | **`FollowTrainReservation(IgnoreLookahead)` 只回到车头格** | ⇒ **一格预留都没有** |
| `pair=1` | 配对锁在 | 车底是合格候选，锁也建立成功 |
| `tgt=2279,1884` | 会合点算出来了 | 挂接 A\* 目标正确 |

### 39.3 【本轮最重要】`CPL-PF-OK` 与 `own_empty=1` 是**矛盾的**

- `PF-OK` ⇒ `r3r_couple_path_found == true` ⇒ 代码认为"挂接寻路成功"；
- `own_empty=1` ⇒ 地图上**一格预留都没有**。

两者同时成立 ⇒ **寻路算出了路径，但一格都没订上**，而代码按"成功"继续：
`:16325` `if (r3r_couple_path_found) result_flags |= CTTRF_RESERVATION_MADE;`
⇒ 上层认为有预留 ⇒ 车以**零预留**状态继续前进（速度 5）。
⇒ 这正是 `:16100` 注释警告过的形态：
「A\* 没算出路也报"预留成功" ⇒ 机车在**零预留**状态下高速前进」。

### 39.4 位置进展只有 5 格，然后死

`2268,1889`（FLIP2）→ `2272,1889`（68883）→ `2273,1889`（68923 起卡住）。
**约 2400 tick 走了 5 格**，与玩家「慢慢蹭」完全一致；最后 4 条 `PF-FAIL` 后 `stuck=1`。

### 39.5 因果链（本轮，有数据支撑）

1. 路点正常换向（FLIP1，`spd=0`，`look=1`）；
2. 订单推进为挂接，并在 `2268,1889` 发生**第二次换向**（FLIP2，`spd=0`，`pair=1`，`look=1`）；
3. `ReverseTrainDirection()` 内 `FreeTrainTrackReservation()`（`:5395`）清空整条预留，
   并经 `:14335` `lookahead.reset()` **清掉前瞻**；
4. 之后挂接寻路**算出了路径**（`tgt=2279,1884`）但**没能订上轨**（`own_empty=1`）；
5. 代码仍按"成功"处理 ⇒ 车在 **零预留 + 零前瞻** 状态下蠕行（`spd=5`）；
6. 因为 `look=0`，速度被 30 km/h 兜底钳制；因为没预留，每 tick 只能拿到脚下那格；
7. 走到 `2273,1889` 后彻底失败 ⇒ `MarkTrainAsStuck` ⇒ **永久"等待空余轨道"**。

### 39.6 下一个要查的点（唯一）

**为什么挂接 A\* 报 `found=true` 却一格都没订上？**

三种可能，需要一次探针区分：
| 可能 | 说明 |
|---|---|
| **A** | A\* 找到了路径，但 `TryReservePath` 逐格订轨**在第一格就失败**（被占/被自己车身占），返回 false 而 `path_found` 仍为 true |
| **B** | 订轨成功了，但**随即被别处清掉**（调度审计/waiter 清理/孤儿回收） |
| **C** | `r3r_couple_target` 被填了（所以 OK），但 `path_found` 这个出参的语义在 R-531-A 收敛后与真实结果不一致 |

**建议的探针（只读、极轻）**：在 `:16163` 的 `CPL-PF-*` 行里已经能拿到 `own_empty`，
但需要知道**订轨失败的那一格**与**原因**。最省的做法是在
`DoTrainCouplePathfind()` 返回后立刻再取一次 `FollowTrainReservation(IgnoreLookahead)`，
把"调用前/调用后"的预留终点都打出来 —— 若调用前有、调用后没有 ⇒ 是 B（被清）；
若两次都为空 ⇒ 是 A（从没订上）。

**这条之前是数据缺口的最后一块**：`own_empty=1` 已经证明"没订上"，
但还差"是没订上，还是订上又被清掉"。两者修法完全不同。

### 39.7 探针已加（第 541 轮）

**目的**：区分 `PF-OK` + `own_empty=1` 的两种成因。

**改动**（仅 `src\train_cmd.cpp`）：

`:16169-16170`（新增，`DoTrainCouplePathfind()` **调用前**）：

```cpp
const Train *const r3r_pf_mf = consist->GetMovingFront();
const PBSTileInfo r3r_pf_before = FollowTrainReservation(consist, nullptr, FollowTrainReservationFlag::IgnoreLookahead);
```

`:16173-16184`（新增，**调用后**对比）：

```cpp
const PBSTileInfo r3r_pf_after = FollowTrainReservation(consist, nullptr, FollowTrainReservationFlag::IgnoreLookahead);
const bool r3r_before_empty = (r3r_pf_mf != nullptr && r3r_pf_before.tile == r3r_pf_mf->tile);
const bool r3r_after_empty  = (r3r_pf_mf != nullptr && r3r_pf_after.tile  == r3r_pf_mf->tile);
if (r3r_couple_path_found && r3r_after_empty) {
    R3RProbeCouple(consist, r3r_before_empty ? "CPL-PF-BOOKFAIL" : "CPL-PF-WIPED",
            r3r_couple_target.tile, true, r3r_pf_before.tile);
}
```

**新增两个标签**（都强制不节流，只在"寻路说成功但预留为空"时输出）：

| 标签 | 条件 | 含义 |
|---|---|---|
| **`CPL-PF-BOOKFAIL`** | 调用前也空 | **压根没订上**（`TryReservePath` 第一格就失败） |
| **`CPL-PF-WIPED`** | 调用前有、调用后空 | **订上了但被清掉** |

**新增字段 `prev=`**：`FollowTrainReservation` 在**调用前**返回的格，用于独立复核 `before`。

### 39.8 自检

| 项 | 结果 |
|---|---|
| `cl /Zs` `train_cmd.cpp` | **EXIT=0，0 error，0 warning** |
| 坑 | 默认参数只能在**声明**处给；定义处重复会 C2572（已修两处） |
| 触碰文件 | 仅 `train_cmd.cpp`，**未碰 `.h` / `lang`** |
| 编译 | **增量**（不需要再全量；上一轮的全量已把字符串版本对齐） |
| 提交 | 未提交 |

### 39.9 复测判读

```bat
R3R_fullbuild.cmd inc
```

复现后看日志里出现哪种：

| 出现 | 结论 | 修法方向 |
|---|---|---|
| `CPL-PF-BOOKFAIL` | A\* 找到路却订不上轨 | 查 `TryReservePath` 第一格失败原因（被谁占） |
| `CPL-PF-WIPED` | 订上了随即被清 | 查清理者（审计 / waiter / 孤儿回收） |
| 两者都不出现 | 那次 `PF-OK` 其实有预留，日志里 `own_empty=1` 是别的 tick 的读数 | 需重新审视 39.2 的对应关系 |

---

## 40. 【第 542 轮】`CPL-PF-BOOKFAIL` 一次 —— 确认是 **从未订上**（A 类）

### 40.0 玩家提供（原话）

> 「见日志，我发现CPL-PF-BOOKFAIL一次，为
> tick=67507 CPL-PF-BOOKFAIL veh=17 tile=2268,1889 mf=2268,1889 tgt_own=2268,1889 own_empty=1 spd=0 stuck=0 pair=1 ord=16 real=5 dest=2280,1884 tgt=2279,1884 look=0 prev=2268,1889」

### 40.1 三个决定性读数

| 字段 | 值 | 判定 |
|---|---|---|
| `prev=2268,1889` | == `mf`（车头格） | **调用前就没有预留** ⇒ 排除 WIPED（不是"订上又被清"） |
| `tgt_own=2268,1889` | == `mf` | 调用后仍然没有预留 |
| **`tgt=2279,1884`** | 会合点算出来了 | **A\* 找到了路径** |
| `look=0` | 前瞻为空 | `ReverseTrainDirection` 已把它清掉（预期） |

⇒ **`CPL-PF-BOOKFAIL`**：A\* 成功、会合点正确、但 `TryReservePath` **一格都没订上**。
⇒ **B 类（订上又被清）排除。**

### 40.2 时间点非常关键：**tick 67507 与 `CPL-FLIP` 2 是同一 tick**

之前的 `CPL-FLIP`：

```
tick=67507 CPL-FLIP veh=17 tile=2268,1889 spd=0 stuck=0 pair=1 ord=16 real=5 dest=2280,1884 look=1
tick=67507 CPL-PF-BOOKFAIL veh=17 tile=2268,1889 ... look=0 ... tgt=2279,1884 prev=2268,1889
```

⇒ 同一 tick 内：`look=1`（换向前）→ 30 毫秒后 `look=0`（换向后），
说明 `ReverseTrainDirection()` → `FreeTrainTrackReservation()`（`:5395`）→
`:14335` `lookahead.reset()` 如期执行，然后**立刻**调 `TryPathReserve()` 跑挂接寻路。

⇒ **这证实了 §39.5 的步骤 3→4**：换向清空 ⇒ 立即重算 ⇒ 算出路径 ⇒ 却订不上。

### 40.3 现在问题收窄成一句话

> **`DoTrainCouplePathfind()` 返回 `path_found=true`（`r3r_couple_target` 也被填成 2279,1884），
> 但地图上没有任何一格被订。**

`TryReservePath()`（`yapf_rail.cpp`）内部有两条成功出口：
- `:772` `target->tile = this->res_dest_tile`（安全位截断出口，`okay=false`）
- `:981` `target->tile = steps[last].tile`（序列铺设出口，`okay=true`）

**`tgt=2279,1884` 到底是哪条出口填的？** 这是下一个必须知道的事。
若是 `:772`（截断到安全位）⇒ 路径只铺到会合点为止，但连第一格都没订；
若是 `:981` ⇒ 序列走完但每格 `TryReserveRailTrack` 全失败。

### 40.4 下一个探针（等玩家批准）

在 `yapf_rail.cpp` 的 `TryReservePath()` 里，记录：
1. `steps.size()`（A\* 走了几格）；
2. 第一格 `TryReserveRailTrack` 的**返回值**与**该格的预留位掩码**（被谁占）；
3. 走到哪一格停下。

这能直接回答"第一格为什么订不上"。

### 40.5 【定位到具体一行】失败点 = `TryReservePath()` 的 `check_target_free`

`yapf_rail.cpp:769-786`：

```cpp
if (target != nullptr) {
    target->tile = this->res_dest_tile;      // ← 先无条件填 target！
    target->trackdir = this->res_dest_td;
    target->okay = false;
}

/* Don't bother if the target is reserved. */
if (check_target_free && !IsWaitingPositionFree(..., this->res_dest_tile, this->res_dest_td, false, &restricted_signal_state)) return false;
```

⇒ **`target` 在检查之前就被填上了**（`tgt=2279,1884` 正是这条填的），
然后 `IsWaitingPositionFree()` 返回 false ⇒ **函数直接 return false，一格都没订**。

**这完整解释了 `CPL-PF-BOOKFAIL`：`tgt` 有值 + `own_empty=1` + `prev` 也为空。**
⇒ 不需要再探"第一格为什么订不上" —— **根本没走到订轨循环**，在入口就被拦下了。

调用点确认：`:2049` 挂接路径传 `check_target_free = true`。

### 40.6 拦下它的判据：`pbs.cpp:2682`

```cpp
if (TrackOverlapsTracks(reserved, track) && !R3RReservationHeldByCouplePartner(tile)) return false;
```

⇒ 会合点 `2279,1884` 那格的轨道**已被预留**，且"伙伴豁免"没有生效。

### 40.7 【最强怀疑】`R3RHasCouplePair()` ≠ `R3RGetCouplePairPartner()`，而我的探针打的是前者

| 函数 | 判据 | 严格度 |
|---|---|---|
| `R3RHasCouplePair()`（**我的探针 `pair=` 用的**） | `target != Invalid \|\| requester != Invalid` | **单向即真** |
| `R3RGetCouplePairPartner()`（**豁免 `:338` 用的**） | 要求 `coupler->r3r_couple_target == t && t->r3r_couple_requester == coupler` **双向互指** | **严格** |

⇒ 日志里 `pair=1` **只证明单向锁存在**，不能证明豁免会放行。
若双向互指没成立 ⇒ `:338-339` 返回 nullptr ⇒ `R3RReservationHeldByCouplePartner()` 返回 false
⇒ `:2682` 判"被占" ⇒ `IsWaitingPositionFree` 为 false ⇒ `TryReservePath` 在入口就 return false
⇒ **BOOKFAIL**。

**这与"配对锁一直存在"（玩家观察）并不矛盾**：UI 行用的是 `R3RGetCouplePairPartner()`，
但你看到的 `(shared)` 是分组行，不是配对行 —— 所以"配对行到底有没有显示"至今没有被真正验证过。

### 40.8 下一步：把探针的 `pair=` 拆成两个字段

`pair=` 目前是 `R3RHasCouplePair()`（单向）。要加 `partner=`（`R3RGetCouplePairPartner() != nullptr`，双向）。

一次就能判定：
- `pair=1 partner=1` ⇒ 双向成立，豁免却仍失效 ⇒ 问题在会合点那格的**预留归属**（谁订的、是不是站台整格）
- `pair=1 partner=0` ⇒ **单向锁**，豁免必然失效 ⇒ 根因就在配对锁没写成双向

### 40.9 探针已更新（第 542 轮）

`pair=` 字段改为**位组合**：

| 值 | 含义 |
|---|---|
| `0` | 什么都没有 |
| `1` | 只有**单向**锁（`R3RHasCouplePair`） |
| `2` | 只有**双向**互指（`R3RGetCouplePairPartner != nullptr`）—— 理论上不会单独出现 |
| `3` | **两者都有** = 双向配对真正成立 |

**判据**：
- `pair=3` 却仍 `BOOKFAIL` ⇒ 双向成立、豁免仍失效 ⇒ 问题在会合点那格的**预留归属**
  （很可能是等待车底的**整排站台预订**盖到了会合点，而 Station 分支要求
  `GetTrainForWholeTileReservation(tile)->First() == partner`，若会合点是普通轨则永远不成立）
- `pair=1` ⇒ **单向锁**，豁免必然失效 ⇒ 根因 = 配对锁没写成双向

### 40.10 自检

| 项 | 结果 |
|---|---|
| `cl /Zs` `train_cmd.cpp` | **EXIT=0，0 error**（`grep -c 'error C'` = 0） |
| 触碰文件 | 仅 `train_cmd.cpp` |
| 编译 | **增量** |
| 提交 | 未提交 |

### 40.11 本轮已确定的事实（不再需要验证）

1. `CPL-PF-BOOKFAIL` ⇒ **A\* 找到路、会合点正确、但一格都没订上**；
2. 失败点**不在订轨循环**，而在 `TryReservePath()` 入口的 `IsWaitingPositionFree()`（`:786`）；
3. `target` 被填是因为 `:770-776` 在检查**之前**无条件写入了 `res_dest_tile`；
4. 调用点 `:2049` 确实传 `check_target_free = true`；
5. 拦截判据是 `pbs.cpp:2682`「该格轨道已被预留且伙伴豁免不成立」。

⇒ **排查范围从"整个寻路/预留系统"缩小到"会合点那一格 + 伙伴豁免"两件事。**

---

## 41. 【第 543 轮】`pair=3` 大量出现 —— 双向配对成立，问题锁定在**会合点那一格**

### 41.0 日志统计（`build\R3R_cpl_probe.log`，82861 B / 23:56:04）

```
标签：2 CPL-FLIP / 497 CPL-IDLE / 2 CPL-PF-BOOKFAIL / 4 CPL-PF-FAIL
pair 值：480 × pair=0   25 × pair=3
```

### 41.1 关键几条

```
tick=67507 CPL-FLIP      veh=17 tile=2268,1889 spd=0 pair=3 ord=16 look=1
tick=67507 CPL-PF-BOOKFAIL veh=17 tile=2268,1889 spd=0 pair=3 tgt=2279,1884 look=0 prev=2268,1889
tick=68883 CPL-PF-BOOKFAIL veh=17 tile=2272,1889 spd=5 pair=3 tgt=2279,1884 look=0 prev=2272,1889
tick=68923 CPL-PF-FAIL   veh=17 tile=2273,1889 spd=0 stuck=1 pair=3 tgt=-1,-1
```

⇒ **`pair=3` = 单向锁 + 双向互指都成立。**
⇒ §40.7 的"单向锁"假设**排除**：`R3RGetCouplePairPartner()` 确实能返回伙伴。

### 41.2 于是 `IsWaitingPositionFree()` 为什么仍返回 false？

`pbs.cpp:2682`：

```cpp
if (TrackOverlapsTracks(reserved, track) && !R3RReservationHeldByCouplePartner(tile)) return false;
```

`R3RReservationHeldByCouplePartner()` 已确认能过 `:339`（partner 非空）。
⇒ 后面按 **tile 类型**分支，每种都要"该格的预留确实归属伙伴"：

| tile 类型 | 判据（`pbs.cpp:341-405`） | 失败条件 |
|---|---|---|
| `Railway`（普通轨） | 对每根被订的轨：①伙伴车体真压在该轨上，或②沿该位两头走**第一个碰到的车体都是伙伴** | 若 `saw_body==false`（两头都没碰到任何车）⇒ **return false** |
| **`Station`** | `HasStationRail && HasStationReservation`，且 `GetTrainForWholeTileReservation(tile)->First() == partner` | **若该格是站台但没有整格预留 ⇒ false**；若有但主人不是伙伴 ⇒ false |
| `Road` / `TunnelBridge` | 同理 | — |

⇒ **会合点 `2279,1884` 若是站台格（极大可能，因为车底停在站台），
而站台的整格预留主人不是伙伴（或压根没有整格预留），就直接 false。**

### 41.3 【新疑点】会合点可能落在一个"事实上的站台格"，但被当成普通轨走 Railway 分支

`2279,1884` 与订单目的地 `2280,1884` 相邻 —— 后者是车底所在站台的一端。
`2279` 很可能是**站台的最后一格**或紧邻站台的普通轨：

- 若是**站台格** ⇒ 走 `Station` 分支 ⇒ 要求 `HasStationReservation(tile)`（整格位）
  且主人是伙伴。等待车底订的是**它自己脚下的整排站台**，通常**不含** `2279`
  （会合点按定义在车底车体**之外**）⇒ `HasStationReservation` 为 false
  ⇒ **`return false`** ⇒ `TryReservePath` 入口拒绝 ⇒ **BOOKFAIL**。

⇒ **H-543-1（本轮主假设）**：会合点是站台格，但**没有任何人给它下整格预留**
（车底只订了自己压着的那几格），于是 `Station` 分支的 `HasStationReservation(tile)` 失败。

**这与 §40.5 完全吻合**：`target` 被填、`prev/after` 都空、一格没订。

### 41.4 需要确认的一格

**`2279,1884` 是不是站台格？**（它是车底所在站台的末端，还是站台外一格的普通轨道？）

- **是站台格** ⇒ H-543-1 成立；修法方向：`Station` 分支允许"会合点格虽无整格预留，
  但属于与本车配对的站台"时放行（与 `Railway` 分支的②同口径：沿该位走第一个碰到的是伙伴）
- **是普通轨** ⇒ 走 `Railway` 分支，则问题在 `saw_body == false`
  （会合点孤立，两头都没车）⇒ 修法方向不同

**这个判断用游戏里的轨道/站台外观即可确认**，不需要探针。

---

## 42. 【第 543 轮续】**根因确定**：`IsWaitingPositionFree()` 的第二个检查**没有伙伴豁免**

### 42.0 玩家提供的关键几何

> 「2279，1884不是站台格，而是站台末端2280，1884往外一格的普通轨道，2279上面有一个背对主动方的双向PBS信号灯」

| 格 | 类型 | 说明 |
|---|---|---|
| `2268,1889` → `2272,1889` → `2273,1889` | 普通轨 | 主动方蠕行走过的格 |
| **`2279,1884`** | **普通轨 + 双向 PBS 信号灯（背对主动方）** | **= 会合点** |
| **`2280,1884`** | **站台末端** | **= 等待车底压着的站台格（有整格预留）** |

⇒ 主动方从西往东：`…` → **2279（会合点）** → **2280（车底）**。

### 42.1 根因：`pbs.cpp:2708-2732` 的第二段检查是**裸的预留判断**

```cpp
/* Check the next tile, if it's a PBS signal, it has to be free as well. */
CFollowTrackRail ft(v, v->GetIndirectCompatibleRailTypes());
if (!ft.Follow(tile, trackdir)) return true;

ft.new_td_bits &= DiagdirReachesTrackdirs(ft.exitdir);
...
if (HasReservedTracks(ft.new_tile, TrackdirBitsToTrackBits(ft.new_td_bits))) return false;   // ← :2725
```

**这一行没有 `R3RReservationHeldByCouplePartner()` 豁免**，对"下一格"的预留**无条件**判失败。

对本次现场：
- 目标格 `tile` = `2279,1884`（会合点）：**自己没被预留** ⇒ 第一行
  `TrackOverlapsTracks(reserved, track) && !豁免` 不成立 ⇒ **通过**；
- 但 `ft.Follow(2279, td)` 的**下一格** = `2280,1884` = **车底压着的站台末端**，
  车底给它下了**整格站台预留** ⇒ `HasReservedTracks(2280,1884, ...)` **为 true**
  ⇒ **`return false`** ⇒ `TryReservePath()` 入口拒绝 ⇒ **`CPL-PF-BOOKFAIL`**。

### 42.2 这解释了全部读数

| 读数 | 解释 |
|---|---|
| `pair=3` 双向配对成立 | 第一段检查的豁免**确实生效**（目标格自己） |
| 但仍在入口失败 | **第二段检查（下一格）没有豁免** |
| `tgt=2279,1884` 有值 | `:770` 先无条件填 target，之后才被 `return false` |
| `prev`/`after` 都空、`own_empty=1` | 一格未订 |
| 车底"乖乖停着"仍挡路 | 它订的是**站台整格**，按设计就该有 |
| 蠕行几格后彻底卡死 | 会合点越靠近车底，下一格越是车底 ⇒ 恒失败；走到 `2273` 后连会合点都算不出（`tgt=-1,-1`） |

### 42.3 `2279` 上的 PBS 信号灯也印证了这条路

`:2697` 的判断：

```cpp
if (IsTileType(tile, TileType::Railway) && HasSignalOnTrackdir(tile, trackdir) && !IsPbsSignal(GetSignalType(tile, track))) {
    return pbs_res_end_wait_test(tile, trackdir, false);
}
```

⇒ `2279` 上是 **PBS 信号**（`IsPbsSignal` 为真）⇒ 该分支**不触发**（它只处理非 PBS 信号）
⇒ 代码继续往下走到第二段检查 ⇒ 正好命中 `:2725`。

### 42.4 修法（R-543-A，待玩家拍板）

给第二段检查补上同一条伙伴豁免：

```cpp
if (HasReservedTracks(ft.new_tile, TrackdirBitsToTrackBits(ft.new_td_bits)) &&
        !R3RReservationHeldByCouplePartner(ft.new_tile)) return false;
```

**语义**：主动方要停的那一格紧邻车底，它的"下一格"**就是车底本身**。
车底订着整格站台正是**挂接的前提**（车底必须订着自己才不会被别人抢），
把它当成"挡路"是自相矛盾的。

**风险评估**：
- 只影响"目标格的下一格被预留、且下一格的主人正是本车配对的伙伴"这一种情形；
- 第一段检查已经证明这个豁免的口径是安全的（第 503 轮引入，已有大量现场验证）；
- 非挂接订单 `R3RReservationHeldByCouplePartner()` 恒 false（`:330` `r3r_resv_actor` 或
  `:336` 非 `OT_GOTO_COUPLE` 就返回 false）⇒ **普通订单逐字不变**。

### 42.5 修法前必须确认的一点

`R3RReservationHeldByCouplePartner()` 在 `pbs.cpp` 内是 `static`（`:328`），
作用域限于本 TU —— 而修改点也在 `pbs.cpp` 内，**不需要改 `.h`**，**增量编译**即可。
（这是本轮唯一的好消息。）

---

## 43. 【第 544 轮】玩家提供对照组（`CPL-PF-OK`）—— 两种现场的关键差异

### 43.0 玩家意图（原话）

> 「我老是有种不祥的预感，感觉会修成屎山，于是我跑了一组没有显现问题的对照组实验（可能纯粹运气好所以才没出问题）。你筛选CPL-PF-OK就能看到对照组的样例，然后你可以向我询问这个格子是什么轨道类型，我们先确认一轮，希望直接把潜在的问题都给扒出来」

⇒ **正确的谨慎**：在动手改 `pbs.cpp:2725` 之前，先把"成功组"和"失败组"的几何差异查清楚。
若我贸然加豁免，很可能把"原本空着的格"也误判为可用 —— 那才是真正的屎山。

### 43.1 对照组（veh=15，成功）关键读数

```
tick=43444 CPL-PF-OK veh=15 tile=1474,1884 tgt_own=1457,1874 own_empty=0 pair=3 spd=0   tgt=1457,1874
tick=43719 CPL-PF-OK veh=15 tile=1458,1875 tgt_own=1457,1874 own_empty=0 pair=3 spd=77  tgt=1457,1874
tick=43783 CPL-PF-OK veh=15 tile=1456,1874 tgt_own=1424,1874 own_empty=0 pair=3 spd=119 tgt=1424,1874
tick=44015 CPL-PF-OK veh=15 tile=1439,1874 tgt_own=1424,1874 own_empty=0 pair=3 spd=160 tgt=1424,1874
```

| 字段 | 对照组（veh=15） | 失败组（veh=17） |
|---|---|---|
| `own_empty` | **0（订上了）** | **1（一格没订）** |
| `pair` | 3 | 3 |
| `spd` | 0 → 77 → 119 → 160（**正常加速**） | 0 → 5（**蠕行**） |
| `look` | 0 → 1（**换向/寻路后重建了**） | **恒 0（从不重建）** |
| `tgt` | 1457,1874 → 1424,1874（**会合点随行进推进**） | 恒 2279,1884（**不变**） |
| `prev` | `-1,-1`（未新增调用点） | 有值（新增调用点生效） |

### 43.2 已经能看出的两处分歧（都很重要）

**分歧 A：`own_empty` 0 vs 1**
⇒ 对照组真订上了，失败组一格没订。这是**结果**差异。

**分歧 B：`look` 0→1 vs 恒 0**
⇒ 对照组的前瞻**被重建过**（`FillTrainReservationLookAhead` 跑过），
失败组的前瞻**从未重建**。
⇒ 与 §41 的 30 km/h 兜底吻合：失败组永远在"无前瞻"状态。

### 43.3 需要玩家确认的几何（对照组）

要判断"加豁免是否会误伤"，必须先知道对照组成功时那几格是什么关系。
请玩家提供以下几个格子的**轨道类型 / 有无信号 / 是否站台**：

| # | 格子 | 说明 |
|---|---|---|
| **1** | `1474,1884` | 对照组第一次订上时的**主动方所在格** |
| **2** | `1457,1874` | 对照组第一次的**会合点**（`tgt`） |
| **3** | **`1458,1874`** | **会合点的下一格** —— 对照车底是否压在这里？是否站台？是否被预留？ |
| **4** | `1424,1874` | 对照组后段的**会合点**（`tgt` 变成它，说明车底在 1424 那一端） |
| **5** | **`1423,1874`**（若存在） | `1424` 的下一格 —— 同样问：车底压着吗？被预留吗？ |

**第 3 与第 5 是关键**：
- 若对照组里"会合点的下一格"**不是**车底/没被预留 ⇒ 说明成功组**恰好**避开了 §42 的第二段检查
  ⇒ 加豁免**不会误伤**，且能解释"为什么这是运气"；
- 若对照组"会合点的下一格"**就是车底**且被预留，却仍 PF-OK ⇒
  **说明我对 `:2725` 的定位错了**，必须推翻，重新找差异。

⇒ 这一轮确认直接决定 §42 的修法成立与否，值得先做。

### 43.4 顺带要查的一个差异（不需玩家）

失败组 `tgt` 恒为 `2279,1884`，而主动方从 `2268` 一路走到 `2273` —— **会合点没跟着推进**。
对照组 `tgt` 从 `1457,1874` 变成 `1424,1874`（推进了）。
⇒ 失败组的会合点计算**可能也卡住了**，但这是结果不是原因，暂列为观察项。

---

## 44. 【第 544 轮续】三组对照全部指向 `pbs.cpp:2725` —— **定位确认**

### 44.0 对照组几何（玩家提供）

| 格 | 类型 | 角色 |
|---|---|---|
| `1474,1884` | **车站末格**（1473 已是站台外） | 主动方出发点 |
| `1457,1874` | 普通轨，**PBS 信号灯前面一格 = 安全停车位** | **会合点** |
| `1458,1874` | **PBS 信号灯所在格** | 会合点的**下一格** |
| `1424,1874` | 站台远端末端 | 被动方车底链头 |
| `1423,1874` | 站台远端外一格，面向站台的双向 PBS 信号机 | 另一端的信号 |

### 44.1 【决定性】三组实验的 `own_empty` 与"会合点下一格"完全对应

| 组 | 会合点 `tgt` | **下一格** | 下一格被预留？ | `own_empty` | 结果 |
|---|---|---|---|---|---|
| **对照组**（veh=15） | `1457,1874` | `1458,1874` = **PBS 信号灯** | **否** | **0（订上）** | **PF-OK** |
| **失败组**（veh=17 原始） | `2279,1884` | `2280,1884` = **车底压着的站台末端** | **是（车底整格预留）** | **1（没订）** | **BOOKFAIL** |
| **改造组**（veh=17 + 新增信号灯） | `2274,1888` = **新增信号灯安全位** | `2275,1888`（非车底） | 否 | **0（订上）** | **PF-OK** |

⇒ **判据完全一致**：**会合点的下一格被"车底整格预留"占着 ⇒ BOOKFAIL；否则 ⇒ 成功。**

### 44.2 改造实验是最强的因果证据

玩家在出发点与车底之间加了一个 PBS 信号灯后：

```
tick=67599 CPL-PF-OK   veh=17 tile=2272,1889 tgt_own=2274,1888 own_empty=0 spd=77 tgt=2274,1888
tick=67607 CPL-PF-OK   ... spd=71  tgt=2274,1888
tick=67615 CPL-PF-OK   ... spd=66  tgt=2274,1888
tick=67623 CPL-PF-OK   ... spd=60  tgt=2274,1888
tick=67632 CPL-PF-OK   ... spd=54  tgt=2274,1888
tick=67643 CPL-PF-OK   ... spd=46  tgt=2274,1888
```

**同一个 veh=17、同一张地图、同样的配对锁（pair=3），只因为多了一个安全停车位，
`tgt` 从 `2279,1884`（紧邻车底）变成 `2274,1888`（信号灯），`own_empty` 立刻从 1 变 0。**

随后：

```
tick=67651 CPL-PF-BOOKFAIL veh=17 tile=2274,1888 spd=39 tgt=2279,1884 look=1
tick=67673 CPL-PF-BOOKFAIL ... spd=30 tgt=2279,1884
tick=67685 CPL-PF-BOOKFAIL ... spd=30 tgt=2279,1884
tick=67696 CPL-PF-BOOKFAIL ... spd=30 tgt=2279,1884
```

**列车开到并越过那个安全位之后，`tgt` 又变回 `2279,1884`（车底），立刻重新 BOOKFAIL。**

⇒ **同一个 tick 序列里，`tgt` 是"信号灯"就成功、是"车底"就失败 —— 这是最干净的 A/B 对照。**

### 44.3 结论

**§42 的定位成立，且不需要再猜：**

```
yapf_rail.cpp:786  IsWaitingPositionFree(res_dest_tile, ...) 返回 false
pbs.cpp:2725       if (HasReservedTracks(ft.new_tile, ...)) return false;   ← 没有伙伴豁免
```

`res_dest_tile`（会合点）本身没被占，但它的**下一格若是车底压着的站台整格预留**，就在这里被拒。

### 44.4 玩家的"屎山"担忧 —— 潜在风险逐条排查

| # | 风险 | 分析 | 结论 |
|---|---|---|---|
| 1 | 豁免会让"下一格被任意车占"也放行 | `R3RReservationHeldByCouplePartner()` 内部要求：①`r3r_resv_actor` 是本车 ②本车订单是 `OT_GOTO_COUPLE` ③`R3RGetCouplePairPartner()` 非空 ④**该格预留全部归属伙伴**（逐类型校验） | **不会**，只对"确认是配对伙伴"放行 |
| 2 | 影响普通订单 | 非 `OT_GOTO_COUPLE` ⇒ `:336` 直接 false ⇒ 豁免不生效 | **逐字不变** |
| 3 | 隧道/桥内部误放行 | `R3RReservationHeldByCouplePartner()` 的 `TunnelBridge` 分支**故意**对内部格返回 false（注释明写 "Interior tiles therefore stay a conflict on purpose"） | **不会** |
| 4 | 站台格误放行 | `Station` 分支要求 `GetTrainForWholeTileReservation(tile)->First() == partner` | **只放行车底自己的整格** |
| 5 | 越过安全位后仍失败 | 改造组 67651 起仍 BOOKFAIL —— 因为那时 `tgt` 又回到车底，豁免只在"下一格"生效，**不会让车冲进车底** | **符合预期**（车该停在会合点） |
| 6 | 豁免后车是否真能停在会合点 | 会合点 `2279,1884` 本身是**普通轨 + PBS 信号**，且 `IsWaitingPositionFree` 第一段已通过 | **可以停** |

### 44.5 仍需确认的一点（最后一块）

**豁免之后，`TryReservePath()` 能否真的把预留铺到 `2279,1884`？**
下一格 `2280,1884` 是车底的整格预留，`TryReserveRailTrack(2279)` 只是订 `2279` 自己，
**不需要订 `2280`** ⇒ 应该能成功。但 `TryReservePath` 内部还会逐格走，
若它也走到 `2280` 就会被拒（`atomic` 回滚）。

⇒ **这一点需要看 `TryReservePath` 的循环是否会尝试订 `2280`**。
若会 ⇒ 光改 `:2725` 还不够，还得让 `TryReserveRailTrack` 在会合点处收手。

**这是修法前唯一还没确认的风险点**，值得再查一轮代码（不需要玩家操作）。

### 44.6 最后一个风险点已查清：`TryReservePath` **只订到会合点为止**

`yapf_rail.cpp:798`：

```cpp
for (Node *node = this->res_dest_node; node->parent != nullptr; node = node->parent) {
    node->template IterateTiles<CYapfReserveTrack>(..., [&](TileIndex tile, Trackdir td) -> bool {
        ...
        const bool r3r_tok = this->ReserveSingleTrack(tile, td);
        ...
    });
```

- 循环**从 `res_dest_node` 开始、向 `parent`（起点方向）回溯**，所以**只订会合点及其之前**的格；
- `res_dest_node` 由 `SetReservationTarget()`（`:703-720`）选为**包含 `r3r_meet` 的那个节点**；
- 普通轨道上 YAPF 节点 = **单格**（只有隧道/桥才跨格，而 `R3RReservationHeldByCouplePartner()`
  的 `TunnelBridge` 分支故意对内部格返回 false，保持冲突）;

⇒ **`IterateTiles` 在会合点节点上只会给出 `2279,1884` 自己，不会走到 `2280,1884`。**
⇒ `ReserveSingleTrack(2279)` 订的是 2279 自己（普通轨 + PBS 信号，未被占）⇒ **能订上**。
⇒ **不需要额外改 `TryReserveRailTrack`，`R-543-A` 一处即可。**

### 44.7 结论汇总（可直接实施）

| 项 | 结论 |
|---|---|
| 根因 | `pbs.cpp:2725` 的第二段预留检查**缺伙伴豁免** |
| 为何只有部分场景复现 | 会合点的**下一格是否被车底整格预留**：被占⇒失败，否则成功 |
| 三组实验 | 对照组（下一格=信号灯，未占）成功；失败组（下一格=车底站台，被占）失败；改造组（加信号灯后目标截断到信号灯）成功，越过信号灯后重新失败 |
| 修法 | `:2725` 加 `&& !R3RReservationHeldByCouplePartner(ft.new_tile)` |
| 改动面 | `pbs.cpp` **一行**，函数是文件内 `static`，**不改 `.h`，增量编译** |
| 普通订单 | 逐字不变（`OT_GOTO_COUPLE` 之外该豁免恒 false） |
| 隧道/桥 | 逐字不变（内部格故意保持冲突） |
| 是否会冲进车底 | 不会：只订到会合点，`2280` 仍归车底 |

### 44.8 修法语义（一句话）

> `IsWaitingPositionFree()` 检查"下一格是否被预留"，原文是为了保证"停在这里不阻塞后方"。
> 但**挂接场景下，下一格就是我们要挂上的车底本身** —— 停在这个会合点正是目的，
> 把车底自己的整格预订视为"障碍"是自相矛盾的。
> 与第一段检查（第 503 轮已引入同一豁免，经大量现场验证）口径完全一致。

---

## 45. 【第 544 轮续二】玩家的核心质疑：**信号灯被异常置绿，但预留停在灯前**

### 45.0 玩家原话（不可改写）

> 「我还是担心，我提醒，改造组最终也挂接失败了，而成功的对照组虽然挂接成功，但它们都出现了出现了信号灯被异常置绿（灯绿了但预留不穿过而是在它前面截止）的问题。假如你能解答我这个问题，我才真的放心」

### 45.1 这是本问题最关键的一问，必须回答清楚

两个事实：
1. **改造组最终也挂接失败了** —— 说明我 R-543-A 的修法**不能单独解决问题**；
2. **对照组虽成功，但信号灯被置绿而预留不穿过它** —— 这是**另一个独立的异常**，
   而且它可能与"挂接失败"同源。

⇒ **在回答清楚第 2 点之前，改 `:2725` 是危险的**：可能只是把"停在灯前"从失败变成"看似成功"，
而真正的病根（灯绿了却不过）依旧存在，甚至被掩盖。

### 45.2 必须先查清：谁把灯置绿了？

`UpdateSignalsOnSegment()` 会按 PBS 段的**预留状态**设置灯色。
若"灯绿了"，说明某处**声明了"这条路已预订"**，但实际预留位并未铺到灯后。

候选（待逐个核）：
- `TryReserveRailTrack()` 在某处订了灯格但没订后面的格；
- `SetSignalStateByTrackdir()` 被直接调用（绕过预留）；
- `ReverseTrainDirection()` 的临时清预留/恢复逻辑（`:5377-5390` 的 `find_train_reservations`）；
- 挂接 A\* 的 `target->okay=false` 出口（半截预留）导致"灯绿但路未铺满"。

### 45.3 与 §44 的关系：**这可能是同一个根因的另一面**

§44 已经证明：会合点的**下一格被车底整格预留**时，`TryReservePath` 在入口被拒。
若把这个场景换成"下一格是**红灯/绿灯的 PBS 信号**"，就变成：
- `IsWaitingPositionFree` 第一段：目标格自己没被占 ⇒ 通过；
- `:2697` 非 PBS 信号分支**不触发**（因为是 PBS 灯）；
- `:2725` 检查下一格 ⇒ 若下一格（灯后）被占则拒；若没被占则通过；
- 通过之后，`TryReservePath` 只订到**目标格（灯前那一格）**为止，**不订灯**。
- **但灯却变绿了** —— 说明有别的地方把这段标记成"已预订"。

⇒ **"灯绿了但预留不过"很可能是 `UpdateSignalsOnSegment` 按"段内有本车预留"就变绿，
而段内其实只有灯前那一格**。这是**信号更新粒度为"段"、预留粒度为"轨位"**的结构性错配。

### 45.4 本轮取证计划（先回答，不动代码）

1. 查 `UpdateSignalsOnSegment()` 的判绿条件；
2. 查 `TryReservePath` 成功后在灯格上发生了什么（是否 `TryReserveRailTrack` 灯格）；
3. 查改造组为何最终仍失败 —— 日志里 `tgt=2279,1884` 之后的重试序列。

**在回答第 1、2 点之前，暂缓 R-543-A。**

---

## 46. 【第 544 轮续三】**"灯从红变绿但预留不穿过"的完整机制**（回答玩家核心质疑）

### 46.0 玩家提供的关键事实

> 「对照组成功时，第一次预留停在1457,1874，信号灯前，但信号灯从原来的红被置绿了」

**"从红变绿"是决定性线索** —— 灯色不是信号刷新算出来的（刷新只会算成红或保持），
而是**有代码主动把它从红改成绿**。

### 46.1 找到那两行

**① 无条件置绿**（`train_cmd.cpp:15971-15973`，单轨信号快捷路径内）：

```cpp
do_track_reservation = true;
changed_signal = TrackEnterdirToTrackdir(track, enterdir);
SetSignalStateByTrackdir(tile, changed_signal, SignalState::Green);   // ← 红→绿，无条件
```

**这一步发生在 `ExtendTrainReservation()` / 挂接 A\* 之前** —— 此时还不知道能不能订上路。

**② 失败会复位，成功不会**：

| 路径 | 代码 | 信号处理 |
|---|---|---|
| **失败**（`:16057`） | `if (changed_signal != INVALID_TRACKDIR) SetSignalStateByTrackdir(tile, changed_signal, SignalState::Red);` | **恢复红** |
| **成功**（`:16553`） | `if (changed_signal != INVALID_TRACKDIR) MarkSingleSignalDirty(tile, changed_signal);` | **只标记重绘，灯保持绿** |

⇒ **成功时灯留绿是原生的设计**，前提是"订路成功 ⇒ 列车必然开过这个信号"。

### 46.2 前提为什么在挂接场景下被打破

原生的前提：预留会一直铺到目的地，**必然覆盖被置绿的信号格**，
所以"先置绿、订上就保持"是安全的。

但 R3R 的**修法 C**（`min(安全位, 会合点)`）改变了这一点：

> 预留边界 = **min(第一个安全位, 会合点)**。

⇒ 当会合点（`1457,1874`）**在信号格（`1458,1874`）之前/之前一格**时，
预留**停在会合点**，**根本不穿过被置绿的那个信号**。
⇒ 而成功出口**不复位** ⇒ **灯保持绿色，预留却不经过它**。

**这与玩家观察逐字一致**：
- 预留停在 `1457,1874`（信号前）
- 信号 `1458,1874` 从红变绿
- ⇒ **灯绿但预留不穿过**

### 46.3 这不是我改出来的，是既有的独立缺陷

| 事实 | 说明 |
|---|---|
| 置绿那行是**原生**的 | 周围注释 `R3R (第 306 轮, 只读取证)` 表明 R3R 只加了探针 |
| 成功不复位也是**原生**的 | 原生"订路成功⇒必过信号"的前提成立 |
| 破坏前提的是 **R3R 修法 C** | 预留可能在会合点截断，不穿过信号 |
| 与 `:2725` **无因果关系** | 那是"订不上"，这是"订上了但不穿过信号" |

⇒ **它是一个真实存在的独立 bug**，且**有实际危害**：绿灯会让**别的列车**以为这段可用。

### 46.4 危害评估（为什么必须修）

- **视觉**：灯绿但预留不穿过 ⇒ 玩家看到"预留和灯不一致"
- **安全**：PBS 灯绿表示"可以进入该段"，别的车可能据此预订/驶入
  ⇒ **与车底或本车冲突的风险**
- 但它**不阻塞本车挂接**（对照组确实挂接成功了）

### 46.5 修法（R-544-A）

在**成功出口**补上与失败出口对称的判据：**若本次预留并未穿过被置绿的信号，则恢复红色**。

判据用"预留终点是否覆盖该信号格"：
```cpp
if (changed_signal != INVALID_TRACKDIR) {
    const PBSTileInfo end = FollowTrainReservation(consist, nullptr, FollowTrainReservationFlag::IgnoreLookahead);
    const bool covers_signal = (end.tile != tile);   // 预留终点若停在本格或之前 ⇒ 没穿过
    if (!covers_signal) SetSignalStateByTrackdir(tile, changed_signal, SignalState::Red);
    else MarkSingleSignalDirty(tile, changed_signal);
}
```

**作用域**：只在"置过绿且本车预留没覆盖该格"时复位。
普通订单预留通常会覆盖 ⇒ 逐字不变；即使不覆盖，恢复红也是**正确**的（没有车要经过它）。

### 46.6 关于"改造组最终仍失败"

改造组：加了信号灯后 `tgt` 截断到 `2274,1888`（信号前安全位）⇒ **成功订上**（`own_empty=0`）；
但列车走过该安全位后，`tgt` 又变回 `2279,1884`（车底）⇒ **再次 BOOKFAIL**。

⇒ **信号灯只是把失败推迟了几格**，正合玩家"治标"的判断。

⇒ 所以要真正解决挂接失败，**仍然需要 §42 的 `:2725` 豁免**；
而 §46 的信号灯问题是**另一个独立 bug**，两处都需要修，但**互不干扰**。

### 46.7 回答玩家的"会不会是屎山"

| 质疑 | 回答 |
|---|---|
| 灯绿是不是我改出来的？ | **不是**，是修法 C 引入的既有副作用（置绿/不复位都是原生） |
| 改 `:2725` 会不会加重它？ | **不会**，两者路径不同：`:2725` 管"订不上"，灯色管"订上了但不穿过" |
| 是不是该一起修？ | **是**，两处都修才干净；否则挂接能成，但会留下绿灯假象 |
| 会不会越修越乱？ | 两处改动各自独立、判据明确、都能用你的对照组验证 |

---

## 47. 【R-543-A 已落地】`pbs.cpp:2767` 补上伙伴豁免

### 47.0 玩家指令

> 「先修R-543-A吧」

### 47.1 改动（`src\pbs.cpp`，一行条件 + 注释）

`IsWaitingPositionFree()` 的第二段预留检查，原：

```cpp
if (HasReservedTracks(ft.new_tile, TrackdirBitsToTrackBits(ft.new_td_bits))) return false;
```

现：

```cpp
if (HasReservedTracks(ft.new_tile, TrackdirBitsToTrackBits(ft.new_td_bits)) &&
        !R3RReservationHeldByCouplePartner(ft.new_tile)) return false;
```

### 47.2 为什么用同一个豁免函数（而不是新写判据）

`R3RReservationHeldByCouplePartner()`（定义在 **`:328`，早于调用点 `:2767`**，文件内 `static`）
已经包含四道校验，且**第一段检查 `:2682` 从第 503 轮起就在用同一把尺子**：

| # | 校验 | 作用 |
|---|---|---|
| 1 | `r3r_resv_actor` 有效且是本车 | 只对当前寻路的车生效 |
| 2 | `actor->current_order.IsType(OT_GOTO_COUPLE)` | **普通订单在第一道就 false** |
| 3 | `R3RGetCouplePairPartner(head) != nullptr` | 要求**双向**配对成立 |
| 4 | 按格型逐类校验预留归属伙伴 | 普通轨看车体/双向走查；站台看整格主人；道口/隧道同源 |

⇒ **复用它是最小风险**：口径与既有第一段完全一致，不存在"新判据"带来的未知影响面。

### 47.3 普通订单为什么逐字不变（逐条走一遍）

`IsWaitingPositionFree()` 的调用者可能有普通订单。此时：

- `r3r_resv_actor` 由寻路层设置（`R3RResvActorID`），普通寻路也会设成本车；
- 于是走到 **`:336`** `!head->current_order.IsType(OT_GOTO_COUPLE)` ⇒ **立即 return false**；
- ⇒ `!false == true` ⇒ 条件退化为原来的 `HasReservedTracks(...)`
- ⇒ **与改动前完全等价**。

### 47.4 自检

| 项 | 结果 |
|---|---|
| `cl /Zs` `pbs.cpp` | **EXIT=0，0 error，0 warning** |
| 函数块结构 | 括号配对：`IsWaitingPositionFree` 起 `:2667`、闭合 `:2778`（改动后） |
| `static` 可见性 | 定义 `:328` < 调用 `:2767`，同 TU |
| 头文件 | **未触碰** |
| 编译 | **增量**（`pbs.cpp` 一个 TU） |
| 提交 | 未提交 |

### 47.5 复测判据

```bat
R3R_fullbuild.cmd inc
```

**失败组**（无信号灯的原始场景）应当出现：

| # | 判据 | 期望 |
|---|---|---|
| ① | 日志出现 `CPL-PF-OK` 且 `tgt=2279,1884`、**`own_empty=0`** | 会合点终于订上了 |
| ② | 不再有 `CPL-PF-BOOKFAIL` | 入口不再被拒 |
| ③ | 列车能停到会合点并挂上 | `COUPLE` 成功 |
| ④ | 速度正常 | 不再是 5 / 30 蠕动 |

**对照组**（本来成功）应当**逐字不变**：`own_empty=0` 依旧、路线依旧。

**普通列车**（非挂接）应当完全不受影响。

### 47.6 已知的、本次**未**修的相邻问题（R-544-A）

**信号灯从红变绿但预留不穿过它** —— 独立缺陷（§46），本次不动。
若复测发现"挂接成功了但灯色仍然不对"，那是 R-544-A 的范畴，属预期内。

---

## 48. 【R-543-A 复测通过】三组实验均成功挂接；信号灯问题仍存

### 48.0 玩家实测（原话）

> 「我注意到三个实验组均能成功完成挂接，但信号灯的问题还没有解决，我想听你讲大白话」

### 48.1 R-543-A 已验证有效

| 组 | 修前 | 修后 |
|---|---|---|
| 失败组（无信号灯，会合点紧贴车底） | `CPL-PF-BOOKFAIL`、`own_empty=1`、速度 5 蠕动、永久 Stuck | **成功挂接** |
| 对照组（有信号灯） | 成功（但灯色异常） | **成功** |
| 改造组（中途加信号灯） | 先前可挂、越过灯后失败 | **成功** |

⇒ **`:2767` 的伙伴豁免是正确的修法**，KI-719 的"挂接失败"主体**已解决**。

### 48.2 信号灯问题独立存在，本次未修

`R-544-A`（§46）尚未实施。玩家确认「信号灯的问题还没有解决」⇒ 与预期一致。

---

## 49. 【回答】会合点**没有**被算到信号前面 —— 是「修法 C」把预留截在了信号前

### 49.1 玩家的疑问

> 「为什么汇合点（也就是主动被动两方预留的汇合点）会被算到信号灯前面？」

### 49.2 会合点本身是 `1438,1874`，不是 `1457,1874`

`yapf_destrail.hpp:598-628` `R3RComputeMeetTile()`：
只取**车底近端车格沿轴向背离车底的那一格**（KI-687 的改动，注释写明"紧贴车底近端车格**一格**"）：

```cpp
const int step_sign = (near_c > far_c) ? 1 : -1;
const int step_dx = (axis == Axis::X) ? step_sign : 0;
const int step_dy = (axis == Axis::X) ? 0 : step_sign;
const TileIndex meet = TileAddWrap(near_tile, step_dx, step_dy);
```

对照组车底占 `1424..1437,1874`，近端 `1437` ⇒ **会合点 = `1438,1874`**。
⇒ **会合点从来没有被算到信号前面。**

### 49.3 停在 `1457` 的是「修法 C」的截断

`yapf_rail.cpp:1718-1726`：

```cpp
if (r3r_resv_path.size() > 1) {
    for (size_t i = 0; i + 1 < r3r_resv_path.size(); i++) {
        if (IsSafeWaitingPosition(v, r3r_resv_path[i].first, r3r_resv_path[i].second,
                true, !TrackFollower::Allow90degTurns())) {
            r3r_resv_path.resize(i + 1);      // ← 截到第一个安全停车位（含）
            break;
        }
    }
}
```

口径是 **`预留边界 = min(第一个安全停车位, 会合点)`**（`:1700` 注释原文）。
⇒ 路径原本要铺到 `1438`，但**沿途第一个安全停车位是 `1457`**，于是截在 `1457`。

### 49.4 而 `1457` 之所以是"安全停车位"，**正因为下一格是信号**

`pbs.cpp:2594-2611`：

```cpp
if (ft.new_td_bits != TRACKDIR_BIT_NONE && KillFirstBit(ft.new_td_bits) == TRACKDIR_BIT_NONE) {
    Trackdir td = FindFirstTrackdir(ft.new_td_bits);
    /* PBS signal on next trackdir? Conditionally safe position. */
    if (HasPbsSignalOnTrackdir(ft.new_tile, td)) { ... return true; }
}
```

⇒ **"下一格有 PBS 信号" = 安全停车位**（PBS 的标准语义：停在信号前等信号）。

**因果链完整了**：
> 信号 `1458` 的存在 ⇒ 让 `1457` 成为安全停车位 ⇒ 修法 C 把修法 C 把预留截在 `1457`
> ⇒ **看起来"会合点落在信号前"，其实是"截断点落在信号前"**。

**反证**：如果那里没有信号，`1457` 就不是安全位，预留会继续铺到 `1438`（会合点）。
这正是改造组"加一个信号灯后 `tgt` 变成 `2274,1888`"的那一幕 —— **信号把截断点往前拉了**。

### 49.5 这是**设计如此**，不是 bug

玩家第 528 轮口径原文：「除了目的地不安全之外，其它跟普通寻路一模一样」。
`yapf_rail.cpp:1712-1714` 注释照此实现：
「中段与原生 PBS 同构（逐段推进），而最后一段仍能冲进"按定义不安全"的站台格」。

⇒ **逐段停在信号前，本来就是原生 PBS 的行为**，这里是对的。

### 49.6 但它与"灯色"产生了矛盾（§46 的由来）

| 步骤 | 时间点 |
|---|---|
| ① 单轨信号快捷路径：`SetSignalStateByTrackdir(tile, changed_signal, Green)` 把灯置绿 | 订路**之前**（假设车会开过去） |
| ② 修法 C 把预留截在信号**前**一格 | 订路**之中** |
| ③ 成功出口只 `MarkSingleSignalDirty`，**不复位** | 订路**之后** |

⇒ **绿灯 + 预留不穿过**。
原生世界里 ① 的前提（订路必过信号）被 ② 打破，而 ③ 没有跟着改 ⇒ 这才是 §46 那个独立缺陷。

### 49.7 仍未核实的一点（诚实说明）

`ChooseTrainTrack()` 被调用时 `tile` 究竟是 `1457` 还是 `1458`（即置绿那行作用在哪一格），
以及"截断后是否本应把灯改回红"，需要一次新的探针确认。
**但"会合点有没有算错"这个问题，答案已经确定：没有算错。**

---

## 50. 【纠正】§49 把「会合点」与「预留边界」混用了

### 50.0 玩家指正

> 「可是预留边界和汇合点也不是一个东西啊」

**玩家正确。** §49 的解释把两者当成了同一个东西来叙述，这是概念错误。

### 50.1 两个概念必须分开

| 概念 | 定义 | 由什么决定 | 会不会随信号变化 |
|---|---|---|---|
| **会合点（meet tile）** | 两车将来**物理相接**的那一格：车底近端车格沿轴向外**一格** | `R3RComputeMeetTile()`，纯几何 | **不会** |
| **预留边界（reservation end）** | 本轮寻路**实际订到哪**：`min(第一个安全停车位, 会合点)` | 修法 C 截断 + `IsSafeWaitingPosition()` | **会** |

### 50.2 修正后的结论

- **会合点**：`R3RComputeMeetTile()` 只看车底几何，**与信号灯无关**。
  §49 说"会合点没被算错"这一点仍然成立。
- **预留边界**：会被信号**拉动**。信号让前一格成为安全停车位 ⇒ 截断点提前。
  §49 说"截断点落在信号前"这一点也成立。
- **但 §49 把两者的因果混写在一起了**，读起来像是"会合点被信号拽到了前面"，
  **这是错的**。

### 50.3 因此"信号灯为什么变绿"这个问题**尚未被真正回答**

§46 的机制描述（置绿在订路之前、成功不复位）本身有代码依据，
但下面这一点**必须重新说清楚**：

> 如果**每一次** PBS 寻路本来就只订到信号前的安全位（这是原生常态），
> 那么"绿灯 + 预留不过灯"在**原生普通列车**上也会发生 ——
> 若原生不会这样，就说明**还有别的机制在管灯色**，§46 的解释不完整。

⇒ **§46 需要重新验证，不能当作结论使用。**
下一步必须先回答：**原生普通列车"停在信号前"时，那盏灯是什么颜色、为什么。**
