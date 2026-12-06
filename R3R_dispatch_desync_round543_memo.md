# R3R 第 543 轮：调度分配机制的联机不同步风险分析（只读）

日期：2026-12-07
性质：只读分析，**本轮不改任何源码**（代码改动只有注释与文档，见 §零）。
玩家问题（原话）：「我想要了解，调度分配机制有关内容会造成联机不同步吗，包括无主排程编辑，
站场调度池，排程分配规则与排程分配等等」
相关 KI：`R3R_KNOWN_ISSUES.md`「第 543 轮」小节（KI-767，分析条目）。
基线：提交 `d5b4f91ef1`（含 KI-764/765/766/763 与并行的 KI-759/760/761）。

## 一、结论摘要

**当前版本没有发现"调度分配机制本身会造成联机不同步"的活动路径。** 四类东西逐条查过：

| 项 | 判定 | 一句话依据 |
|---|---|---|
| 无主排程编辑 | **不构成风险** | 增删改全部走专用网络命令（`Insert/Delete/Move/Duplicate/ModifyR3RLooseOrder`），GUI 只 `Post` |
| 站场调度池（条目/坑位） | **不构成风险** | 增删改走命令；领取/归还在 tick 内、只用同步量；`issued/limit/rule` 已进校验和（第 537 轮 KI-727） |
| 排程分配规则（三元组） | **不构成风险** | 同上，`rule_var/rule_op/rule_value` 在命令里改、进校验和 |
| 排程分配规则程序（如果/否则/或者…） | **不构成风险** | 程序整体经 `SetR3RDispatchProgram` 命令替换；求值 `R3RDispatchProgramRun()` 是纯函数（无随机、无客户端设置）；逐条指令进校验和 |
| 排程分配（领到哪张表、坑位收发） | **不构成风险** | 每 tick 在链头 tick 里执行，遍历 `std::vector` 物理序；判据全取同步缓存 |

真正的风险不在"现在的逻辑"，而在两处**靠纪律维持**的结构性位置（F-1、F-2）与两条
"确定但静默"的未覆盖字段（F-3、F-4），见 §五。

## 二、四条通用判据（尺子）

联机不同步只有这四条成因，后面所有结论都归到它们：

1. **状态只在一端被改**：`Command::Post()` 之前/之后直接改游戏状态（第 538 轮 KI-756 的
   教训：`TrainDepotRankDropTargetFirst()` 在 Post 之前本地改 `r3r_priority`，12 次修复失败）。
2. **状态进了模拟但不进校验和**：两端分叉后永远检测不到（KI-743 的 `TCF_NO_DRIVING_CAB`、
   KI-727 之前的池字段）。
3. **状态进档但不重算**：读档时用存档值覆盖重算值，而该值随客户端来源不同。
4. **同一输入的输出不确定**：依赖容器遍历顺序、指针地址、未同步的随机数、客户端本地设置。

## 三、取证（代码锚点）

### 3.1 编辑路径：全部命令化（判据 1 不成立）

- **无主排程编辑**：`src\command_type.h:805-809` 五个专用命令
  `InsertR3RLooseOrder` / `DeleteR3RLooseOrder` / `MoveR3RLooseOrder` /
  `DuplicateR3RLooseOrder` / `ModifyR3RLooseOrder`。GUI 侧
  `src\r3r_schedule_gui.cpp` 只有 `Command<...>::Post`（`:388` 建档、`:429` 公开、
  `:470` 改名、`:482` 删除、`:661` 指派），grep `GetScheduledDispatchMutable` /
  `SetScheduledDispatch(` / `AddScheduledDispatch` 在该文件**零命中**。
- **站场调度池**：`src\command_type.h:793-797`
  `AddR3RDispatchPoolEntry` / `RemoveR3RDispatchPoolEntry` / `SetR3RDispatchPoolLimit` /
  `SetR3RDispatchPoolRule` / `SetR3RDispatchProgram`；实现在
  `src\station_cmd.cpp:3046/3077/3098/3121/3156`。GUI 侧
  `src\station_gui.cpp:3825`、`src\r3r_dispatch_program_gui.cpp:326` 均 `Post`。
- **上游调度表编辑**：`src\schdispatch_gui.cpp` 共 **24 处**
  `Command<Commands::SchDispatch...>::Post`，且全文件 grep
  `->schedules` / `scheduled_dispatch_` 赋值**零命中**。
