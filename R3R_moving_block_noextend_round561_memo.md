# R3R 移动闭塞 M6 实机复测：区间内预留不延伸 —— 第 561 轮（2026-12-08）

> 状态：**根因已确认，已修复并编译**（`NINJA_RC=0` / `[3/3] Linking` / 0 错误），复测待做。
> 输入：玩家实机验证（M6 全量重编版 `build\openttd.exe` @ 2026-12-08 08:35:33）。
> 关联：M4（`..._round558_memo.md`）的 walk 判据、M6（`..._round560_memo.md`）。
> KI：`R3R_KNOWN_ISSUES.md`「第 561 轮」· KI-779。

---

## 1. 玩家报告（原话）

> 「我进行了实机验证，我注意到列车在进入移动闭塞区间时不会自己延伸预留」

关键点：
- **"进入移动闭塞区间时"** —— 说明区间状态确实建立起来了（M1 指令 + M2 状态机在工作）。
- **"不会自己延伸预留"** —— 预留停在某处不再增长。列车随后应该会因为"预留终点是 0 速目标"
  而减速停在那里（这是既有 `LimitSpeedFromLookAhead` 的行为）。

## 2. 与 M4 设计意图的偏差

M4 的设计是：区间内每 tick 按差额补订（`budget = brake(cur_speed) + M − 剩余预留`），
让预留终点"跟着车走"。实际表现是**完全不补**。

⇒ 不是"补得不够"，而是**补订这个动作根本没有发生**。

## 3. 猜测根因（待验证）

### G-19（首要嫌疑）：`ChooseTrainTrack()` 的 early-haverserved 早退挡在前面

`ChooseTrainTrack()` 里有一段"下一格已经有我的预留，直接开进去"的早退
（`train_cmd.cpp` 约 `:16515`）：

```
const bool r3r_pick_exit = (res_tracks != TRACK_BIT_NONE && ...);
if (r3r_pick_exit) return { FindFirstTrack(res_tracks), result_flags };
```

其中 `res_tracks = GetReservedTrackbits(tile) & DiagdirReachesTracks(enterdir)` 只看**下一格**。

- 固定闭塞下：预留一路铺到安全等待位置，这段早退是主路径；续订由 lookahead 的
  `next_extend_position` 驱动（`TryLongReserveChooseTrainTrackFromReservationEnd`），
  而且那条路依赖 **LR 信号**（长预留信号）才有事可做。
- **移动闭塞下**：预留被刻意铺成"刚好 brake + M"这么长，所以**车前方永远还有几格
  本车预留** ⇒ `res_tracks != NONE` 恒成立 ⇒ 早退恒命中 ⇒
  `ExtendTrainReservation()` **从来没被调用过**。
- 而移动闭塞没有 LR 信号，`TryLongReserveChooseTrainTrackFromReservationEnd()` 走一圈
  什么也不铺。

⇒ 两个条件叠加，预留就"停在原地"，直到列车减速停在预留末端。
**这条解释与"完全不延伸"的现象完全吻合。**

### G-20：`r3r_mb_capable` 要求 `lookahead != nullptr`

若进区间瞬间 lookahead 为空，M4 的四种模式判定都不会开启 → 退化到固定闭塞。
但固定闭塞**会**铺到安全等待位置，不会表现为"不延伸"。故这条只能解释"没进移动闭塞"，
不能解释"不延伸"。**优先级低。**

### G-21：预算差额算错，`budget` 恒为 0

`budget = max(0, brake + M − (reservation_end_position − current_position))`。
若 `current_position` 在两次续订之间没有推进（例如 `AdvanceLookAheadPosition()` 的重基
或裁剪导致它不随车前进），差额恒 ≥ 0 但 `r3r_mb_walked >= budget` 可能在第一格就成立
⇒ 每 tick 只订 1 格甚至 0 格。表现会是"缓慢延伸"而不是"完全不延伸"。**与现象不符。**

## 4. 取证结果（根因已确认）

### 4.1 结论：G-19 修正为 —— **续订链路的唯一铺路出口被 LR 信号条件挡住**

实测三个行号锚点：

| 位置 | 内容 |
|---|---|
| `train_cmd.cpp:16779` | `if (r3r_pick_exit) return { FindFirstTrack(res_tracks), result_flags };` |
| `train_cmd.cpp:16875` | `res_dest = ExtendTrainReservation(consist, origin, ...)` |
| `train_cmd.cpp:16515` | `if (ft.Follow(tile, td) && HasLongReservePbsSignalOnTrackdir(...)) { ChooseTrainTrack(...); }` |

调用链（真实制动下的每 tick 续订）：

