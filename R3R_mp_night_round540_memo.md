# R3R 第 540 轮：今晚联机崩溃 + 本地回环潮 取证备忘（2026-12-07 凌晨）

> 本文件是本轮唯一可信状态载体。对话只是过程；结论以本文件 + `R3R_KNOWN_ISSUES.md` 为准。
> 日志内时间戳为 **UTC**；括号内为本机时间（UTC+8）。玩家口语的"今晚"= 本机 2026-12-06 23:00 ~ 2026-12-07 01:09。

## 一、玩家报告（原话要点）

1. 「今晚又用 1.0.9 的最新发行版和朋友跑了一次联机，产生了一份崩溃日志」
2. 「关于你刚才要的用于修复刚才的不同步的客户端日志，我向朋友要来了 `C:\Download\descyn.rar`」
   ⇒ 实际路径为 `%USERPROFILE%\Downloads\descyn.rar`（29,794,526 B，mtime 2026-12-07 01:21），
   `C:\Download` 不存在。
3. 「又尝试本地回环联机，再次产出了多份同步错误与崩溃日志」

## 二、输入清单（`%USERPROFILE%\Documents\OpenTTD\`）

### 2.1 与朋友的联机（发行版 v1.0.9，Build 2026-12-06 01:16:16）

| 文件 | 本机 mtime | 大小 | UTC |
|---|---|---|---|
| `crash-20261206T163755Z.log` | 12-07 00:38 | 77,685 B | 16:37:55 |
| `crash-20261206T163755Z.sav` | 12-07 00:38 | 9,985,208 B | 同上 |
| `inconsistency-20261206T150223Z.log/.sav` | 12-06 23:02 | 194,466 B / 18,066,372 B | 15:02:23 |
| `inconsistency-20261206T150354Z.log/.sav` | 12-06 23:03 | 234,141 B / 18,037,740 B | 15:03:54 |
| `desync-server-20261206T153510Z.log/.sav` | 12-06 23:35 | 87,114 B / 9,916,060 B | 15:35:10 |
| `desync-server-20261206T153529Z.log/.sav` | 12-06 23:35 | 88,623 B / 9,915,460 B | 15:35:29 |

### 2.2 本地回环（同一台机，server + client 各一份）

| 文件 | mtime | 大小 |
|---|---|---|
| `desync-server-20261206T170535Z.log/.sav` | 01:05 | 28,856 B / 8,120,036 B |
| `desync-server-20261206T170557Z.log/.sav` | 01:05 | 29,508 B / 8,109,380 B |
| `desync-server-20261206T170649Z.log/.sav` + `desync-client-...170649Z.sav` | 01:06-01:07 | 30,278 B |
| `desync-server-20261206T170712Z.log/.sav` + `desync-client-...170711Z.sav` | 01:07 | 31,653 B |
| `desync-server-20261206T170750Z.log/.sav` + `desync-client-...170750Z.sav` | 01:07 | 34,511 B |
| `desync-server-20261206T170846Z.log/.sav` + `desync-client-...170846Z.log/.sav` | 01:08 | 35,570 B（两端 log 同为 35,570 B） |
| `crash-20261206T170553Z.log` + `crash.dmp` | 01:06 | 13,948 B / 3,274,374 B |

⇒ 回环在 **约 3 分半钟内连爆 6 次 desync + 1 次崩溃**，是本轮最强的可复现现场。

## 三、崩溃 A（与朋友联机，发行版）：`Vehicle::RemoveFromShared` 空指针写

```
[00] Vehicle::RemoveFromShared + 88  (src\vehicle.cpp:4812)
[01] DeleteVehicleOrders      + 211 (src\order_cmd.cpp:4841)
[02] Vehicle::PreDestructor   + 1514(src\vehicle.cpp:1275)
[03] DeleteLastWagon          + 223 (src\train_cmd.cpp:21802)
[04] TrainLocoHandler         + 543 (src\train_cmd.cpp:22356)
```

- `C0000005`，Fault type **1 (write)**，Fault addr **`0x68`**（很小的偏移 ⇒ 基址是空指针）。
- 崩溃格 `:4812` 的语句：

```cpp
void Vehicle::RemoveFromShared()
{
	bool were_first = (this->FirstShared() == this);
	VehicleListIdentifier vli(..., this->FirstShared()->index);
	this->orders->RemoveVehicle(this);
	if (!were_first) {
		this->previous_shared->next_shared = this->NextShared();   // <= :4812 崩在这里
	}
```

- 读寄存器：`RBX` 指向车 86、故障地址 `0x68` ⇒ `this->previous_shared == nullptr`
  而 `were_first == false`。**这两件事在原生语义下互斥**（若 `previous_shared` 为空，
  沿链回溯的 `FirstShared()` 必然是 `this` 自己）。
- 唯一能制造这种矛盾的是 **R3R 的排程借用**：`v->orders` 被改成**另一条链**的
  `OrderList`，但 `previous_shared`/`next_shared` 没有跟着接线。
  于是 `FirstShared()` 沿着别人的 `first_shared` 找到别的车 ⇒ `were_first = false`，
  而 `previous_shared` 仍是空 ⇒ 解引用即崩。
