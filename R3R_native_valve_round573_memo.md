# R3R 第 573 轮：C 类改动"原生优先"阀门

日期：2026-12-09
状态：**已实现 + 已编译**（自证见 §5）

## §1 玩家指令（原话）

> 我要求C类全部回退原生，或至少用阀门让原生回退原生。并为你更改一份长期规则：
> R3R的更改除非我的明确授权，不得更改原生既有行为

长期规则已写入项目记忆（`ide-aaff203f-ff31-4f5d-93ac-ee0f2677d014.md`）。

## §2 阀门设计

```cpp
static constexpr bool R3R_PATHFINDING_NATIVE = true;   // 默认 = 原生
```

- **`true`（默认）**：普通订单（非 `OT_GOTO_COUPLE`）的行驶预留逐字走 JGRPP 0.73.5 原生实现。
- **`false`**：走 R3R 版实现（移动闭塞、闭环备忘、air 白名单、答案本缓存等）。
- 挂接订单在原生里根本不存在，故不受阀门约束（不算"改变原生行为"）。

阀门在**两个文件**各有一份常量（`train_cmd.cpp` / `yapf_rail.cpp`），
值必须一致；文件之间不为一个开关增加头文件依赖（本树改 `.h` 会触发全量重编）。

## §3 已落地的门控点

| # | 位置 | 原生行为 | R3R 行为（阀门关闭时） |
|---|---|---|---|
| 1 | `ExtendTrainReservation()` | 调 `ExtendTrainReservationNative()`（**0.73.5 原文逐字副本**） | 调 `ExtendTrainReservationImpl()` |
| 2 | `FreeTrainTrackReservation()` 的释放归属守卫 | 无条件 `ClearPathReservation()`（原生） | KI-479/KI-787 的归属检查 |
| 3 | `TryReservePath()` 的答案本 | 不读缓存，每次真算 | `R3RAnswerReplay()` 复用上次路径 |

### 3.1 原生实现的来源

`ExtendTrainReservationNative()` 是从
`git show 5389ea187f:src/train_cmd.cpp`（JGRPP 0.73.5）**整段复制**的 114 行，
只加了未使用的 `dry_run` 形参以对齐调用点。原文内容（含 `while (ft.Follow(...))`
的四个退出条件、`IsSafeWaitingPosition`/`IsWaitingPositionFree` 的用法、
slot 处理、几何回滚）**一行未改**。

## §4 逐项核实结论（含对上一轮清单的订正）

| 项 | 上一轮判断 | 实际 | 处理 |
|---|---|---|---|
| C-1 `ExtendTrainReservation()` | 「签名多 origin/slot」 | **错**：原生 0.73.5 本来就有 `origin` 与 `temporary_slot_state` | 已加阀门（真正差异是函数体：114 行 → 716 行） |
| C-2 `FreeTrainTrackReservation()` | 「签名被改」 | **错**：原生本来就有 `(Train*, TileIndex, Trackdir)` | 已给归属守卫加阀门 |
| C-3 `TryReserveRailTrackdir()` | 「语义改变」 | **准**：代码层只是提取局部变量；行为变化来自 `TryReserveRailTrack()` 的两条豁免，而两条豁免都要求 `current_order` 是 `OT_GOTO_COUPLE` + 活配对锁 ⇒ **普通列车本就是原生行为** | 无需改 |
| C-4 `yapf_destrail.hpp` yard 过滤 | 「影响普通车站寻路」 | 门控是 `GetR3RYard() != R3R_YARD_NONE`，默认 NONE ⇒ **普通订单不受影响** | 无需改 |
| C-5 `ReserveRailStationPlatform()` 逐格 | 「粒度变化」 | 普通列车上 `TryReserveRailTrack()` 的 Station 分支等价于原生
（`HasStationRail && !HasStationReservation` 就置位）；额外只多了 `plat_tracks == NONE` 的断言保护 | 无需改 |
| 答案本缓存（新发现） | 上一轮漏列 | 普通寻路复用上次算出的路径 ⇒ **确实改变原生行为** | 已加阀门 |

⇒ 现在普通订单：**延伸走原生副本、释放走原生无条件、寻路不读缓存**，
三处合起来与 0.73.5 逐字等价。

## §5 构建自证

- `ninja -C build -j 2 openttd`：`[3/3] Linking CXX executable openttd.exe`，**exit 0**。
- `src/train_cmd.cpp` 20:25:30 → obj 20:25:51；`yapf_rail.cpp` 编译后重链。
- `build\openttd.exe` **2026-12-09 20:28:05，53 447 680 B**。
- `read_lints` 两文件 0 诊断。
- 编译中修掉一处顺序问题：阀门常量原本定义在 `FreeTrainTrackReservation()` 之后
  （`error C2065`），已移到使用点之前。

## §6 已知副作用（必须让玩家知道）

**移动闭塞对普通列车失效。** 原因：移动闭塞按定义就是"改变普通列车预留长度"，
与铁律冲突；阀门打开时普通列车走原生延伸，不会进入 `r3r_mb_*` 分支。

⇒ 移动闭塞是玩家此前明确要求的功能（第 551~567 轮）。若要恢复，**需要你明确授权**，
届时把两个文件里的 `R3R_PATHFINDING_NATIVE` 改成 `false`，
或（更精确）给移动闭塞单独开一个"仅在本车处于移动闭塞区间时走 R3R 延伸"的判据。

## §7 未处理（等你决定）

- 移动闭塞是否恢复（见 §6）。
- 现象 1（预留停在非安全位 ⇒ 卡死）在**原生模式下**会怎样：
  预计回到原生行为（`Handle stuck trains` 每 `path_backoff_interval` 重试），
  但需实机确认。若原生模式仍有卡死，那才是原生自身的缺陷，届时再谈是否授权偏离。
