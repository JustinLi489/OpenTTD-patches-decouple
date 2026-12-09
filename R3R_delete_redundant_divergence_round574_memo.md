# R3R 第 574 轮：删除与原生寻路的不必要分叉（接回原生）

日期：2026-12-09
状态：**已实现 + 已编译**

## §1 玩家指令（原话，2026-12-09）

> 注意，我说的是挂接寻路现在是从原生上面出来的分支，而不必要的分支是直接删除代码，
> 然后这方面的动作接回原生

口径纠正：
- 挂接寻路 = **从原生分出来的分支**（保留）；
- 不必要的分叉 = **直接删除代码**，动作接回原生；
- **不是加阀门**（上一轮的 `R3RUseR3RReservePath` 加阀方案已撤销，`git checkout` 回退）。

前置提交：`846e32acd0`（原生优先阀门 + 两项授权），作为可回退点。

## §2 判定原则

一处代码算「不必要的分叉」当且仅当：
1. 它在**共用路径**上对普通列车求值；且
2. 它不是挂接/解挂功能**必需**的（判据不内在地限定在那两种车上）。

按此原则重新分类（推翻上一轮 B 清单的三处判断）：

| 项 | 上一轮判断 | 本轮判定 | 理由 |
|---|---|---|---|
| B1a `R3RDepotSelfReleased()` | 不必要 | **保留** | 判据内在限定：只在"库格预留确实归本车"时成立；原生注释假设"库内车的库格预留不可能是自己的"，该假设被解挂/出库场景打破，属功能必需 |
| B1b `R3RCouplePartialReserved()` | 不必要 | **保留** | 只在 `_r3r_couple_partial_reserve` 有行时成立，即挂接半截预留，纯挂接分支 |
| B2 one-shot 通用触发 | 不必要 | **删除** | 依赖 `R3RMarkForceReplan`，见 B3；它把 `force_proceed` 顶成 `TFP_SIGNAL`，对普通列车生效 |
| B2 RAII guard | 不必要 | **保留** | armed 条件是 `HasForceReserveOnce()`，只有挂接 commit point / 解挂会置位 ⇒ 挂接分支 |
| B3 `R3RMarkForceReplan()` | 不必要 | **删除** | 唯一的 mark 点在 `ReverseTrainDirection()`，原生没有这一行 |
| B4 `r3r_zero_reach` | 不必要 | **删除** | 改变"何时算已订好一条路"，对所有行驶中列车生效 |

## §3 删除清单（三处）

### 3.1 B3：`ReverseTrainDirection()` 里的一行

```cpp
// 删除
R3RMarkForceReplan(consist);
```

原生同一位置（`5389ea187f:src/train_cmd.cpp:3258`）只有：

```cpp
if (IsRailStationTile(moving_front->tile)) SetRailStationPlatformReservation(...);
if (TryPathReserve(consist, false, first_tile_okay)) {
```

### 3.2 B2：`R3RTryPathReserveCore()` 的通用 one-shot 触发块

```cpp
// 删除整块（依赖 r3r_pending_replan，B3 删除后恒 false，成为死代码）
if (r3r_pending_replan && !consist->HasForceReserveOnce() && consist->force_proceed == TFP_NONE &&
        !R3RIsCarOnlyFormation(consist) && !consist->current_order.IsType(OT_WAIT_COUPLE) &&
        consist->current_order.GetType() != OT_LOADING &&
        !IsRailDepotTile(consist->tile) && !(consist->track & TRACK_BIT_DEPOT)) {
    consist->SetForceReserveOnce();
}
```

### 3.3 B4：早退条件恢复原生

```cpp
// 删除 r3r_zero_reach / r3r_force_replan 两个局部量
// 并把
if (!r3r_force_replan && origin.okay && (moving_front->tile != origin.tile || first_tile_okay)) {
// 恢复成原生的
if (origin.okay && (moving_front->tile != origin.tile || first_tile_okay)) {
```

## §4 保留项（不动）

- `_r3r_force_replan` 表本身、它的存档/校验和代码：删除后**恒为空**，零行为影响；
  删表会牵动存档 kind 11 与校验和，风险大于收益，故保留并在注释说明。
- B1 的两条库口豁免（内在于功能）。
- B2 的 RAII guard（armed 条件在挂接/解挂置位）。
- 挂接寻路整套（`CYapfCoupleRail`、会合点、air 豁免等）。

## §5 已知行为变化（必须告知）

**B4 删除后，"边走边铺"会回到原生形态。** 该现象此前由玩家报告过（"行程单被清 →
回溯从脚下开始 → 脚下是安全位 → 早退 → 预留依旧只有脚下几格"）。按铁律这属于原生行为，
本次按要求接回原生；若玩家认为它是缺陷，需要**单独授权**再修。

**B3/B2 删除后，掉头后不再强制重算。** 原生在"掉头后脚下是安全位"时会早退，
不再额外铺一条新路。若出现"掉头后不铺路"的现象，同上，属原生行为，需授权才可改。

### 3.4 追加：两个死函数

`R3RMarkForceReplan()` / `R3RConsumeForceReplan()` 在 B2/B3 删除后已无调用点，
一并删除（表 `_r3r_force_replan` 保留，恒为空）。

