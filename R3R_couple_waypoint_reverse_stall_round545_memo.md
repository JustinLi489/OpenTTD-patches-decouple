# R3R 第 545 轮：挂接列车在路点掉头、走出路点格后突然停住（速度仍显示正常）

日期：2026-12-07
状态：取证中
玩家报告（原话）：「我注意到，挂接寻路出现了新的问题。列车在路点转头之后会正常铺设预留，
但走行出路点格之后就会突然不移动，但速度依然显示为正常移动时候的速度」

## 一、现象拆解

| 观察 | 含义 |
|---|---|
| 路点掉头后"正常铺设预留" | 路径规划与 `TryPathReserve` 成功，`lookahead` / 预留链存在 |
| 走出路点格后突然不动 | 物理位置不再推进 |
| 速度仍显示正常行驶值 | `cur_speed` 非零且未被清零 |

"速度非零 + 不移动"只可能来自两类：
① `TrainController()` 每 tick 都提前返回（位置不更新），而 `TrainLocoHandler` 的清速分支没被触发；
② 移动分支根本没进（`j < adv_spd` 的停驶分支），但那会把速度显示成刹车中的值，不符。

历史对照：KI-348 是 `cur_speed == 0` 恒走停驶分支（速度显示 0），与本轮**不同**。

## 二、嫌疑（待验证）

**G-545-A（本轮首选）：第 542 轮 KI-763 新增的"进格硬防线"把车钉住。**

第 542 轮在 `TrainController()` 的进格处加了：

```cpp
const bool r3r_couple_entry = first->current_order.IsType(OT_GOTO_COUPLE) && !GetCoupleIsDepot();
const bool r3r_entry_reserved = TryReserveRailTrack(gp.new_tile, TrackBitsToTrack(chosen_track), false);
if (!r3r_entry_reserved && r3r_couple_entry) return false;
```

`return false` 只是"本 tick 不前进"，**不改 cur_speed** ⇒ 与"速度仍显示正常"吻合。

触发条件候选：
- **G-545-A1**：掉头后机车跨格，`gp.new_tile` 上那一位是掉头**之前**铺的预留，方向/归属变了，
  `R3RReservationHeldBySelf()` 判不出是自己（它要 `head->current_order` 是 GOTO_COUPLE 且双向
  回溯都指向自己），于是 `TryReserveRailTrack` 返回 false ⇒ 每 tick 都 `return false` ⇒ 原地踏步。
- **G-545-A2**：路点格之后的第一格本属"已订给自己"，但 `TryReserveRailTrack()` 内部
  `R3RReservationHeldByCouplePartner()` / `R3RReservationHeldBySelf()` 都要求
  `r3r_resv_actor` 是本车（`R3RResvPhaseGuard` 设置），而 `TrainController` 的调用上下文
  可能没有设置该 phase actor ⇒ 两条豁免都不生效 ⇒ 自己的位被判成"订不上"。

**G-545-B（备选）：掉头后的跨格判定让 `chosen_track` 落在"本格没有的轨"上**，
`TryReserveRailTrack` 的断言/前置条件不满足而失败（KI-335 修过同一形态：
`CPL-RET veh=57 ret=0x4 而 14,15 只有 0x9`）。

## 三、取证

- **`TrainController()` 的调用点忽略返回值**：`src\train_cmd.cpp:23524`
  `TrainController(moving_front, nullptr);` —— 第 542 轮新加的 `return false` 只是
  "本 tick 不前进"（位置不更新），**不清 `cur_speed`、不置 `Stuck`** ⇒
  与玩家看到的"速度仍显示正常、车却不动"逐字吻合。G-545-A 成立。
- **`r3r_resv_actor` 在 `TrainController()` 里是正确的**：函数开头有
  `R3RResvPhaseGuard r3r_resv_phase_guard("controller", R3RResvActorID(v));`
  ⇒ G-545-A2（actor 不是本车）**证伪**。
- **两条豁免同时落空的形态（根因）**：挂接预留天然是"机车段 + 车底段"首尾相接的一条
  连续链。从机车要进的那一格往两头走，一端碰到本链（自己），另一端碰到配对车底（伙伴）。
  - `R3RReservationHeldBySelf()`（`src\pbs.cpp:2157`）旧判据要求**两端都必须是本链**
    （`:2201-2202` 两行 `if (... != head) return false;`）⇒ 这种形态判 false；
  - `R3RReservationHeldByCouplePartner()`（`pbs.cpp:328`）要求"两头碰到的第一个车体
    都是伙伴"，碰到自己就否 ⇒ 也 false。
  ⇒ `TryReserveRailTrack()` 报失败 ⇒ 第 542 轮的硬防线每 tick `return false` ⇒ 钉死。
