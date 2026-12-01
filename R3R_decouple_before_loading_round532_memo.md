# R3R 第 532 轮：解挂在「到站停稳」就触发，不等装卸完成

- **日期**：2026-12-01
- **轮次**：第 532 轮（上一轮 = 第 530/531 轮，KI-702…KI-716）
- **状态**：取证中（先落盘，后深挖；以下带「待验证」的条目是猜测，不是结论）

## 1. 玩家报告（原话要点）

> 假设列车 A 正执行「前往车站 1」，但下一条命令是解挂，那么列车 A 到站之后只要停稳，就会立刻解挂，而不是完成装卸再执行解挂。

- 期望：**到站 → 装卸（按订单的装载/卸载条件、时刻表等待）→ 装卸完成 → 解挂**。
- 实测：**到站停稳 → 立刻解挂**，装卸似乎被跳过。
- 未提供日志（`build\R3R_debug.log` 2026-12-01 00:24 / 47182 B 是挂接现场 `CPL-GATE`/`MEET-STAGE`，无一条 `DECOUPLE`，与本症状无关）。

## 2. 既有设计（第 2026-10-01「拍板 1 同 tick 闭环」）

代码锚点（`src\train_cmd.cpp`）：

- `:21037` `auto r3r_try_decouple_arrival = [&]() { ... }` —— 解挂闸门。
- `:21038` 首判 `if (consist->cur_speed != 0) return;`（必须停稳）。
- `:21052` `const Order *cur_real = consist->GetOrder(consist->cur_real_order_index);`
- `:21065` 只有 `cur_real->IsType(OT_DECOUPLE)` 时才求值位置合法性（库内 / 站台上）。
- `:21227` `consist->HandleLoading(mode);`
- `:21230` `if (consist->current_order.IsType(OT_LOADING)) return true;` ← **装卸期间整段 return，闸门不跑**
- `:21232-21236` 注释明确写：闸门放在 `HandleLoading()` 之后，为的是「索引推进」与「解挂」同 tick。

配套 `src\vehicle.cpp:3932 void Vehicle::HandleLoading(bool mode)`：

- `:3947` 早退条件：`mode || !LoadingFinished || (current_order_time < wait_time && leave_type != OLT_LEAVE_EARLY) || ShouldVehicleContinueWaiting(this)`
- `:3952` `this->LeaveStation();`
- `:3969` `this->IncrementImplicitOrderIndex();`（只有装卸完成这一条路会推进索引）

⇒ **按现有设计，解挂只可能在「装卸完成 → LeaveStation → 索引推进到 DECOUPLE」这一 tick 发生**，正常装卸期间 `current_order == OT_LOADING` 被 `:21230` 挡住。

## 3. 疑点（登记即落盘）

- **U-1**：若 `:21230` 真的挡住了装卸期，玩家看到的「停稳就解挂」只能是 `LoadingFinished` 在停稳首 tick 就被置位 ⇒ 要么装卸本就瞬间完成（无货/无装载条件），要么置位判据被错误触发。**待验证**。
- **U-2**：`cur_real_order_index` 与 `cur_implicit_order_index` 是两套索引，闸门读的是 **real**（`:21052`）。若在列车停稳到站那一刻 `cur_real` 已经提前一格压在 DECOUPLE 上，而 `current_order` 尚未变 OT_LOADING，则 `:21230` 挡不住，闸门会立即开火。**待验证：谁在何时把 real 索引推到 DECOUPLE**。
- **U-3**：列车「到站停稳」的 tick 里 `current_order` 到底是什么（OT_GOTO_STATION / OT_LOADING / OT_WAITING）？`OT_WAITING`（路点或等待点）不在 `:21230` 的保护范围内。**待验证**。
- **U-4**：解挂也可能由 `nothing_to_release || non_segment_chain` 分支（`:21097`）静默跳过 —— 该分支同样表现为「到站就解挂/订单被吃掉」，玩家无法从界面上区分。**待验证**。
- **U-5**：玩家排的 DECOUPLE 若是 **原生 JGRPP 的解挂订单**（不涉及 ★ 段链），R3R 可能根本没走 `:21037` 闸门，而是 ProcessOrders 里原生路径直接解挂（原生语义 = 到达即解挂，本来就不等装卸）。**待验证**。

## 4. 猜测根因（待验证）

