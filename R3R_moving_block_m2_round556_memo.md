# R3R 移动闭塞 M2 落地 —— 第 556 轮（2026-12-08）

> 状态：**已实现 + 已编译（[2/3] train_cmd.cpp.obj → [3/3] Linking，NINJA_RC=0），行为仍为零变更**。
> 内容：M2 = 区间状态（经入口信号进入、经其它信号离开）+ `R3RDSK_MOVING_BLOCK` 入档 +
> 校验和覆盖 + 清理 + desync 摘要可见。
> 前序：`..._round551_memo.md` ~ `..._round554_memo.md`（设计）、`..._m1_round555_memo.md`（M1）。
> KI：`R3R_KNOWN_ISSUES.md`「第 556 轮」· KI-776 追加 M2。

---

## 1. 玩家本轮口径

> 「所以现在是没有更改列车的接线对吗，那请你继续M2吧，还有，我认为这里等出了初步成果再提交也不迟，
> 至少现在先把添加的内容添加完吧」

- 确认：M1 阶段**列车侧零接线**（`ExtendTrainReservation()` 未动），插入指令不影响任何行为。✔
- 继续 M2。
- **暂不提交**，等初步成果；先把内容加完。

---

## 2. M2 做了什么（只 `src/train_cmd.cpp` 一个文件）

### 2.1 状态表（`train_cmd.cpp:15906-15977`）

```
struct R3RMovingBlockState { TileIndex tile; Trackdir td; };
static std::map<uint32_t, R3RMovingBlockState> _r3r_moving_block;
```

- 键 = **链头** index（与 `_r3r_waiter_purged` / `_r3r_just_reversed` / `_r3r_couple_autoreserve` 同构）。
- 值 = 入口信号所在格 + 轨向；进入时写入，离开时整行删除。
- 位置紧跟 `HasLongReservePbsSignalOnTrackdir()`，因为新判据与它同构。

### 2.2 入口判据 `HasMovingBlockStartOnTrackdir()`（`:15940`）

六道早退，与 `HasLongReservePbsSignalOnTrackdir()` 同构：

1. `train_braking_model != TBM_REALISTIC` → false（D5 口径，且真实制动是可事后关闭的存档设置）；
2. 非 `Railway` / 非 `RailTileType::Signals` → false；
3. 该轨向没有信号 → false；
4. `!IsPbsSignal(type) || !IsOnewaySignal(type)` → false（**执行侧复核**，堵 M1 的 P-6 缺口：
   程序可以被 `PROG_SHARE`/`PROG_COPY` 挂到非单向 PBS 灯上）；
5. `!IsRestrictedSignal(tile)` → false（快筛，与长预留同款）；
6. 程序无 `TRPAUF_MOVING_BLOCK` → false；否则 `Execute()` 并取 `TRPRF_MOVING_BLOCK`。

**`Execute()` 的副作用问题（已核实，非猜测）**：`TraceRestrictProgram::Execute()` 里
`TRIT_COUNTER` 明写 `if (!(input.permitted_slot_operations & TRPISP_CHANGE_COUNTER)) break;`
（`tracerestrict.cpp:1207`），槽位动作同样要 `TRPISP_ACQUIRE`。我们传的是
`TraceRestrictProgramInput(tile, trackdir, &VehiclePosTraceRestrictPreviousSignalCallback, nullptr)`，
**不授予任何权限** ⇒ 计数器/槽位一律不执行，只读标志。这与上游长预留判据（`:15895`）用的是同一模式。
另外第 6 道早退先做 `actions_used_flags` 位测试，**只有真带该指令的程序才会被 Execute**。

### 2.3 状态迁移 `R3RMovingBlockUpdate()`（`:15966`）

| 情况 | 动作 |
|---|---|
| 经过入口信号 | 写入/刷新 `{tile, td}` |
| 无状态行 | 什么都不做 |
| 经过的正是同一盏入口信号（掉头/折返） | 保持（不算离开） |
| 经过其它任意信号 | 删除整行（离开） |

调用点：`TrainMovedChangeSignal()` 内（`:18789`），紧跟在
`UpdateSignalsOnSegment(...) == SigSegState::Path && HasSignalOnTrackdir(tile, trackdir)` 之后、
**两个 `return` 之前**。这一点是刻意的：`CHANGED_NORMAL_TO_PBS_BLOCK`（普通闭塞信号）会在
下面立刻 return，而普通信号恰恰是合法的区间出口，放后面就会漏记。

### 2.4 入档 `R3RDSK_MOVING_BLOCK = 17`（`:18893-18901`）

- 写：`Save_R3DS()` 里 kind 16 之后，`std::map` 天然有序，直接遍历
  → `key = 链头, a = 轨向, tile = 入口格`（`:19331`）。
- 读：`Load_R3DS()` 的 `switch` 加 `case`（`:19460`）；老版本读到走 `default:` 忽略，**不升 SLV**。
- 清：`R3RSessionStateReset()` 加 `_r3r_moving_block.clear();`（`:18979`）。
- 修剪：`R3RPruneNonHeadSessionRows()` 加同款 `not_head` 循环（`:19076`）。

### 2.5 校验和覆盖（`:19687` 位集 + `:19809` 遍历）

- kind 位集加 `| (1u << R3RDSK_MOVING_BLOCK)`，否则 `Save_R3DS()` 末尾的 L-11 体检会把它报成
  `R3R-SC-COVERAGE missing kind=17`（这正是 L-13/L-15 的教训）。