- 崩溃车 `veh 86`：`Train [N/A], c:0, st:W`，`trk 0x01`，tile `EAF551 (5457x1879)`；
  上下文里另一辆是 `veh 196 Train 4`。`[N/A]` 表示已无名字（正在被删除）。
- **疑点 REG-540-A（待验证）**：`:4812` 之前 `this->orders->RemoveVehicle(this)` 已经执行，
  若 `orders` 是借来的表，这一句同样会**从别人的表里删掉一辆不属于它的车** ——
  比崩溃本身更危险（静默污染别人的排程）。需要在日志里找 `ORD-*` 痕迹确认。

## 四、崩溃 B（本地回环）：**存档线程里 liblzma 崩**

```
[00] hc_find_func          (liblzma lz_encoder_mf.c:273)
...
[10] LZMASaveFilter::WriteLoop (src\sl\saveload.cpp:3643)
[11] SaveFileToDisk        (src\sl\saveload.cpp:4020)
[12] std::thread ... (非主线程 ottd:savegame)
```

- `C0000005` read，`Fault addr 000001DFB36B991C`，`RAX 0x45237`、`RDX 0x30713C9F`。
- 崩在**压缩器内部**，不是 OpenTTD 自己的逻辑 ⇒ 最可能是**内存已被破坏**
  （堆踩踏/越界写），压缩时读到了坏指针；也可能与崩溃 A 的 `DeleteVehicleOrders`
  在保存线程期间并发释放有关（存档线程只读快照，理论上不该被改）。
- **疑点 REG-540-B（待验证）**：崩溃 A 的 `RemoveFromShared` 越界写
  （`previous_shared` 为空时不会写，但**若 previous_shared 是野指针则会写坏别人**）
  是否就是这里的内存破坏来源。两者相隔 28 分钟、同一晚、同一版本。

## 五、待办（本轮）

1. [ ] 解压 `descyn.rar`，取客户端日志/存档（上一轮 KI-758 缺的正是这份）。
2. [ ] 确认 R3R 借用（`r3r_follow_orders`）与 `previous_shared` 的一致性缺口，
      并找出 `DeleteVehicleOrders`/`DeleteLastWagon` 进入 `RemoveFromShared` 的完整链路。
3. [ ] 用回环那 6 对 desync 做**同帧**对比（同一台机、两端存档都有），
      这次应该能直接看出分叉点。
4. [ ] 结论回填 `R3R_KNOWN_ISSUES.md`（KI-759 崩溃 A / KI-760 崩溃 B / KI-758 续）。


---

## 七、根因收口（第 540 轮，已改码 + 已编译）

### 7.1 不同步根因（KI-761）：`_r3r_waiter_purged` 的行在两端被**不对称**地清理

**证据（本地回环 6 份报告，6/6 完全相同形态）**：

| 报告 | 服务端 | 客户端 | 其余摘要 |
|---|---|---|---|
| 17:05:35 / 17:05:57 / 17:06:49 / 17:07:12 / 17:07:50 / 17:08:46 | `waiter_purged=6`：`veh=33 60 87 119 226 299` | `waiter_purged=0`（无列表） | **逐字相同**（含 `wbar=4`、`seg id=1..7`、全部车辆行） |

**机制（由排除法确定，不是猜测）**：

1. 这三张表的键一律是**链头**：写入端用 `consist->index`（`train_cmd.cpp:22558`）。
2. 车一旦被并入别的链、不再是 `v->First()`，服务端的 `TrainLocoHandler()` **永远轮不到它**
   ⇒ 行永久残留（`R3RPruneStaleCoupleSessionRows()` 注释 `:18843-18846` 本身就承认这点）。
3. 客户端**读档**时 `R3RPruneStaleCoupleSessionRows()`（`sl/afterload.cpp` 调用）会把
   "不是链头"的行全清 ⇒ 两端立刻不同。
4. 这三张表**都进校验和**（`:19494-19497`，标记 `0x11/0x13/0x14`）⇒ 新加入的客户端在
   第一个 `FRAME_DONE` 就失配。现场"3 分半钟 6 次"正是**每次重连都必炸**。
5. `wbar` 表不参与这条清理，所以它两端一致 —— 反证了"R3DS 块本身读进来了"，
   排除"存档没写/没读"的可能。

**修法**（`src\train_cmd.cpp`，未碰 `.h`）：

- 抽出 `static void R3RPruneNonHeadSessionRows()`，判据仍是 `Vehicle::GetIfValid(id) == nullptr || v->First() != v`，
  覆盖 `_r3r_waiter_purged` / `_r3r_just_reversed` / `_r3r_couple_autoreserve` 三张表。
- 三个调用点，两端同时执行：
  1. `R3RUpdateStateChecksum()` 入口（**每 tick**，两端，紧接 `R3RDbgTracePriorityInvariant()`）；
  2. `Save_R3DS()` 入口（让写进档的状态就是规范形）；
  3. `R3RPruneStaleCoupleSessionRows()`（读档路径，原有三段循环改为调用同一个原语）。