- **G-1**：闸门的「完成事件」错位 —— `:21230` 只挡 `OT_LOADING`，不挡「已经到站但尚未进入装载状态」的中间 tick，再叠加 real 索引提前落到 DECOUPLE ⇒ 停稳即解挂。
- **G-2**：`LoadingFinished` 在该站被过早置位（例如 `GetStationLoadingVehicle()` 找不到站台车 / 装载 tick 未跑到），导致首 tick 即 LeaveStation。
- **G-3**：DECOUPLE 走的是原生 `DecoupleTrain()` 调用点（非 R3R 闸门），原生语义就是「到达即解挂」，R3R 只做了部分接管。

## 5. 复测判据（修好后）

1. 列车到站后，界面上先出现装载/卸载过程（`current_order == OT_LOADING`），货物量变化；
2. 装卸条件满足（含时刻表等待）那一 tick 才出现 `DECOUPLE-*` 日志与分离；
3. 带 `full load` 的站台订单：未装满前绝不解挂；
4. 无货可装的站台：解挂仍然发生（不能把功能修死），但发生在停站完成之后。

## 6. 取证记录（逐步回填）

- **2026-12-01 第 1 组（代码静态核对，已确认）**：
  - `src\train_cmd.cpp:21037` 解挂 lambda；`:21038` 停稳；`:21052` 读 `GetOrder(cur_real_order_index)`；`:21065` 仅当 `cur_real->IsType(OT_DECOUPLE)` 才判位置；`:21066-21069` 位置 = 库内 或 链中有一节在站台 tile。
  - `:21227` `HandleLoading(mode)` → `:21230` **只拦 `OT_LOADING`** → `:21236` 闸门。⇒ `OT_LOADING_ADVANCE`（超长列车分段装载）、`OT_WAITING` 不被拦。
  - `src\vehicle.cpp:3932` `HandleLoading`：`:3947` 早退条件（`mode || !LoadingFinished || 等待时间未到 || ShouldVehicleContinueWaiting`），`:3952` `LeaveStation()`，`:3969` `IncrementImplicitOrderIndex()`。
  - `src\vehicle_base.h:1148-1171` `IncrementImplicitOrderIndex()`：当 `cur_implicit == cur_real` 时经 `SkipToNextRealOrderIndex()` 同步推进 real（`:1158-1161`）⇒ **装卸结束那 tick real 索引已压在 DECOUPLE 上**，闸门同 tick 开火（这正是 2026-10-01 拍板 1「同 tick 闭环」的预期）。
  - `src\order_cmd.cpp:5807` `case OT_DECOUPLE: return false;` ⇒ 原生 ProcessOrders 不解挂，**解挂只有 `:21037` 闸门一个出口**。
  - `src\economy.cpp:1635-1644` `PrepareUnload()` 复位 `LoadingFinished`；`:2059-2080` 检修所 tile 直接置 `LoadingFinished` 并 1 tick 离站。
  - `src\train_cmd.cpp:17643` `TrainEnterStation()`；`:17744-17758` KI-648「到达车站后停止」路径：清速 + `current_order.Free()` + `IncrementRealOrderIndex()`（不装卸）；`:17761` 正常路径 `BeginLoading()`。
  - **结论（事实层）**：正常站台订单下，解挂只可能发生在「装载结束 → LeaveStation → 索引推进」这一 tick；不存在「装卸中途被闸门打断」的代码路径（`OT_LOADING` 被 `:21230` 挡住）。玩家看到的「停稳即解挂」必须由下列之一解释：①索引在到站时已提前落到 DECOUPLE（`OT_LOADING_ADVANCE`/KI-648 路径）；②装载瞬间完成（无匹配货 / 不装卸 / 检修所）；③车长超站台导致装载跳过。
- **2026-12-01 第 2 组（当前树状态）**：`git log` HEAD = `f264b614b0`（第 531 轮探针物理删除），工作区干净；`build\openttd.exe` @ 2026-11-30 20:01 = 剥离后内测树，**源码内已无任何日志探针**（`R3RDbgWrite`/`R3RProbe*` 均为 0 命中）⇒ 本轮无法靠日志取证，需要玩家确认现象细节或重新加只读探针。
- **2026-12-01 第 3 组（玩家确认现象）**：①**完全没装卸就解挂**；②订单属性＝普通的「如果可能就装载 / 如果可能就卸载」，**没有**满载等待 / 到达车站后停止 / 等待调度；③**车长不长于站台**；④解挂后**真的分成两列车**。⇒ 排除 G-C（KI-648 属性路径）；把候选收窄到 G-A（索引/表在到站时已指向 DECOUPLE）与 G-B（BeginLoading 后 `LoadUnloadVehicle` 判「无可装卸」立即 finished）。

## 7. 临时只读探针（第 532 轮，定位后删除）

