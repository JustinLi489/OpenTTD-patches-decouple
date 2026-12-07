# R3R 第 547 轮：路点掉头后订不到路，机车仍然不停住

日期：2026-12-07
状态：取证中
玩家报告（原话）：「我注意到路点转头但订不到路的挂接机车还是会不停住」

前情：第 546 轮 KI-770 已把"`ChooseTrainTrack()` 早退谎报 `CTTRF_RESERVATION_MADE`"
与"进格守卫静默冻住"两处改成原生 `MarkTrainAsStuck`。玩家实测仍不停住 ⇒ 说明还有别的
出口没走 `MarkTrainAsStuck`，或 `MarkTrainAsStuck` 被别的东西立刻撤销。

## 一、现象

- 触发：路点掉头 + 挂接订单 + 订不到路。
- 期望（KI-770 之后）：`MarkTrainAsStuck()` ⇒ `cur_speed = 0` ⇒ 当场停住。
- 实测：**不停住**。

## 二、候选（待验证）

- **G-547-A**：`ChooseTrainTrack()` 之外的路径根本没走到 KI-770 的守卫。掉头后
  第一 tick 走的可能是 `TrainLocoHandler` 里另一条分支（例如"���上有预留就沿链走"、
  `is_stopped` 早退、`TrainCheckIfLineEnds`、`ExtendTrainReservation` 自己的失败出口），
  这些地方既不 `FreeTrainTrackReservation` 也不 `MarkTrainAsStuck`。
- **G-547-B**：`MarkTrainAsStuck()` 确实调了，但**同一 tick 内**被别处清掉了：
  - `R3RDecoupleInterlockWait`/stuck 重试块的早退分支里有 `flags.Reset(Stuck)`；
  - `ReverseTrainDirection()`（stuck 超时掉头）；
  - `TryPathReserve` 成功路径里的 `consist->flags.Reset(VehicleRailFlag::Stuck)`
    （`train_cmd.cpp:18260` 一带）——若某次内部重试成功一次就清掉，但预留随即又被释放，
    则表现为"一直在动、标记不持久"。
- **G-547-C**：`MarkTrainAsStuck()` 只在 `mark_stuck || cur_speed != 0` 时调用，
  而掉头后的这一 tick `cur_speed` 恰为 0（掉头会清速），于是**跳过**；下一 tick 车已
  重新加速（`TrainLocoHandler` 的移动分支不依赖预留就推进），速度非零但已经走过了守卫。
- **G-547-D**：`TrainLocoHandler` 的移动分支（`j >= adv_spd` 的 `else`）在
  `lookahead == nullptr` 时会重建 lookahead，然后**无条件** `TrainController()`，
  而 `TrainController` 内部虽然 `ChooseTrainTrack` 报失败，却只影响 `chosen_track`，
  车仍按 `best_track` 移动（原生如此）；真正拦住它的只有"没有预留的格
  `TryReserveRailTrack` 失败"这一层 —— 而这一层在内测版里只对**非车库型 GOTO_COUPLE**
  生效（KI-763），若订单这一刻已不是 GOTO_COUPLE（掉头推进到别的订单），就完全不拦。

## 三、取证

- **原生的做法是一条不变量，不是散补丁**：`TrainController()` 里
  `TrainMovedChangeSignal()` 返回 `CHANGED_NORMAL_TO_PBS_BLOCK`（= 进入一个自己完全没有
  预留的 PBS 段）时：

  ```cpp
  if ((!HasReservedTracks(gp.new_tile, v->track) &&
       !TryReserveRailTrack(gp.new_tile, FindFirstTrack(v->track))) ||
       !TryPathReserve(first)) {
      MarkTrainAsStuck(first);
  }
  ```

  （`src\train_cmd.cpp:21860` 一带）。即原生对"手上没有预留还想走"这件事有一道**兜底闸**，
  不依赖具体哪个寻路出口失败。
- **挂接路径绕过了它**：KI-770 只补了 `res_dest` 无效与进格订位失败两处，而挂接分支里
  仍有组合能"零预留继续开"（例如 `res_dest` 有效但 `okay` 为假、且走到末尾被
  `result_flags |= CTTRF_RESERVATION_MADE;` 顺手盖上；以及 `TrainCheckIfLineEnds` 之外的
  其它入口）。⇒ G-547-A/G-547-D 成立：**不能靠逐个出口补，必须补那道不变量闸**。
- **判据可复用**：KI-479 已经验证过"手上有自己的预留"的正确口径 ——
  `FollowTrainReservation(consist, nullptr, IgnoreLookahead)`：没有预留时它**停在车头格**
  （`train_cmd.cpp:16869` 一带的注释）。这里直接复用，不新造判据。
- **滞后一 tick 的必要性**：走到预留末端的那一 tick，读数会短暂等于车头格，
  下一 tick 才续订。立刻判定会打断 KI-719 修好的"达速"，所以要求**连续 2 tick** 命中。

## 四、结论