- **为什么"掉头之后"特别容易命中**：掉头会释放整条预留再重铺，重铺出来的一段通常正好是
  "从机车到车底"这条混合链的首段；而路点格之后的第一格往往就是这一段。
  （掉头与 `FreeTrainTrackReservation` 的关系见 `ReverseTrainDirection()`。）

## 四、结论（定案）

**KI-769：`R3RReservationHeldBySelf()` 不承认"一端自己、一端配对伙伴"的连续预留链，
导致挂接机车在掉头后重铺出的首段上被第 542 轮的进格硬防线永久拦停；
硬防线只 `return false` 不清速度，于是表现为"速度正常但不动"。**

## 五、修法（仅 `src\pbs.cpp`，未改任何 `.h`）

`R3RReservationHeldBySelf()` 的 plain rail 分支，把"两端都必须是本链"放宽为：

> 两端只允许「本链 / 配对伙伴 / 无人」，且**至少一端必须是本链**。

```cpp
const Train *const r3r_pair = R3RGetCouplePairPartner(head);
auto r3r_self_or_pair = [&](const Train *t) -> bool {
    if (t == nullptr) return true;
    if (t->First() == head) return true;
    return r3r_pair != nullptr && t->First() == r3r_pair;
};
if (!r3r_self_or_pair(a) || !r3r_self_or_pair(b)) return false;
const bool r3r_self_at_a = (a != nullptr && a->First() == head);
const bool r3r_self_at_b = (b != nullptr && b->First() == head);
return r3r_self_at_a || r3r_self_at_b;
```

判据矩阵（`a`/`b` = 从该位向两头走到预留链尽头碰到的车）：

| a | b | 结果 | 说明 |
|---|---|---|---|
| 自己 | 伙伴 | **放行**（本次修复） | 挂接现场最常见的"机车段+车底段" |
| 自己 | 无人 | 放行 | 原有行为不变 |
| 伙伴 | 无人 | 交 `CouplePartner` 豁免 | 原有分工不变 |
| 伙伴 | 伙伴 | 交 `CouplePartner` 豁免 | 原有分工不变 |
| 自己 | 第三方 | **拦** | 第 542 轮防撞语义不回退 |
| 伙伴 | 第三方 | **拦** | 同上 |
| 无人 | 无人 | 上方库内特判 / 拦 | 原有行为不变 |

刻意不做：
- **不改 `R3RReservationHeldByCouplePartner()`**：两条豁免职责分离，本轮只补"有自己"的那一侧；
  同时改会让判据互相吞并，日后无法归因。
- **不给 `TrainController()` 的 `return false` 加清速/置 Stuck**：那是行为改动，
  会波及"正常等信号"的观感，本轮只修根因。已登记为 U-545-2。

## 五之二、构建自证

- 手工 INCLUDE/LIB + 直接 ninja（`R3R_fullbuild.cmd inc` 的 vcvars64/沙箱问题未变）：
  `[4/5] pbs.cpp.obj → [5/5] Linking CXX executable openttd.exe`、`RC=0`、0 错误 0 警告。
- `src\pbs.cpp` 22:58:06 → obj 22:59:13 → `build\openttd.exe` 23:01:12（53,368,320 B）；
  `read_lints` 0；`build\R3R_incbuild.done` = `EXIT_CODE=0`。
- 发布树未编（v1.0.9gama 不含本修复）。

## 六、复测判据

1. 正判据：路点掉头后走出路点格，列车**继续前进**，不再出现"速度正常但位置不动"。
2. 正判据：掉头后重铺的首段（机车 → 车底）不再引发 `TryReserveRailTrack()` 失败。
3. 负判据：第 542 轮防撞语义保持 —— 机车遇到**第三方**长预留时仍停在断点，不越界。
4. 负判据：普通订单（非挂接）与车库型挂接行为逐字不变（本函数只服务挂接的两条豁免入口）。
5. 负判据：库里铺出的预留（KI-561 的库口特判）行为不变。

## 七、未确认

- U-545-1：掉头现场是否还叠加了 `chosen_track` 跨格取轨的问题（G-545-B，KI-335 同族）？
  本轮未取到现场日志，若复测仍偶发，需要 `CPL-RET` / `TRP` 行。
- U-545-2：`TrainController()` 的 `return false` 只"不动"不清速，导致界面显示"仍在行驶"。
  是否要在连续 N tick 订不上时 `MarkTrainAsStuck`（显示"等待空余轨道"）？
  属观感改动，等本轮根因修复的复测结果再定。
- U-545-3：`R3RReservationHeldByCouplePartner()` 对"一端伙伴、一端没人"的形态依赖
  "至少一个方向碰到伙伴"放行；本轮未复核该支是否覆盖所有挂接现场。