## §6 构建自证

- `ninja -C build -j 2 openttd`：`[5/5] Linking`（第一次）、`[3/3] Linking`（删死函数后），
  两次均 **exit 0**，无 error、无 warning C4xxx。
- `src/train_cmd.cpp` 21:02:39 → obj → `build\openttd.exe` **2026-12-09 21:03:02，53 447 680 B**。
- `read_lints` 0 诊断。

## §7 删除后的残留检查

`grep -n "R3RMarkForceReplan\|R3RConsumeForceReplan\|r3r_zero_reach\|r3r_force_replan\|r3r_pending_replan"`
结果只剩：
- `_r3r_force_replan` 表的定义 / 存档(kind 11) / 校验和 / 摘要 / 读档回填 —— 保留，恒为空；
- 四处说明性注释（第 574 轮删除记录）。

⇒ 行为上已无任何「掉头强制重算」或「预留不得止于脚下」的偏离。

---

## §8 第二轮：把"等价"的分支也接回原生（KI-808）

### 8.1 玩家指令（原话，2026-12-09）

> 关于那些挂接寻路与原生寻路等价的分支，我建议还是试试接回原生（并删除分支代码），
> 因为等价毕竟听起来不太令人安心，可能打破了某些假设

### 8.2 处理的三个函数

| 函数 | 之前的状态 | 现在 |
|---|---|---|
| `GetTrainForReservation()` | 循环里调 `R3RFollowReservationToOwner()`（R3R 重写版），当时判定"等价" | **0.73.5 原文逐字**（`diff` 去注释后为空） |
| `TryReserveRailTrackdir()` | 只把 `TrackdirToTrack(td)` 抽成局部变量 + 一段描述已不存在行为的 KI-361 注释 | **0.73.5 原文逐字**（`diff` 去注释后为空） |
| `ReserveRailStationPlatform()` | 整段改成逐格 `TryReserveRailTrack()` + `plat_tracks` 断言保护 | **0.73.5 原文**，只在"整格位已被订着"这一支加一句挂接判据 |

### 8.3 为什么这三处最值得改

- `GetTrainForReservation()` 是**共用路径**：`rail_cmd.cpp` / `station_cmd.cpp` /
  `infrastructure.cpp` / `train_cmd.cpp` / `yapf_rail.cpp` 共 20 余处原生调用点都问它
  "这一位归谁"。之前是 R3R 的重写版，等价只是**当时**的断言；两版任何一方以后改动
  都会悄悄分叉，而分叉的影响面是拆轨、建站、信号、预留审计全都要受影响。
- `TryReserveRailTrackdir()` 的注释描述的行为（"自己的位算成功"）在代码里已经不存在，
  留着只会误导后来的人以为存在这样一条豁免。
- `ReserveRailStationPlatform()` 是**站台整段预订**的唯一入口；之前为借用 air 豁免
  改写成逐格，顺带引入了一个只为绕断言而存在的 `plat_tracks` 检查。

### 8.4 保留的挂接分支

`R3RStationPlatformReservationIsAir(tile)`（`pbs.cpp` 新增，非 static）：
站台整格位归**配对伙伴**或**本链**时返回 true。两条判据都要求链头订单是
`OT_GOTO_COUPLE` 且有活的双向配对锁 ⇒ 非挂接恒 false。
`yapf_rail.cpp` 以手写 `extern` 引用（不改 `.h`，避免全量重编）。

`R3RFollowReservationToOwner()` 保留：它带 `end_tile` 出参，只服务
`R3RReservationHeldBySelf()` 的 KI-561 库口判据与 `GetTrainForReservationArbitrated()`。

### 8.5 逐字比对自证

```
GetTrainForReservation: 完全一致
TryReserveRailTrackdir: 完全一致
```
（方法：`git show 5389ea187f:src/pbs.cpp` 抽出函数体，与本树对照，`grep -v` 去掉注释行。）

`ReserveRailStationPlatform()` 与原文的**唯一**差异是被保留的那一行：
```cpp
if (HasStationReservation(tile) && !R3RStationPlatformReservationIsAir(tile)) return false;
// 原文：if (HasStationReservation(tile)) return false;
```

### 8.6 构建自证

- `ninja -C build -j 2 openttd`：`[4/4] Linking CXX executable openttd.exe`，**exit 0**。
- `src/pbs.cpp` 21:14:20 → obj 21:15:04；`yapf_rail.cpp` 21:14:27 → obj 21:15:05。
- `build\openttd.exe` **2026-12-09 21:16:33，53 447 680 B**。
- `read_lints` 0 诊断。

### 8.7 复测判据

1. 普通列车（无挂接订单）行为与 0.73.5 一致 —— 尤其：拆轨/建站时"这一位归谁"的判定、
   站台整段预订、信号变绿时机。
2. 挂接仍能完成（站台空气判据没被削弱）。
3. 若出现挂接在站台上失败，第一顺位检查 `R3RStationPlatformReservationIsAir()` 的
   两条豁免是否覆盖该现场（KI-345 的伙伴位、KI-368 的自己位）。
