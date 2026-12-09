# R3R 第 577 轮：现象 2 的真正根因 —— `dry_run` 只挡"写"不挡"擦"

日期：2026-12-09
状态：**已修复 + 已编译**（自证见 §6）

## §1 玩家报告（原话）

> 不错，现在我们需要解决的问题是：前几轮有一个现象2，veh0执行前往挂接命令时把别人的预留清除了两格

第 576 轮的修复**无效**（玩家实测）。本轮按玩家要求回退并另找原因。

## §2 `dry_run` 是什么（R3R 自造，原生没有）

`ExtendTrainReservation()` 的 `dry_run` 参数来自第 531 轮 KI-711，是 R3R 为了让挂接寻路
能复用这个函数而加的旁路。语义：**只探路、不写地图**。

```cpp
if (!dry_run && !TryReserveRailTrackdir(v, tile, cur_td)) { ... }   // 只有非 dry_run 才真订
const bool r3r_was_booked = !dry_run && HasReservedTracks(...);
```

引入理由（代码注释原文）：玩家 2026-11-30 报告「预留在不安全的道岔终止，随后机车走过那个
道岔位，随即出现偏离预留的行驶，并造成孤儿预留」。成因是 `ExtendTrainReservation()` 按
`v->dest_tile`（**订单车站**）方向铺路，而挂接 A* 的目的地是**会合点**；方向不同时，
Extend 铺的那段没人走 ⇒ 孤儿预留。于是让挂接订单传 `dry_run = true`，
只借它的"能不能走通"结论，真实订轨交给挂接自己的 `R3RReservePathSequence()`。

调用点（`ChooseTrainTrack()`）：
```cpp
const bool r3r_couple_want_full_path = consist->current_order.IsType(OT_GOTO_COUPLE) && !GetCoupleIsDepot();
res_dest = ExtendTrainReservation(consist, origin, &tracks, &dest_enterdir, temporary_slot_state,
        r3r_couple_want_full_path);
```

## §3 真正的根因

`dry_run` 只挡住了**写**，没挡住**擦**。

`ExtendTrainReservation()` 失败出口的回滚循环（上游也是这个形状）沿**几何路径**逐格
`UnreserveRailTrackdir()`，它默认"路上每一格都是自己刚写的"——这在原生成立，因为原生
**永远真订**。但挂接走 `dry_run = true`，**一格都没写**，回滚照着一个不留 ⇒ 清的全是别人的位。

这恰好解释了玩家看到的"清除了两格"。

## §4 日志证据（build\R3R_debug.log，2026-12-09 21:33，44 行）

veh0（`ord=16` 前往挂接）每 20 tick 一轮，完整形态：

```
BACKOUT-CLEAR veh=0 ord=16 tile=1084,1461 track=1 wrote=1 walked=4 wrote_n=4 tick=58829
BACKOUT-CLEAR veh=0 ord=16 tile=1084,1460 track=1 wrote=1 walked=4 wrote_n=4 tick=58829
BACKOUT-CLEAR veh=0 ord=16 tile=1084,1459 track=1 wrote=1 walked=4 wrote_n=4 tick=58829
FOREIGN-CLEAR phase=extend-backout actor=0 tile=1084,1459 track=1 owner=84 stand=-1 ord=16 tick=58829
BACKOUT-CLEAR veh=0 ord=16 tile=1084,1458 track=1 wrote=1 walked=4 wrote_n=4 tick=58829
```

- `phase=extend-backout` ⇒ **不是** `FreeTrainTrackReservation()`，第 576 轮改的地方根本没被走到
  （这就是那次修复无效的原因）；
- `walked=4 wrote_n=4` ⇒ 走了 4 格、探针认为"写了 4 格"；
- **但 dry_run 实际一格没写** ⇒ 那 4 条 `wrote=1` 是**探针误标**；
- 于是 4 次释放拿掉了 84 / 85 的两格 —— 与玩家描述逐字吻合。

## §5 两处修复

### 5.1 行为修复（核心）

```cpp
/* dry_run 时一格都没订，回滚必须整段跳过 */
if (!dry_run) while (tile != stopped || cur_td != stopped_td) { ... }
```

普通订单 `dry_run` 恒为 `false` ⇒ 与 0.73.5 **逐字一致**；只有挂接路径受影响。

### 5.2 探针修复（避免再被自己的日志骗）

```cpp
if (!dry_run) {
    if (r3r_was_booked) r3r_air_bits.emplace_back(tile, cur_td);
    else r3r_written_bits.emplace_back(tile, cur_td);
}
```

## §6 第 576 轮的回退

`FreeTrainTrackReservation()` 的归属守卫恢复成原生的**无条件释放**。

理由不只是"没修好"，更是它**本身有害**：判据是
`r3r_owned = (owner == nullptr || owner == consist->First())`，而 `GetTrainForReservation()`
是沿链走到尽头才回答 —— 本车自己的位若与别的车首尾相接，会被答成"别人的"，
于是守卫跳过释放，**本车自己的位永久残留**。日志里 `actor=0 owner=57 stand=0` 那一族
（格上停的是自己、却被判成 57 的位）正是这种形态。

