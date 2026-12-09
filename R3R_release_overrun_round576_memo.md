# R3R 第 576 轮：现象 2 定位 —— 挂接机车的释放沿预留越界清掉车底的两格

日期：2026-12-09
状态：**根因已定位（待实现修复）**

## §1 玩家报告（原话）

> 不错，现在我们需要解决的问题是：前几轮有一个现象2，veh0执行前往挂接命令时把别人的预留清除了两格

## §2 此前判读的错误（必须记下来）

第 572~573 轮我得出结论「现象 2 不成立（795/795 `wrote=1`）」，并把它解释成
「veh0 每 20 tick 把自己两格写进去又收回」。**那个结论只覆盖了 `extend-backout`
与 `yapf-resv` 两类 phase，漏掉了 `controller`。**

日志里真正的证据一直都在：

```
FOREIGN-CLEAR phase=controller actor=0 tile=1084,1459 track=1 owner=84 stand=85 ...
FOREIGN-CLEAR phase=controller actor=0 tile=1084,1458 track=1 owner=84 stand=85 ...
```

- `phase=controller` ⇒ 来自 `TrainController()` → `FreeTrainTrackReservation()`，
  **不是** `ExtendTrainReservation` 的回滚；
- `actor=0` = veh0（挂接订单 `ord=16`）；
- **`stand=85`** ⇒ 该格上站着 **85 号车（不是 veh0）**，即确实是别人的范围；
- `owner=84` ⇒ 沿预留链回溯，尽头是 84 号车；
- **恰好两格** ⇒ 与玩家"清除了两格"逐字吻合。

我之前把这 2 条当成"自己站在格上清自己的位"（因为 `stand` 是 85 而误认为 85 是我方），
这是**误判**。`stand=85` 恰恰证明动手时格上停的是别人。

## §3 根因（代码级）

### 3.1 释放函数当前是无条件释放

`FreeTrainTrackReservation()`（`src/train_cmd.cpp`，第 573 轮加阀后）：

```cpp
bool r3r_owned = true;
if (!R3R_PATHFINDING_NATIVE) {      // ← 阀门打开（默认 true）时整块跳过
    ... 站台/桥隧/道口/普通轨 的归属检查 ...
}
if (r3r_owned) ClearPathReservation(consist, tile, td);
```

⇒ 阀门打开时 `r3r_owned` 恒 `true`，**无条件释放** —— 与 0.73.5 原生一致。

### 3.2 为什么这在挂接场景下必然越界

原生之所以能无条件释放，依赖一个隐含前提：**一条 PBS 预留的尽头是"安全位"**
（信号前 / 站台尽头 / 线路尽头）。沿几何路径走，只要碰到没预留的格就 `break`，
所以释放范围天然止于本条预留。

R3R 的挂接刻意打破了这个前提（这是挂接功能的前提本身）：

- 会合点（`R3RMeetTile`）按定义就**紧贴等待车底**；
- 机车预留的最后一格 = 车底脚下的那一段站台/轨道；
- 车底自己也为它压着的整段站台下了**整格预留**（不然会被别的车抢走）。

于是**两条预留首尾相接**，`FreeTrainTrackReservation()` 沿机车预留往前走到尽头后，
`ft.Follow()` 还能继续走进车底的预留里 —— 那里是 **84 号车**的位。
`ClearPathReservation()` 无条件清，于是 1084,1458 / 1084,1459 两格被抹掉。

这正是 KI-210 记录过的"两条预留相接时沿链走会越界"的老问题，
只是那次修的是**回收器**，没修**释放器**。

## §4 修法

按玩家铁律的口径（挂接是原生之上分出来的分支，其专属判据可以保留）：
**释放的归属守卫只对挂接订单生效**，普通订单继续走原生的无条件释放。

```cpp
/* 挂接订单：预留天然与车底首尾相接（会合点就在车底脚下），
 * 沿几何路径释放必然越界清掉车底的位 —— 这是原生不存在的情形。
 * 普通订单：走原生无条件释放（0.73.5 逐字）。 */
bool r3r_owned = true;
if (consist->current_order.IsType(OT_GOTO_COUPLE) || !R3R_PATHFINDING_NATIVE) {
    ... 既有归属检查（站台/路点/桥隧/道口 用整格位查询，普通轨用 GetTrainForReservation）...
}
if (r3r_owned) ClearPathReservation(consist, tile, td);
```

即把第 573 轮的 `if (!R3R_PATHFINDING_NATIVE)` 改成
`if (consist->current_order.IsType(OT_GOTO_COUPLE) || !R3R_PATHFINDING_NATIVE)`。

为什么这不是"又给普通列车加偏离"：条件里 `OT_GOTO_COUPLE` 是**挂接专属**，
普通订单的取值与原生完全一致。

## §5 待验证（修复后复测）

1. `FOREIGN-CLEAR phase=controller actor=<挂接车> ... stand=<他车>` 的行数应归零；
2. 玩家现场：veh0 前往挂接时不再让 1084,1458/1459 上 84 的位消失；
3. 挂接仍能完成（守卫只是"不越界"，不该影响自己范围内的释放）；
4. 普通列车的释放行为与 0.73.5 一致（本次条件对普通订单无影响）。

## §6 实现与构建自证

`src/train_cmd.cpp` 的 `FreeTrainTrackReservation()`：

```cpp
// 改前（第 573 轮）
if (!R3R_PATHFINDING_NATIVE) { ...归属检查... }
// 改后（第 576 轮）
if (consist->current_order.IsType(OT_GOTO_COUPLE) || !R3R_PATHFINDING_NATIVE) { ...归属检查... }
```

- `ninja -C build -j 2 openttd`：`[3/3] Linking CXX executable openttd.exe`，**exit 0**。
- `src/train_cmd.cpp` 21:27:15 → obj 21:27:58。
- `build\openttd.exe` **2026-12-09 21:30:25，53 451 776 B**。
- `read_lints` 0 诊断。

## §7 本轮与此前判读的差异（诚实记录）

| 轮次 | 结论 | 现在 |
|---|---|---|
| 572~573 | "现象 2 不成立，795/795 `wrote=1`" | **错**。那次统计只覆盖 `phase=extend-backout` 与 `yapf-resv`，漏了 `phase=controller` |
| 573 | 把那 2 条 `actor=0 owner=84 stand=85` 读成"自己清自己" | **错**。`stand=85` 恰恰说明格上停的是别人；"恰好两格"与玩家描述吻合 |
| 576（本轮） | `FreeTrainTrackReservation()` 沿预留越界，进入车底预留并清掉 | 与代码结构和日志双重吻合 |

教训：**统计必须按 `phase` 分开**再下"是否成立"的结论，否则一个 phase 的干净会掩盖另一个 phase 的问题。