- 遍历：`((idx << 40) ^ (tile << 4) ^ td ^ (0x18ULL << 32))`。
  **标记刻意不放低位**：格的 `TileIndex` 是 26 bit，`tile << 4` 占 bits 4..29，
  低 8 位放标记会与它相撞（上面几行 `^ 0x11` 那种写法只适用于 16 bit 编号的表）。
  改放 `<< 32`（bits 35..36），与 idx 的 40+ 也不重叠。

### 2.6 desync 摘要可见（`:20337-20346`）

新增 `session: moving_block=N` 一行 + 最多 40 行明细（`veh= entry=x,y td=`）。
理由：M2 阶段它不影响任何判定，两端不一致就是 M3/M4 接上消费端之后必然 desync 的前兆，
所以现在就要能看见。M1 时这个数字必然是 0，M2 之后只有在"列车真的经过入口灯"时才非零。

---

## 3. 本轮**仍然**没有做的事

- `ExtendTrainReservation()` / `IsSafeWaitingPosition()` **一行未动** ⇒ 预留行为零变更。
- 没有 `brake(v) + M` 判据、没有"订到 ≥1 格即成功"、没有 C2 间隔、没有答案本接线。
- 没有 M 设置项（D6 的 `vehicle.r3r_moving_block_margin`）。
- 没有 L1 轨迹层（D14 已拍板，排在 M3）。

⇒ 玩家可见的变化只有一处：**经过挂了该指令的单向路径信号之后**，
desync 报告里 `moving_block=1`（含 `veh=` 与入口坐标）。列车跑法、预留、信号全都不变。

## 4. 构建自证

| 判据 | 值 |
|---|---|
| ninja | `NINJA_RC=0` |
| 日志（解码后） | `[2/3] Building CXX object ...train_cmd.cpp.obj` → `[3/3] Linking CXX executable openttd.exe` |
| 错误 | 0（`error C*` / `fatal error` / `FAILED:` 三样全空） |
| `src\train_cmd.cpp` | 06:58:28 |
| `train_cmd.cpp.obj` | 06:59:43（晚于源码） |
| `build\openttd.exe` | **2026-12-08 07:00:42**，53 374 976 B |
| 日志文件 | `build\R3R_m2_build.log` |
| `read_lints` | 0 诊断 |

本轮只改 `.cpp` ⇒ 增量合法（`tracerestrict.h` 06:08:38 早于上一轮全量产出的 obj 06:43:07），
所以只重编了 `train_cmd.cpp` 一个 TU 并重新链接，用时 2 分 06 秒。

## 5. 未提交（按玩家口径）

工作树现有：`R3R_KNOWN_ISSUES.md`、`src/lang/*.txt` ×2、`src/tracerestrict.{h,cpp}`、
`src/tracerestrict_gui.cpp`、`src/train_cmd.cpp` + 两份新备忘。按"一个问题结案前不反复提交"，
等 M2 实机验证 / M3 初步成果后再一起提交。

## 6. 复测判据（M2）

1. 在单向路径信号上挂「移动闭塞区间开始」，让列车开过去 → 之后**若**触发 desync 报告，
   里面应出现 `session: moving_block=1` 与 `moving_block: veh=N entry=x,y td=K`；
2. 同一列车再经过下一盏信号 → 该行消失（`moving_block=0`）；
3. **列车跑法、速度、预留显示、信号灯色全部与改动前逐字相同**（这是 M2 的硬判据）；
4. 存读档：存前有 `moving_block=1`，读档后仍为 1 且 `entry=` 坐标不变；
5. 关掉真实制动 → 指令本身就不许插入（M1 的红框），所以不会出现"指令在但状态不进"；
6. 若把带该指令的程序 `PROG_SHARE` 到非单向 PBS 灯上：M1 允许、**但经过那盏灯不会进入状态**
   （§2.2 第 4 道的执行侧复核生效）。这一条正是 P-6 缺口的关闭证明。

## 7. 疑点 / 猜测登记

- **P-8（已知、可接受）**：单机模式下 `R3RPruneNonHeadSessionRows()` 只在 `Save_R3DS()`
  与联机校验和里跑（`R3RUpdateStateChecksum()` 开头对非联机直接 return）。所以"列车在区间内被删除"
  留下的行会活到下次存档/联机为止；若期间 `VehicleID` 被回收给新车，新车会短暂继承一个
  陈旧"在区间内"标记。同类问题在 `_r3r_waiter_purged` 等表上同样存在（既有设计取舍），
  M2 阶段无行为影响；M4 接消费端前需要收紧（候选：车辆析构处显式 erase，或让消费端先校验
  `entry` 格与当前 `GetReservedTrackbits` 是否自洽）。
- **P-9（待验证）**：`TrainMovedChangeSignal()` 只在**运动前端**经过新格时被调用，
  因此"列车停稳在区间内、前端不再移动"时状态保持不变 —— 这是期望行为；但若列车在区间内
  **掉头**（前端变成原后端），状态仍按链头保存，不会因掉头而误清。M4 接消费端时要重新审这条，
  因为掉头会让"前方"语义翻转。
- 猜测 G-11（待验证）：若复测发现"经过入口灯却不进状态"，第一嫌疑不是判据写错，而是
  `UpdateSignalsOnSegment(...) != SigSegState::Path`（例如该格其实不在 PBS 段里），
  因为调用点整个包在这个条件里。