- 语义依据：这三张表只在"该车是链头"时有意义（消费端也用 `consist->index`），
  非链头的行是死行；统一清理不改变任何有效行为。

### 7.2 崩溃根因 A（KI-759）：`RemoveFromShared()` 在"不在环上"时仍被调用

- `order_cmd.cpp:4837` 原本只要 `IsOrderListShared()`（= `num_vehicles > 1`）就调用
  `v->RemoveFromShared()`，而 `:4818` 早就算好了正确的判据 `r3r_borrow_is_shared`
  （= 环上成员），却只用在"旧版借用布局"那一支。
- R3R 的借用/直接赋值会让 `orders` 指向别人的共享表而**不在环上**：`FirstShared()`
  返回人家 ⇒ `were_first=false`；`previous_shared` 仍为空 ⇒ `:4812` 空指针写
  （故障地址 `0x68` = 空基址 + `next_shared` 偏移，与崩溃完全吻合）。
- 修法：`if (v->IsOrderListShared() && r3r_borrow_is_shared)` 才走 `RemoveFromShared()`；
  否则新增一支**只摘指针**（表归真正的主人，既不 `RemoveFromShared` 也不 `FreeChain`）。
  仅改 `src\order_cmd.cpp`。

### 7.3 崩溃 B（KI-760，liblzma 存档线程）：保留为"同族"

崩在 `LZMASaveFilter::WriteLoop` 之下的压缩器内部，属内存已被踩坏的典型表现；
`RemoveFromShared` 那条路径除了空指针写，也可能在 `previous_shared` 是野值时写坏堆。
本轮**未单独证明**因果，标记为"待 KI-759 修好后复测是否复现"。

### 7.4 朋友的客户端日志（`descyn.rar`）

解压到 `build\_descyn\`，共 6 个文件、3 组：

| 文件 | 对应服务端 | 说明 |
|---|---|---|
| `desync-client-20261206T015834Z.log/.sav` | `desync-server-20261206T015835Z.log`（上一轮 KI-758） | 两端 `waiter_purged=5`，一致 |
| `desync-client-20261206T153510Z.log/.sav` | `desync-server-20261206T153510Z.log` | **服务端 2 / 客户端 1**（同族不对称） |
| `desync-client-20261206T153529Z.log/.sav` | `desync-server-20261206T153529Z.log` | **服务端 2 / 客户端 1** |

⇒ 朋友的两次 desync 也带同一个"会话行数量不等"的签名（2 vs 1），与回环 6/6 一致。
其余车辆行只在 `spd=` 上不同（两份报告取样帧相差 15 帧），不作为证据。

### 7.5 编译与验证状态

- 构建：手工 `INCLUDE/LIB` + `ninja -C build openttd.exe`（vcvars64 仍被沙箱 `reg.exe` 挡住）：
  `[2/4] order_cmd.cpp.obj → [3/4] train_cmd.cpp.obj → [4/4] Linking`、`RC=0`。
  `src\order_cmd.cpp` 01:31:52 / `src\train_cmd.cpp` 01:31:48 → `build\openttd.exe` **01:35:14 / 53,368,320 B**；
  `read_lints` 0 条。发布树未编。
- **双端实测未完成**：尝试用 `desync-server-20261206T170846Z.sav` 做本地回环（`-D` 服务器 + `-n 127.0.0.1:3979#1`
  无窗口客户端），进程能起来（服务器常驻 ~900 MB），但专用服务器的控制台输出不落 stdout、
  客户端也无日志产出，**无法确认客户端是否真正加入**，30~35 秒内没有新 `desync-*.log`。
  这个"没复现"不能当作修复证据（基线组同样没复现）。⇒ 需要玩家在真机上用同一份存档重跑回环。

### 7.6 复测判据（交给玩家）

1. 用 `desync-server-20261206T170846Z.sav` 开服，客户端加入：
   修复前 10 tick 内必炸（现场 6/6），修复后应**不再产生新的 `desync-*.log`**。
2. 若仍炸，看报告里的 `session: seam=... waiter_purged=...`：
   两端数字必须相等，且 `waiter_purged veh=` 列表逐行相同。
3. 崩溃 A 的判据：联机中删除/崩溃清理车辆、车库拖拽、解挂后不再出现
   `vehicle.cpp:4812` 的 `C0000005 write, addr 0x68`。
4. 崩溃 B：若仍出现 `lz_encoder_mf.c` 栈，说明还有第二条内存破坏路径，需另开一轮。

### 7.7 最终构建（清理注释后）

- 去掉 `R3RPruneStaleCoupleSessionRows()` 里已空的 lambda，重编：
  `[2/3] train_cmd.cpp.obj → [3/3] Linking`、`RC=0`、**0 warning**。
- 产物：`src\train_cmd.cpp` 01:38:33 / `src\order_cmd.cpp` 01:31:52 →
  `build\openttd.exe` **2026-12-07 01:41:19 / 53,368,320 B**；`read_lints` 0 条。
- 发布树（`build-release\`）**未编**，仍停在 v1.0.9 发行版（不含本轮 KI-759/KI-761）。