- 结论：玩家说的"无主排程编辑 / 站场调度池 / 分配规则"三样，界面侧没有任何一处直接写状态，
  全部经命令通道 ⇒ 服务端重放、客户端同步，判据 1 不成立。

### 3.2 分配执行：在 tick 内，只用同步量（判据 4 不成立）

- 入口 `TrainDispatchHandler(Train *v)`（`src\train_cmd.cpp:8163`），调用点
  `:22770` —— 每 tick、每个链头、**在"停止即冻结"早退门之前**（KI-605 的修法），
  且**没有** `_local_company` / `_settings_client` 守卫 ⇒ 两端必跑同一份。
- 领取判据 `Station::R3RDispatchPoolPick()`（`src\station_cmd.cpp:2705`）：
  遍历 `std::vector<R3RDispatchPoolEntry>` 的物理序（不是哈希表），按
  `schedule != except` → `issued < limit` → 表可用 → 规则程序放行 的顺序挑第一个。
- 规则程序 `R3RDispatchProgramRun()`（`:2603`）：参数只有 `prog / slot / entry / stats`，
  内部无 `Random()`、无 `_settings_client`、无 `_local_company`（grep 取证）⇒ 纯函数。
- 判据取自本车缓存：`GetDisplayMaxSpeed()` / `gcache.cached_power` /
  `gcache.cached_max_te` / `reliability` / `R3RConsistReferenceEngine()` 的 `engclass`
  （`train_cmd.cpp:8210-8221`）—— 全部由 `ConsistChanged()` 决定的同步量。
- 池状态写入：`R3RDispatchPoolAcquire()`（`station_cmd.cpp:2730`，`issued++`）由 tick 调用
  （`train_cmd.cpp:8249`）；`R3RDispatchPoolRelease()` 由 `R3RReturnDispatchPool()`
  （`train_cmd.cpp:8332`）在 tick 调用。增删改在命令里。
- 结论：同一状态必得同一结果，判据 4 不成立。

### 3.3 校验和覆盖：池/规则/程序已在里面（判据 2 已闭合）

第 537 轮（KI-727，注释在 `src\train_cmd.cpp:19695` 起）已经把整套站场调度状态收进
R3R 状态校验和：

- 整站池：`schedule` / `issued` / `limit`（`:19722`）+ `host` / `rule_var` / `rule_op`（`:19725`）；
- 每个场：`shared_with` / `is_workshop`（`:19732`）+ `program` 逐条
  `kind/var/op/result/value/extra`（`hash_program`，`:19718`）+ 池条目（`:19737`）。
- 遍历顺序：`Station::Iterate()` 按池索引升序，场与池都是 vector 物理序。

⇒ "池状态两端不同"会**直接产出 desync 日志**，不再是静默通道。这是本轮最重要的正面结论。

## 四、逐项判定（汇总）

| 机制 | 写在哪 | 走命令？ | 进校验和？ | 判定 |
|---|---|---|---|---|
| 无主排程建档/删除/改名/公开 | 命令 | 是 | 表本体由 R3VP 存；索引经 `R3ROrderListIndexOrZero` | 安全 |
| 无主排程**订单**增删改移 | 命令 | 是 | 订单表内容本身在存档 + 借用关系进校验和 | 安全 |
| 池条目增删 | 命令 | 是 | 是（`schedule/limit`） | 安全 |
| 坑位上限 `limit` | 命令 | 是 | 是 | 安全 |
| 分配规则（单条三元组） | 命令 | 是 | 是（`rule_var/rule_op/rule_value`） | 安全 |
| 分配规则程序 | 命令 | 是 | 是（逐条指令） | 安全 |
| 领取（`issued++`） | tick | — | 是 | 安全 |
| 归还（`issued--`） | tick | — | 是 | 安全 |
| 调度表起止时刻/上次发车 | tick + 命令 | — | **否**（见 F-3） | 确定但静默 |
| 每车 `dispatch_records` | tick + 命令 | — | **否**（见 F-2） | 确定但静默 |

## 五、四个发现（按风险排序）

### F-1（中；当前安全，但脆弱）GUI 会**临时修改实时**调度表，靠备份/还原兜住

两条界面预测路径会改 `DispatchSchedule`（订单表里的**实时游戏状态**，不是副本）：

