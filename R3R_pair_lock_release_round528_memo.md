# R3R 第 528 轮：配对锁（KI-182 pair lock）的销毁场景补齐 —— 临时分析报告

- 轮次：第 528 轮（2026-11-29）
- 输入：玩家报告（原文要点）
  > 以列车挂接为特色的 OpenTTD R3R 补丁包存在所谓的"配对锁"机制，但目前来看配对锁的销毁有很多场景完全没有考虑到。我目前能够预想到但是没做到的场景有：
  > 1，配对双方任意一方退出挂接预备状态（即 order_type 变更）。
  > 2，配对双方任意一方任意一方变更启停状态为"停止"。
  > 3，配对双方任意一方的 train 对象被销毁（卖出或撞毁）。
- 本轮目标：把上述三类事件的锁销毁补上，并顺带把同类"链头身份被改动"的场景查一遍。

---

## 一、机制现状（取证锚点）

### 1.1 锁的存储

`src\vehicle_base.h:449-468`（注释 + 两个字段）：

```
VehicleID r3r_couple_target    = Invalid();  // 主动侧（执行 GOTO_COUPLE 的机车链头）记住"我要挂谁"
VehicleID r3r_couple_requester = Invalid();  // 被动侧（WAIT_COUPLE 等待车底链头）记住"谁锁了我"
```

- 注释明写：两者 **NOSAVE**；"stale value is always recognised by the two-sided check (the counterpart must point back)"。
- 存储粒度 = **链头**（两个字段只在链头有意义；配对建立时 `R3RPairCoupleTargets()` 用 `First()` 归一）。

### 1.2 锁的建立与判定

- `src\couple_group.cpp:526-541` `R3RPairCoupleTargets(coupler, target)`：先 `R3RUnpairCoupleTargets()` 两侧，再互相写索引。
- `src\couple_group.cpp:491-498` `R3RCouplePairMatches()`：双向回指才算匹配。
- `src\couple_group.cpp:500-516` `R3RGetCouplePairPartner()`：任一半 → 解析对端；对端必须仍是指向自己的链头。
- `src\couple_group.cpp:518-524` `R3RHasCouplePair()`：**只看自己两字段是否非 Invalid，不验证对端存活** —— 本轮风险点之一。
- `src\couple_group.cpp:543-558` `R3RUnpairCoupleTargets()`：清自己两半 + 对端回指自己的那一半。
- 只有 `R3RCoupleAllowed()`（`couple_group.cpp:560-571`）把 pair 当作硬闸门（寻路终点 / 回溯安全 / 到达闸门都走它）。

### 1.3 现在仅有的销毁点（全部在 `src\train_cmd.cpp`）

| 位置 | 场景 |
|---|---|
| `:9686-9687` | 解挂拆链（Decouple）后两半都清 |
| `:11652-11653` | 挂接成功（Couple 提交点）后两半都清 |
| `:12493-12510` | `R3REnsureCouplePair()` 里"本链订单已不是 GOTO_COUPLE"→ 仅主动侧清；被动侧**只在对端已消失时**清自己那半 |
| `:12550` | `R3REnsureCouplePair()` 稳态检查（对端不再是合法目标 / 对端 Stopped / 组或目的地不合）→ 清 |
| `:13405` | GOTO_COUPLE 已到目的地但找不到候选（parked-wait 心跳）→ 清 |
| `:13470` | 提交失败次数达上限 → 清 |

### 1.4 维护函数的调用时机（关键缺口）

`src\train_cmd.cpp:20490-20530`：

```
TrainDispatchHandler(consist);
if (!r3r_pending_depot_couple && consist->vehstatus.Test(VehState::Stopped) && consist->cur_speed == 0) {
    return true;                       // ← :20508 停驶早退
}
R3RSkipCoupleOrdersForRealArtic(consist);
R3REnsureCouplePair(consist);          // ← :20527 唯一的常规维护点
```

