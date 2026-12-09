# R3R 联机崩溃日志分析（第 578 轮，2026-12-10）

## 0. 输入

玩家报告：R3R 补丁包（挂接/解挂）联机测试产出多份崩溃日志，另有 1 份「挂接的 bug 行为」。
日志位置：`C:\Users\冯洁敏\Documents\OpenTTD\` 与 `C:\Users\冯洁敏\Downloads\`（后者在 `报错.rar` 内）。

今日（2026-12-09 UTC / 12-10 本地）共 8 份日志：

| # | 文件 | UTC | 版本 | 构建时间 | 崩溃类型 |
|---|------|-----|------|----------|----------|
| A | Documents\crash-20261209T110232Z.log | 12-09 11:02 | R3R-v1.1.0-4-g8c9985d45-m | Dec 9 09:13:40 | follow_track.hpp:143 断言 |
| B1 | Downloads\crash-20261209T154413Z.log | 12-09 15:44 | R3R-v1.1.1 (0) | Dec 9 22:57:12 | order_cmd.cpp:1073 断言 |
| B2 | 报错.rar\crash-20261209T155227Z.log | 12-09 15:52 | R3R-v1.1.1 (0) | 同上 | 同上 |
| B3 | 报错.rar\crash-20261209T162130Z.log | 12-09 16:21 | R3R-v1.1.1 (0) | 同上 | 同上 |
| B4 | Documents\crash-20261209T171221Z.log | 12-09 17:12 | R3R-v1.1.1 (0) | 同上 | 同上 |
| C1 | 报错.rar\crash-20261209T164319Z.log | 12-09 16:43 | R3R-v1.1.1 (0) | 同上 | C0000005 读 0x10 |
| C2 | 报错.rar\crash-20261209T164401Z.log | 12-09 16:44:01 | R3R-v1.1.1 (0) | 同上 | C0000005 读 0x10 |
| C3 | 报错.rar\crash-20261209T164436Z.log | 12-09 16:44:36 | R3R-v1.1.1 (0) | 同上 | C0000005 读 0x10 |

`报错.rar` 内 5 份日志已解到 `crash_reports_20261209\`（只解 `*.log`，sav/png 未解）。

## 1. 符号化方法（后续可复用）

崩溃日志只有栈地址。`build\openttd.exe`（Dec 9 22:55）比崩溃二进制旧，**用它的 pdb 解析会得到完全错误的符号**
（实测把 `OrderList::DebugCheckSanity` 解析成 YAPF `TeleportCost`）。

正确产物是 `build-release\openttd.exe`（Dec 9 23:01，24 011 776 B）+ `build-release\openttd.pdb`（310 521 856 B），
与日志的 `Build date: Dec 9 2026 22:57:12`、`R3R-v1.1.1 (0)` 吻合。

进程基址 = `0x7FF793FC0000`（从 B4/B3 已知符号反推，4 KiB 对齐；`DebugCheckSanity` 的返回地址在函数内 +0x398）。
校验：`0x7FF794A0A858 - base = 0xA4A858`，`DebugCheckSanity` 的 RVA = `0xA4A4C0` ⇒ `+0x398`，行号正是 `order_cmd.cpp:1073`。
（B4 的 `DebugCheckSanity` 地址是 `0x7FF656A8A858`，基址 `0x7FF65603E000`，同一偏移。）

工具：`crash_reports_20261209\sym.cpp`（dbghelp，`SymLoadModuleEx` + `SymFromAddr` + `SymGetLineFromAddr64`），
编译脚本 `build_sym.bat`（**不能**用 vcvars64：沙箱拦 `reg.exe`，Windows SDK 的 INCLUDE/LIB 丢失，需手写）。

## 2. A 类：`follow_track.hpp:143` 断言（1 份，v1.1.0-4 旧测试版）

```
Assertion failed at line 143 of src\pathfinder\follow_track.hpp
[05] CFollowTrackT<0,Train,1,0>::Follow          follow_track.hpp:138
[06] IsSafeWaitingPosition                        pbs.cpp:2735
[07] R3RProbeExtExit                              train_cmd.cpp:15457
[08] ExtendTrainReservation                       train_cmd.cpp:16166
[09] ChooseTrainTrack                             train_cmd.cpp:17182
```

- 断言本意：调用者传入的 `(old_tile, old_td)` 在该格上不是合法 trackdir。
- 触发者是**调查探针** `R3RProbeExtExit`：它为了写 `EXT-EXIT` 调用 `IsSafeWaitingPosition()`，
  传进去的 trackdir 与 tile 不匹配。
- `grep R3RProbeExtExit src/` **0 命中** —— 该探针已在 `c3302ec5bc`（v1.1.1）删除，
  `R3RProbeExtWalk/R3RProbeExtRes` 同样 0 命中。⇒ **v1.1.1 不含此崩溃路径**，判定为旧测试版自身缺陷，不需要改代码。
- 待确认：玩家口中的「R3R-v1.0.1」是否即 v1.1.1（日志实际版本是 v1.1.0-4 与 v1.1.1）。

## 3. B 类：`order_cmd.cpp:1073` `v->orders == this`（4 份，v1.1.1）

断言位置（`src/order_cmd.cpp:1071-1073`）：

```cpp
for (const Vehicle *v = this->first_shared; v != nullptr; v = v->NextShared()) {
    ++check_num_vehicles;
    assert_msg(v->orders == this, "{}, {}", fmt::ptr(v->orders), fmt::ptr(this));
}
```

四份日志的断言参数**全部**是 `0x0, 0x<表指针>`：

| 文件 | 参数 | 现场 |
|------|------|------|
| B1 154413 | 0x0, 0x1fb800b30f0 | `CallVehicleTicks -> OnPeriodic: veh 321` |
| B2 155227 | 0x0, 0x2484b657460 | `CallVehicleTicks -> OnPeriodic: veh 291`（Train 5） |
| B3 162130 | 0x0, 0x217a9f13d00 | `CheckCaches` |
| B4 171221 | 0x0, 0x1573f0dfbf0 | `CheckCaches`（服务器收到客户端 desync 后写日志） |

⇒ 一致形态：**某辆车仍挂在共享排程环 `first_shared` 上，但它的 `orders` 被清成了 `nullptr`**。

两条可达调用链（已符号化）：

- **正常游戏内崩溃**（B2）：
  `OrderList::DebugCheckSanity` ← `CheckOrders`（`order_cmd.cpp:4163` 的 `WITH_ASSERT` 自检，行号 4166）
  ← `Train::OnPeriodic`（`train_cmd.cpp:24872`）← `CallVehicleTicks`。
  即：**不开 desync 日志也会崩**，只要编了 `WITH_ASSERT`（v1.1.1 就是）。
- **desync 日志路径**（B3/B4）：`CheckCaches`（`cachecheck.cpp:621`）→ 同一断言。

### 已排查的写 `orders = nullptr` 点（`train_cmd.cpp` / `order_cmd.cpp`）

| 位置 | 是否先离环 |
|------|-----------|
| train_cmd.cpp:8099（`R3RReturnBorrowedOrders` 第一支） | 是（`RemoveFromShared()`） |
| train_cmd.cpp:8177（同函数 `else if (orphan)`） | **否** ⇒ 可疑 |
| train_cmd.cpp:2366（`NormalizeTrainVehInDepot`，先 `DeleteVehicleOrders(u)`） | 由 `DeleteVehicleOrders` 处理 |
| train_cmd.cpp:5138（卖头车，`new_head->orders = first->orders` 直接覆盖） | **否** ⇒ 可疑（旧环仍指向 `new_head`） |
| order_cmd.cpp:4676-4685（采纳别人的表） | 是 |
| order_cmd.cpp:4859 / 4873 / 4881（`DeleteVehicleOrders`） | 依分支；需逐个复核 |
| order_cmd.cpp:3874（复制排程重建表） | 前置 `assert(!IsShared())` |

**当前判定**：B 类是 R3R 借用/归还体系仍在「直接赋值 `orders`」的地方漏了环维护。
需要复现崩溃存档（`crash-20261209T171221Z.sav` 在 Documents，`164319/164401/164436` 的 sav 在 rar 内）
以确定是哪一辆车、哪张表、`orders` 是何时被清空的；尚未验证，不下结论。

## 4. C 类：`C0000005` 读 `0x10`（3 份，v1.1.1）

三份 RIP 完全相同（`0x7FF7945283F0`），故障地址 `0x10`，寄存器 `RCX=0x10`，指令字节
`48 8B 01`（`mov rax,[rcx]`）→ 对 `0x10` 取指针。

符号化（build-release.pdb，基址 `0x7FF793FC0000`）：

```
TinyString::empty                      core/tinystring_type.hpp:105
FormatString+0x306F                    strings.cpp:2159
FormatString+0x1B7                     strings.cpp:1516
GetStringWithArgs                      strings.cpp:497
AppendStringWithArgsInPlace            strings.cpp:535
VehicleViewWindow::GetVehicleStatusString  vehicle_gui.cpp:4825
VehicleViewWindow::DrawWidget          vehicle_gui.cpp:4889
... NWidgetBackground::Draw / Window::DrawWidgets / UpdateWindows / VideoDriver::Tick
```

`strings.cpp:2158-2159`：

```cpp
const Depot *d = Depot::Get(args.GetNextParameter<DepotID>());
if (!d->name.empty()) {
```

`d == nullptr` 时 `d->name` 的地址就是 `nullptr + offsetof(Depot, name)`；`Depot::name` 偏移正好 **0x10**，
于是 `TinyString::empty()` 拿到 `this = 0x10`，读 `0x10` 崩溃。

⇒ **车辆详情窗口格式化 `{DEPOT}` 时，订单里的 DepotID 指向一个已不存在的车库**。
现场新闻（C1 尾部）：`列车 5 由于超速无法停在 深圳客整所` —— 正是车库订单状态串。
三次崩溃间隔 42 s / 35 s，符合玩家反复点开同一辆车详情窗。

待确认（未验证）：
1. 车库为何消失而订单仍引用它（玩家拆车库 / 车库属于别的公司 / R3R 复制或借用订单时带上了失效 DepotID）。
2. 原生代码是否有同样的空指针风险（`strings.cpp` 这处本来就没有判空）。

## 5. 「挂接的 bug 行为」

玩家提到另有一份挂接 bug 行为，但本次给的文件里只有崩溃日志与截图/存档，没有描述或录像。
**待玩家补充**：现象（哪两列车、挂接后出现什么错误：位置/朝向/排程/解挂后状态）、是否可复现、
对应存档时间点。

## 6. 复现尝试（失败）

用 `build\`（HEAD，含临时只读扫描）加载紧急存档：

- B4 `crash-20261209T171221Z.sav`：加载成功（8192×8192 地图 + 326 个 GRF，单次加载 > 45 s，约 1~3 min），
  扫描输出只有两行 `UNREG`（veh 3 / veh 33 的 `orders` 指向表 0 但不在表 0 的环上），**没有 `BAD` / `LIST` 行**。
- B2 `crash-20261209T155227Z.sav`（当场 CheckOrders 崩溃的存档）：扫描文件为空，同样干净。
- 临时扫描的做法：在 `AfterLoadGame()` 末尾（`src/sl/afterload.cpp`，`return true` 之前）遍历
  `OrderList::Iterate()`，对每个环逐成员比对 `v->orders == ol` 与 `declared/walked` 计数，
  另扫所有 `orders/orders_backup/r3r_follow_orders` 非空但不在其环上的车；只写文件、不 assert。
  扫完已 `git checkout -- src/sl/afterload.cpp` 撤销，未留在树里。
- 结论：**坏环不是存档带出来的，是联机过程中现场产生的**（两份存档都不含坏环）。
  因此无法靠读档复现，只能按代码路径收口。

## 7. 修复（已编译，待游戏内复测）

### 7.1 KI-813：归还借用时先离环 + 旧机制持有判据

1. `R3RReturnBorrowedOrders()` 的 `else if (orphan)` 支（`src/train_cmd.cpp`，原 `:8177`）：
   原来无条件 `chain->orders = nullptr`。若该车仍挂在 `orders` 的共享环上（单成员表
   `first_shared == chain` 也算），环上就留下一个 `orders == nullptr` 的成员，
  正是四份日志的 `0x0, 0x<表>`。修法与 `:2404` / `:8099` 同口径：

   ```cpp
   if (chain->orders != nullptr &&
           (chain->PreviousShared() != nullptr || chain->NextShared() != nullptr ||
            chain->orders->GetFirstSharedVehicle() == chain)) {
       chain->RemoveFromShared();
   }
   chain->orders = nullptr;
   ```

2. `R3ROrderListOwnedInChain()`（`src/train_cmd.cpp`）：旧机制分支原来要求
   `shared && 在环上` 才算"表归本链"。单成员表（或读档后还没补齐的环）必然 `shared == false`，
   于是把自己持有的表误判成"无主"，调用方随即走 `orphan` 归还并清空 `orders`。
   改为只要 `PreviousShared() != nullptr || FirstShared() == s` 即算持有（去掉 `shared` 前置）。

**覆盖面**：这两处覆盖 `R3RReturnBorrowedOrders(..., true)` 的两条来源（孤儿表归还、解挂/拖车）。
`orders = nullptr` 的其余位置已逐个核对：`:2404/:8099` 有离环守卫，`:2366` 前置 `DeleteVehicleOrders()`，
`order_cmd.cpp:4676-4685/:4841` 先 `RemoveFromShared()`。
**未验证**：没有现场可复现，实际触发序列仍未实证；本轮只按"唯一未设防的清空点"收口。

### 7.2 KI-812：`{DEPOT}` 失效车库的空指针

`src/strings.cpp` 的 `SCC_DEPOT_NAME`，在 `Depot::Get()` 之后加：

```cpp
if (d == nullptr) break;
```

`d == nullptr` 时不再解引用 `d->name`（`Depot::name` 偏移 0x10，正是故障地址）。
调用方的文本模板保留，只是车库名位置为空。

**根因（推断，未实证）**：`RemoveOrderFromAllVehicles()`（`order_cmd.cpp:4233`）只遍历
`Vehicle::IterateFrontOnly()`，且只处理 `v->FirstShared() == v` 的表；R3R 的
停放排程 `orders_backup`、调度池排程、段行都不在扫描范围。拆掉车库后，这些表里仍留着
`OT_GOTO_DEPOT` + 失效 DepotID，恢复执行后状态串就会格式化 `{DEPOT}`。
**未做**：把清理扩展到停放/池排程（需要按 OrderList 而不是按车辆清理，改动面较大），
本轮先用判空挡住崩溃；若复测仍出现"指向空车库的订单"，再补清理。

## 8. 构建自证

- 增量：`[2/5] afterload.cpp.obj`（撤销诊断后的时间戳触发）、`[3/5] train_cmd.cpp.obj`、
  `[4/5] strings.cpp.obj`、`[5/5] Linking CXX executable openttd.exe`，ninja exit 0。
- 版本串 `R3R-v1.1.1-1-ged9a89df2-m`（内测树，含未提交修改）。
- 未编发布树 `build-release`（按既有口径，发布版需玩家明确要求）。
- 构建方式：沙箱拦 `reg.exe`，`vcvars64` 拿不到 Windows SDK，改为手补
  `INCLUDE/LIB` 后直接调用 `ninja -C build openttd.exe`。

## 9. 待玩家确认

1. ~~「挂接的 bug 行为」的具体描述~~ → 见 §10（玩家已补充）。
2. 日志版本：三份是 `R3R-v1.1.0-4`（旧测试版），四份是 `R3R-v1.1.1`；
   **玩家补充：口头说的「R3R-v1.0.1」是口误，实为 v1.1.1**。

## 10. 玩家补充的挂接 bug 行为（2026-12-10，原话要点）

> 「本来列车都完成挂接配对了，但是在玩家的一系列手动行为（如手动跳过命令，手动掉头）之后，
> 就算列车再次重新配对成功，也可能找不到路线。此外，我观察到了游戏中的一次错误配对的现象。
> 不同挂接分组的列车配对了」

拆成两条独立症状：

- **症状 1（找不到路线）**：已配对成功 → 玩家手动操作（跳过当前命令 / 手动掉头）→
  再次配对成功 → 界面/新闻报「无法找到路线」（`STR_NEWS_VEHICLE_IS_LOST` =
  `{WHITE}{VEHICLE} 无法找到路线.`，由 `Vehicle::SetPathfindingLost()` 置
  `VehicleFlag::PathfinderLost`，`src/vehicle.cpp:1140` / `:1149` 两处）。
  时间线：**配对成功之后的下一段寻路**才失败，不是配对本身失败。
- **症状 2（错误配对）**：不同挂接分组（不同段组 / 不同配对对象）的列车被配成了一对。

已知同类线索（本轮日志内）：
- `Downloads\crash-20261209T154413Z.log` 尾部新闻：`列车 2 无法找到路线.`
  （Type 11，Ref1 = 2，Ref2 = 321）—— 与症状 1 同串，但不是同一辆车（321 是崩溃车）。

初步猜测（**已在 §12 更新**）：
- G-1（**已证伪/被替代**）：手动跳过命令把索引推到配对订单之后导致状态错位 ——
  真正的原因是**分组白名单闸门被探针剥离误删**，见 §12。
- G-2（**部分成立**）：手动掉头会换链头，但配对锁存在链头上且 `R3RResolveCouplePairHalf()`
  要求存下的 ID 仍是链头，因此掉头会让锁自然失效；跨组配对不是掉头引起的，
  而是扫描闸门把非法候选锁了进来（§12）。

## 11. 下一步

1. 查「跳过命令」对 R3R 段/借用状态的影响（`CmdSkipToOrder` → R3R 侧是否有对应钩子）。
2. 查手动掉头对 `r3r_priority` / 段归属的作用。
3. 查 `OT_GOTO_COUPLE` 的寻路目标解析（`ChooseTrainTrack` 里 couple 分支的终点判定）。
4. 要复现，需要玩家提供「症状 1 / 症状 2」各自的存档（配对成功后、手动操作前一刻最佳）。

## 12. 根因：探针剥离误删了分组白名单的 `continue`（KI-816，已修 + 已编）

### 12.1 证据链

`R3REnsureCouplePair()` 的候选扫描循环（`src/train_cmd.cpp`，当前 `:13320`）现在是：

```cpp
if (!R3RCoupleAllowedIgnoringPair(coupler, t)) {
    const bool r3r_dest_ok = R3RCoupleTargetAtOrderStation(coupler, t);
    if (!r3r_dest_ok) continue;
}
```

`git show 6df9322001:src/train_cmd.cpp`（v1.0.4 检查点）里同一处是：

```cpp
if (!R3RCoupleAllowedIgnoringPair(coupler, t)) {
    ++r3r_s_ign;
    const bool r3r_dest_ok = R3RCoupleTargetAtOrderStation(coupler, t);
    if (!r3r_dest_ok) ++r3r_s_ignd;
    r3r_near_note(t, r3r_dest_ok ? "group" : "dest-station");
    continue;                       // ← 无条件排除
}
```

`git show f41dd84fa2`（"strip every debug probe", 2026-11-27）的 hunk
`@@ -15152,32 +12597,18 @@ static void R3REnsureCouplePair(Train *v)` **删掉了探针三行，同时删掉了
那句 `continue;`**，变成只在"目的地也不对"时才排除。

即：**自 2026-11-27（v1.0.8 前后）起，被分组白名单拒绝的候选仍会被选成 `best` 并被配对锁住。**
v1.1.1 沿用了这个缺陷 ⇒ 与玩家本次联机测试的时点吻合。

### 12.2 与两个症状的对应

- **症状 2「不同挂接分组的列车配对了」**：
  锁建立后，`CheckTrainCollision` 的"贴着即挂"捷径（`:21654` 库内 / `:21739` 区间）
  **只检查配对锁** `R3RCouplePairMatches()`，不看分组白名单。
  于是"锁了但分组不符"的两列车一旦贴上就被 `Couple()` 焊在一起。
  （`TrainCoupleHandler` 的到点闸门 `R3RCanCoupleNow` 是查分组的，挡不住碰撞这条路。）
- **症状 1「再次配对成功却找不到路线」**：
  ① 挂接寻路自己的目的地测试用 `R3RCoupleAllowed()`（含分组）⇒ 对被拒候选 恒 `found=0`，
  所以那条"配对成功"的路线根本订不出来；
  ② steady-state 判据（`:13249`）要求 `R3RCoupleAllowedIgnoringPair()`，与被拒的锁矛盾
  ⇒ 每 tick 拆锁+重扫（锁抖动），玩家看到"又配上了"，实际没有一条能走通的路线；
  ③ 玩家手动跳命令/掉头之后重扫，仍可能锁到同一批非法候选 ⇒ 表现为"再配上还是没路线"。

### 12.3 修法（`src/train_cmd.cpp`，未碰 `.h`）

1. 恢复无条件排除（KI-816 主修）：

   ```cpp
   if (!R3RCoupleAllowedIgnoringPair(coupler, t)) continue;
   ```

   并在注释里写明这是 2026-11-27 探针剥离误删控制流的回归。
2. 两处"贴着即挂"改用完整许可（防第二道口子）：

   ```cpp
   R3RCoupleAllowed(loco, v->First())   // 原来是 R3RCouplePairMatches(...)
   ```

   与到点闸门 `R3RCanCoupleNow()` 同源，配对锁 + 分组 + 目的地一次判完。

### 12.4 同类回归审计（本次已做）

对三次探针剥离提交逐个检查"删掉的行里含 `continue;`/`break;`/`return`"的 hunk：

| 提交 | 日期 | 结论 |
|------|------|------|
| `f41dd84fa2` | 2026-11-27 | **命中 1 处**：`R3REnsureCouplePair()` 的分组闸门（本次已修） |
| `f264b614b0` | 2026-11-30 | 仅探针辅助函数内部的 `break`，无需改 |
| `03fd851b04` | 2026-11-27 | 无裸控制流删除 |
| `c3302ec5bc` | 2026-12-09 | 删除项都在被整体移除的探针块内（`fail_own`/`blk` 等局部变量） |
| 其余（`GroundVehicle::CargoChanged`、`R3RDumpCoupleIdentity`、`ReserveTrackUnderConsist`、FSCP 探针） | — | 纯探针块 |

另用脚本扫过当前 `train_cmd.cpp` / `pbs.cpp` / `couple_group.cpp` / `order_cmd.cpp` /
`vehicle.cpp` / `sl/afterload.cpp` / `yapf_rail.cpp` / `yapf_destrail.hpp`：**没有空的 `if {}` 块**。

### 12.5 构建自证

`[2/3] train_cmd.cpp.obj` → `[3/3] Linking CXX executable openttd.exe`，ninja exit 0；
`build\openttd.exe` 2026-12-10 02:16，53 425 664 B；`read_lints` 0。
（同一棵树里还含 §7 的两处崩溃修复。）未编发布树。

### 12.6 复测判据

1. 分组不符的两列车贴在一起**不再**被挂上（原来会挂）。
2. GOTO_COUPLE 机车不再频繁出现"锁建立→下一 tick 消失"的抖动（有探针版可看
   CPL-PAIRLOCK/CPL-PAIRUNLOCK 计数，发行版看界面配对标记是否稳定）。
3. 手动跳命令 / 手动掉头后再配对，机车能正常订路到会合点，"无法找到路线"新闻不再出现。
4. 正常的同组挂接、跨公司（组开放）挂接不受影响。

## 13. 玩家提问：终点快照的生命周期是否等于配对锁（2026-12-10）

> 玩家原话：「挂接寻路的目的地快照是否生命周期完全等于配对锁的生命周期，即配对锁建立时存在，
> 销毁时一同销毁」

### 13.1 结论：**不相等，而且差得很远**

| | 配对锁 | 挂接目的地快照 |
|---|---|---|
| 存储位置 | `Train::r3r_couple_target` / `r3r_couple_requester`（链头，随车存档） | `CYapfDestinationTrainRailT` 的 `snap_*` 成员 |
| 实例寿命 | 车辆本身 | **每次寻路一个局部 `Tpf pf1`**（`yapf_rail.cpp:2327`），调用返回即析构 |
| 建立 | `R3RPairCoupleTargets()`（`couple_group.cpp:527`） | `SetDestination()` 首行的 `R3RTakeStaticTargetSnapshot()`（`yapf_destrail.hpp:376`） |
| 销毁 | `R3RUnpairCoupleTargets()` / `R3RReleaseCouplePair()` | 对象析构；或下一次 `SetDestination()` 首行重置 |
| 有效窗口 | 多 tick 到永久（只在跳单/停止/销毁/成交时释放） | **一次寻路调用内**（微秒级） |

也就是说：**没有任何一处代码让二者同生共死。** 锁的建立/销毁完全不碰任何快照；
快照的建立也不由锁触发（它是"寻路被调用"的副产物），而只是**读取**锁来判定自己能否成立。

### 13.2 只保证一个方向

`R3RTakeStaticTargetSnapshot()` 在取快照时要求（`yapf_destrail.hpp:388-401`）：

1. 订单不是车库型挂接（`GetCoupleIsDepot()` == false）；
2. 链头 `r3r_couple_target != Invalid` 且 ID 有效；
3. 目标是 `IsPrimaryVehicle()`；
4. **`t->current_order.IsType(OT_WAIT_COUPLE)`**（只认 `current_order` 副本）；
5. 目标在站台格 `IsRailStationTile(t->tile)`；
6. `R3RCouplePairMatches(act, t)`（双向锁）。

⇒ 「快照成立 ⇒ 锁成立」只在取快照那一瞬间成立；**「锁成立 ⇒ 快照成立」不成立**。
至少四种锁存在但永远没有快照的形态：

- **车库型挂接**（`GetCoupleIsDepot()`）：第 1 条直接 return；
- **库内等待的车底**：KI-699（`train_cmd.cpp:2915`）明确说库内停放态 `current_order` 恒为
  `OT_NOTHING`、等待命令在有效表里，判据要用 `R3RIsWaitingForCouple()`；但快照这里
  仍用裸 `current_order` ⇒ **该分支永远取不到快照**，与扫描层/到点闸门（都用
  `R3RIsWaitingForCouple`）不一致；
- **车底不在站台格**（连接轨上、刚被解挂还没进站台）：第 5 条；
- 目标 `current_order` 副本尚未更新（停驶列车不跑 `ProcessOrders`，副本可能长期过期）：
  第 4 条。

### 13.3 快照的"影响"反而比锁活得更久（真正的隐患）

快照只活在一次寻路里，但它会**写进一个全局、跨车辆、跨 tick 的段成本缓存**：
`CYapfCostRailT::PfCalcCost()` 在会合点命中时把该格钉成段末并标记 `EndSegmentReason::Station`
（`yapf_costrail.hpp:888-890`），随后无条件写回缓存（`:912-918`，
`end_segment_reason & ESRF_CACHED_MASK`，而 `Station` **在**该掩码里，见 `yapf_type.hpp:50-62`）。
这个缓存的实现是 `stGetGlobalCache()` 里的函数级 `static Cache C`
（`yapf_costcache.hpp:146-157`），**只有轨道布局/信号变化时才整体 flush**
（`s_rail_change_counter`，`yapf_cache.h:26-29`）。

而"会合点激活时禁用段缓存"（`yapf_costrail.hpp:653`）**只关掉了读**：

```cpp
if (is_cached_segment && Yapf().R3RMeetActive()) is_cached_segment = false;
```

写回那一步用的是 `if (!is_cached_segment)`，被上面置假后**照样写入**。
于是：

- 一次挂接寻路会把「在会合点（站台外的接近轨）就结束、且原因=Station」的段写进全局缓存；
- 之后**任何车辆**的寻路（普通订单、或者快照不成立的挂接寻路——车库挂接、库内车底）
  经过同一段轨道时都会读到这个被人为截断的段：代价偏小、终点被当成车站，
  该分支就地终止 ⇒ 表现为**该方向"找不到路线"**，或者预留只铺到会合点前面。
- 配对锁早已销毁，这个残留仍然存在，直到有人改轨道/信号。

**这就是玩家直觉指向的那个不对称**：快照本身比锁短得多，但它的"截断效应"比锁长得多。

### 13.4 顺带发现的一处死判据

`yapf_rail.cpp:2401`：

```cpp
if (R3R_ANSWER_BOOK_ENABLED && Yapf().R3RMeetTile() == INVALID_TILE && this->R3RAnswerReplay(...))
```

它读的 `R3RMeetTile()` 走的是 `snap_valid`，而此处**在同一次调用里 `SetDestination()`（:2409）
还没执行**，`pf1` 是新建的局部对象 ⇒ `snap_valid` 恒 false ⇒ 该判据**恒为"允许抄答案"**，
与注释（"挂接订单不读答案本"）相反。目前不炸只因为下游
`R3RAnswerReplay()` 自己还有 `if (veh->current_order.IsType(OT_GOTO_COUPLE)) return false;`（:1319）
和联机早退（:1310）。属潜在缺陷，不是本次现场原因（联机下答案本整体关闭）。

### 13.5 待办（未改码）

- U-A：`R3RTakeStaticTargetSnapshot()` 的第 4 条改用 `R3RIsWaitingForCouple(t)`，与扫描层/到点闸门统一。
- U-B：会合点激活时**连写回也禁掉**（`PfCalcCost` 的 `if (!is_cached_segment)` 增加
  `|| Yapf().R3RMeetActive()`），或把 `EndSegmentReason::Station` 从挂接截断的写回里剥掉；
  两者都需要玩家认可（会略微降低缓存命中率）。
- U-C：给 `R3RMeetTile()` 在 :2401 的用法补一次显式 `current_order` 判据，别依赖下游兜底。

## 14. 按玩家口径落地：快照与配对锁同生共死（第 579 轮，KI-818）

### 14.1 玩家需求（2026-12-10 原话要点，逐条对号）

| # | 玩家要求 | 落地位置 |
|---|---------|---------|
| 1 | 快照单位是一个 tile | `Vehicle::r3r_couple_snap_tile`（`TileIndex`） |
| 2 | 配对锁创建时**一同创建** | `R3RPairCoupleTargets()`（`couple_group.cpp`）末尾写入 |
| 3 | 值 = 等挂列车所在**站台到发线上任意一格** | `R3RCoupleSnapTileOf()`：沿车底逐节找第一格 `IsRailStationTile()` |
| 4 | 配对锁销毁时**同步销毁** | `R3RUnpairCoupleTargets()`（唯一出口）两端一起清 `INVALID_TILE`；`R3RReleaseCouplePair()` 走它 |
| 5 | 与**普通寻路答案本**完全无关 | 答案本只在 `Yapf().R3RMeetTile() == INVALID_TILE` 时才抄，而挂接现在有锚点 ⇒ 恒不抄；`R3RAnswerReplay()` 内部另有 `OT_GOTO_COUPLE` 早退 |
| 6 | 与**移动闭塞虚预留**完全无关 | 快照纯字段，不读也不写 `r3r_air_path` / 虚预留表 |
| 7 | 快照**进存档**，防联机不同步 | `R3VP` chunk 新增 `couple_snap_tile`（`SLE_UINT32`）；`Load_R3VP()` 显式归零后再读；`R3RHasParkState()` 纳入；`R3RUpdateStateChecksum()` 标记 `0x30` |
| 8 | 寻路被撤销不得留下残留 | 快照只由锁持有，寻路对象**只读**（`ch->r3r_couple_snap_tile`），不再现算 ⇒ 能读到即说明锁还在 |

### 14.2 关键改动清单

1. `src/vehicle_base.h`：`Vehicle` 新增 `TileIndex r3r_couple_snap_tile = INVALID_TILE;`
   （与 `r3r_couple_target` / `r3r_couple_requester` 相邻，注释写明生命周期严格相等）。
   **改了头文件 ⇒ 必须全量重编**（`Vehicle` 布局变化）。
2. `src/couple_group.cpp`：
   - 新增静态 `R3RCoupleSnapTileOf(const Train *t)`：逐节找第一格站台格；没有则 `INVALID_TILE`。
   - `R3RPairCoupleTargets()`：写完双向锁后两端同时写同一个锚点格。
   - `R3RUnpairCoupleTargets()`：清锁时两端同时清锚点（这是"快照残留"的唯一防线）。
3. `src/train_cmd.cpp`：
   - 悬空半锁清理处（原 `:13212`）补 `r3r_couple_snap_tile = INVALID_TILE`。
   - `R3RUpdateStateChecksum()` 增一行锚点格（标记 `0x30`，与 `0x11..0x2F` 不冲突）。
4. `src/sl/couple_group_sl.cpp`：`R3VP` 增 `couple_snap_tile`；`R3RHasParkState()` 纳入；
   `Load_R3VP()` 的"先归零再读"补上锚点。
5. `src/pathfinder/yapf/yapf_destrail.hpp`：
   - `R3RTakeStaticTargetSnapshot()` 改为**读锁的字段**，并校验车底仍在同一车站/同一轴/同一排号；
   - 去掉 `t->current_order.IsType(OT_WAIT_COUPLE)`（KI-699 已证该副本不可靠，锁才是权威）；
   - `R3RStaticTargetValid()` 同步改为"同一条到发线"口径（站台内挪车不再让快照失效）。
6. `src/pathfinder/yapf/yapf_costcache.hpp`：`PfNodeCacheFetch()` 在
   `Yapf().R3RMeetActive()` 时直接回落到**局部缓存**，于是挂接寻路既不读也不写全局段缓存
   —— 修掉 §13.3 那条"截断效应活得比锁久"的污染（对应 U-B）。

### 14.3 残留风险与取舍

- 全局段缓存那条（§14.2 第 6 项）只在**挂接寻路**里禁用它，普通寻路逐字不变；
  代价是挂接寻路失去段复用（挂接本就是低频、短程寻路）。
- 快照写进存档用的是**表驱动**（`SlTableHeader`），旧存档没有该键 ⇒ 读回默认
  `INVALID_TILE`，与修复前逐字等价，不需要提升存档版本号。
- 快照只存在两份（主动方/被动方链头各一份），两者由同一函数同时写入、同时清除，
  所以不会出现"一端有锚点一端没有"的中间态。
- **未做**：玩家手动拆散配对锁（改单/停运/跳命令）走的是 `R3RReleaseCouplePair()`，
  它调用 `R3RUnpairCoupleTargets()` ⇒ 锚点同步清零，符合第 4 条要求。

### 14.4 构建

因 `vehicle_base.h` 改动（`Vehicle` 布局变化），必须全量重编：已删除 `build\` 下全部
626 个 `.obj`，用 `R3R_fullbuild_579.cmd`（手补 INCLUDE/LIB，绕过沙箱拦 `reg.exe` 导致
vcvars64 丢 SDK 的老问题）以 `-j6` 全量构建。

**自证（2026-12-10 03:31）**：

- 入口脚本本次新建 `R3R_fullbuild_579.cmd`（既有 `R3R_fullbuild.cmd` 走 vcvars64，在本沙箱
  下拿不到 Windows SDK，故另写一个手补 INCLUDE/LIB 的等价入口）。
- 日志 `build\r3r_579_fullbuild.log` 尾部 `[698/698] Linking CXX executable openttd.exe`；
  全量耗时 25 分 53 秒，进程 `EXIT=0`。
- `error C####` / `fatal error` / `LNK####` 计数 **0**。
- `build\openttd.exe` 2026-12-10 **03:31**，53 428 224 B；`build\openttd.pdb` 同时更新。
- `read_lints` 对 6 个改动文件 **0 诊断**。
- 加载冒烟：`港澳城市运输, 1953-03-06.sav` 连续运行 150 秒无崩溃、无新崩溃日志
  （`Vehicle` 布局变化后旧存档仍可正常读入，因车辆表按名字逐字段存读）。
- 存档字段自证：`grep -a couple_snap_tile build\openttd.exe` **命中 1 次**
  （表驱动存档会以字段名作字符串常量）；`couple_target` 命中 2 次、`couple_requester` 1 次。
- 未编发布树 `build-release`（按既定口径，需玩家明确要求）。






