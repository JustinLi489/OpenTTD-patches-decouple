# R3R 第 546 轮：订路失败仍然走行（不铺预留）；要求最大程度移植原生 MarkTrainAsStuck

日期：2026-12-07
状态：取证中
玩家报告（原话）：「我在修复后的版本注意到列车明明无法成功订路也会走行，只是不铺设预留。
或许你应该最大程度移植原生对此怎么marktrainasstuck的」

## 一、现象拆解

| 观察 | 含义 |
|---|---|
| 订路失败 | `TryPathReserveWithResultFlags()` 返回没有 `TPRRF_RESERVATION_OK` |
| 仍然走行 | 车没被停住（`cur_speed > 0`），`TrainController` 照常推进 |
| 不铺预留 | 地图上没有位可走 ⇒ 物理上在"零预留前进" |

这正是 KI-713 / KI-480 / KI-479 反复出现过的形态，说明挂接路径上"失败 ⇒ 停住"这条链
还有漏口。

## 二、要求（玩家口径）

「最大程度移植原生对此怎么 marktrainasstuck」⇒ 以**原生上游的处置**为基准，而不是继续
在 R3R 里叠加自己的判据。目标是：凡是原生在"订不到路"时会 `MarkTrainAsStuck` 的地方，
挂接分支必须做出**逐字同构**的处置。

## 三、原生基准（已取证）

- **原生 `MarkTrainAsStuck()`**（`src\train_cmd.cpp:5196`）：首次命中时
  `flags.Set(Stuck)` + `wait_counter = 0` + **`cur_speed = 0`、`subspeed = 0`、`SetLastSpeed()`**
  + 刷新车辆窗口。⇒ 原生"标卡住"的效果就是**当场停住**，而不是继续滑行。
- **由谁调用**：`TrainController()` 调 `ChooseTrainTrack(..., CTTF_MARK_STUCK | CTTF_NON_LOOKAHEAD)`
  （`:21305` 一带），而 `ChooseTrainTrack()` 在订路失败的各条出口里
  `if (mark_stuck) MarkTrainAsStuck(consist);`（本文件多处，如 `:17284`）。
  原生还有一处直接写在运动层：`TrainMovedChangeSignal()` 返回
  `CHANGED_NORMAL_TO_PBS_BLOCK` 且 `TryReserveRailTrack()`/`TryPathReserve()` 失败时
  `MarkTrainAsStuck(first)`（`:21860`）。
- **不变量**：原生 `ChooseTrainTrack()` 的出口只有两种结局 ——
  「`CTTRF_RESERVATION_MADE`」或「订不到 ⇒ 车被标卡住（速度清零）」。
  **绝不会"没有预留、车还在跑"**。

## 四、取证与根因

**KI-770：`ChooseTrainTrack()` 在"`res_dest` 无效"的早退上谎报 `CTTRF_RESERVATION_MADE`。**

- 第 539 轮 KI-757 为了堵崩溃加了一条守卫（现 `:17204` 一带）：
  `if (res_dest.tile == INVALID_TILE) return { best_track, result_flags };`
- 但**它前面一行**是 `result_flags |= CTTRF_RESERVATION_MADE;`（`:17163`，
  上游的"走到这里说明已经订上了"写法）。于是这条早退**一格都没订也上报预留成功**：
  - `R3RTryPathReserveCore()` 只看 `CTTRF_RESERVATION_MADE` ⇒ 报 OK；
  - `TrainController()` 用 `result.track` 继续推进（原生本来就不看这个标志）；
  - 没有 `lookahead`、也没有床位预留 ⇒ 玩家看到的"订不到路照样走，只是不铺预留"。
- 第二条同族缺口：第 542 轮 KI-763 的进格硬防线 `if (!r3r_entry_reserved && r3r_couple_entry) return false;`
  只"本 tick 不前进"、**不清速度**，界面显示"速度正常但不动"（正好是 KI-769 的伴生观感）。
- 注意：`mark_stuck` 只是 `ChooseTrainTrack()` 的一个入参，原生在运动路径上恒为真
  （`TrainController` 传 `CTTF_MARK_STUCK`）；R3R 另有 `mark_as_stuck=false` 的
  重试入口（停着的车），那里不该强行标卡 —— 所以本轮的停手判据写成
  `mark_stuck || consist->cur_speed != 0`，与 `:16732` 已有的写法一致：
  **在动的车一律停住，停着的车保持"原地等"**。

## 五、修法（仅 `src\train_cmd.cpp`，未改 `.h`）

1. **把 `result_flags |= CTTRF_RESERVATION_MADE;` 移到守卫之后**，并在守卫里补上原生
   "probably lost" 的处置：

```cpp
if (res_dest.tile == INVALID_TILE) {
    if ((result_flags & CTTRF_RESERVATION_MADE) == 0) {
        FreeTrainTrackReservation(consist, origin.tile, origin.trackdir);
        if (mark_stuck || consist->cur_speed != 0) MarkTrainAsStuck(consist);
    }
    return { best_track, result_flags };
}
result_flags |= CTTRF_RESERVATION_MADE;
```

   - 挂接寻路真成功时 `CTTRF_RESERVATION_MADE` 已在挂接分支里置过（`:16963`），守卫原样返回，
     不会误停；
   - 真没订到 ⇒ 走原生"撤预留 + 标卡住"，`MarkTrainAsStuck()` 会把速度清零 ⇒ 当场停住。

2. **进格硬防线（KI-763）失败时也标卡住**，逐字照抄原生 `:21860` 的处置：

```cpp
if (!r3r_entry_reserved && r3r_couple_entry) {
    MarkTrainAsStuck(first);
    return false;
}
```

   ⇒ 不再"静默冻住"，而是界面显示"等待空余轨道"，并由 stuck 重试机制
   （`path_backoff_interval`、`wait_for_pbs_path` 后掉头）接管。这同时收口了 U-545-2。

刻意不做：不把 `mark_stuck` 一律改成 true（会波及停着的车"原地等"的口径）；
不改 `R3RTryPathReserveCore()` 对 `mark_as_stuck` 的透传语义。

## 五之二、构建自证

- 手工 INCLUDE/LIB + 直接 ninja（`R3R_fullbuild.cmd inc` 的 vcvars64/沙箱问题未变）：
  `[4/5] train_cmd.cpp.obj → [5/5] Linking`，第二次 `[2/3] → [3/3] Linking`，`RC=0`、
  0 错误 0 警告。
- `src\train_cmd.cpp` 23:22:23 → obj 23:23:05 → `build\openttd.exe` **23:23:20**
  （53,370,880 B）；`read_lints` 0；`build\R3R_incbuild.done` = `EXIT_CODE=0`。
- 发布树未编（v1.0.9gama 不含 KI-769 / KI-770）。

## 六、复测判据

1. 正判据：订不到路的挂接机车**当场停住**（速度归零），界面显示"等待空余轨道"，
   不再"速度正常但不动"、也不再"零预留前进"。
2. 正判据：订到路时行为不变（照常铺预留、照常前进、`COUPLE-OK` 正常）。
3. 负判据：停着的等待车（`mark_as_stuck=false` 的重试路径）不被强行标卡，
   仍按既有"原地等 + `path_backoff_interval` 重试"运行。
4. 负判据：普通订单（非挂接）的预留/速度/卡住语义逐字不变。
5. 负判据：第 542 轮防撞语义保持 —— 第三方占位时停在断点（现在伴随 `Stuck` 标记）。
6. 联机：新判据不新增任何存档字段，两端由同一套活状态推导。