⇒ **被玩家停止的列车根本不进配对维护**。这是场景 2 的直接成因，也让场景 1/3 在"停着的那一方"身上永远不被发现。

---

## 二、逐场景缺口

### A. 任一方退出挂接预备状态（order_type 变更）

现有覆盖：
- 主动侧：`R3REnsureCouplePair()` 在 `!current_order.IsType(OT_GOTO_COUPLE)` 时清（`:12493-12495`）。
- 被动侧：**不清**。`:12496-12504` 明确只在对端已消失时清自己那半（第 310 轮修"抖动"时故意保留），对端仍活着时 `r3r_couple_requester` 一直保留。

缺口：
1. 被动侧（WAIT_COUPLE 车底）订单被改掉（改成 GOTO_DEPOT / 跳过 / 删单 / 批量改类型）后，若主动侧此刻**停着**或**在库里**（都不跑 `R3REnsureCouplePair`），锁永久悬挂：
   - 该车底 `R3RGetCouplePairPartner()` 仍返回主动机车 ⇒ 扫描里 `locker != nullptr`，别的机车无法接手（`train_cmd.cpp:12605-12608` 的"先到先得"）；
   - 该车底 `R3RHasCouplePair()` 恒 true。
2. 主动侧订单被改掉但车停着：同样不进维护，锁不释放（且 `_r3r_pair_verdict` / `_r3r_pair_scan_tick` 缓存也不失效）。
3. 命令层没有即时销毁：`CmdSkipToOrder`（`order_cmd.cpp:2214` 直接 `current_order.Free()`）、`CmdDeleteOrder`（删当前单只改索引，不刷新 `current_order`）、批量/群改类型等都不碰锁。

### B. 任一方变更为"停止"（VehState::Stopped）

- `R3RCanCoupleNow()`（`train_cmd.cpp:12348-12351`）会把 `active-stopped` / `target-stopped` 拒掉，**但拒掉的是"挂接"，不是"锁"**。
- 稳态检查 `:12540-12542` 只要求 **对端** 没停；本车停了就永远走不到这一行（`:20508` 早退）。
- ⇒ 玩家按"停止"把正在接近的机车停下：机车保留 `r3r_couple_target`，等待车底保留 `r3r_couple_requester`；车底被永久占位，除非机车重新启动或另一条路径碰巧清掉。
- 反向亦同：玩家停止等待车底，机车若此刻停着/在库，锁也不释放。
- 注意：`VehState::Stopped` 同时被 R3R 自己的停车工具使用（`r3r_parked`、库内待挂 `r3r_pending_depot_couple`、`:17391` 等）。**不能用"看到 Stopped 就清锁"** 做全局判据，否则库内挂接流程（`:20580-20595` 临时清 Stopped 再 EnsurePair）会被每 tick 打断。因此本场景只在**玩家命令**这一入口处置。

### C. 任一方 train 对象被销毁（卖出 / 撞毁）

- 卖车：`CmdSellRailWagon()`（`train_cmd.cpp:4626`）→ `ArrangeTrains()` 拆链 → Execute 分支末尾 `delete sell_head;`（`:4718`）。全程无 `R3RUnpairCoupleTargets`。若被卖掉的正是持有锁的链头，对端留下一个指向"已销毁对象"的索引。
- 撞毁：`Train::Crash()`（`:18262`）/ `TrainCrashed()`（`:18298`）/ `TrainsCrashed()`（`:18319`）全程无解锁。撞毁后对象还会残留一段时间（`VehState::Crashed`），期间对端可能继续按"锁还在"行动。
- 破产 / 公司移除：`src\economy.cpp:477` 的 `delete v`；`src\vehicle.cpp:1289 ~Vehicle()` 递归删除整链 —— 无解锁。
- 失效性：`R3RResolveCouplePairHalf()`（`couple_group.cpp:481-489`）在索引失效或不再是链头时返回 nullptr，所以"对端真死"会让 `R3RGetCouplePairPartner()` 变空、寻路/到达闸门自然失效；**但**：
  1. 自己那一半字段仍非 Invalid ⇒ `R3RHasCouplePair()` 恒 true（`:15877` 的 `pair_ready` 用它放行"行驶中保持现状"、`R3RIsParkedWaiting` 等读它）；
  2. `_r3r_pair_verdict` / `_r3r_pair_scan_tick` / `_r3r_couple_enter_tick` 三个缓存不失效；
  3. `VehicleID` 是无代号的 `PoolID`（`src\core\pool_id_type.hpp:50-94`，`IsValidID` 只查槽位未释放，`src\core\pool_type.hpp:162`），索引复用后旧锁可能解析到一个**新** train 对象（双向回指检查通常能挡住，但前提是对端还在跑维护）。

