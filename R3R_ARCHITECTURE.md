# R3R 相对原生 JGRPP 的改动总览

> 生成时间：2026-12-05。数据全部由源码实测统计，非凭记忆。
> 用途：跨会话的架构参考。具体缺陷与历史见 `R3R_KNOWN_ISSUES.md`，
> 单轮取证过程见 `R3R_*_memo.md`。

## 0. 一句话定位

R3R 在 JGRPP 之上加了一层**「可解耦段（segment）」模型**：
把一列车的车厢切成若干可独立识别的段，段可以合链/拆链/借用排程/自动调度，
并且这套状态必须**确定性地**在联机各方之间保持一致。

这也是它最大的风险来源：它往一个"每 tick 追求模拟确定性"的引擎里，
塞进了一套**跨 tick 存活的会话态**。

## 1. 规模

| 项 | 数量 |
|---|---|
| 含 `R3R` 标识的源文件 | **85** |
| 被改动的**原生**文件（非新增） | **71** |
| 新增源文件 | **16**，约 **6 029** 行 |
| `train_cmd.cpp` | 24 041 行，其中 **2 360** 行涉及 R3R（≈10%） |
| `train_cmd.cpp` 里的 R3R 静态函数 | **131** |
| 新增语言串 | **275** |
| 新增命令类型 | **10** |
| 新增订单类型 | **4** |
| 新增存档 chunk | **7** |
| 新增扩展存档特性 | **2** |

## 2. 新增文件（全部为 net-new）

| 文件 | 行数 | 职责 |
|---|---|---|
| `src/couple_group.cpp` | 1548 | 耦合组核心逻辑 |
| `src/couple_group.h` | 759 | 耦合组类型与 API |
| `src/couple_group_gui.cpp` | 992 | 耦合组列表/管理窗口 |
| `src/r3r_dispatch_program_gui.cpp` | 968 | 调度程序编辑器 GUI |
| `src/r3r_schedule_gui.cpp` | 698 | 排程编辑器 GUI |
| `src/sl/couple_group_sl.cpp` | 385 | R3VP/R3SG/R3DS/CGPP/CGVR 存档 |
| `src/couple_group_cmd.cpp` | 296 | 7 个耦合组命令 |
| `src/couple_group_type.h` | 83 | `CoupleGroupID` / `CoupleGroupMask` |
| `src/couple_score.cpp` | 66 | 匹配评分 |
| `src/widgets/*.h` | 64 | 窗口控件表 |
| 其余 `.h` | ~150 | 头文件 |

## 3. 数据模型：车辆上新增的持久字段

全部加在 `Vehicle`（`src/vehicle_base.h:409-468`），**不进 `VEHS`**，
而是单独写进 `R3VP` / `CGVR` chunk —— 这样车辆表布局不变（存档兼容性考虑）。

| 字段 | 含义 |
|---|---|
| `r3r_segment_id` | 该车所属段的 ID（`R3R_SEGMENT_NONE` = 单段链） |
| `r3r_priority` | 段在链内的优先级 1..n，**最小者 = 控制段** |
| `r3r_follow_orders` | 跟随的表（借用态） |
| `r3r_follow_owner` | 跟随谁 |
| `r3r_orders_borrowed` | 借用标记（含旧式 `orders` 交换的兼容） |
| `r3r_follow_pool` + `r3r_pool_orders` | 借用的是"调度池"条目（分层借用） |
| `orders_backup` + 三个 `orders_backup_*_index` | 借出期间自己排程的停放处与书签 |
| `unitnumber_backup` / `name_backup` / `group_id_backup` | 号 / 名 / 分组的停放副本 |
| `couple_groups`（`uint64_t` 位掩码） | 该段所属的耦合组（可同时属于多个） |
| `r3r_couple_target` / `r3r_couple_requester` | 挂接配对锁（主动方/被动方） |
| `dispatch_records` | 调度记录 |

另外在 `Train::flags`（`VehicleRailFlags`）里占用 **7 个结构位**：

| 位 | 名称 |
|---|---|
| 2 | `SegmentFront`（★ 段首） |
| 15 | `SegmentBack`（⊗ 段尾） |
| 24 / 25 | `ArticGroupHead` / `ArticGroupMember` |
| 26 | `SegmentFlipped` |
| 28 | `FakeDualHead` |
| 29 | `ArticGroupFlipped` |

> 位 23（`ForceFlipReverse`）是**退役但保留**的槽位，为的是不打乱已存档的位布局。

## 4. 存档格式

### 4.1 新增 chunk（`src/sl/`）

| Chunk | 文件 | 内容 |
|---|---|---|
| `R3VP` | `couple_group_sl.cpp` | 每车的挂起排程 / 段记账（SparseTable） |
| `R3SG` | `couple_group_sl.cpp` | 段身份表（SparseTable） |
| `R3DS` | `couple_group_sl.cpp` | 解耦 seam / 孤儿年龄等**会话态表**（SparseTable） |
| `R3SM` | `order_sl.cpp` | 订单侧标记 |
| `SYRD` | `station_yard_sl.cpp` | 站台场（station yard） |
| `CGPP` | `couple_group_sl.cpp` | 耦合组池 |
| `CGVR` | `couple_group_sl.cpp` | 车辆↔耦合组映射 |

### 4.2 新增扩展存档特性（`src/sl/extended_ver_sl.h`）

- `XSLFI_DECOUPLE_ORDERS` — 解耦/挂接订单特性
- `XSLFI_R3R_ORDER_TYPE_ENC` — 订单类型编码 v2（≥ `OT_DECOUPLE` 的类型以 base 15 + 子类型存）