`src\train_cmd.cpp` 新增 `static void R3RDecoupleTrace(const char *tag, const Train *consist, const Order *real)`（定义在 `HandlePossibleBreakdowns()` 之前），用 `fopen(…, "a")` 追加写 `build\R3R_decouple_trace.log`（失败退回当前目录 `R3R_decouple_trace.log`），零判定改动。两个调用点：

1. `TrainEnterStation()` 的 `BeginLoading()` 之前 —— 仅当「当前 real 或下一条 real 是 OT_DECOUPLE」时打 `DEC-STN`（过滤掉无关列车，避免刷屏）。
2. `r3r_try_decouple_arrival()` 的 `if (should_decouple)` 分支入口 —— 打 `DEC-GATE`。

字段：`veh tick curType real imp num realType nextType spd lf cpay cot last tile plat own load leave wait cargo cap`。

判读表（`OrderType` 枚举见 `order_type.h`：1=GOTO_STATION、2=GOTO_DEPOT、3=LOADING、4=LEAVESTATION、8=IMPLICIT、9=WAITING、10=LOADING_ADVANCE、15=DECOUPLE、16=GOTO_COUPLE、17=WAIT_COUPLE）：

| 现场 | 结论 |
|---|---|
| `DEC-STN` 与 `DEC-GATE` 的 `tick` 差 ≤ 3，`curType=4`、`lf=1`、`cargo` 不变 | G-B 成立：BeginLoading 后装卸立即判完成（站台无可装卸 / 不匹配） |
| `DEC-GATE` 的 `curType=1`（GOTO_STATION）或 `10` | G-A 成立：索引/表在进站前已指向 DECOUPLE，闸门绕过了装卸 |
| `own=0` | 读的是**借来的订单表**（follow/pool/driving orders），表与 `current_order` 不同源 |
| `cpay=0` + `lf=0` + `cot` 很小 | 根本没进入装卸（BeginLoading 未执行或走了「意外停靠」分支） |
| `plat=-1` | `GetStationLoadingVehicle()` 为空，位置判据走的是库内分支（不应出现） |

复测操作：启动 `build\openttd.exe`，让带「前往车站 + 下一条解挂」的列车跑一次到站，然后提供 `build\R3R_decouple_trace.log`（或其中 `veh=` 对应的几行）。

## 8. 构建记录（第 532 轮）

- `R3R_fullbuild.cmd inc` **在沙箱内失败**：`fatal error C1083: 无法打开包括文件 "windows.h"` / `crtdbg.h`。根因是项目记忆里已登记的 **`reg.exe` 被安全中心程序黑名单拦截** ⇒ `call vcvars64.bat` 静默丢掉整段 Windows SDK 路径（INCLUDE/LIB 只有 MSVC/ATLMFC）。`reg.exe` 的拦截提示明确写「cannot be approved or bypassed from the current command」，即使在沙箱外重跑同样失败。
- 绕法（本轮实测可用，**未改任何脚本**）：手工把 Windows SDK 的 include/lib 注入环境，再直调 ninja：
  - `INCLUDE = C:\Program Files (x86)\Windows Kits\10\Include\10.0.26100.0\{ucrt,um,shared};D:\VISUAL STUDIO\MAIN PACK\VC\Tools\MSVC\14.51.36231\include`
  - `LIB = C:\Program Files (x86)\Windows Kits\10\Lib\10.0.26100.0\{ucrt\x64,um\x64};D:\VISUAL STUDIO\MAIN PACK\VC\Tools\MSVC\14.51.36231\lib\x64`
  - `"/d/gcc new/mingw64/bin/ninja.exe" -C build -j2 openttd`
- 结果：`NINJA_EXIT=0`、日志 `build\R3R_nosdk_build.log` 中 `warning|error` 计数 **0**、`[2/3] Building CXX object …train_cmd.cpp.obj` → `[3/3] Linking CXX executable openttd.exe`、`build\openttd.exe` **2026-12-01 01:04 / 53 267 456 B**（晚于 `src\train_cmd.cpp` 01:02）；exe 内 `DEC-GATE` / `DEC-STN` 字面量各命中 1 次。`read_lints` = 0。
- 第一次编译曾报 `warning C4477`（`%u` 对 `VehicleID`），已改为 `consist->index.base()` 后重编清零。

## 9. 玩家提供现场日志（2026-12-01）与判读

```
DEC-STN  veh=17 tick=232 curType=1 real=10 imp=10 num=19 realType=1  nextType=15 spd=5 lf=0 cpay=0 cot=373 last=5 tile=7719158 plat=7719158 own=0 load=0 leave=0 wait=0 cargo=0 cap=0
DEC-GATE veh=17 tick=233 curType=4 real=11 imp=11 num=19 realType=15 nextType=17 spd=0 lf=1 cpay=0 cot=0   last=5 tile=7719158 plat=7719158 own=0 load=0 leave=0 wait=0 cargo=0 cap=0
```