```
AdvanceLookAheadPosition()                       // early 1648 附近
  current_position == next_extend_position
  → TryLongReserveChooseTrainTrackFromReservationEnd(v, true)
      → origin = FollowTrainReservation(v)       // 预留终点
      → TryLongReserveChooseTrainTrack(v, origin.tile, origin.trackdir, true, ...)
          ... 前面全是隧道桥/深度/节点预算的守卫 ...
          → :16515  if (ft.Follow(...) && HasLongReservePbsSignalOnTrackdir(...))
                        → ChooseTrainTrack(...)  ← **唯一的铺路出口**
          → 否则直接返回，什么也不做
```

**关键在于 `:16515` 的第二个条件**：`HasLongReservePbsSignalOnTrackdir()` 只对
**LR（长预留）信号**返回 true。移动闭塞区间内没有 LR 信号（区间内不应有信号，D2/§4.4），
所以这个 `if` 恒为假 ⇒ 函数直接返回 ⇒ **`ChooseTrainTrack()` 一次都不会被调用**
⇒ 它内部的 `ExtendTrainReservation()`（`:16875`）**从未执行** ⇒ 预留不延伸。

这与"完全不延伸"（而不是"延伸得很慢"）吻合，也解释了为什么 M4 的 budget/距离判据
看起来都对却毫无作用 —— **那段代码根本没有跑到**。

### 4.2 附带确认：pick_exit 不是本例的主因，但仍是必须处理的第二道门

`r3r_pick_exit`（`:16779`）排在 `ExtendTrainReservation`（`:16875`）之前，
判据是"**下一格**有没有本车预留"。一旦续订把控制流送进 `ChooseTrainTrack`：

- `tile` 是 `origin`（预留终点）之后的那一格，正常情况下那里**没有**本车预留
  （预留正是终止于 `origin`），所以 `pick_exit` 不命中，能走到 Extend；
- 但若某次 `origin` 与真实预留末端不一致（例如 `FollowTrainReservation` 因预留无效
  退化成"车当前所在格"），`pick_exit` 就会命中并早退。

⇒ 先修 4.1 这一处（缺的是"入口"，不是"门"）。修完仍不延伸时再查 pick_exit。

### 4.3 为什么固定闭塞不需要这段也能续订

固定闭塞下预留铺到安全等待位置（信号前）。列车开到预留末端时，**下一格没有本车预留**
⇒ `ChooseTrainTrack` 从 `TrainController` 的主路径进入（不是从续订进去），
直接走 Extend 铺下一段。也就是说固定闭塞靠"走完一段再铺一段"，
而移动闭塞刻意把每段铺短，就必须靠**续订**来补 —— 而续订这条路本来只为 LR 信号准备。

## 5. 修复方案（本轮实施）

**改一处**：`TryLongReserveChooseTrainTrack()` 的 `:16515`，给出口加一个"移动闭塞区间内"
的平行条件：

```
const bool r3r_mb_extend = 真实制动 && 本车在 _r3r_moving_block 里 && 非挂接订单;
if (ft.Follow(tile, td) && (r3r_mb_extend || HasLongReservePbsSignalOnTrackdir(...))) {
    ChooseTrainTrack(...);
}
```

理由：
- 语义上完全一致 —— 这段的注释本来就是 "We reserved up to a LR signal, reserve past it
  as well"，移动闭塞要做的正是"reserve past"；
- **区间外行为逐字不变**（`r3r_mb_extend` 为假时条件与改前完全等价）；
- 不新增任何状态、不改存档、不改校验和；
- 不会引入 A\* 开销：`ChooseTrainTrack` 在 `origin` 之后那格没有本车预留时会走
  `ExtendTrainReservation()`（逐格 walk），也就是 M4 已经写好的那条路径。

**不采用的方案**（记下以防后来重复讨论）：
- 在 `AdvanceLookAheadPosition()` 里直接调 `ExtendTrainReservation()`：那会绕过
  `ChooseTrainTrack` 的信号/订单/安全检查，风险远大于收益。
- 放宽 `pick_exit`：它不是本例的病因（§4.2），放宽会削弱固定闭塞的既有语义。

## 6. 旧的待验证清单（保留，均已由 §4 回答）

1. ~~G-19 的直接证据：区间内列车是否根本没进入 `ExtendTrainReservation()`~~
   → **已确认：是**（`:16515` 挡住，`ChooseTrainTrack` 不被调用）。
2. `TryLongReserveChooseTrainTrackFromReservationEnd()` 在无 LR 信号时的行为
   → **已确认：只是重新 `FollowTrainReservation` 然后调用本函数，本函数什么都不做**。
3. `CheckNextTrainTile()` 是否是另一条可触发的续订路径
   → 待修好后复测确认（若修好后仍不延伸，再查这条）。

## 7. 复测判据（修复后）

1. 区间内列车行驶时，预留终点随车前进（显示预留时可直观看出来）；
2. 列车**不减速**、不停在区间中间；
3. 区间外行为逐字不变；
4. 前车停住时后车仍能平滑停在 1 格间隔处（D12 保持）。