> 这两个保证了"原生 JGRPP 读 R3R 存档"能识别并（在可忽略时）丢弃这些特性。

## 5. 命令与订单

### 5.1 新增命令类型（`command_type.h`，共 10 个）

- 段操作：`MakeSegment`、`DemoteSegment`
- 耦合组：`CreateCoupleGroup`、`RenameCoupleGroup`、`DeleteCoupleGroup`、
  `SetCoupleGroup`、`SetCoupleGroupAllowOthers`、`SetCoupleGroupParent`、`RemoveCoupleGroup`
- 站台场：`SetR3RStationYard`

### 5.2 新增订单类型（`order_type.h`，共 4 个）

| 值 | 类型 | 语义 |
|---|---|---|
| 15 | `OT_DECOUPLE` | 从列车尾部解开若干车辆 / 最小可解单元 |
| 16 | `OT_GOTO_COUPLE` | 前往并挂接一条等待中的车底（站内或库内） |
| 17 | `OT_WAIT_COUPLE` | 原地等待被挂接 |
| 18 | `OT_COUPLE_END` | 关闭 16 之后的"空气区间"标记 |

## 6. 核心机制（解释型）

1. **段（segment）**：链内由 ★/⊗ 界定的可解耦单元。段身份存在 `R3SG` 表里，
   车上只存 ID ⇒ 挪动 ★ 便宜。
2. **控制段（control segment）**：`r3r_priority` 最小的段。
   它的排程就是整列显示/执行的排程。
3. **借用（borrow）**：链头执行别人的表时，用 `r3r_follow_orders` 表达；
   自己的表**留在 `orders` 里**（不清空），位置停进 `orders_backup_*` 书签。
   归还时按书签恢复（数据流单向：书签 → 活索引）。
4. **优先级重排**：`R3RRenumberPriorities()` 稳定排序压成 1..n。
   挂接时"被动方在前、主动方追加"（`R3RMergePriorities`）。
5. **seam（解耦缝）**：解挂时后车要等前车让出站台到发线，且必须**同时**能拿到预留
   才放行（`R3RDecoupleInterlockWait`）。这段状态在 `R3DS`。
6. **站台场 / 调度池（station yard）**：给整条站台指定"场"，池里放排程，
   列车到站领取（`R3RDispatchPoolPick`），领到的表以 `r3r_follow_pool` 标记。
7. **耦合组（couple group）**：玩家层的分组，可嵌套（`parent`）、可跨公司开放，
   一个段可同时在多个组里（位掩码）。

## 7. GUI 层

- `WindowClass::CoupleGroup` — 耦合组列表
- `WindowClass::R3RSchedule` / `R3RScheduleEditor` — 排程总览与编辑器
- 调度程序编辑器（`r3r_dispatch_program_gui.cpp`）
- 改动到的原生 GUI：`order_gui`、`station_gui`、`vehicle_gui`、`depot_gui`、
  `group_gui`、`order_serialisation_gui` 等

## 8. 联机 / 同步层（本轮工作的主战场）

R3R 自建了一套**独立于原生**的同步检查：

| 机制 | 位置 | 作用 |
|---|---|---|
| `R3RUpdateStateChecksum()` | `train_cmd.cpp` | 把 R3R 状态并入原生 `_state_checksum`（原生只累加 tick/日期/资金/基础设施） |
| `R3DS` 会话态表 | `couple_group_sl.cpp` | 让加入者从存档恢复会话态，而不是从空表开始 |
| 覆盖自检 `_r3r_coverage_missing` | `train_cmd.cpp` | 报告"入了档却没进校验和"的 kind |
| desync 摘要 `R3RWriteDesyncSummary()` | `train_cmd.cpp`，由 `crashlog.cpp` 调用 | 检出后告诉你**哪里**不一样 |

> 设计原则（本系列踩坑得出的）：**凡是会改变模拟分支、且能跨 tick 存活的量，
> 必须同时满足 ① 进存档 ② 进校验和 ③ 在摘要里可见**。缺任一条都会导致
> "分叉无声"或"检出了但看不出在哪"。

## 9. 与原生交互的高风险点（实测踩过的坑）

1. **原生校验和覆盖面太窄**：车辆侧只收一处寻路结论
   （`train_cmd.cpp:16563`），R3R 必须自己补。
2. **`OrderList` 的 `num_vehicles` / `first_shared` 是 NOSAVE**，
   读档时靠 `Initialize()` 重建 ⇒ 两端可能各自自洽却彼此不等。
3. **`unitnumber` 与 7 个结构位原本都不在校验和里** ⇒ 分叉静默
   （已在 KI-737/738 补上）。
4. **车库拖拽 `CmdMoveRailVehicle` 与调度挂接 `Couple()` 是两条不同路径**：
   前者缺 `R3RMergePriorities` / `R3RUnpairCoupleTargets` 等多种收口，
   落点更容易偏离"settle 的不动点"。
5. **`r3r_priority` 会留空洞**：只在被调用时压实，某段被拖走后可能超过段数
   （KI-741 已让陈旧值不参与排序，KI-742 的空洞来源仍在）。
6. **诊断本身也会骗人**：`MAX_ROWS=60` 曾把关键车辆行截断；跨时刻快照对比
   曾把 `tile` / `hold_calls` 的取样差当成状态差。

## 10. 当前状态（2026-12-05）

- ✅ 崩溃（`C0000005` / `veh 33` / 站台格）已修并实测。
- ✅ 车库拖拽合链导致的"控制段翻转"（KI-741）已修，`depot-edit out` 两端一致。
- ⚠ 仍存在一处**独立**的不同步：R3R 层状态在两端报错时刻完全一致，
  分叉疑在原生预留/信号层，未定位。