### D. 额外发现（玩家未列，但同族）：车库拖动改链头

`CmdMoveRailVehicle()`（`train_cmd.cpp:4300` 起）经 `ArrangeTrains()` 改链头身份，只调用 `R3RSyncChainAfterDepotEdit()`（`:4561-4562`），**不碰配对锁**。若被拖动/拼接的是持锁链头，留下同类悬挂。本轮先登记，是否同轮修见 §四 Q-528-2。

---

## 三、修法设计（已落地）

### 3.1 新增统一释放原语

`src\couple_group.h` 声明、`src\train_cmd.cpp` 实现（三个缓存表都在 train_cmd.cpp）：

```
void R3RReleaseCouplePair(Train *v, const char *why);
```

语义：
1. 归一化到 `Train::From(v->First())`；
2. 无锁直接返回（低频路径，零稳态开销）；
3. 记录对端指针（用于清缓存），`R3RUnpairCoupleTargets(head)` 清两半；
4. 清 `_r3r_pair_scan_tick` / `_r3r_pair_verdict`（本链 + 对端），让下一次扫描立刻重来、不让旧结论继续放行；
5. 清 `_r3r_couple_enter_tick`（**只清本链**：对端若是仍在执行 GOTO_COUPLE 的机车，它的"先到先得"时间戳必须保留，否则会被后来者抢锁）；
6. 本分支已无探针体系（2026-11-27 物理剥离），**不加日志**；`why` 参数保留给未来诊断/回溯用（见 §3.5）。

### 3.2 场景 A：每 tick 的"订单预备态"不变量（含停驶列车）

在 `TrainLocoHandler()` 的 `TrainDispatchHandler()` 之后、**`:20508` 停驶早退之前**插入：

```
R3RValidateCouplePairOrderState(consist);   // 仅当本链持锁才做事
```

判据（不读 `current_order`，避免 OT_NOTHING 瞬态误伤）：

```
持锁 && 不满足"角色匹配" ⇒ R3RReleaseCouplePair(consist, "order-changed")
角色匹配 = (持主动半 r3r_couple_target && 当前索引处订单是 OT_GOTO_COUPLE)
        || (持被动半 r3r_couple_requester && 当前索引处订单是 OT_WAIT_COUPLE)
```

用"角色"而不是"类型属于 {GOTO_COUPLE, WAIT_COUPLE}"：否则等待车底把订单从 WAIT_COUPLE 改成 GOTO_COUPLE（它现在想去挂别人了）仍算"预备态"，锁不会销毁。

- 用"订单表里当前索引处的那条"而不是 `current_order` 副本：玩家跳单/删单/批量改类型后，索引与订单表**当 tick 就是最新的**，而 `current_order` 可能还停留在旧副本（尤其停驶列车不跑 `ProcessOrders`）。
- `GetOrder()` 越界返回 nullptr（`vehicle_base.h:1219-1223`），无需额外守卫。
- 该检查天然覆盖主动侧与被动侧，也覆盖"停着的被动方订单被改"这一现有 `R3REnsureCouplePair()` 故意不处理的分支。
- 放在停驶早退之前：停驶列车也要被清（这正是场景 1+2 的组合漏洞）。