## §7 构建自证

- `ninja -C build -j 2 openttd`：`[3/3] Linking CXX executable openttd.exe`，**exit 0**。
- `src/train_cmd.cpp` 21:35:16 → obj 21:39:08。
- `build\openttd.exe` **2026-12-09 21:40:28，53 451 776 B**。
- `read_lints` 0 诊断。

## §8 复测判据

1. **`FOREIGN-CLEAR phase=extend-backout` 行数 = 0**（这是本轮的正面判据）。
2. veh0 前往挂接时，84/85 在 `1084,1458` / `1084,1459` 的位不再消失。
3. 挂接仍能完成 —— dry_run 的"探路结论"不受影响，只是不再误擦别人的位。
4. 普通列车（无挂接订单）行为与 0.73.5 一致。

## §9 我此前的两个错误（记录以免重犯）

1. **被自己的探针骗了**：以「795/795 `wrote=1`」宣布"现象 2 不成立"，而那个 `wrote=1`
   本身就是 dry_run 下的误标。教训：**探针字段必须有"这个读数在什么前提下才有意义"的守卫**。
2. **没核对 phase 就改函数**：日志里是 `phase=extend-backout`，我却去改
   `FreeTrainTrackReservation()`。教训：**改之前先把日志里的 phase 映射到具体函数**。

---

## §10 首版失效原因（玩家实测"还没生效"）

### 10.1 日志证据（build\R3R_debug.log，21:43，101 行）

探针修复**生效了**（`wrote=0 wrote_n=0`，说明 `wrote=` 已正确反映 dry_run 下"一格没写"），
但回滚**仍在校**：

```
BACKOUT-CLEAR veh=0 ord=16 tile=1084,1459 track=1 wrote=0 walked=4 wrote_n=0 tick=59149
FOREIGN-CLEAR phase=extend-backout actor=0 tile=1084,1459 track=1 owner=84 stand=85 ord=16 tick=59149
...
BACKOUT-CLEAR veh=0 ord=16 tile=1084,1458 track=1 wrote=0 walked=4 wrote_n=0 tick=59169
FOREIGN-CLEAR phase=extend-backout actor=0 tile=1084,1458 track=1 owner=84 stand=85 ord=16 tick=59169
```

### 10.2 根因：补丁打在了错误的函数里

本文件里现在有**两个**函数含同一段"几何路径回滚"：

| 函数 | 谁走 |
|---|---|
| `ExtendTrainReservationNative()`（15617 起，0.73.5 原文副本） | **普通订单** |
| `ExtendTrainReservationImpl()`（15752 起，R3R 版） | **挂接订单**（`dry_run = true`） |

第 577 轮首版的 python 替换按 `while (tile != stopped || cur_td != stopped_td)` 匹配，
命中的是**文件里第一个**，也就是 `Native` 副本 —— 而 `Native` 的 `dry_run` 恒为
`false`（普通订单从不传 true），所以那道 `if (!dry_run)` 永远不会成立，
等于**什么都没做**。挂接真正走的 `Impl` 回滚完全没被保护。

### 10.3 修正

1. `Native` 副本**还原成 0.73.5 原文**（去掉误加的 `if (!dry_run)`），
   保持"普通订单逐字走原生"的承诺。
2. `Impl` 的回滚循环加上 `if (!dry_run) while (...)`。
3. 自检：`Native` 范围内 `if (!dry_run) while` 命中 **0**；`Impl` 范围内命中 **1**。

### 10.4 构建自证

- `ninja -C build -j 2 openttd`：`[3/3] Linking CXX executable openttd.exe`，**exit 0**。
- `src/train_cmd.cpp` 21:45:34 → `build\openttd.exe` **2026-12-09 21:47:41**（53 451 776 B）。
- `read_lints` 0 诊断。

### 10.5 这次为什么应该真的生效

判断依据不再是"我觉得改对了"，而是三个可核的事实：
1. 挂接订单走 `Impl`（`R3RMustUseNativePathfinding()` 对 `OT_GOTO_COUPLE` 返回 false）；
2. `Impl` 里 `dry_run` 为 true（调用点传 `r3r_couple_want_full_path`，veh0 是非车库型挂接）；
3. `Impl` 的回滚循环现在被 `!dry_run` 拦住 ⇒ `BACKOUT-CLEAR` 与
   `FOREIGN-CLEAR phase=extend-backout` 都应**完全消失**。

### 10.6 教训（第三次同类错误）

前两次是「没核对 phase 就改函数」，这次是「同名逻辑存在于两个函数，替换命中了错的那个」。
⇒ **在本文件里做批量替换前，必须先确认目标函数名在文件中的作用域边界**
（`grep -n "^static PBSTileInfo ExtendTrainReservation"` 已经能一眼看出有两个）。
