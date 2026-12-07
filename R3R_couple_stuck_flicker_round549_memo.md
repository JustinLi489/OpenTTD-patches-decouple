# R3R 第 549 轮：KI-772 未收口 —— 等待时仍在两种状态间闪烁并冒粒子

日期：2026-12-08
状态：取证中
玩家报告（原话）：「刚才的"列车等待时一直在"等待空余轨道"和"前往挂接但速度为0准备起步"之间
切换状态，同时机车狂喷粒子特效（蒸汽机车的蒸汽，内燃机车的黑烟和电力机车的电火花，
这个现象在这里由机车起步造成）"问题依然存在」

即第 548 轮 KI-772（`ChooseTrainTrack()` 出口复核，不再谎报 `CTTRF_RESERVATION_MADE`）
**没有解决问题**。说明清 `Stuck` 的源头不止那一处。

## 一、下一步取证目标

逐条核对"每 tick 会执行到、且会 `Reset(VehicleRailFlag::Stuck)` 或重新加速"的位置：

| 行号 | 所在 | 是否会每 tick 命中 |
|---|---|---|
| 18008 / 18092 | `TryPathReserveCore()` | 待查 |
| 18232 / 18287 | `TryPathReserveCore()` 成功路径 | 待查 |
| 22641 | 待查（`TrainCoupleHandler`?） | 待查 |
| 23329 | `TrainLocoHandler()` 卡住块 | 待查 |
| 21367 | `TrainController()` 反向信号 | 待查 |

## 二、候选

- **G-549-A**：`TryPathReserveWithResultFlags()` 的**入口门**（`R3RIsParkedWaiting` /
  `R3RShouldActAsWaitingForCouple`）在 `TryPathReserveCore()` **之前**返回
  `TPRRF_NONE`，但 `Stuck` 的清零点在别处仍被执行。
- **G-549-B**：`TrainLocoHandler()` 的卡住块在 `path_backoff_interval` 命中时
  调 `TryPathReserveWithResultFlags()`；若那里"部分成功"（booked>0 但很快失效），
  会清 `Stuck` 并让车起步。
- **G-549-C**：`MarkTrainAsStuck()` 本身只清速，但 `TrainController()` 在本 tick
  仍被调用（KI-771 的 `return true` 只跳过移动分支，但**卡住块**在它之前/之后另有路径）。

## 三、取证

**KI-772 无效的原因（已定位）**：复核加在了 `ChooseTrainTrack()` 的**函数出口**，但挂接订单
在 `res_dest.okay == false` 的"半截预留"分支（`:17110` 一带）就 `return` 了 ——
**永远走不到函数出口**，那段复核对挂接是死代码。

**真正的谎报源头（更早）**：
- `:16566`（"预留有效且不长"的快速出口）**无条件**写 `result_flags |= CTTRF_RESERVATION_MADE;`
- 紧接着 `:16576` 只对**非挂接**订单收工返回：
  `if (!r3r_couple_want_full_path) return ...;`（KI-710 让挂接继续往下走）
- ⇒ 挂接订单**带着这个成功标志**继续执行，最后在 `res_dest.okay == false` 的
  "半截预留"分支 `R3RMarkCouplePartialReserve(consist); return { best_track, result_flags };`
  —— **一格都没订，却把标志带了出去**。
- 挂接的 Extend 是 dry_run（KI-711），`okay == false` 完全可能就是"一格都没订上"。

**后果链（与玩家描述逐字吻合）**：每 tick
① `R3RTryPathReserveCore()` 读到 `CTTRF_RESERVATION_MADE` ⇒ 走成功路径
   ⇒ `flags.Reset(VehicleRailFlag::Stuck)`（`:18287`）
② 标记一清，界面变"准备起步"，`UpdateSpeed()` 加速一次 ⇒ **冒一次粒子**
③ 下一 tick KI-771 的闸又发现"前方无预留" ⇒ `MarkTrainAsStuck`
⇒ 界面回到"等待空余轨道" ⇒ **每 tick 一个来回**。

## 四、结论

**KI-773：挂接订单的成功标志由上游 `:16566` 写入后一路带到各提前返回；KI-772 的出口复核
因为挂接在中途就 return 而成为死代码。必须在挂接的每个出口分别核实"真的有预留"。**

## 五、修法（仅 `src\train_cmd.cpp`，全部落在挂接守卫内）

**玩家 2026-12-08 中途质询「你好像动了原生」，据此收窄了两处**：
- 撤掉了原先加在共用"真失败"出口（`res_dest.okay == false` 的**非挂接**兜底）上的
  `result_flags &= ~CTTRF_RESERVATION_MADE;` —— 挂接在那个 `if` 里已经 return，
  那行只对普通订单生效，与本次问题无关，属于误改。
- 判据从"挂接守卫内的局部 lambda"改为 `ChooseTrainTrack()` 之前的
  `static auto r3r_couple_has_reservation_ahead = [](const Train *consist)`：
  **只定义、不执行**，调用点全部在挂接守卫内，普通订单行为与此函数无关。
- 按玩家指示把 `R3RTakeSelfLock` 分支的判据**回退**为原生的 `if (mark_stuck)`。

最终三处改动（全部在 `IsType(OT_GOTO_COUPLE) && !r3r_couple_depot` 之内）：

1. `ChooseTrainTrack()` 之前：新增 static 判据 lambda（只定义）。
2. `R3RTakeSelfLock`（自锁交叉 = 物理不可达）出口：补
   `result_flags &= ~CTTRF_RESERVATION_MADE;`（`if (mark_stuck)` 保持原生写法）。
3. "半截预留"出口（`res_dest.okay == false`）：若
   `!r3r_couple_has_reservation_ahead(consist)` ⇒ 清标志 + 撤预留 + `MarkTrainAsStuck`。

判据口径沿用 KI-479 / KI-771（`FollowTrainReservation(IgnoreLookahead)`：无预留时停在
车头格）。只读、幂等。**真存在半截预留时判据为真，行为与改动前逐字一致。**

## 五之二、构建

- 首次编译失败两次（`error C3861: r3r_couple_has_reservation_ahead 找不到标识符`）：
  第一版把 lambda 定义在第一个挂接 `if` 块内，而使用点在另一个块 —— 作用域不足，
  改为文件内 static lambda 后通过。
- 最终：`[2/2] Linking CXX executable openttd.exe`、`RC=0`、0 错 0 警；
  `src\train_cmd.cpp` 00:35:56 → obj 00:36:17 → `build\openttd.exe`
  **2026-12-08 00:38:28**（53,372,928 B）；`read_lints` 0；
  `build\R3R_incbuild.done` = `EXIT_CODE=0`。发布树未编。

## 六、复测判据

1. 正判据：订不到路时界面**稳定显示"等待空余轨道"**，不再每 tick 切换，**不再冒粒子**。
2. 正判据：订得到路时不受影响（正常铺预留、正常起步、`COUPLE-OK`）。
3. 正判据：路径放开后（前车走开/信号转绿）能自动续走，订单不丢。
4. 负判据：普通订单（非挂接）与库内挂接的速度/预留/卡住语义**逐字不变**
   （本轮所有改动都在挂接守卫内，且已撤掉误改的原生出口）。
5. 负判据：第 542 轮防撞语义保持。
6. 联机：判据只读、由两端同状态推导 ⇒ 不引入分叉面。