（`tile=7719158` = 0x75C8F6 → **2294,1884**，4096 地图。）

### 9.1 判读（结论层）

1. **闸门确实晚于装卸**：`real` 从 10（GOTO_STATION）跳到 11（DECOUPLE）**只能**由 `Vehicle::HandleLoading()` → `LeaveStation()` → `IncrementImplicitOrderIndex()` → `SkipToNextRealOrderIndex()` 产生（`vehicle.cpp:3952/3969`、`vehicle_base.h:1158-1161`）。DEC-GATE 那一行 `curType=4`（`OT_LEAVESTATION`）、`lf=1`（`LoadingFinished`）正是"装卸已收尾、正在办离站"的状态。⇒ **"闸门只看停稳、不等装卸"这一怀疑与日志不符**；索引根本到不了解挂，除非装卸流程已经走完。
2. **异常在"装卸零动作完成"**：232→233 只隔 1 tick，`cargo/cap` 无变化，`cot` 从 373 归 0（`MakeLoading` 复位），说明 `OT_LOADING` 只存在了约 1 tick 就被判"装载完成"。原生语义下，只要发生过一次真实装/卸，`LoadUnloadVehicle` 会走 `anything_loaded || anything_unloaded` 分支并给出 `new_load_unload_ticks`（列车默认 10 tick/片），不会 1 tick 收尾 ⇒ **这一步什么都没装、也没卸**。
3. **`own=0`**：`GetEffectiveOrders() != orders`，即该列车读的是跟随表（`r3r_follow_orders`），`num=19` 来自那张表。

### 9.2 能让"装卸 1 tick 零动作完成"的三条代码路径（静态核对，按可疑度排序）

| # | 位置 | 触发条件 | 后果 |
|---|---|---|---|
| **P-1** | `economy.cpp:2075-2080` | 列车"装载代表车"所在 tile 属于**检修所场**（`st->R3RIsWorkshopTile(station_tile)`，`station_cmd.cpp:2201` ⇒ 该 tile 的场或整站被标记为检修所） | 直接 `LoadingFinished=1`、`load_unload_ticks=1`、`return` —— **任何**停在该 tile 的到站订单都被静默跳过装卸，不判订单是否真的来检修。1 tick 后离站 ⇒ 索引落到解挂 ⇒ 闸门开火。**这是 R3R 自有逻辑，且是无条件的。** |
| **P-2** | `economy.cpp:2146-2151` | `station_tile` 不是车站 tile，或 `GetStationIndex(station_tile) != last_station_visited`（"在站内掉头"兜底） | 同样 `LoadingFinished=1`、`ticks=1`、`return`。 |
| **P-3** | `economy.cpp:~2478-2519` | 站台没有该车能装的货、车上也没有可卸的货，且订单不是满载型 | `finished_loading=true` ⇒ `LoadingFinished` 置位。**这是原生行为**（空站台不逗留）。 |

### 9.3 玩家口径（本轮）

> 「解挂是一个靠检测『下一条命令』来执行的动作，而阻止列车解挂的闸门，现阶段是『列车停稳』而非『列车完成装卸』……我认为加探针虽然有效，但我认为目前可以不添加探针。」

- 处理：**探针已全部撤回**（`git checkout -- src/train_cmd.cpp src/economy.cpp`，工作区回到 HEAD `f264b614b0`），并按 SDK 注入方式重编干净二进制：`NINJA_EXIT=0`、`[4/4] Linking`、`build\openttd.exe` 2026-12-01 01:22 / 53 267 456 B，exe 内 `DEC-GATE` / `R3R_decouple_trace` 命中 **0**。
- 与日志的差异已如实登记：闸门**不是**只认停稳（见 9.1 第 1 点），真正待定的是"什么算装卸完成"。

### 9.4 待确认（决定修法，二选一）

- **Q-1**：车站（2294,1884）是否被划成**检修所**（某个场，或整站 `r3r_whole_workshop`）？该车停车位是否正好落在检修所 tile 上？
- **Q-2**：解挂那一刻站台**有没有**这列车能装的货（哪怕是少量）？

