# R3R 第 548 轮：等待时在"等待空余轨道 / 准备起步"之间每 tick 切换，并狂冒粒子

日期：2026-12-08
状态：取证中
玩家报告（原话）：「这次列车至少不会不按预期的移动了，但是，我注意到列车等待时一直在
"等待空余轨道"和"前往挂接但速度为0准备起步"之间切换状态，同时机车狂喷粒子特效
（蒸汽机车的蒸汽，内燃机车的黑烟和电力机车的电火花，这个现象在这里由机车起步造成），
我希望机车能够安静的在无法订路的时候乖乖保持"等待空余轨道"，不每刻变状态，
这样也就不会乱冒粒子特效」

## 一、现象

- 位置：订不到路的挂接机车（KI-771 已能让它第 0 tick 停住，不再乱走）。
- 症状：`Stuck` 标志每 tick **被清又被打**，界面在"等待空余轨道"↔"准备起步"之间闪，
  每次"起步"都触发一次加速 ⇒ 冒一次粒子（蒸汽/黑烟/电火花）。

## 二、候选

- **G-548-A**：`ChooseTrainTrack()` 末尾仍有 `result_flags |= CTTRF_RESERVATION_MADE;`
  **无条件置位**（KI-770 只把 `res_dest` 无效那条守卫的置位移到守卫之后，主干这条没动）。
  于是"一格都没订也报成功" ⇒ `TryPathReserveCore()` 成功路径 `flags.Reset(Stuck)`
  把标记清掉 ⇒ 车加速一次（冒粒子）⇒ 下一 tick KI-771 的闸再 `MarkTrainAsStuck`
  ⇒ 振荡。
- **G-548-B**：`MarkTrainAsStuck()` 里的 `SetLastSpeed()` 与"清速"本身让 `last_speed`
  在 0/非 0 之间跳，界面状态跟着跳。
- **G-548-C**：stuck 重试块在 `path_backoff_interval` 命中时调用重试，成功后清 `Stuck`。

## 三、取证

- **G-548-A 成立**。`ChooseTrainTrack()` 主干尾部（`:17212`）是无条件
  `result_flags |= CTTRF_RESERVATION_MADE;`。这对普通订单正确（`ExtendTrainReservation()`
  此时真的订了轨，`res_dest` 有效即代表订上了），但**挂接订单的 Extend 是 dry_run**
  （KI-711：只探路不写地图）⇒ **一格没订也置位成功**。
- **后果链（与玩家描述完全一致）**：
  1. `R3RTryPathReserveCore()` 走成功路径 ⇒ `consist->flags.Reset(VehicleRailFlag::Stuck)`
     （`:18287`）把 KI-771 刚打上的标记清掉；
  2. 标记一清，`TrainLocoHandler` 的卡住重试块不再接管，`UpdateSpeed()` 让车加速一次
     ⇒ **冒一次粒子**（蒸汽/黑烟/电火花），界面变回"准备起步"；
  3. 下一 tick KI-771 的闸又发现"前方没有预留" ⇒ 再 `MarkTrainAsStuck`
     ⇒ 界面又变"等待空余轨道"。
  ⇒ 每 tick 一个来回，正是"两种状态来回闪 + 狂冒粒子"。
- G-548-B / G-548-C **不成立**：`SetLastSpeed()` 与重试块都没制造这个振荡，
  它们只是把①的后果显示出来。

## 四、结论

**KI-772：挂接订单的预留是 dry_run，但 `ChooseTrainTrack()` 尾部照普通订单的语义
无条件宣称 `CTTRF_RESERVATION_MADE`；这个"假成功"每 tick 清一次 `Stuck`，
于是车每 tick 起步一次（冒粒子）、再被 KI-771 的闸停一次。**

## 五、修法（仅 `src\train_cmd.cpp`）

在 `ChooseTrainTrack()` 的**函数出口统一复核一次**（比在每个 return 前各补一遍可靠）：

```cpp
if (consist->current_order.IsType(OT_GOTO_COUPLE) && !consist->current_order.GetCoupleIsDepot()) {
    const Train *const r3r_tail_front = consist->GetMovingFront();
    const PBSTileInfo r3r_tail_own = FollowTrainReservation(consist, nullptr, FollowTrainReservationFlag::IgnoreLookahead);
    if (r3r_tail_front == nullptr || r3r_tail_own.tile == r3r_tail_front->tile) {
        result_flags &= ~CTTRF_RESERVATION_MADE;
        if (changed_signal != INVALID_TRACKDIR) SetSignalStateByTrackdir(tile, changed_signal, SignalState::Red);
        FreeTrainTrackReservation(consist, origin.tile, origin.trackdir);
        MarkTrainAsStuck(consist);
    }
}
```

- 非车库型挂接只有"车头前方真的能看到本链的预留"才算成功；否则清标志、恢复信号、
  撤残留、标卡住 —— 与原生 `CHANGED_NORMAL_TO_PBS_BLOCK` 同一结局。
- 因为假成功不再发生，`TryPathReserveCore()` 不会每 tick 清 `Stuck`
  ⇒ **状态稳定在"等待空余轨道"，不再起步、不再冒粒子**。
- 判据复用 KI-479 / KI-771 已验证的 `FollowTrainReservation(IgnoreLookahead)`
  （无预留时停在车头格）。只读、幂等。
- 作用域仅非车库型挂接；普通订单与库内挂接逐字不变。

## 五之二、构建

- `[5/5] Linking CXX executable openttd.exe`、`RC=0`、0 错 0 警；
  `src\train_cmd.cpp` 00:17:07 → obj 00:17:46 → `build\openttd.exe`
  **2026-12-08 00:18:40**（53,371,904 B）；`read_lints` 0；
  `build\R3R_incbuild.done` = `EXIT_CODE=0`。发布树未编。

## 六、复测判据

1. 正判据：订不到路的挂接机车**稳定显示"等待空余轨道"**，界面不再每 tick 切换；
   不再起步 ⇒ **不再冒粒子**（蒸汽/黑烟/电火花）。
2. 正判据：订得到路时不受影响（正常铺预留、正常起步、`COUPLE-OK`）。
3. 正判据：路径放开后（前车走开/信号转绿）车能自己续走，订单不丢。
4. 负判据：普通订单（非挂接）与库内挂接的速度/预留/卡住语义逐字不变。
5. 负判据：第 542 轮防撞语义保持。
6. 联机：判据只读、由两端同状态推导 ⇒ 不引入分叉面。