1. `src\timetable_gui.cpp:136-146`：先 `BackupPosition()` 备份每个调度表，装
   `scope_guard` 还原；随后 `:243` `ds.UpdateScheduledDispatchToDate(...)`、
   `:254` `ds.SetScheduledDispatchLastDispatch(...)`。
2. `src\departures.cpp:1872-1905`：同款（`anno.original_position_backup` + `scope_guard`，
   `:1901` 起是还原 lambda）。

`DispatchSchedule::PositionBackup`（`src\order_base.h:1437-1440`）**只含两个字段**：
`scheduled_dispatch_start_tick` 与 `scheduled_dispatch_last_dispatch` —— 恰好是这两条
GUI 路径唯一会改的字段，所以**当前是安全的**。

风险在"纪律"：**将来任何新的 GUI 预测若改了其它字段（槽位 vector、flags、duration、名字表），
备份里没有它 ⇒ 客户端单边改状态 ⇒ 判定 1 直接命中，而症状与调度毫无关系**。
这正是 KI-756 那类 bug 的翻版。

### F-2（低）每车 `dispatch_records` 不进校验和

`v->dispatch_records` 是 `BaseConsist` 的成员（`src\base_consist.h:64`），入档
（`src\sl\vehicle_sl.cpp:1112-1114`、`1298`），并且决定 `DispatchSlot` 条件单的走向
（`src\order_cmd.cpp:5090`、`5420`）—— 属硬模拟量。
写点：`src\timetable_cmd.cpp:1020`（tick 内，`UpdateScheduledDeparture` 一侧）与命令内清理
（`train_cmd.cpp:4752`、`11271`，身份迁移时清空）。全部确定 ⇒ 当前不是缺陷；
但 R3R 校验和块（`train_cmd.cpp:19450-19790`）里**没有**它，属"确定但静默"。

### F-3（低）调度表起止时刻 / 上次发车不进校验和

`scheduled_dispatch_start_tick` / `scheduled_dispatch_last_dispatch` 是上游就有的字段：
入档（`src\sl\order_sl.cpp:389-390`），直接决定下一班槽位（`GetScheduledDispatchTime`），
由 tick 的 `UpdateScheduledDispatch()`（`schdispatch_cmd.cpp:1112`）与命令推进，
GUI 只临时改并还原（F-1）。同样"确定但静默"。

### F-4（无害，但必须守住边界）两个本地 `std::set`

`_r3r_dispatch_no_slot`、`_r3r_dispatch_empty_notified`（`train_cmd.cpp:8146/8150`）
是进程内静态集合，不入档、不进校验和，只用于「同一条列车只留一行日志 / 只弹一次框」。
当前**没有**任何状态变更依赖它们 ⇒ 无害。
硬约束：**不得用它们 gate 任何会改游戏状态的逻辑**（那就是客户端单边分叉）。

## 六、给下一轮的可选加固（本轮未实施）

- **H-1（建议做，低成本）**：给 F-2/F-3 各补一行 `UpdateStateChecksum`，
  把"确定但静默"变成"可检测"。位置：`train_cmd.cpp` 的 R3R 校验和块末尾，
  遍历 `Vehicle::Iterate()` 时把 `dispatch_records` 排序后按 `(schedule_index, record)` 收；
  以及 `OrderList` 的 `DispatchSchedule` 两个字段（按表索引收）。
- **H-2（建议写成注释约束）**：在 `DispatchSchedule::PositionBackup` 处写明
  「任何允许 GUI 临时修改的字段都必须加进本结构，否则就是单边改状态」。
- **H-3（提醒）**：`Station::R3RDispatchPoolPrune()`（`station_cmd.cpp:2334`）
  目前**没有任何调用者**（只有声明与定义）。若将来接到车站窗口刷新里，它会
  `issued = 0` 并删除条目 —— 那是典型的"GUI 直接改状态"，必须先改成命令或只读。

## 七、回答玩家的问题（一句话版）

会，但**不是现在这套逻辑**。调度分配的四类操作（无主排程编辑、池条目、分配规则、规则程序）
全部走网络命令；分配执行在 tick 内、只用两端一致的量；池与规则已经进了校验和。
真正要盯的是"GUI 里临时改实时调度表"这条通道（F-1）和两条还没覆盖的静默字段（F-2/F-3），
以及永远不能把本地节流集合（F-4）用来决定游戏状态。
