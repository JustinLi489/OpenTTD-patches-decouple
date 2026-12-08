# R3R 移动闭塞：速度在 80-90 浮动 + 授权速度上升极慢 —— 第 564 轮（2026-12-08）

> 状态：**根因已确认（两条），已修复 + 已链接**（`NINJA_RC=0` / `[2/2] Linking` / 0 错误，
> `build\openttd.exe` @ 2026-12-08 09:49:04），复测待做。
> 输入：玩家实机验证（KI-781 棘轮版 `build\openttd.exe` @ 2026-12-08 09:31:08，250 km/h 车）。
> 关联：KI-779（续订链路）、KI-780（单位与自锁）、KI-781（棘轮）。
> KI：`R3R_KNOWN_ISSUES.md`「第 564 轮」· KI-782。

---

## 1. 玩家报告（原话）

> 「我发现列车的速度又在八九十之间浮动了，这可是250的高速列车欸。还有就是，你这个授权速度
> 上升的那么慢，打发谁呢。我需要你讲一下根因」

三个症状：
- **S1** 250 km/h 的车速度在 **80~90** 之间**浮动**（不是稳定在某个值，是来回波动）；
- **S2** 授权速度**上升极慢**；
- **S3** 要求讲清根因（不是再打补丁）。

## 2. 根因（已确认，两条叠加）

### 2.1 位置轴的单位已经查明：`current_position` = **位置更新次数**

- `AdvanceLookAheadPosition()` 在 `TrainController` 的移动循环里调用
  （`train_cmd.cpp:22545`、`:22594`），位置在 `v->x_pos = gp.x` 之后。
- 函数体是 `v->lookahead->current_position++`（`:1609`）。
- OpenTTD 的列车位置按像素推进：**直轨每次走 2 像素（一格 16 像素 ⇒ 8 次）、
  对角每次走 1 像素（⇒ 16 次）** —— 这正是 `pbs.cpp:1185`
  的 `(IsDiagonalTrackdir(td) ? 16 : 8)` 的来历。
- ⇒ **位置轴 = "位置更新次数"，直轨格 8、对角格 16，与预留终点完全同一坐标系。**

**这条本身没问题，但它带来一个致命推论：高速时一 tick 内 `current_position` 会前进多步。**

### 2.2 致命缺陷一：续订触发用 `==` 精确相等，跨步时**直接跳过**

`AdvanceLookAheadPosition()` 末尾（`train_cmd.cpp:1651`）：

```cpp
if (v->lookahead->current_position == v->lookahead->next_extend_position) {
    SetTrainReservationLookaheadEnd(v);
    TryLongReserveChooseTrainTrackFromReservationEnd(v, true);   // ← 唯一的续订入口
    ...
}
```

`current_position` 快进时是**跳着**增加（一次位置更新可能跨过多个单位，甚至跨格），
所以 `== next` 这个精确相等条件**被跳过的概率极高**。

### 2.3 致命缺陷二：无信号区间里 `next_extend_position` 被设成"当前值"，`==` 之后**永不成立**

`TrainReservationLookAhead::SetNextExtendPosition()`（`pbs.cpp:1360-1389`）：

```cpp
int32_t threshold = this->current_position + 24;
for (item : items) {
    if (item.type == TRLIT_SIGNAL && item.start > threshold) { next = item.start - 24; ... return; }
}
this->next_extend_position = this->current_position;   // ← 区间内无信号，走这一行
```

移动闭塞区间内**按设计没有信号**（D2 / 设计稿 §4.4）⇒ 每次都走到最后一行
⇒ `next_extend_position = current_position`。

而它只在**续订分支内部**被调用（`train_cmd.cpp:1656` 的
`SetNextExtendPositionIfUnset()`），于是：

```
current = X, next = X        → == 成立，续订一次，next 又被设回 X
current = X+1                → X+1 != X，不续订
current = X+2                → 不续订
...
```

**整个区间里几乎只会续订一次。**

### 2.4 两条叠加 = 周期性浮动（S1）的完整机制

```
① 进区间：续订一次，铺 brake(v_target) + M
② 之后 current 递增、next 不动 ⇒ 再无续订
③ 预留被逐渐吃掉，remaining → 0 ⇒ 允许速度被压（列车开始减速）
④ current 超过 reservation_end_position + 8
   ⇒ AdvanceLookAheadPosition() 里 v->lookahead.reset()（:1611-1615 的丢弃分支）
⑤ 下一次 FillTrainReservationLookAhead 重建 lookahead：
   current_position = 0、next_extend_position = 0
   ⇒ 重建后的第一次位置更新 current=0 == next=0 ⇒ 又续订一次
⑥ 回到 ①
```

**这就是"浮动"**：铺一次 → 开到末端 → 丢弃 → 重建 → 再铺一次。
速度表现为"加速 → 被压 → 再加速"的锯齿，平均值被拖到 80~90。

### 2.5 为什么"授权速度上升那么慢"（S2）

两条原因：