判读：
- 若 Q-1 = 是 ⇒ **P-1 成立**，修法 = 把检修所豁免从"停在该 tile 就跳过装卸"收紧为"**该订单的目的场确实是这个检修所**"（`TrainEnterStation()` 里 `:17717-17726` 已有同一判据 `dest_yard != R3R_YARD_NONE && st->R3RIsYardWorkshop(dest_yard) && st->R3RGetYardOfTile(load_tile) == dest_yard`），否则检修所 tile 上的普通到站订单照常装卸。影响面＝只有"停在检修所 tile 上的非检修停靠"，正是当前被静默吞掉的那一类。
- 若 Q-2 = 有货却没装 ⇒ 指向 P-2 或 `own=0` 的跟随表装载类型不匹配，需要另一次针对性核对（届时再加一次性探针）。
- 若 Q-1 = 否且 Q-2 = 无货 ⇒ **P-3 原生行为**，R3R 侧不动闸门；玩家若要"解挂必须等装卸真的结束（含等货）"，需要单独定义"完成"的口径（例如把解挂单挂在满载等待订单之后，或在解挂前插入等待条件），这属功能设计而非缺陷修复。

## 10. 结案（2026-12-01，玩家自行复核）

### 10.1 玩家原话

> 「啊，似乎可以结案了，这是我傻瓜的观察，不是游戏本身的问题：当事车站是第一次来车，压根没产生客货流。列车第一次到站理所当然不装卸。」

⇒ **不是缺陷，是原版语义 + 观察条件**。当事车站（2294,1884，站 id=5）是首次通车，站台一个货包都没有；列车当时也空载（`cargo=0 cap=0`）。P-3 成立：无可装可卸 ⇒ `LoadUnloadVehicle` 直接 `finished_loading=true` ⇒ `LoadingFinished` ⇒ 下一 tick `LeaveStation()` ⇒ 索引落到 `OT_DECOUPLE` ⇒ 闸门开火。全程 1 tick，看起来就像"停稳即解挂"。

### 10.2 结论摘录（留给后续轮次，避免重复怀疑）

1. **解挂闸门在装卸之后**，这条已被日志硬证：`real` 由 `HandleLoading()→LeaveStation()→IncrementImplicitOrderIndex()` 推进，闸门只在 `real` 已压在 `OT_DECOUPLE` 且 `cur_speed==0` 时求值（`train_cmd.cpp:21037-21052`）。**不存在"不等装卸"的旁路**（除 KI-648「到达车站后停止」属性，该属性明确就是"停稳即停、不装卸"）。
2. **"没装卸就解挂"≠ 跳过装卸**：`OT_LOADING` 状态确实存在过（日志 `cot` 从 373 归 0 即 `MakeLoading` 复位），只是**没有货可运**，装载判定 1 tick 内即 `finished`。真实有货时 `LoadUnloadVehicle` 会进 `anything_loaded || anything_unloaded` 分支并给出 `new_load_unload_ticks`（列车 10 tick/片），不会瞬完。
3. **想要"解挂前必须等货/等时刻"**：用订单属性即可（满载等待 / 时刻表等待 / 条件订单），不必改闸门。

### 10.3 本轮遗留的 R3R 自有疑点（不属本 KI，未修，仅登记）

- `economy.cpp:2075-2080` 的**检修所豁免是无条件的**：只要列车装载车所在 tile 属于检修所场（`R3RIsWorkshopTile()`），该次到站就被判 `LoadingFinished` 并 1 tick 离站，**不校验订单目的场是否真是这个检修所**。`TrainEnterStation():17717-17726` 判断"是否进厂检修"时用的是更严的三合一判据（`dest_yard != R3R_YARD_NONE && st->R3RIsYardWorkshop(dest_yard) && st->R3RGetYardOfTile(load_tile) == dest_yard`），两处口径不一致。⇒ 登记为 **REG-532-10-A**：把检修所 tile 上的**普通到站订单**（目的地不是该检修所）也一并吞掉装卸。本轮未复现、未改码，留作后续玩家报告时优先查证。
- 若将来确认要收紧，改动只在 `economy.cpp` 那一处豁免的判据，不需要碰解挂闸门。

### 10.4 收尾状态

- 源码：与 HEAD `f264b614b0` 逐字一致（`src/train_cmd.cpp`、`src/economy.cpp` 均已 `git checkout` 还原，探针 0 残留）。
- 二进制：`build\openttd.exe` 2026-12-01 01:22 / 53 267 456 B，exe 内 `DEC-GATE` / `R3R_decouple_trace` 命中 0。
- 临时产物：`build\R3R_decouple_trace.log`、`build\_probe_check.txt` 已删除（内容已抄录于 §9）。
- KI：`R3R_KNOWN_ISSUES.md` 第 532 轮 **KI-717 = 结案（非缺陷）**。