**KI-771：原生用「进入无预留的 PBS 段 ⇒ MarkTrainAsStuck」这道不变量闸兜住"零预留前进"；
挂接路径绕过了它（KI-770 只补了两个出口）。补一条同构的兜底闸即可，不必继续追各个出口。**

## 五、修法（仅 `src\train_cmd.cpp`）

在 `TrainLocoHandler()` 的**移动分支内**、`TrainController()` 循环之前插入：

```cpp
if (consist->current_order.IsType(OT_GOTO_COUPLE) && !consist->current_order.GetCoupleIsDepot() &&
        consist->cur_speed > 0) {
    static std::unordered_map<uint32_t, uint8_t> r3r_nores_miss;
    const Train *const r3r_nr_front = consist->GetMovingFront();
    const PBSTileInfo r3r_nr_own = FollowTrainReservation(consist, nullptr, FollowTrainReservationFlag::IgnoreLookahead);
    if (r3r_nr_front != nullptr && r3r_nr_own.tile == r3r_nr_front->tile) {
        uint8_t &miss = r3r_nores_miss[consist->index.base()];
        if (miss < 2) miss++;
        if (miss >= 2) MarkTrainAsStuck(consist);
    } else {
        r3r_nores_miss.erase(consist->index.base());
    }
}
```

- 命中即 `MarkTrainAsStuck()`：置 `Stuck`、清 `cur_speed`/`subspeed` ⇒ 当场停住，
  界面显示"等待空余轨道"，随后由 stuck 重试机制按 `path_backoff_interval` 重试，
  订到了就自己走（订单不丢）。
- 滞后的 `miss` 计数是**同步状态的纯函数**（同 tick、同车、同订单 ⇒ 两端读数一致），
  不进存档、不引入分叉面。
- 作用域：仅"非车库型 `OT_GOTO_COUPLE` + 正在动"。普通订单与库内挂接逐字不变。

刻意不做：不把这道闸套到全部订单上（会改变原生对"非 PBS 单格预订"的既有行为）；
不改 `ChooseTrainTrack()` 里已有的各出口处置。

## 五之三、续修（玩家 2026-12-07 第二次反馈）

**玩家原话**：「我注意到路点转头但订不到路的挂接机车现在会等两tick然后走一小段路，
等两tick然后走一小段路。或许你应该让订不到路的列车第0tick就mark as stuck」

上一版的两个缺陷：
1. **2 tick 迟滞**让车在等待期里照常推进 ⇒ "停两 tick → 蠕行一小段 → 再停两 tick"；
2. **mark 之后仍然执行 `TrainController()`** ⇒ 即使这一 tick 刚标卡住，还会再挪一格。

修正：
- 迟滞删除（`r3r_nores_miss` 计数整体移除，不残留状态）；
- 一读到"前方没有本链的预留"就 `MarkTrainAsStuck(consist)`，**紧接着 `return true`**，
  本 tick 不再执行 `TrainController()`。

为什么不误伤正常车：这道检查在 `TrainController()` **之前**，而正常 PBS 车每 tick 都在
`TrainController()` 里把预留续到前方，进入移动分支时读数本就领先车头格。真正读到
"等于车头格"的只有两种：①完全没有预留（要抓的）；②刚进移动分支、预留还没铺的瞬间 ——
那正是原生 `CHANGED_NORMAL_TO_PBS_BLOCK` 也要停住的形态。若某条路真把正常车误停，
它会在下一次 stuck 重试时自己走起来（订单不丢），可见、可复现、可再修，
比"静默蠕行"好排查。

## 五之二、构建状态

- 第一版（2 tick 迟滞）编译通过但链接被运行中的游戏挡住（`LNK1168`）。
- 第 0 tick 版：游戏已关闭，完整编译并链接成功 ——
  `[5/5] Linking CXX executable openttd.exe`、`RC=0`、0 错误 0 警告；
  `src\train_cmd.cpp` 00:02:58 → obj 00:03:50 → `build\openttd.exe`
  **2026-12-08 00:04:58**（53,371,904 B）；`read_lints` 0；
  `build\R3R_incbuild.done` = `EXIT_CODE=0`。发布树未编。

## 六、复测判据

## 四、结论（待填）

## 五、修法（待填）

## 六、复测判据

1. 正判据：路点掉头后订不到路的挂接机车**当 tick 就停住**（速度归零），
   不再出现"停两 tick → 蠕行一小段"的抖动；界面显示"等待空余轨道"。
2. 正判据：订得到路时**不受影响** —— 沿自己的预留正常走完全程、不出现"每段末减速再起步"。
3. 正判据：停住后路径放开（第三方车走开/信号转绿）⇒ stuck 重试自动订路，车自己继续走，
   订单不丢。
4. 负判据：普通订单（非挂接）与库内挂接的速度/预留/卡住语义逐字不变。
5. 负判据：第 542 轮防撞语义保持（第三方占位时停在断点）。
6. 联机：新增的 `miss` 计数不进存档、是同步状态的纯函数 ⇒ 不引入分叉面。