1. **上面那个周期**：每次续订只能让预留"顶到这一次的 goal"，而很快又断供。
2. **`R3R_MB_SPEED_STEP = 16` 太小**。16 内部单位 ≈ 10 km/h。
   `v_target = cur_speed + 16` ⇒ 允许速度只比当前速度高 10 km/h；
   而预留长度 = `brake(cur+16) + M`，反推允许速度 ≈ `cur+16`。
   在高速段 `Δbrake = ((v+16)²−v²)/decel ≈ 2v·16/decel`，
   对 v=400、decel=400 只有 32 位置单位 ≈ 4 格 —— 一旦有采样误差/离散化，
   这点余量就没了，于是"涨一点就被吃掉"。

⇒ 玩家要的"总是尝试提高速度"，需要的是一条**明显领先**的授权曲线，
而不是刚好高出一点点。

## 3. 修复

### 3.1 续订触发：移动闭塞下改用 `>=` + 廉价预检（`:1651`）

```cpp
bool r3r_extend_now = (current_position == next_extend_position);   // 固定闭塞原样
if (!r3r_extend_now && current_position >= next_extend_position) {
    r3r_extend_now = R3RMovingBlockNeedsExtend(v);   // 仅移动闭塞列车、且确实不够长
}
```

- `>=` 保证**跨步不漏**；
- `R3RMovingBlockNeedsExtend()` 只在"本车在区间里 + 真实制动 + 非挂接 +
  `remaining < goal`"时返回 true ⇒ **续订只在真需要时发生**，不会每 tick 空跑
  `FollowTrainReservation` + `VehicleOrderSaver`（性能兜底）；
- **固定闭塞完全不受影响**（`==` 那一路原样保留）。

### 3.2 授权速度的领先量：`STEP` 改为随速度增长（`:15474`）

```cpp
static const int R3R_MB_STEP_MIN = 32;                 // 最少领先 32 内部单位 ≈ 20 km/h
const int step = std::max<int>(R3R_MB_STEP_MIN, (int)v->cur_speed / 4);
v_target = min(线路允许最高速, cur_speed + step);
```

- 低速时至少领先 20 km/h（起步不再肉）；
- 高速时领先 1/4 当前速度（v=400 ⇒ 领先 100 ≈ 62 km/h）⇒ 授权曲线明显在车前面，
  "总是尝试提高速度"才有实际意义；
- 上限仍是 `cached_max_track_speed`（不读 lookahead，无反馈环）。

### 3.3 抽出共用辅助（避免两处各写一份）

新增（`AdvanceLookAheadPosition` 之前）：

```
static int  R3RMBStepFor(const Train *v);          // max(32, cur_speed/4)
static int  R3RMBRefSpeed(const Train *v);         // min(max_track, cur_speed + step)
static int64_t R3RMBMarginUnits();                 // margin_tiles * 8
static bool R3RMovingBlockNeedsExtend(const Train *v);   // 前向声明，定义在状态块处
```

`ExtendTrainReservation()` 内改用同一组函数，删掉原来的局部常量，
保证"预检用的 goal"与"walk 用的 budget"**完全同一个公式**（否则预检通过但 walk 不铺，
或反过来，都会退化成原来的周期）。

## 4. 复测判据

1. **不再浮动**：250 km/h 车在区间内速度应**单调爬升**到接近线路限速，
   允许有小的加速阶梯，但**不得出现周期性掉速**（原 80~90 锯齿）；
2. **起步快**：从低速/静止进入区间，速度应明显快速上升（不再要几十秒才爬一点）；
3. **预留随速度变长**：低速短、高速长；
4. **被前车压住时**：速度降到"能在截断处停住"，前车走后**继续爬升**；
5. 前车停住时后车仍停在 1 格间隔（D12 保持）；
6. 区间外行为逐字不变；
7. **性能**：`PERF-TICK` 的 `loco` 桶不应显著上升（若上升，说明预检没起到作用）。

## 5. 待观察

- **P-21（性能风险）**：修好后"每个位置更新都可能触发续订"，高速时一 tick 多次。
  预检把"不需要时"挡掉了，但稳态下列车几乎一直处于 `remaining < goal` 边缘，
  仍可能每 tick 触发数次 `FollowTrainReservation`（走一遍几十格预留）。
  若 `PERF-TICK` 显示 `loco` 明显上升，下一步应把 `FollowTrainReservation` 的结果缓存。
- **G-27（待验证）**：若修好后仍出现"偶发掉速"，第一嫌疑是 `lookahead` 被
  `:1611-1615` 丢弃（`current > end + 8`）—— 那意味着某次续订失败（例如岔道/前车），
  属正常；但若**频繁**发生，说明续订仍在漏。
- **G-28（待验证）**：`STEP` 随速度增长后，高速跟车间隔会明显大于 `brake+M`。
  这是"总是尝试加速"的必然代价；若玩家觉得间隔太大，调小 `R3R_MB_STEP_MIN` 或去掉 `/4`。