### 3.3 场景 B：玩家启停命令入口

`src\vehicle_cmd.cpp` `CmdStartStopVehicle()` 的 Execute 分支、`v->vehstatus.Flip(VehState::Stopped)`（`:1341`）之后：

```
if (v->type == VehicleType::Train && v->vehstatus.Test(VehState::Stopped)) {
    R3RReleaseCouplePair(Train::From(v), "stopped");
}
```

- 只管**玩家命令**，不碰 R3R 自己的停车（`r3r_parked` / `r3r_pending_depot_couple`），避免打断库内挂接。
- 启动（解除停止）不释放：锁已在上一次停止时销毁，重新扫描即可。

### 3.4 场景 C：销毁

1. **卖车**：`CmdSellRailWagon()` Execute 分支、`delete sell_head;`（`:4718`）之前：若原链头 `first` 不在幸存链上（`new_head != first`），`R3RReleaseCouplePair(first, "sold")`。这样卖掉持锁链头时同时清掉对端回指；卖掉尾部车厢（链头幸存）不动锁。
2. **撞毁**：`Train::Crash()`（`:18262`）开头 `R3RReleaseCouplePair(this, "crashed")`；`TrainsCrashed()` 两列车都会各自走到。
3. **任意销毁兜底**：`Vehicle::~Vehicle()`（`vehicle.cpp:1289`）在 `CleaningPool()` 早退之后、且仅当 `this->type == Train && this->Previous() == nullptr`（链头）时释放。覆盖破产 / 公司移除 / 任何 `delete`。
   - **必须只对链头做**：析构是"头 → next"递归，非链头的 `previous` 指向已析构对象，`First()` 会解引用悬空内存。
   - `CleaningPool()` 时直接跳过（状态本来就要丢弃）。

### 3.5 日志

**无。** 2026-11-27 的发布准备轮已把 `R3RDbgWrite` / `R3RDbgEdge` / `R3R_PROBES` 物理删除（见 `R3R_release_probe_strip_20261127_memo.md`），本轮不重新引入日志设施。`R3RReleaseCouplePair()` 保留 `why` 形参并在实现里 `(void)why;`，只为将来若要加诊断时不必改全部调用点；`why` 取固定字面量（`order-changed` / `stopped` / `sold` / `crashed` / `destroyed`）。

---

## 四、待玩家拍板 / 未确认

- **Q-528-1（场景 B 的边界）**：玩家"停止"正在挂接中的一方 ⇒ 本轮按玩家口径**销毁锁**。这意味着重新启动后要重新扫描、且目标可能已被别人锁走。若玩家希望"停止=暂停会合、锁保留"，请撤回此项（改动只在 `CmdStartStopVehicle` 一处）。
- **Q-528-2（场景 D）**：车库拖动改链头是否同轮一并销毁锁？本轮倾向"是"（与卖出同族：链头身份变了），但玩家未列，先登记。
- **U-528-1**：`Vehicle::~Vehicle` 兜底在"两列车同 tick 先后析构"时，第一列已清两半，第二列无锁可清 —— 预期无副作用，未实测。
- **U-528-2**：`_r3r_couple_enter_tick` 只清本链的取舍：若被销毁/改单的是**被动方**，主动机车的"先到先得"时间戳保留是否正确？倾向正确（机车仍在同一 GOTO_COUPLE 事件里），待复测。
- **U-528-3**：场景 A 用"当前索引处的订单"判据后，读档瞬间 `cur_real_order_index` 与订单表若不一致（R3R 已有 `R3RRefreshOrderBookmark` 等修）会不会误清一次锁？最坏影响 = 多一次重扫，断言不会有。

## 五、复测判据

1. 机车 GOTO_COUPLE 接近中，玩家把**等待车底**的订单改成别的类型 ⇒ 该车底下一刻可被另一台机车锁走并挂上（此前会永远显示"已被占"）。
2. 同上，但把**机车**订单跳过 / 删除 / 批量改类型 ⇒ 等待车底同样立刻可被别人接手（包括机车处于**停止**状态的组合）。
3. 机车接近中玩家按"停止" ⇒ 等待车底不再被该机车占位，可被另一台机车接手；机车重新启动时会重新扫描配锁。
4. 卖掉持锁链头 ⇒ 对端 `R3RGetCouplePairPartner()` 立刻为空，不再把已卖车当目标；卖掉非链头的尾部车厢时锁保留、挂接不受影响。
5. 撞毁持锁链头 ⇒ 同 4，且对端不会继续朝撞毁车开去。
6. 破产/公司移除（或任何 `delete`）⇒ 对端半锁归零。
7. 负判据：正常挂接全程行为不变（成功合并仍走既有 `:11652` 的清理）；库内待挂（`r3r_pending_depot_couple`）不得因 Stopped 被判据误清而失效。
8. 负判据：玩家只是**添加/移动**订单（当前执行的订单类型未变）时不得解锁。

## 六、构建自证（2026-11-29）

- 本机 `C:` 剩余 **0 字节**，`Edit` 工具的 checkpoint 备份写失败（`ENOSPC`，与第 526 轮备忘 §6.6 同一问题）。本轮全部改动改用 Python 脚本直接写 UTF-8（无 BOM）文件；`couple_group.h` 是 CRLF、其余文件是 LF，脚本按文件原样保留换行。
- `couple_group.h` 的新声明触发 20 个 TU 重编 + 链接：`[21/21] Linking CXX executable openttd.exe`，`EXIT_CODE=0`，`error C / warning C / FAILED:` 计数 **0**。
- 时间戳：`src\train_cmd.cpp.obj` 11:15:33（12 470 260 B）、`src\vehicle_cmd.cpp.obj` 11:15:44、`src\vehicle.cpp.obj` 11:15:48 → `build\openttd.exe` **2026-11-29 11:17:37，53 302 784 B**。之后按"半锁角色"细化 A 判据，第二次只重编 `train_cmd.cpp`（`[3/3] Linking`，`EXIT_CODE=0`）：obj 11:20:42（12 470 532 B）→ exe **11:22:00（53 302 784 B）**。
- `read_lints`：`src/train_cmd.cpp`、`src/couple_group.h`、`src/vehicle.cpp`、`src/vehicle_cmd.cpp` 全部 0 条。
- 命令：手工设 `INCLUDE`/`LIB`/`PATH`（MSVC 14.51.36231 + Windows SDK 10.0.26100.0）后 `ninja -C build -j2 openttd.exe`，输出重定向到 `build\R3R_inc528.log`，`build\R3R_inc528.done` = `EXIT_CODE=0`（沿用第 526 轮 §6.4 的手工法，`R3R_fullbuild.cmd` 的 `reg.exe` 初始化会被本机安全策略拦截）。
- `build-release` 未编（按既定口径，发布版只在玩家明确要求时编）。

## 七、边界与后续

- GOTO_COUPLE 改成另一个 GOTO_COUPLE（目的地变更、类型不变）时，停驶期间不释放；重新启动后由 `R3REnsureCouplePair()` 的稳态检查在同一 tick 丢弃并重扫。玩家口径只要求 `order_type` 变更，未扩判据。
- Q-528-2（车库拖动改链头）未做：`CmdMoveRailVehicle()` 仍只调 `R3RSyncChainAfterDepotEdit()`。风险较低（旧链头不再是链头时 `R3RResolveCouplePairHalf()` 自然解析为空），但字段会残留，等玩家拍板。
- C 盘空间：本轮结束时仍为 0 字节可用，需玩家清理，否则带 checkpoint 的编辑工具会持续失败。
