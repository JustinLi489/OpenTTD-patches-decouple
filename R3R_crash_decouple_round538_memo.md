# 第 538 轮：v1.0.9 动态测试产出的崩溃与不同步（2026-12-05 起）

## 一、输入

玩家 2026-12-05 报告：执行了动态测试，产出新的不同步/崩溃日志。全部由 **R3R-v1.0.9**
（本轮刚发布的版本，`R3R_PROBES_DEFAULT=0`）产出。

| 文件 | 本地时间 | 类型 | 游戏日期 | 载入后 tick |
|---|---|---|---|---|
| `crash-20261204T153209Z` | 23:32 | 崩溃 | 1920-02-19 | 53870 |
| `crash-20261204T154654Z` | 23:46 | 崩溃 | 1920-02-24 | — |
| `crash-20261204T154802Z` | 23:48 | 崩溃 | 1920-02-24 | — |
| `desync-server-20261204T153920Z` | 23:39 | 不同步 | — | — |
| `desync-server-20261204T155210Z` | 23:52 | 不同步 | — | — |
| `desync-server-20261204T155538Z` | 23:55 | 不同步 | — | — |
| `desync-server-20261204T164852Z` | 00:48 | 不同步 | — | — |

## 二、崩溃（三份完全同源）

三份的 `Crash reason` 与栈**逐字相同** ⇒ 同一个确定性 bug，可复现三次：

```
Exception:  C0000005
Fault type: 0 (read)
Fault addr: FFFFFFFFFFFFFFFF      ← 读地址 -1
Message:    <none>                ← 不是断言，是硬崩溃

[00] GetFreeUnitNumber + 93      (src/vehicle.cpp:3125)
[01] NormaliseTrainHead + 348    (src/train_cmd.cpp:4286)
[02] DecoupleTrain + 1706        (src/train_cmd.cpp:9735)
[03] TrainLocoHandler lambda_1   (src/train_cmd.cpp:22034)
[04] TrainLocoHandler            (src/train_cmd.cpp:22119)
[05] Train::Tick                 (src/train_cmd.cpp:22634)
```

**关键点**：
- `Message: <none>` ⇒ **不是** `dbg_assert`，是真正的访问违例（读 `0xFFFFFFFFFFFFFFFF`）。
  也就是说：即使 `WITH_ASSERT` 开着，这条路径也**不会**被断言拦住，只会在
  release/内测版上直接崩。
- 现场车辆：`CallVehicleTicks: veh: 3: (Train 2, ... trk: 0x02, Station)` ——
  一辆停在**车站**上的列车（`trk: 0x02` = TRACK_X，不是库内）。
- 上一次同步记录：`VEH_LOAD_UNLOAD`。

## 三、待验证

- V-1：`GetFreeUnitNumber` 为何读到 -1 —— 见下文取证。
- V-2：为什么在**车站**解挂会走 `NormaliseTrainHead` → `GetFreeUnitNumber`。
- V-3：`R3R_PROBES=1` 但 `R3R_PROBES_DEFAULT=0` —— 需确认这是否等于"探针实际开着"，
  以及发布包是否因此与设计不符（待查 `R3R_PROBES` 的定义方式）。

## 四、崩溃根因（已确认）：tick 里调用了只许在命令上下文用的 `GetFreeUnitNumber()`

### 4.1 完整链条

```
TrainLocoHandler (train_cmd.cpp:22119)
  └─ lambda_1 (:22034)            ← DECOUPLE 订单在【车站】执行
      └─ DecoupleTrain(consist, true) (:9735)
          └─ NormaliseTrainHead(u)  (:9735 处，对解出的那一半)
              └─ :4286
                  head->unitnumber = Company::Get(head->owner)->freeunits[head->type]
                                          .UseID(GetFreeUnitNumber(VehicleType::Train));
                      └─ GetFreeUnitNumber (vehicle.cpp:3124-3125)
                          const Company *c = Company::Get(_current_company);
                          if (c->group_all[type].num_vehicle >= max_veh)   ← 崩在这里
```

### 4.2 为什么 `c` 是空的

`GetFreeUnitNumber()` 读的是**全局 `_current_company`**，不是 `head->owner`：

```cpp
// src/vehicle.cpp:3124
const Company *c = Company::Get(_current_company);
if (c->group_all[type].num_vehicle >= max_veh) return UINT16_MAX;   // :3125 ← 崩
```

而 `_current_company` **只在命令执行期有效**。OpenTTD 自己在 tick 里需要它时都会临时保存/恢复：

```cpp
// src/vehicle.cpp:1951
AutoRestoreBackup cur_company(_current_company, AutoRestoreBackupNoNewValueTag{});
...
_current_company = front->owner;
```

tick 期间它停在 `COMPANY_SPECTATOR`（255）/ 无效值 ⇒ `Company::Get(255)` 越界返回
`nullptr` ⇒ `c->group_all[...]` 空指针解引用。

**汇编旁证**（`Bytes at instruction pointer`）：
`42 0F B7 84 00 48 1F 00 00` = `movzx eax, word ptr [rax+rcx+0x1F48]`，
崩时 `RAX: 0000000000000000`（即 `c == nullptr`）、`RCX: 0x10`。
⇒ 读 `c->group_all[type].num_vehicle` 时 `c` 为 0，与推断一致。

### 4.3 为什么 `Message: <none>`

这是**纯空指针解引用**，不是 `dbg_assert`。所以 `WITH_ASSERT` 也拦不住 ——
12 份旧日志里那种"断言"形态在这里不出现，直接崩进程。

### 4.4 为什么以前没崩

上游这条路径只从命令里跑（`CmdMoveRailVehicle` 等），那时 `_current_company` 是
正在下命令的公司，`Company::Get` 合法。**R3R 的 `DECOUPLE` 订单让 `DecoupleTrain()`
从 `TrainLocoHandler()`（tick）被调用**，于是踩上这个前提。

进一步条件：`head->unitnumber == 0`。有号时 `:4285` 直接早退。
`R3RRestoreUnitNumber()` 经核对**只会恢复、不会置 0**（`:4224-4250`），
所以是解出的那一半**本来就没有号**（纯车底 / 无号链头）。

### 4.5 修法

把 `:4286` 改成**按 `head->owner` 取号池**，与 R3R 自己在
`R3RSyncChainAfterDepotEdit()` 里早已采用的口径一致（那里的注释明确写着
"`GetFreeUnitNumber()` must not be used because it reads the global `_current_company`,
which is meaningless while a vehicle is being ticked"）：

```cpp
Company *const c = Company::GetIfValid(head->owner);
if (c != nullptr && c->group_all[head->type].num_vehicle < 上限) {
    const uint16_t n = c->freeunits[head->type].NextID();
    if (n != UINT16_MAX) head->unitnumber = c->freeunits[head->type].UseID(n);
}
```

要点：
- 用 `head->owner`，**不碰 `_current_company`**；
- 保留 `GetFreeUnitNumber()` 原本的两道检查（公司车辆上限、号池满）；
- 公司无效时**不发号**（宁可暂时无号，也不要崩）。

## 五、根因收口：R3R 自己写下了一个 tick 不安全的"兜底"

`DecoupleTrain()` 里有一段（`train_cmd.cpp:9356-9384`）已经**明确知道**这个坑：

```cpp
/* ... allocate it from the formation's OWN company pool (u->owner),
 * NOT via GetFreeUnitNumber() which reads the global _current_company
 * (invalid during vehicle ticks → crash). */
...
if (u->unitnumber == 0 && u->unitnumber_backup == 0) {
    u->unitnumber = Company::Get(u->owner)->freeunits[VehicleType::Train].NextID();
    if (u->unitnumber != UINT16_MAX) ...UseID(u->unitnumber);
}
```

**但紧接着的注释自己写下了崩溃条件**（`:9376-9379`）：

> 有备份时留 `unitnumber == 0` 的窗口，让紧随的 settle 或末尾的 `NormaliseTrainHead(u)`
> 去取回；**万一两条路都没取到，`NormaliseTrainHead()` 的兜底仍会发一个合法新号。**

而 `NormaliseTrainHead()` 的这个"兜底"（`:4286`）恰恰就是
`GetFreeUnitNumber()` —— 即上面注释刚说过"不能用"的那个函数。

⇒ **根因确定**：`DecoupleTrain()` 从 tick 调用 `NormaliseTrainHead()`，
而后者在 `unitnumber == 0` 时走 `GetFreeUnitNumber()` ⇒
`Company::Get(_current_company)` 越界返回 nullptr ⇒ 空指针解引用崩溃。

> 这也解释了为什么三份崩溃的栈完全一致：只要有一列车在**车站**执行 DECOUPLE、
> 解出的那一半既无号也无备份（`R3RRestoreUnitNumber()` 不会置 0，见 `:4224`），
> 就必然走到这条兜底。

## 六、四份不同步的分类（初步）

四份都是 R3R-v1.0.9 / 同一 build（`Dec 4 2026 18:11:35`），**客户端与服务端版本一致**，
日志有效。

| 日志 | 子帧 | 载入后 tick | 段行（服务端/客户端） | 主要差异 |
|---|---|---|---|---|
| `153920` | FRAME_DONE | 805 | 4/4 **一致** | veh 1,2 `tile` 差 1；**veh 87 `pri` 1↔2、veh 88 `pri` 2↔1** |
| `155210` | FRAME_DONE | 4836 | 3/3 但内容互换 | 服务端 `seg2 orders=4, seg3=0`；客户端 `seg2 orders=0, seg3=5` ⇒ **表已换主** |
| `155538` | FRAME_DONE | 6499 | 3/1 | 客户端**整个丢了 seg 2、3**；带状态车辆 70→33 |
| `164852` | VEH_TRAIN | **11** | 5/5 **一致** | 8 辆车 `tile` 差 1，R3R 字段全同 |

**读法**：
- `153920` / `155210` 是**优先级/段归属**分歧（`pri` 互换、`orders` 换主），
  属"控制段归属"这一族，与旧 `165205` 同源，**尚未定位**。
- `164852` 段行一致、R3R 字段一致，只有 `tile` 差 1 且 `VEH_TRAIN` 失配 ⇒
  **读档后 11 tick 就分叉**，但**不是** KI-725 那种段丢失（我的修复生效了）。
  这是**另一条读档后分叉路径**，尚未定位。
- `155538` 客户端丢段 —— 形态像 KI-725，但同一 build 下 KI-725 已修，
  需单独确认；可能是另一条丢段路径。
- **注意**：`tile` 差 1 也可能只是"两端快照不在同一 tick"的取样假象，
  不能直接当根因；`pri` 互换则不受取样时间影响，是硬证据。

## 七、修法（已实现，内测树已编译）

`src\train_cmd.cpp` `NormaliseTrainHead()` 末段（原 `:4285-4286`）改为按 `head->owner` 取号池：

- 用 `Company::GetIfValid(head->owner)`，**不再碰 `_current_company`**；
- 保留 `GetFreeUnitNumber()` 原有的两道检查：公司车辆上限（按 `head->type` 选
  `max_trains/max_roadveh/max_ships/max_aircraft`）与号池满（`NextID() == UINT16_MAX`）；
- 公司无效时**不发号**（`unitnumber` 保持 0），而不是解引用空指针。

与 `DecoupleTrain()`（`:9356-9384`）里早已存在的安全写法完全同款，也与
`R3RSyncChainAfterDepotEdit()`（`:8362` 起注释）的口径一致。

编译：`[2/3] train_cmd.cpp.obj` → `[3/3] Linking`，`RC=0`，`error C`/`warning C` **0**。
（中途一次真实错误：`UseID()` 非 const，`const Company *` 不成立 → C2662，改为
`Company *const` 后通过。）

### 7.1 池的越界语义（补充确认，支撑根因）

`Pool::Get(Tid)`（`core/pool_type.hpp:402-405`）**不做边界检查**，其前置条件是
`index < first_unused`；越界时 `PoolBase::Get()`（`:152-155`）直接
`Tops::GetPtr(GetRaw(index))` —— 读 `m_items[255]` 的越界内存。
本崩溃 `RAX = 0` 说明那次越界读到的东西被解成了 `nullptr`，于是
`c->group_all[VehicleType::Train].num_vehicle`（偏移 0x1F48）空指针解引用。

## 八、验证：**未能运行期复现，修法属"按因修"而非"按证修"**

诚实记录：

1. 用**未修复**的 `build-release\openttd.exe`（v1.0.9）加载
   `crash-20261204T153209Z.sav`，运行 70 秒**没有崩溃**，也没有新 `crash-*.log`。
2. 用**已修复**的内测版加载同一存档，运行 110 秒同样不崩。
3. 尝试用控制台 `save` 证明模拟在推进 —— `save` 未产出文件（stdin 管道下
   专用服务器没有处理该命令），因此这条不能作为"游戏确实在跑"的证据。
4. 尝试 `wmic` 取 CPU 时间 —— **被安全策略拦截**（WMIC 在黑名单），未绕过。

⇒ **该存档不重现这个崩溃**（很可能是因为存档里那次 DECOUPLE 已经走完，
重新载入不会重放同一次解挂）。所以"修复有效"目前只有**代码依据**：
移除了唯一的 `_current_company` 依赖，且该依赖在 tick 上下文必然无意义。

**没有做的**：
- 无法构造"车站解挂 + 解出半无号无备份"的现场来正面复现（需要 GUI 操作）。
- 双端实测。

## 九、结论

- 崩溃根因：**确定**（栈 + 汇编 + 代码注释三证一致）。
- 崩溃修法：**已实现、已编译**；运行期验证**未达成**（存档不重现）。
- 四份不同步：**均未定位**，详见 §六；其中 `153920` 的 `pri` 互换是硬证据，
  `164852` 的"读档后 11 tick 分叉 + 段行一致"说明存在**第二条读档分叉路径**。

### 9.1 补充：`155538` 的"客户端丢段"不是报告截断

客户端段共 555 行、以 `*** End of OpenTTD Multiplayer Client Desync Report ***` 收尾，
`veh=` 行 33 条、`seg id=` 只有 1 条，**且没有 `... N more` 行** ⇒
总数量就是 33。服务端 60 条 + `... 10 more` = 70，段行 3 条。

⇒ 客户端**确实**少了 37 辆车的非默认 R3R 状态（段 ID / 优先级 / 借用 / 书签），
不是取样截断。这条与 KI-725 同形态但发生在已修复的 v1.0.9 上，
说明**还有第二条丢段路径**，尚未定位。

### 9.2 补充：后台验证任务的最终读数（2026-12-05 01:32）

后台任务 `ZeLrFS` 结束（退出码 0，`failed` 状态只因最后 `ls` 找不到文件）：

```
--- 结果 ---
ls: cannot access '.../save/r3r_fix_probe.sav': No such file or directory
```

三条读数：

1. **控制台 `save` 经 stdin 管道未被处理** ⇒ 这条"证明模拟在推进"的路径作废，
   与 §八第 3 点一致。`-D` 模式下 stdin 不接到控制台。
2. **已修复的内测版在这份崩溃存档上连续运行了 6 分 23 秒**（`Duration: 6m 23s`），
   期间**没有**产出新的 `crash-*.log`。这比 §八 里 110 秒的读数更有分量，
   但**仍然不能证明修复有效** —— 因为同一份存档在**未修复**的 v1.0.9 上也没崩
   （§八第 1 点，70 秒），说明该存档本就不重现。
3. 任务以 `taskkill` 结束，不是崩溃退出。

⇒ 结论不变：**该存档不重现此崩溃**；修复仍只有代码依据。要正面验证，需要在 GUI 里
构造"车站解挂出一列车底、且它 `unitnumber == 0 && unitnumber_backup == 0`"，
沙箱无法完成 —— 这一条留给玩家侧复测。

## 十、玩家实机复测确认（2026-12-05）

玩家原话：

> 「经过我实测，崩溃已经消失。这是否意味着今天产生的所有日志代表的问题全部已经修复？」

**记录**：KI-736（车站解挂 → `GetFreeUnitNumber()` 读全局 `_current_company` → 空指针）
**经玩家实机复测确认消失**。这是该修复的**第一条运行期证据**，
补上了 §八/§九 里"只有代码依据、没有正面复现"的缺口。

⇒ KI-736 状态从"已修（运行期未复现）"升级为"**已修并经实机验证**"。

**但这只覆盖 3 份崩溃日志。** 同日产生的 4 份不同步（U-538-A）**一份也没修**，
见 §六 / §九.1 —— 详见下方回答。

## 十一、重大线索：四份不同步**全部**围绕同一组车辆（veh 87/88 + 链 89–115）

横向比对四份日志的差异车号：

| 日志 | 差异车号 | 段行 S / C |
|---|---|---|
| `153920` | 1, 2, **87, 88** | 4 行 / 4 行（一致） |
| `155210` | **87, 88**, 99 | `2:4, 3:0` / `2:0, 3:5` |
| `155538` | **87, 88** | 3 行 / **1 行** |
| `164852` | 31, **87**, 92, 97, 101, 102, 108, 113 | 5 行 / 5 行（一致） |

**veh 87 与 88 在四份里全部出现**；`164852` 的差异车（92/97/101/102/108/113）
与 `155538` 客户端丢失的车辆（89–115）是**同一条编组**。

⇒ 这四份不是四个独立故障，而是**同一条编组上的同一类结构问题在四个时刻的不同表现**。

### 11.1 `155538` 的形态最完整

客户端丢失的车辆是 **89–115 一整段连续区间**（27 辆），服务端把它们分成两段：

- 服务端 `seg=3`：89–98、101–115（25 辆）
- 服务端 `seg=2`：99、100（2 辆）

⇒ 客户端上这**整条编组只剩一个段**（段行从 3 减到 1），
即"多段链被收敛成单段"——正是 `R3RSyncSegmentIds()` 在 `segs.size() < 2` 时的清理形态。
但**只发生在客户端**，服务端没有。

### 11.2 与 KI-725 的区别（关键）

KI-725 是**读档时**收敛，会立刻失配（旧日志 5–15 tick）。
而 `155538` 是载入后 **6499 tick** 才失配 ⇒ **不是读档路径**，
是**运行期**某一端把这条链收敛成了单段。

⇒ 存在一条**运行期**路径，能让其中一端认为该链只有一段。
候选方向（未验证）：
- `R3RSettleChainSegments()` 的某个运行期调用点（耦合 / 解挂 / 车库编辑），
  在该端看到的 ★ 标记与服务端不同 ⇒ `R3RGetSegmentHeads()` 返回 1 个 ⇒ 清 ID；
- 或该链的 ★ 标记本身在两端不同（`CmdMakeSegment`/`CmdDemoteSegment` 已补 settle，
  但其它改 ★ 的路径未逐一核）。

### 11.3 优先建议

不再把四份当四件事查，而是**盯这条编组**：
玩家若记得对 veh 87/88 那条车做过什么（反复解挂/合链/车库拖动？），
那就是现场入口。这条线索比逐个日志猜要可靠得多。

## 十二、玩家现场回忆（2026-12-05，决定性）

玩家原话：

> 「155538的这次崩溃里面，我似乎是将veh87和veh88合链，而且是车库内设为段之后手动拖动的合链，
> 而非调度命令挂接的合链。同时我注意到手动拖动的合链会导致客户端的不同步，
> 而调度驱使的耦合就不会」

（玩家说的"崩溃"应指该次会话；`155538` 本身是 desync 日志。）

**两条关键断言**：
1. `155538` 现场 = **veh87 + veh88 在车库内合链**，且是**先「设为段」再手动拖拽**，
   **不是**调度命令驱动的挂接。
2. **经验规律**：手动拖动的合链 ⇒ 客户端不同步；调度驱动的耦合 ⇒ 不同步。

### 12.1 这条回忆的价值

它把"四份不同步围绕同一条编组"从**猜测**升级为**有操作入口的现场**：

- `veh 87/88` 在四份日志里全部出现（§十一）⇒ 与玩家回忆的"合链对象"完全吻合；
- 操作类型明确为 **`CmdMoveRailVehicle`（车库拖拽）+ `CmdMakeSegment`（设为段）**，
  而不是 `Couple()`（调度挂接）；
- 并且给出了**可验证的二分**：两条路径中只有手动拖拽那条会分叉
  ⇒ **差异必然在 `CmdMoveRailVehicle` 独有、而 `Couple` 没有的代码里**
  （或反过来：`Couple` 做了、拖拽漏了的某件事）。

### 12.2 已排除的方向

- **不是** `CmdMakeSegment` 漏 settle —— 上一轮 KI-728 已给
  `CmdMakeSegment` / `CmdDemoteSegment` 补了 `R3RSettleAfterSegmentMarkerEdit()`。
  但需注意：本轮日志出自 **v1.0.9**，**已包含** KI-728 ⇒ 说明漏的**不是**这个。
- **不是**读档路径 —— `155538` 载入后 6499 tick 才失配（§11.2）。

### 12.3 待查（本轮重点）

对比两条合链路径，找出**只有拖拽会做/不会做**的那一步：

| 路径 | 入口 | 提交点 |
|---|---|---|
| 调度耦合 | `Couple(v, u)`（`:12274` 打 ★，`:12367` settle） | `R3RSettleChainSegments(v, "couple")` |
| **手动拖拽** | `CmdMoveRailVehicle`（`:4592` 打 ★/⊗） | `R3RSyncChainAfterDepotEdit(src_head)` + `(dst_head)`（`:4603/4604`） |

已知两者的结构性差异候选：
1. `Couple()` 会走 `R3RBeginBorrow()` 停位（`orders_backup_*`），拖拽走 `DEPOT-PARK` 块；
2. 拖拽对 **两条链**（src/dst）各 settle 一次，`Couple` 只对合并后的单链一次；
3. 拖拽路径有 `r3r_parked` 清理与号/名取回块（`:8255` 起），`Couple` 没有；
4. `Couple` 在 `:12367` 之前有 `ConsistChanged(CCF_TRACK)` + lookahead 重建，
   拖拽路径的 `ConsistChanged` 位置不同。

## 十三、两条合链路径的实际差异（按玩家二分法核查）

### 13.1 调用集合对比

`Couple()`（`:11781-12479`）调用而**拖拽路径不做**的：

| 调用 | 作用 | 拖拽是否做 |
|---|---|---|
| `R3RSettleLoadingBeforeChainEdit()` | 链编辑前收口装载态 | **否** |
| `R3RReleaseChainReservations()` | 释放旧预留 | **否** |
| `R3RRespaceChainAfterEdit()` | 重排车距 | **否** |
| `R3RUnpairCoupleTargets()` | 解除配对锁 | **否** |
| `R3RClearStaleWaitMarker()` | 清陈旧等待标记 | **否** |
| `R3RMergePriorities()` | 合并优先级 | **否**（拖拽走 DEPOT-PARK + `R3RRenumberPriorities`） |

拖拽独有：`R3RParkTrainGroupID` / `R3RRestoreTrainGroupID` / `R3RReleaseParkedUnitNumber` /
`R3RParkTrainName` / `R3RRestoreTrainName`（经由 `R3RSyncChainAfterDepotEdit`）。

**两条路径都最终走 `R3RSettleChainSegments()`** ⇒ 差异不在"有没有 settle"。

### 13.2 真正的机制疑点：★ 与段 ID 互为输入，且有两个静默提前返回

`R3RSettleChainSegments()` 的顺序是：

```
R3RRefreshOrderBookmarks(only_unset=true)
R3RSyncSegmentIds(chain)       ← 输入 ★，输出 ID
R3RResyncSegmentFronts(chain)  ← 输入 ID，输出 ★   ★★ 反方向
```

**这是一个互相依赖的不动点迭代**，而 `R3RResyncSegmentFronts()` 有两条
**静默提前返回**（`train_cmd.cpp` 对应函数内）：

1. `if (should.empty()) return;` —— 全链 ID 相同时（`should` 只有链头、被
   `should[0] == chain` 删掉后为空）⇒ **直接返回，既不补 ★ 也不回收 ID**；
2. "同一 ID 出现在两个分离 run" 的循环里 `return;` —— **只报告、不写入**。

于是存在这样的状态：**ID 说"3 段"，★ 只有链头一个**。
它在"再 settle 一次"之前是稳定的，因为：
- `R3RSyncSegmentIds()` 用 ★ 数段 ⇒ 数到 1 段 ⇒ 走 `segs.size() < 2` 分支
  ⇒ **清空全部 `r3r_segment_id` 并 `R3RSegmentFree()` 所有旧行**；
- 而 `R3RResyncSegmentFronts()` 拿到的是"同一个 ID"⇒ `should.empty()` ⇒ 返回。

### 13.3 为什么这解释了"两端不同、且 155538 客户端丢 2 行"

- **服务端从不重读存档**，它的内存态就是"ID=3 段、★ 只在链头"这种非不动点状态，
  但**只要不再 settle**，它就自洽地跑下去；
- **客户端读档**后，一旦该链走到任何 settle（车库编辑 / 耦合 / 解挂），
  就会按 §13.2 的路径**一次性清成单段**：`segs.size()<2` ⇒ 清 ID、释放段 2、段 3 的行。
- 现场 `155538`：客户端段行 **3 → 1**，链 89–115 的车全部 `seg=0`
  —— 与这条路径**逐项吻合**。

### 13.4 为什么"手动拖拽合链"更容易触发

拖拽路径**不打 `R3RMergePriorities()`**，而是靠 `R3RRenumberPriorities()` +
DEPOT-PARK 的 `R3RBeginBorrow()` 重建优先级；且它**不做** `R3RUnpairCoupleTargets()`
与 `R3RReleaseChainReservations()`。这些差异让拖拽后的
"★ 集合 / ID 集合 / 优先级" 三者更容易落在**非不动点**上（§13.2 的形态），
而 `Couple()` 因为有 `R3RMergePriorities()` 与更完整的收口，落点更接近不动点。

⇒ **与玩家的经验规律一致**：拖拽容易留非不动点，调度耦合不容易。

### 13.5 结论与下一步

- 根因**性质已明确**：段状态不是"settle 的不动点"，而服务端不需要重算 ⇒
  读档方一重算就分叉。这是 KI-725 / 本轮四份不同步的**共同结构性根因**
  （KI-725 只堵了"读档时主动规范化"那一半，没堵"读档后第一次 settle 会改状态"）。
- **真正的修法方向**（未实施）：让 `R3RSyncSegmentIds()` 在 `segs.size() < 2`
  时**不要无条件清空**，而是保留 ID 并把 ★ 补回到 ID 的 run 起点
  （即让 ID 成为权威、★ 跟随），使 settle 幂等。
  但这会改动段语义，风险高，需要先与玩家确认口径。
- **短期可做**：`R3RResyncSegmentFronts()` 的两条静默 `return` 改为**先补 ★ 再返回**，
  让"ID=3 段 / ★=1 个"这种状态在第一次 settle 就收敛到 3 段，而不是被清成 1 段。

### 13.6 自我更正：§13.2/§13.3 的机制有一处漏洞

§13.2 推断"拖拽当场留下非不动点、客户端读档后一 settle 就清成单段"。
**这个推断与日志事实冲突**：

- `r3r_segment_id` **在校验和里**（`R3RUpdateStateChecksum()` 的车辆块，
  `(idx << 40) ^ (r3r_segment_id << 24) ^ ...`）；
- `155538` 的失配发生在**载入后 6499 tick**，而且失配前 6498 个 tick 校验和一直相同；
- ⇒ **两端在这 6499 个 tick 里 `r3r_segment_id` 完全相同**。

如果拖拽当时就留下"ID=3 段 / ★=1 个"的差异，那一次 commit 之后的第一个
`state checksum` 就会失配，**不会等到 6499 tick**。

⇒ **拖拽当时并没有产生分叉**。§13.2 描述的状态（若存在）是**两端共有**的，
不构成失同步原因。

### 13.7 修正后的准确定位

**真正要解释的是**：在 tick 6499 那一刻，两端输入相同，却有一端的链
89–115 被 settle 成单段、另一端保持 3 段。

tick 期能调用 `R3RSettleChainSegments()` 的只有三处：
- `Couple()`（调度挂接成功）
- `DecoupleTrain()`（DECOUPLE 订单执行）
- （读档 / 命令路径不在 tick 内）

⇒ **分叉点在某次 tick 期的 Couple 或 Decouple**，且**它的判定输入里有一项
不在校验和覆盖范围内**。

**仍未定位**的是那一项输入。已排序的候选（按可疑度）：

1. `R3RGetSegmentHeads()` 读 `IsSegmentFront()` —— 来自 `Train::flags`，
   **已入档**（`vehicle_sl.cpp:1311-1313`）且随车字段入校验和，**排除**；
2. `R3ROrderListHolderInChain()` / `R3RReelectControlSegment()` 读
   `orders` / `orders_backup` / `r3r_orders_borrowed` / `IsR3RFollower()` —— 全部已入档、已入校验和；
3. `R3RSegmentIdHeldElsewhere()` 扫描**其它链**的车 —— 纯读已入档字段，但
   **扫描范围依赖 `Vehicle::Iterate()` 的池顺序**（两端一致），**倾向排除**；
4. `R3RResyncSegmentFronts()` 的两条静默 `return`（§13.2）—— 仍是**真实缺陷**，
   但它的作用是"**该修的不修**"，本身不引入两端差异；
5. **尚未纳入校验和的量**：`OrderList::num_vehicles` / `first_shared`（NOSAVE，
   读档由 `Initialize()` 重建）、以及 5 张"提示/探针"表
   （`_r3r_waiter_nobook_logged` / `_r3r_dispatch_no_slot` / `_r3r_dispatch_empty_notified` /
   `_r3r_couple_fail_news_shown` / `_r3r_couple_depot_news`）。

⇒ **下一步应查第 5 项**：这些量如果被 Couple/Decouple 的判定读到，
就能解释"输入在校验和里全同、但判定结果不同"。

### 13.8 玩家经验规律的另一种解释

"拖拽合链会分叉、调度耦合不会"可能不是**路径差异**，而是**频率差异**：
拖拽合链留下的链更容易在之后进入"多段 + 借用 + 控制段"的复杂态，
从而**更容易触发** §13.7 那个尚未定位的判定分支。这条与 §13.7 不冲突。

### 13.9 本轮排除清单（已定性，不必再查）

| 候选 | 结论 | 证据 |
|---|---|---|
| ★/⊗ 标记读档丢失 | **排除** | ★ 存在 `Train::flags`（`VehicleRailFlag::SegmentFront`），而 `Train::flags` **已入档**：`vehicle_sl.cpp:1311-1313` |
| `OrderList::num_vehicles` 漂移（KI-732） | **确定排除** | `CheckCaches` 遍历**全部**订单表调 `DebugCheckSanity()`（`cachecheck.cpp:620-623`），而该函数同时校验 `first_shared` 环与 `num_vehicles` 计数（`order_cmd.cpp:1052-1075`）。若漂移，desync 时的 CheckCaches 必断言；12+4 份日志里只有 crash 那份触发断言 |
| 5 张"提示/探针"表影响判定 | **排除** | `_r3r_waiter_nobook_logged`（`(void)` 强转）、`_r3r_couple_fail_news_shown`（`find()==end()` 决定是否出新闻）、`_r3r_couple_depot_news`（节流）、`_r3r_dispatch_no_slot`（只 insert/erase，**无读点**）、`_r3r_dispatch_empty_notified`（只 insert）—— 全部只影响日志/新闻 |
| `R3ROrderListHolderInChain` / `R3RReelectControlSegment` 读未同步量 | **倾向排除** | 只读 `orders` / `orders_backup` / `r3r_orders_borrowed` / `IsR3RFollower()`，全部已入档且已入校验和 |
| 拖拽当时产生分叉 | **排除** | `r3r_segment_id` 在校验和里；失配在 6499 tick，之前 6498 个 tick 校验和相同（§13.6） |

### 13.10 仍然成立的缺陷（与本次失同步无直接因果，但该修）

- `R3RResyncSegmentFronts()` 的两条静默 `return`（`should.empty()` 与"同 ID 跨 run"）
  ⇒ **该补的 ★ 不补、该报的问题只报告不修**。它不引入两端差异，但会让
  "ID 与 ★ 不一致"的状态长期存在，是本类问题反复出现的土壤。

### 13.11 结论

- **崩溃（3 份）**：已修 + 玩家实机确认消失。
- **不同步（4 份）**：**未修，且根因未定位**。本轮把搜索空间从"两条路径的差异"
  收窄到"tick 期 settle 读了某项不在校验和覆盖内的输入"，
  并**排除了 5 个曾怀疑的方向**（§13.9）。剩下的方向需要新证据。
- **需要的证据**：一次带**新版增强摘要**的复现 —— 摘要现在会逐车打印
  `spd/ord/dest/real/impl/tt/tile/st` 与全部会话表逐行，
  能看出分叉当 tick 两端到底哪个量不同。旧日志没有这些字段，无法进一步判定。

## 十四、玩家本地回环复现（2026-12-05 02:38）—— 本轮最重要的输入

玩家原话：「我本地回环联机复现了不同步」

新增三份日志（都在 `Documents\OpenTTD`）：

| 文件 | 本地时间 | 类型 | 版本字符串 |
|---|---|---|---|
| `crash-20261204T173953Z.log` | 01:41 | 崩溃 | **`R3R-v1.0.9`**（build `Dec 4 18:11:35`） |
| `desync-client-20261204T183746Z.log` | 02:38 | 不同步 | **`R3R-v1.0.9-1-g45758d9ae-m`** |
| `desync-server-20261204T183757Z.log` | 02:38 | 不同步 | 同上（两份字节数相同，75763） |

### 14.1 新的崩溃**不是**回归

- 版本是 **`R3R-v1.0.9`**（旧版），**不是**我 01:16 编的修复版；
- 形态与前三份完全一致：`C0000005` / read / `FFFFFFFFFFFFFFFF` / `Message: <none>` /
  `veh: 33 ... trk: 0x02 ... Station`；
- 头部注明 "loaded an emergency savegame" ⇒ 是崩溃后的紧急存档被再次载入时又崩。

⇒ **KI-736 的修复未被推翻**；这份崩溃只是旧版仍在跑的证据。

### 14.2 关键：不同步日志出自**我的新构建**

`Version: R3R-v1.0.9-1-g45758d9ae-m` —— `-1-g` = tag 之后 1 个提交（docs 提交），
`-m` = **工作区有未提交改动**（即我 01:16 那版：崩溃修复 + 增强摘要）。

⇒ 这是**第一份带增强摘要的不同步日志**，能逐车看到
`spd/ord/dest/real/impl/tt/tile/st` 和全部会话表逐行。
这正是 §13.11 说"需要的证据"。

### 14.3 待分析

- A-1：两端逐车差异（新摘要字段能否定位分叉点）
- A-2：`mismatch:` 行在本份日志里的形态（首次 grep 未命中，需看实际格式）
- A-3：是否仍是同一条编组（veh 87/88）
- A-4：客户端与服务端的段行差异

### 14.4 分析结果：**精确到帧、精确到命令、精确到字段**

日志：`desync-client-20261204T183746Z.log`（客户端段 1–471，服务端段 472–949，同文件内含两份）。

**时间线（frame 号）**：

| frame | 事件 |
|---|---|
| ~1994 | 客户端载入存档（`1006 state ticks ago`） |
| **2900**（`0xB54`） | **最后一次成功同步**（`Last sync at`） |
| **2956**（`0xB8C`） | `CmdMoveRailVehicle \| 88, 100, 1` |
| **2961**（`0xB91`） | `CmdMoveRailVehicle \| 88, 100, 1`（同名命令第二条） |
| **3000**（`0xBB8`） | **失配** |

⇒ frame 2900 时两端**完全一致**，2956/2961 两条**车库拖拽**命令之后到 3000 就分叉。
**这是运行期分叉，不是读档分叉**，而且触发命令正是玩家说的"手动拖动合链"
（`CmdMoveRailVehicle`），**不是**调度耦合（`Couple`）。

**逐车对比（新摘要生效，60+60 行全部对齐）**：**只有 veh 87 一辆不同**，
其余 59 辆（含 `tile`/`spd`/`ord`）**逐字相同**；段行 5 条、会话表 2 行也**完全相同**。

| 字段 | 服务端 | 客户端 |
|---|---|---|
| `seg` | 4 | 4（同） |
| `pri` | **1** | **2** |
| `fol` | 0（无跟随） | **5**（跟随 OL#5） |
| `own` | Invalid | **88** |
| `num`（`unitnumber_backup`） | **0** | **2** |
| `borrowed` | 0 | **1** |
| `real`/`impl`/`tt` | 0/0/0 | **1/1/1** |
| `tile` | 39904954 | 39904954（同） |

段行差异：

| 段 | 服务端 | 客户端 |
|---|---|---|
| seg 4 | `orders=4 real=0 tt=0 num=2` | `orders=0 real=65535 tt=65535 num=2` |
| seg 5 | `orders=0 num=3` | `orders=5 real=1 tt=65535 num=3` |

**读法**：
- **服务端**：veh87（seg4 段头）`pri=1` ⇒ **它是控制段**，seg4 拥有 OL#4。
- **客户端**：veh87 `pri=2` ⇒ **它变成跟随者**，跟着 veh88 的 OL#5；seg4 因此没有表。
- 这正是 `165205` 那份"控制段相反"的**同一形态**，但这次能逐字段看清了。

### 14.5 新发现的校验和缺口：`v->unitnumber` 本身不在 R3R 校验和里

`R3RUpdateStateChecksum()` 的车辆块只收了两项带号字段：

- 第 56 行：`v->unitnumber_backup`（摘要里的 `num=`）
- 第 69 行：段行的 `rec->unitnumber`

**`v->unitnumber`（车号本体）没有进校验和。**

⇒ 如果两端 `unitnumber` 不同，**同步检查完全看不出来**；只有当某个操作把它
"冻进 `unitnumber_backup`"（车库拖拽的 KI-475 冻结分支正是如此）时，
`unitnumber_backup` 才进校验和、才暴露出分叉。

现场与此**完全吻合**：客户端 veh87 `num=2`（冻结了车号 2），服务端 `num=0`（没冻），
而两端 `tile`/`spd` 全同。

**为什么这次是运行期分叉、而 frame 2900 同步能通过**：因为 2900 那一刻两端的
`unitnumber` 差异**不在校验和覆盖范围**；2956 的拖拽把它冻进 `unitnumber_backup`，
3000 的检查才发现。

### 14.6 尚未确定的一环

还没确定**两端 `unitnumber` 或拖拽分支为什么不同**。已核实的排除项：

- `NormaliseTrainHead()` 的调用点**只有** `CmdMoveRailVehicle`(4644/4645/4831)、
  `DecoupleTrain`(9767/9768)、`Couple`(12371)，**读档路径不调用它**
  ⇒ 客户端不是"读档时补发车号"造成的差异。
- `train_cmd.cpp` 里的 `_settings_client` 全部是音效/重绘/新闻，不改模拟；
  `_local_company` 5 处也全是新闻/窗口，不改模拟。
- 段行、会话表、seam 两端完全一致 ⇒ 不是会话表残留（KI-733/L-17 已生效）。

### 14.7 下一步（建议）

1. **把 `v->unitnumber` 加进 `R3RUpdateStateChecksum()`**（与 KI-730 同类：存了档、
   决定分支、却没进校验和）。代价是可能暴露一批"本来就不同"的号，但那正是要查的。
   这是**校验和覆盖修复**，不是新探针。
2. 若加上后立刻在第一帧就报分叉 ⇒ 说明 `unitnumber` 从读档起就不同，
   再查"读档后谁改号"（`freeunits` 位图重建 `vehicle_sl.cpp:511/514/716/727` 与
   `UseID` 的调用面）。
3. 若加上后仍只在拖拽后报 ⇒ 锁定 `CmdMoveRailVehicle` 的 DEPOT-PARK 分支，
   逐行比对两端分支条件。

### 14.8 已落地：`v->unitnumber` 补进校验和（KI-737）

只改 `src\train_cmd.cpp` 的 `R3RUpdateStateChecksum()` 车辆块，新增一行：

```cpp
UpdateStateChecksum((idx << 40) ^ (((uint64_t)v->unitnumber) << 16) ^ 0x2E);
```

标记 `0x2E` 与已用的 `0x11`~`0x2D` 不重叠；号放 bits 16..31，`idx` 仍在 40+。

**这不是新探针**：`unitnumber` 本来就存进档、本来就会决定分支（KI-475 冻结），
只是此前没进校验和 —— 与 L-15/KI-730 完全同类。

编译：`[2/3] train_cmd.cpp.obj` → `[3/3] Linking`，`RC=0`，`error C`/`warning C` 0。

**预期判读（下次复现时）**：
- 若失配**提前到读档后第一帧** ⇒ 两端 `unitnumber` 从载入起就不同，
  继续查 `freeunits` 位图重建（`vehicle_sl.cpp:511/514/716/727`）；
- 若仍在某次 `CmdMoveRailVehicle` 之后 ⇒ 锁定 DEPOT-PARK 冻结分支的两端条件差异。

## 十五、第二次回环测试（2026-12-05 03:02/03:03）

新增两份：`desync-client-20261204T190220Z.log`（03:03）、
`desync-server-20261204T190232Z.log`（03:02），字节数同为 75901。

### 15.1 重要：这份日志**不含** KI-737（`unitnumber` 校验和）

- 日志内 `Build date: Dec 5 2026 01:10:44`；
- 而 KI-737 是**02:53 改码、02:55:56 编出**（`build\openttd.exe` mtime 02:55:56）；
- ⇒ 玩家这次跑的是**上一版内测版**（含 KI-736 崩溃修复 + L-14 增强摘要），
  **没有**我 02:55 新加的 `v->unitnumber` 校验和。

**⇒ 本次日志无法用于验证 KI-737 的效果。** 需要玩家换成 02:55 之后的 exe 再跑一次。

（另：`-m` 后缀 + `Revision text changed ... not modified` 说明这份二进制对应
"docs 提交之后、工作区有改动"的状态，与 01:16 那次编译吻合。）

### 15.2 但仍有新信息

| 项 | 183746（上一次） | 190220（本次） |
|---|---|---|
| 失配帧 | `0xBB8`（3000） | `0x1450`（5200） |
| 最后同步 | `0xB54`（2900） | `0x13EC`（5100） |
| 载入后 tick | 1006 | **1672** |
| 同步持续 | 100 帧 | **100 帧** |

⇒ **两次都是"最后同步 → 失配"恰好 100 帧**。这个常数很可疑：
`CmdDesyncCheck` 或某种周期检查的间隔如果是 100 帧，就说明"分叉实际发生得更早，
只是每 100 帧才检查一次"。

### 15.3 待核对
- B-1：本次的差异车号是否仍是 veh 87（或扩展到别的车）
- B-2：本次失配前 100 帧内的命令
- B-3：`unitnumber` 相关字段（`num=`）两端是否仍不同

### 15.4 根因：R3R 的 `VehicleRailFlag` 位**一个都不在校验和里**（KI-738）

`R3RUpdateStateChecksum()` 的车辆块逐项核对过，覆盖了：
`r3r_segment_id`、`r3r_priority`、`r3r_follow_orders/owner/pool`、`orders_backup` 三索引、
`unitnumber_backup`、`group_id_backup`、`couple_groups`、`r3r_orders_borrowed`、
以及我新加的 `v->unitnumber`。

**但没有一项覆盖 `Train::flags`（`VehicleRailFlags`）。** 而 R3R 的状态有 7 位存在里面
（`src\train.h:27-58`）：

| 位 | 名称 | 语义 | 是否影响判定 |
|---|---|---|---|
| 2 | `SegmentFront` | **★ 段首** | **是**：`R3RGetSegmentHeads()` 的唯一输入，决定"链上有几段" |
| 15 | `SegmentBack` | ⊗ 段尾边界 | 是（段边界） |
| 24 | `ArticGroupHead` | 铰接组头角色 | 是 |
| 25 | `ArticGroupMember` | 铰接组成员角色 | 是 |
| 26 | `SegmentFlipped` | 段逻辑已反转 | 是（NewGRF 镜像） |
| 28 | `FakeDualHead` | 假双头后半 | 是（能否作为合法链头） |
| 29 | `ArticGroupFlipped` | 铰接组整体翻转 | 是 |

⇒ **任何一端 ★ 与另一端不同的情况，同步检查完全看不见**，
直到某条依赖 ★ 的分支被执行（例如 §15.4 的冻结分支 `if (src->IsSegmentFront())`）。

### 15.5 与现场逐项吻合

两次回环日志（183746 / 190220）的差异**完全相同**：

```
S: veh=87 seg=4 pri=1 fol=0 own=Invalid num=0 borrowed=0 | real=0
C: veh=87 seg=4 pri=2 fol=5 own=88      num=2 borrowed=1 | real=1
```

`CmdMoveRailVehicle 88, 100, 1` 两条，随后 100 帧失配。

- 客户端对 veh87 执行了冻结（`:4598` 的 `if (src->IsSegmentFront())`）
  ⇒ 客户端 `veh87.unitnumber_backup = veh87.unitnumber = 2`；
- 服务端**没**冻结（`num=0`）⇒ 服务端走的是 `else` 分支（`IsSegmentFront()` 为假）；
- 也就是说 **`src->IsSegmentFront()` 两端不同** —— 而 ★ **恰好就是那个不在校验和里的位**。

⇒ 分叉的真实起点：**★ 标记两端不同**（`unitnumber` 只是它的下游表现）。

### 15.6 修法（本轮实施）

1. **把 R3R 的 7 个结构位加进 `R3RUpdateStateChecksum()`**（mask 常数）；
2. **摘要里打出这些位**（便于下次直接目视比对）。

`ForceReserveOnce`（位 27）**有意不含**：它是"下一次预留绕过信号"的一次性授权，
属会话态，与 tick 时序强相关，加进去可能引入误报。

### 15.7 落地与验证（KI-738）

**改动**（只 `src\train_cmd.cpp`）：
1. 新增文件级常量 `R3R_STRUCTURAL_RAIL_FLAGS`（7 个结构位），
   注释写明"两处共用本常量，避免两边手写掩码写歪"；
2. `R3RUpdateStateChecksum()` 车辆块新增
   `UpdateStateChecksum((idx << 40) ^ ((flags & mask) << 8) ^ 0x2F);`（标记 0x2F）；
3. 摘要车辆行末尾追加 `fl={:x}`（同一 mask），便于目视比对 ★/⊗。

**编译踩坑（两次真实错误，已修）**：
- 注释里写了 `Breakdown*/Platform*`，其中 `*/` **提前闭合了注释块**，
  引发 `error C2065 "Platform"` + `C3872 U+3002` + `C4138 注释外找到 */` 连锁错误
  ⇒ 改成 `Stuck、Breakdown 系列、Platform 系列等`；
- `flags` 是 `Train` 的成员、不是 `Vehicle` 的 ⇒ `Train::From(v)->flags.base()`。

**验证**：
- 编译 `[3/4] afterload.obj` → `[4/4] Linking`，`RC=0`、`error C|warning C` **0**；
- 用 `desync-server-20261204T190232Z.sav` 实跑并（临时钩子）导出摘要：
  **60 行全部带 `fl=`**，取值合理：
  - `fl=1000004` = ArticGroupHead(24) + SegmentFront(2)
  - `fl=2008000` = ArticGroupMember(25) + SegmentBack(15)
  - `fl=1000000` = ArticGroupHead(24)、`fl=2000000` = ArticGroupMember(25)
  ⇒ 证明该 mask **确实覆盖了现实中携带的 R3R 结构位**，不是空转。
- **钩子已删除**（`grep` 计数 0），重编后再次加载：进程存活、**无** `r3r_sum.txt` 写出。
- `ReadLints` 0。

### 15.8 给玩家的下一步

**本次日志（`190220`）不含 KI-737/KI-738**（`Build date 01:10:44`，早于 02:53 的改动）。
需要换成当前 `build\openttd.exe`（03:2x 编出）再跑一次回环，然后看：

| 结果 | 含义 |
|---|---|
| 失配**提前到读档后第一帧** | 两端 ★ 或 `unitnumber` 从载入起就不同 ⇒ 查读档重建 |
| 失配**仍在 `CmdMoveRailVehicle 88,100,1` 之后** | 说明 ★ 是**运行期**被改的 ⇒ 查拖拽路径里改 ★ 的三处（MakeSegment/DemoteSegment/ResyncSegmentFronts） |
| 摘要里 `fl=` **两端不同** | 直接给出是哪一位 ★/⊗ 不同 —— 这是最想要的结果 |

## 十六、第三次回环测试（2026-12-05 03:34/03:35）—— KI-738 假设被证伪

文件：`desync-client-20261204T193432Z.log`（03:35）、`desync-server-20261204T193441Z.log`（03:34）。

### 16.1 版本判定更正（重要）

- 日志头 `Build date: Dec 5 2026 01:10:44`，但**摘要里有 `fl=` 字段**（出现 120 次 = 两份×60 行）；
- `fl=` 是 KI-738 才加的 ⇒ **这份确实是含 KI-738 的新构建**；
- `Build date` 之所以是旧时间，是因为 `generated/rev.cpp` 只在**版本号变化**时重生成，
  本轮版本串没变（仍 `R3R-v1.0.9-1-g45758d9ae-m`），所以那行时间戳**不可用作构建判据**。
- ⇒ **我上一轮"用 Build date 判断是否新构建"的方法是错的**，正确判据是
  "摘要里有没有 `fl=`"。此更正同样适用于 §15.1 的结论（`190220` 确实无 `fl=` ⇒ 那份才是旧版）。

### 16.2 决定性读数：★ 两端**相同**

veh 87：

```
S: veh=87 seg=4 pri=1 fol=0 own=Invalid num=0 borrowed=0 | real=0 impl=0 tt=0 tile=39904954 fl=1000004
C: veh=87 seg=4 pri=2 fol=5 own=88      num=2 borrowed=1 | real=1 impl=1 tt=1 tile=39904954 fl=1000004
```

**`fl=1000004` 两端逐字相同** = `ArticGroupHead(24) | SegmentFront(2)`。

⇒ **`IsSegmentFront()`（★）两端一致**，KI-738 的假设（"★ 不同导致冻结分支走岔"）
**在本现场不成立**。

**但 `fl` 相同这件事本身也有价值**：它证明 KI-738 的校验和新增项**确实在工作**
（该字段被打印出来且可比对），只是这一次它不是差异所在。

### 16.3 真正差异仍在"借用关系"

差异全部集中在 veh 87 的 R3R 字段：

| 字段 | 服务端 | 客户端 |
|---|---|---|
| `pri` | 1 | **2** |
| `fol` / `own` | 0 / Invalid | **5 / 88** |
| `borrowed` | 0 | **1** |
| `num`（`unitnumber_backup`） | 0 | **2** |
| `real`/`impl`/`tt` | 0/0/0 | **1/1/1** |

⇒ 客户端认为 veh87 **跟着 veh88 的排程（OL#5）跑**，服务端认为 veh87 **自持**。
这是"借用关系"分叉，★ 相同、段 ID 相同（都是 seg=4）。

### 16.4 其余"差异"是取样假象

差异车号列表里除 87 外还有 0/1/2/33–59，但逐行看**只有 `tile` 差 1**，
且 33–59 是一条正在跑的编组（veh33 `spd=30`）。
⇒ 这是两端快照**不在同一 tick** 的取样假象，**不是真差异**。
（我在 §十一/§13 已经警告过这一点，本轮得到确认：`tile` 列不能单独作为判据。）

### 16.5 本次是**纯读档分叉**（与前两次形态不同）

头部读数：

```
Game loaded at: 1920-02-23 (50, 2), (66 state ticks ago)   ← 载入后仅 66 tick 就失配
Last sync at:   1920-02-23 (50, 2), 00001964 (6500)
Desync at:                             000019C8 (6608)
```

命令日志（最近 4 条，全部在**载入之前**）：

| frame | 命令 |
|---|---|
| 6290 (0x1892) | `CmdMoveRailVehicle 88, 100, 1` |
| 6293 (0x1895) | `CmdMoveRailVehicle 88, 100, 1` |
| 6535 (0x1987) | `CmdPause 0` |

⇒ **载入之后（6542→6608）没有任何命令**，两端却分叉。

### 16.6 借用的清除点全在命令路径，不在 tick

核对 `R3RReturnBorrowedOrders()` 的全部调用点：

| 调用点 | 函数 | 是否 tick 可达 |
|---|---|---|
| `:7926` | `R3RReturnDispatchPool` | 否 |
| `:7993` / `:8018` / `:8046` | `R3RSyncDrivingOrders` | 否（只被 `R3RSyncChainAfterDepotEdit`:8286 与 `DecoupleTrain`:9542/9543 调用） |
| `:10873` | `R3RRelocateFrontIdentity` | 否 |
| `:12148` | `Couple` | 否 |

⇒ **两端在载入后都不该发生"借用状态变化"**。

### 16.7 因此分叉只能来自**读档本身**

既然载入后无命令、借用变化不可由 tick 产生，那么客户端 `fol=5 / borrowed=1 / own=88`
只能是**读档路径产生的**（或存档里本就有、服务端后来清掉）。

读档里会置 `borrowed = true` 的只有两处（`:7420` / `:7436`）：
- `chain->orders_backup != nullptr`
- `chain->r3r_follow_orders != nullptr`

**关键限制（诚实记录）**：摘要是在**失配那一刻**生成的，即**读档之后**。
所以 `fol=5/borrowed=1` 是读档后的结果，**无法用摘要反推存档里的原值**。
要确定"是读档造出来的，还是存档里就有"，必须直接解析存档的 `R3VP` 块。

### 16.8 结论与下一步

| 项 | 状态 |
|---|---|
| KI-736 崩溃 | 已修 + 玩家实测确认 |
| KI-737 `unitnumber` 校验和 | 已加，但本现场差异不在它 |
| **KI-738 ★ 校验和** | **已加，且本现场证明 ★ 两端相同 ⇒ 不是本次病因（对本例证伪）** |
| 真正的差异 | **veh87 的借用关系**（客户端认为跟随 veh88 的 OL#5） |
| 起点 | **读档**（载入后 66 tick 无命令即分叉） |

**立即下一步（静态可做）**：解析 `desync-client-20261204T193432Z.sav` 的 `R3VP` 块，
读出 veh87 存档时的 `r3r_follow_orders` / `r3r_orders_borrowed`，
即可判定"读档造的"还是"存档有、服务端清了"。

## 十七、解析玩家存档：**推翻"分叉来自读档本身"**（2026-12-05）

玩家指定存档：`OpenTTD\save\Tredean Transport, 1953-01-04.sav`
（第二新，`Calendar date` 与失配日志的 `1953-01-04` 完全对应）。
玩家同时提出质疑：「当时我在存档里面还是做的拖段合链的操作，然后立刻不同步了，
还请你确定，因为我对你的"分叉来自读档本身"带有质疑」。

### 17.1 解析方法（可复现）

1. `.sav` 头 8 字节，其后是 **XZ** 流（魔数 `FD 37 7A 58 5A 00` 在 offset 8）⇒ `lzma.decompress`，
   解出 810 756 431 字节。
2. 块框架：`tag(4)` + `type(1)` + **`gamma(长度+1)`** + 负载。
   依据 `saveload.cpp`: `SlSaveChunk` 写 type 字节；`SlIterateArray` 里
   `length = SlReadArrayLength(); _sl.obj_len = --length;` ⇒ gamma 值是 **obj_len+1**，0 为终止符。
3. `R3VP` 位于 offset 810 753 049，长度 2366 字节；首个"对象"是表头（13 个字段），
   之后每行 = `gamma(len+1)` + `稀疏索引` + 13 字段。
4. 字段顺序与类型取自 `src\sl\couple_group_sl.cpp:128-159`
   （follow_orders/owner/orders_backup 为 u32 引用，4 个 u16 索引，name_backup 为 gamma 串，
   grp u16，borrowed/follow_pool 各 u8，pool u32，priority u16，segment_id u16）。
5. 校验：解析结束正好落在 2362/2362（块尾），**61 行全部行长自洽**，无一行长度不符。

### 17.2 决定性读数

**整个存档 61 行 R3VP 里，`follow_orders`/`orders_borrowed`/`follow_pool`/`pool_orders`/
`orders_backup` 非零的行数 = 0。**

```
veh87: follow_orders=0 follow_owner=1048575(Invalid) orders_backup=0
       obi=0 obii=0 obit=65535 unb=0 grp=65535 borrowed=0 fpool=0 pool=0
       priority=1  segment_id=0        ← 无段、无借用、pri=1
veh88: follow_orders=0 follow_owner=Invalid orders_backup=0
       obi=1 obii=1 obit=65535 unb=0 borrowed=0 fpool=0 pool=0
       priority=1  segment_id=0
```

存档里的段只有 **1 / 2 / 3**（veh0–2 = seg2、veh3–29 = seg1、veh33–59 = seg3），
**没有 seg4、seg5**；`priority != 1` 的只有 veh0（=2）。

### 17.3 结论：**玩家是对的，我上一轮的"分叉来自读档本身"是错的**

对照三方状态：

| | segment | priority | follow | borrowed | num |
|---|---|---|---|---|---|
| **存档（拖拽前）** | **0（无段）** | **1** | **0** | **0** | **0** |
| 服务端（失配时） | 4 | 1 | 0 | 0 | 0 |
| 客户端（失配时） | 4 | **2** | **5** | **1** | **2** |

- 存档里 **seg4/seg5 根本不存在**，而失配时**两端都有** seg4/seg5
  ⇒ 这两个段是**拖段合链操作**造出来的，**不是读档造出来的**；
- 存档里 **没有任何借用关系**，读档路径不可能凭空造出一个借用
  （读档只会在 `orders_backup != nullptr` 或 `r3r_follow_orders != nullptr` 时置 borrowed，
  两者在存档里都是 0）；
- ⇒ 客户端那个 `follow=5 / borrowed=1 / pri=2` 是**拖拽命令执行后**产生的。

**因此：本次不同步确实源自"车库内设为段 + 手动拖动合链"，与玩家回忆一致。**
我先前把"载入后 66 tick 才分叉"读成"分叉来自读档"，是**把时间相关性当成了因果**，
这个推断**撤回**。

### 17.4 我错在哪（写清楚，避免再犯）

`Game loaded at ... (66 state ticks ago)` 只说明**失配发生在前者之后 66 tick**，
并不说明"这 66 tick 内没有发生任何状态改变"。而命令日志里
`CmdMoveRailVehicle`（帧 6290/6293）与 `CmdPause 0`（帧 6535）**都早于**
`Last sync`（6500）与失配（6608）—— 我误以为"命令都在载入之前"，
据此推出"载入后无命令 ⇒ 无状态改变 ⇒ 必是读档"。这一步是**错的**：
载入帧的判定我没有独立证据，只是从 `desync - 66` 反算，而这个反算与命令帧号**互相矛盾**
（6290 < 6542），矛盾本身就该阻止我下那个结论。

**教训：帧号之间矛盾时，不得用其中一个反推另一个。**

### 17.5 现在的准确问题

拖段合链在两端执行同一条命令，为什么只有客户端决定"veh87 跟随 veh88 的 OL#5"？

分叉点在 `R3RSyncDrivingOrders()` 的 owner 判定：它要先确定"谁持有当前驱动的那张表"，
而这一步依赖 `orders` 指针拓扑与 `IsShared()`/`num_vehicles`。
`orders` 引用随 `VEHS` 入档，但 **`num_vehicles` / `first_shared` 是 NOSAVE**，
读档时由 `Initialize()` 重建 —— 若重建结果与服务端内存不同，`IsShared()` 就不同，
主人的判定也随之不同，于是同一端把它当"控制段"、另一端当"跟随者"。

⇒ **待查（下一步，静态）**：`desync-client-20261204T193432Z.sav` 的 `VEHS` 里
veh87/veh88 的 `orders` 引用是否指向同一张表；若指向同一张，则继续查
`Initialize()` 对共享环的重建是否会把 `num_vehicles` 算成 1。

## 十八、解析两端失配存档：段行指向**不同的订单表**（2026-12-05）

解析对象（失配瞬间两端各自写出的存档）：

- `desync-client-20261204T193432Z.sav`
- `desync-server-20261204T193441Z.sav`

方法：与 §17 同（XZ + `tag/type/gamma(len+1)`）。`R3SG` 字段布局取自
`src\sl\couple_group_sl.cpp:286-295`（orders 为 u32 引用，三个 u16 索引，
borrowed u8，unitnumber u16，name 为 gamma 串，group u16）。
**校验：两端各 5 条段行全部解析成功、行长自洽。**

### 18.1 决定性读数

| 段 | 服务端 `orders` | 服务端 `real` | 客户端 `orders` | 客户端 `real` |
|---|---|---|---|---|
| 1 | 1 | 0 | 1 | 0 |
| 2 | 0（无） | 65535 | 0（无） | 65535 |
| 3 | 1 | 0 | 1 | 0 |
| **4** | **4** | **0** | **0（无）** | 65535 |
| **5** | **0（无）** | 65535 | **5** | **1** |

（`unb`/`grp` 两端完全一致：2/1/3/2/3 与 65534。）

### 18.2 这条读数说明什么

1. 两端都有 seg4、seg5（说明拖段合链确实在**两端**都执行了，段结构一致）；
2. 但**持有订单表的是不同的段**：服务端 seg4 持 **OL#4**（4 条），
   客户端 seg5 持 **OL#5**（5 条）；
3. 两端的**订单表索引不同（4 vs 5）、条数不同（4 vs 5）**，`real` 也不同（0 vs 1）。

⇒ 分叉**不只是"谁跟随谁"**（§16 的表层），而是**两端给合并后的链挂了不同的订单表**。
一条命令在两端挂到不同的表上，这是必须解释的核心异常。

### 18.3 与 §17 的关系（结论进一步收敛）

- 存档（拖拽前）：`seg=0`、无借用、段只有 1/2/3 ⇒ 合并是拖拽造的（§17）；
- 失配（拖拽后）：两端段结构相同（1–5 都在），但**表归属不同**；
- ⇒ 分叉发生在**拖拽命令内部**"把哪张表交给哪个段"这一步，
  而不是读档、也不是后续 tick。

### 18.4 下一步（具体到函数）

`CmdMoveRailVehicle` 的表交接只有两处（`train_cmd.cpp:4563` 附近）：

```cpp
if (src_head->orders == nullptr && !src_head->IsR3RFollower()) {
    src_head->orders = src->orders;              // 直接赋值，不经 AddToShared
    if (src_head->orders != nullptr) src_head->AddToShared(src);
}
```

以及 `R3RSyncChainAfterDepotEdit()` → `R3RSyncDrivingOrders(chain, false)`（`:8286`）里
决定 owner 的那一段。要查的是：**这两端在进入这段代码时，`src->orders` / `src_head->orders`
是否已经不同**。若相同，则差异在 `R3RSyncDrivingOrders` 的 owner 判定；
若不同，则差异更早（在 `VEHS` 还原或此前的交接）。

**下一步（静态）**：解析两份失配存档的 `VEHS` 块，读出 veh87 / veh88 / 100 / 101
的 `orders` 引用值（`vehicle_sl.cpp:1224` 的 `SLE_CONDREF(Vehicle, orders, REF_ORDERLIST)`），
即可一步定位"表在两端的初始归属是否已经不同"。
`VEHS` 是完整车辆表、字段极多，需按"表头类型字节 + 逐字段长度"通用解析，
不能手抄字段表（我上一轮手抄时漏跳了一个 u16，导致结果不可用 —— 见 §17.5）。

### 18.5 `VEHS` 解析未完成（诚实记录，附下一步障碍点）

尝试按"表头类型字节 + 逐字段长度"通用解析 `VEHS`，**未成功**，原因已定位：

1. 框架没问题：`VEHS` 表头长度 gamma = 0x1BFB → 表头 7162 字节（范围 3..7165），与预期一致；
2. 首个字段解析正常：`type=2(U8), namelen=4, "type"` —— 确认**字段名长度就是 strlen，不加 1**
   （这点与 `R3VP` 一致：`follow_orders` 为 `06 0d "follow_orders"`）；
3. **但字段 "type" 之后的下一个类型字节是 0x1B(=27)**，超出 `VarFileType` 合法范围。
   ⇒ 说明带"取值名表"的枚举字段（如 `Vehicle::type` 的 train/roadveh/ship/…）
   在表头里**不是单纯的 1 字节类型 + 名字**，还跟着额外的枚举名数据
   （`SavegameFileType` 高位带附加标志）。我目前没有把这一层完全解对，
   **因此没有拿到 veh87/88 的 `orders` 引用值，本轮不作任何相关结论。**

> 教训：本轮两次解析失败（§17.5 手抄字段表漏跳 u16、§18.5 枚举字段附加数据）
> 都是"没有先验证解析器再取数"。**以后凡是要引用解析结果，必须先让解析器
> 走完整块、长度自洽，才允许把读数写进结论**（`R3VP`/`R3SG` 两次都做到了这一点，
> 所以它们的读数可用；`VEHS` 没有做到，所以不用）。

### 18.6 本轮结论（可引用部分）

| 证据 | 是否可靠 | 内容 |
|---|---|---|
| §17 `R3VP`（61 行自洽） | ✅ | 存档（拖拽前）`seg=0`、**零借用**、段只有 1/2/3 |
| §18 `R3SG`（两端各 5 行自洽） | ✅ | 失配时**段结构相同**，但**表归属不同**：服务端 seg4→OL#4(4 条)、客户端 seg5→OL#5(5 条)，`real` 0 vs 1 |
| `VEHS` orders 引用 | ❌ | 未解出，暂无结论 |

**由此确定的因果方向**：

1. 拖段合链**在两端都执行了**（段 4、5 两端都存在）；
2. 但**两端把合并后的链挂到了不同的订单表上**（OL#4 4 条 vs OL#5 5 条）；
3. 这条差异**不是读档造成的**（存档里既无段 4/5，也零借用）。

⇒ 分叉点在 `CmdMoveRailVehicle` 的**表交接**或紧随的
`R3RSyncChainAfterDepotEdit()` → `R3RSyncDrivingOrders()` 的 **owner 判定**。
**下一步只需查这两处**，不必再查读档路径。

## 十九、静态取证：控制段选举依赖 `v->orders` 指针，而该指针不进任何校验和

### 19.1 **先修正 §18 的结论（我读错了因果方向）**

§18 我写"两端把链接到了不同的订单表"。**这个说法是错的。**

`R3RSettleChainSegments()`（`train_cmd.cpp:7111`）末尾依次调用：

```
R3RBorrowControlTraitsLive(chain, tag);
R3RBorrowControlTraits(chain, tag);
R3RSyncSegmentTraits(chain, tag);        ← 写"控制段"那一行
R3RSyncHiddenSegmentTraits(chain, tag);  ← 写其余段各自的行
```

而 `R3RSyncSegmentTraits()`（`:6614`）写的是：

```cpp
if (row->orders != ctrl->GetEffectiveOrders()) { row->orders = ctrl->GetEffectiveOrders(); ... }
```

⇒ **段行的 `orders` 是"控制段手里那张表"的镜像**，不是独立事实。

于是 §18 的表可以这样读（因果倒过来）：

| | 控制段 | seg4 行 | seg5 行 |
|---|---|---|---|
| 服务端 | **seg4**（veh87） | `orders = ctrl->GetEffectiveOrders()` = OL#4 | hidden，自己那张 = 无 |
| 客户端 | **seg5**（veh88） | hidden，自己那张 = **无** | `orders` = OL#5 |

**完全自洽。** 所以 `R3SG` 的差异是**结果**，真正的自变量是"**谁是控制段**"。
§18.2 的"两端挂到不同表"以及 §18.6 的"分叉点在表交接"**均作废**。

### 19.2 控制段是怎么选的

`R3RSyncDrivingOrders()`（`:7975`）第一行：

```cpp
Train *owner = R3RGetPriorityHead(chain);   // = 取 r3r_priority 最小的段
if (owner == chain) { 归还借用; return; }
```

而 `R3RReelectControlSegment()`（`:7310`）会**改写优先级**（`:7324`）：

```cpp
OrderList *ol = cur->GetEffectiveOrders();          // cur = 当前最低优先级的段
Train *const holder = R3ROrderListHolderInChain(chain, ol);
if (holder == nullptr || holder == cur) return;      // 号码牌已指对
holder->r3r_priority = 0;                            // ★ 让"持表者"变成第 1
R3RRenumberPriorities(chain);
```

`R3ROrderListHolderInChain()`（`:7267`）的判据是**指针同一性**：

```cpp
if (s->orders == ol && !(s->r3r_orders_borrowed && !s->IsR3RFollower())) return s;
```

⇒ **"谁持有那张 `OrderList` 指针"决定控制段**，进而决定
`pri`、`real/impl/tt`、`borrowed`、以及段行内容 —— 即 §16 观察到的**全部**差异。

**这与现场完全吻合**：要让客户端选 veh88 当控制段，只需
`veh87->GetEffectiveOrders() == veh88->orders`（即 veh87 指向 veh88 那张表）。

### 19.3 决定性缺陷：`v->orders` **不在任何校验和里**（KI-739）

穷举核对：

- **原生**校验和（`openttd.cpp:1655-1693`）：只累加 tick / 日期 / 公司资金 /
  基础设施数量；车辆侧只有 **`train_cmd.cpp:16563`** 一处
  （`consist->index << 32 | path_found << 16 | next_track`，即"一次寻路结论"）。
  文件内非 R3R 的 `UpdateStateChecksum` 调用**有且仅有这一处**。
- **R3R** 校验和（`R3RUpdateStateChecksum()`）：收了 `r3r_segment_id`、`r3r_priority`、
  `r3r_follow_orders`、`orders_backup`、`r3r_pool_orders`、`r3r_follow_owner`、
  `unitnumber_backup`、`group_id_backup`、`couple_groups`、`r3r_orders_borrowed`、
  `v->unitnumber`(本轮新加)、结构位(本轮新加)、段行、会话表 ——
  **唯独没有 `v->orders` 本身**。

⇒ **两端 `veh87->orders` 指向不同表时，所有校验和可以逐字相同。**
差异只有在某个**派生量**被写入并被哈希时才暴露 —— 而段行的 `orders` 正是派生量，
它在下次 settle 时被改写、随即进校验和 ⇒ **这就是"看起来晚了几十/几百帧才报"的原因**。

### 19.4 这解释了此前所有"摘要逐行相同却失配"的案子

之前我把 `160820` / `170123`（VEH_TRAIN 子帧、两端 R3R 摘要逐行相同）列为"无根因"。
现在有了一个**同一类**的解释：`v->orders` 不在摘要里、也不在校验和里，
两端在这上面分叉时，摘要当然逐行相同，而行为会不同。

### 19.5 修法（建议，未实施）

把 `v->orders` 的**表索引**加进 `R3RUpdateStateChecksum()`，与已有的
`R3ROrderListIndexOrZero()` 同口径（该函数已能安全把指针换成索引）：

```cpp
const uint64_t own_orders = R3ROrderListIndexOrZero(v->orders, r3r_live_orders);
UpdateStateChecksum((idx << 40) ^ (own_orders << 8) ^ 0x30);
```

同时摘要车辆行加 `ol=` 字段，便于目视。

**风险**：这会显著提高检出率，可能立刻暴露一批"本来就不同"的存档
（例如借用期 `orders` 指向与否的合法差异）。所以要先确认
`v->orders` 在**合法**状态下是否可能两端不同 —— 若存在这种合法差异，
需改用 `GetEffectiveOrders()` 的索引。

### 19.6 仍未确认（诚实记录）

- **没有直接读到两端的 `veh87->orders` 值**（`VEHS` 解析未完成，见 §18.5）。
  所以"两端 `v->orders` 不同"目前是**由机制反推的必要条件**，不是直接读数。
- 要坐实，只差一件事：把 `VEHS` 的枚举字段表头解对，读出 veh87/88 的 `orders` 引用。

## 二十、VEHS 解析：表头已完全解出，**数据行未对齐 ⇒ 不采用任何 VEHS 读数**

### 20.1 表头：**完全解出**（可复现）

`VEHS` 表头 7162 字节，采用"**扁平字段到 type==0 终止，随后按字段顺序写各结构子表**"
（依据 `saveload.cpp:1985-1998` 的注释 *"After the table, write down any sub-tables"*）。
名字长度 = **strlen**（不加 1）。

解析结果**正好结束于 7165 = 表头终点**，结构为：

```
顶层 7 字段: type(U8), train/roadveh/ship/aircraft/effect/disaster (STRUCT, 0x1B)
  train(18): common(STRUCT), crash_anim_pos, force_proceed, track, flags, wait_counter,
             tunnel_bridge_signal_num, tunnel_bridge_tile_ctr, gv_flags, reverse_distance,
             speed_restriction, signal_speed_restriction, critical_breakdown_count,
             weight_override, power_override, max_speed_override, r3r_parked, lookahead(STRUCT)
  train.common(77): ... orders 在第 43 位 ...
  train.lookahead(14) + items(6) + curves(2)
```

### 20.2 数据行：**未对齐，固定多算 88 字节**

- 行边界本身**正确**（`VEHS` 是稀疏表：行首是 `gamma(索引)`，实测 veh87 行首 0x57=87、
  veh88 行首 0x58=88，符合）；**126 行、每行 259 字节**，两端的行长度完全一致。
- 但按 `common(77) + 15 标量 + lookahead(56)` 展开计算，**每一行都恰好多出 88 字节**
  （126/126 行，误差恒定）。说明有若干字段我不该展开、或不该按当前尺寸计。
- 尝试过：结构字段长度前缀、`name` 字符串的两种长度约定、跳过嵌套结构等，**均未消除这 88 字节**。

### 20.3 因此 **不采用** VEHS 读数（关键纪律）

用"在行内搜索小整数"的替代办法试过，但得到**自相矛盾**的结果：

- 偏移 120 处，两端 u32 都等于 **5**；
- 偏移 235 处，服务端 u32 = **4**、客户端 = **0**；
- 而按 `R3SG`，服务端 seg4 持 OL#4、客户端 seg5 持 OL#5，**两端都该有一个 4/5 的引用**，
  与上述读数对不上。

⇒ 无法判定哪个偏移是 `orders`，**任何 VEHS 读数都不可引用**。
本条只保留两个**不需要字段名**的客观事实：

1. **veh88 一整行两端逐字节相同**（仅 2 个易变位上不同，且所有行都不同 ⇒ 非状态差异）；
2. **veh87 只在 8 个非常量位置上不同**：偏移 11（C=3/S=2）、82/84/86（C=1/S=0）、
   139（C=0xED/S=0xAD）、204/205（C=0x15CA/S=0x1738）、238（C=0/S=4）。
   （另 76/78 为全表易变位，与状态无关。）

### 20.4 结论：本轮**没有坐实** `v->orders` 的读数

- §19 的机制结论（控制段选举依赖 `v->orders` 指针、而它不在校验和/摘要里）**保持成立**，
  但它是**由代码推导**的，不是由 VEHS 读数直接证实的；
- 「两端 `veh87->orders` 不同」仍是**必要条件推断**，**不是直接证据**。

### 20.5 下一步（两条路，成本都很低）

1. **让摘要直接打印它**（我建议这条）：在 `R3RWriteDesyncSummary()` 的车辆行加
   `ol=`（`R3ROrderListIndexOrZero(v->orders, ...)`）。这是**纯格式化已有内存**，
   不进 tick、不进校验和，属 L-14 同一类改动 —— 需要玩家点头（之前定过"不加探针"）。
2. **一次性调试转储**：加临时钩子把 veh87/88 的 `orders` / `GetEffectiveOrders()` /
   `r3r_priority` 打到 stdout，取一次数即删。同样是临时手段，不留在发布版。

在此之前，**VEHS 这条路我建议放弃** —— 投入产出比已经不划算，且有更短的路径。

## 二十一、`ol=` 生效：决定性读数，**§19 的核心推断被证伪**

日志：`desync-client-20261204T202521Z.log` / `desync-server-20261204T202531Z.log`
（这版含 `ol=`/`eff=`，即 §20.5 推荐的第 1 条改动已在二进制里）。

### 21.1 读数

```
S: veh=87 seg=4 pri=1 fol=0 ... own=Invalid num=0 borrowed=0 ol=4 eff=4 | real=0 impl=0 tt=0 tile=39904954 fl=1000004
C: veh=87 seg=4 pri=2 fol=5 ... own=88      num=2 borrowed=1 ol=4 eff=5 | real=1 impl=1 tt=1 tile=39904954 fl=1000004
```

**`ol=4` 两端完全相同。**

⇒ **§19 推断的「两端 `veh87->orders` 指向不同表」被证伪。**
`v->orders` 两端都指向 **OL#4**，是**同一个**表。

### 21.2 真正的差异：`eff` 与 `fol`

| 字段 | 服务端 | 客户端 | 说明 |
|---|---|---|---|
| `ol`（`v->orders`） | **4** | **4** | **相同** |
| `eff`（`GetEffectiveOrders()`） | **4** | **5** | 不同 |
| `fol`（`r3r_follow_orders`） | 0（无） | 5 | 不同 |
| `own`（`r3r_follow_owner`） | Invalid | 88 | 不同 |
| `borrowed` | 0 | 1 | 不同 |

`GetEffectiveOrders()` 在借用态下返回 `r3r_follow_orders`，所以：

- **服务端**：`fol=0` ⇒ `eff = ol = OL#4`，veh87 **自持**、不跟随；
- **客户端**：`fol=5` ⇒ `eff = OL#5`，veh87 **跟随 veh88**（`own=88`）。

⇒ **差异只在"跟随指针"这一件事上**，`orders` 本身两端一致。
这也说明 §19 把那句 `s->orders == ol` 当成主因是**方向错了**：
真正翻转控制段的是 **`GetEffectiveOrders()` 的返回值**（借用态下走 follow），
而不是 `orders` 指针本身。

### 21.3 为什么我上一轮加 `ol=` 是对的

即使它证伪了我的推断，这个字段仍然必要：
- 它**排除了** `v->orders` 这个候选，把搜索空间从"指针拓扑"缩到"跟随指针"；
- 没有它，我只能继续在 `VEHS` 里猜偏移（§20），而那已经证明不可行。

### 21.4 现在的问题变得很窄

**是谁、在什么时候给客户端的 veh87 设上了 `r3r_follow_orders = OL#5` / `owner = veh88`？**

既然 `ol` 两端相同、段结构（seg=4/5）两端相同、★（`fl`）两端相同，
那唯一能产生 follow 的路径就是 `R3RSyncDrivingOrders()` 的 **else 分支**
（`train_cmd.cpp:8075` 附近 `chain->r3r_orders_borrowed = true`），
它进入 else 的条件是：

```cpp
Train *owner = R3RGetPriorityHead(chain);   // 取 r3r_priority 最小的段
if (owner == chain) { 归还借用; return; }
// else: chain 变成 follower，跟随 owner
```

⇒ **只要 `owner != chain`，链头就会被设成 follower。**

服务端 `pri=1` ⇒ `owner == chain` ⇒ 归还分支；客户端 `pri=2` ⇒ `owner = veh88` ⇒ 跟随分支。

**所以真正要查的是：那一 tick 里 `R3RGetPriorityHead()` 为什么在客户端返回 veh88、
在服务端返回 veh87 —— 即两端的 `r3r_priority` 何时开始不同。**

### 21.5 下一步（明确、可执行）

`r3r_priority` **在**校验和里（`(r3r_segment_id << 24) ^ (r3r_priority << 8)` 一类的项），
所以它一旦不同，**下一次 `state checksum` 就会失配**。
⇒ 用"失配帧"反推：本次失配帧与上一次成功同步帧之间，只隔了 `CmdMoveRailVehicle`
⇒ **priority 的分叉就发生在那条命令的执行过程中**。

要定位到语句，需要看 `R3RRenumberPriorities()` 的输入 —— 它是
`while` 里反复取"当前最小 pri"，所以**输入 pri 的初始值**决定输出。
两端初始 pri 若相同，输出必相同 ⇒ **必然有一端在进入 settle 前 pri 就被改过**。

候选（按可疑度）：
1. `R3RReelectControlSegment()` 里的 `holder->r3r_priority = 0`（`:7324`）——
   它依赖 `R3ROrderListHolderInChain()`，而该函数用 `s->orders == ol`；
   虽然 `ol` 最终相同，但**中间某次 settle 时** `GetEffectiveOrders()` 可能不同；
2. `R3RReconcilePrioritiesAfterSegmentEdit()` 的 offset 路径（`:7222`）；
3. 拖拽路径 `DEPOT-PARK` 块里的 `R3RRenumberPriorities()`。

⇒ 要一次定位，最省的做法是**在 `R3RRenumberPriorities()` 入口打一行**（输入 pri 序列 +
调用 tag）。这是纯只读格式化、不进 tick 判定，与 `ol=` 同类。
**但这需要玩家再跑一次。**

## 二十二、**根因锁定**：`pri` 排序在两端互换（2026-12-05）

### 22.1 两处诊断改进（KI-740）

1. **车辆行上限 `MAX_ROWS(60)` → `MAX_VEH_ROWS(200)`**（仅车辆行，不改共用的 `MAX_ROWS`）：
   现场失配的 veh87 恰好是第 60 行，**veh88 被 `rows >= MAX_ROWS` 直接丢弃** ——
   这是 `160820`/`170123`"摘要逐行相同却失配"长期查不出的原因之一：
   **关键行被截断，不是没差异**。
2. **新增一行 `pri!=1:` 紧凑映射**：只列非默认 priority 的车，长度与链长无关、永不被截断。

### 22.2 决定性对比（分别加载两端失配存档）

| | 服务端 `desync-server-...202531Z.sav` | 客户端 `desync-client-...202521Z.sav` |
|---|---|---|
| `pri!=1:` | **`0:2 88:2`** | **`0:2 87:2`** |
| veh87 | `seg=4 pri=1 fol=0 own=Invalid num=0 borrowed=0 ol=4 eff=4` | `seg=4 pri=2 fol=5 own=88 num=2 borrowed=1 ol=4 eff=5` |
| veh88 | `seg=5 pri=2`（其余见下） | `seg=5 **pri=1** fol=0 own=Invalid num=3 borrowed=0 ol=5 eff=5 bkr=1 bki=1` |

⇒ **`pri` 完全互换**：服务端 `veh87=1 / veh88=2`，客户端 `veh87=2 / veh88=1`。

**两端都有两个段（seg4、seg5）、都带 ★（`fl=1000004` 含 bit2 `SegmentFront`）
⇒ 段结构本身两端一致，唯一差异就是"谁排第 1"。**

### 22.3 完整的因果链（已闭环）

`R3RGetPriorityHead()` 取 `pri` 最小的段作为 `owner`（`train_cmd.cpp:7280`）：

1. **服务端**：`veh87 pri=1` 最小 ⇒ `owner = veh87 = chain` ⇒ 走
   `if (owner == chain) { R3RReturnBorrowedOrders(...); return; }` ⇒ **veh87 自持**、
   `fol=0`、`borrowed=0` ⇒ `eff = ol = OL#4`。
2. **客户端**：`veh88 pri=1` 最小 ⇒ `owner = veh88 ≠ chain` ⇒ 走 **else 分支**
   （`:8075` 附近）⇒ `veh87.r3r_orders_borrowed = true`、跟随 `owner`
   ⇒ `fol=5 / own=88 / borrowed=1` ⇒ `GetEffectiveOrders()` 返回 **OL#5**。

**两端行为差异 100% 由 `pri` 排序不同决定，不需要任何其他未知量。**

### 22.4 为什么 `R3RRenumberPriorities()` 会给出不同结果

该函数（`:7236`）是**稳定排序**：反复取"当前 pri 最小的段"，严格 `<` 保持并列时的物理顺序，
依次赋 1、2、…。

⇒ **输入相同 ⇒ 输出必然相同。** 所以两端在进入它之前 `pri` 就已经不同。

结合 §17 的存档解析（拖拽前 veh87、veh88 **都是 `pri=1`、`seg=0`、无段**），
合并后首次 `R3RRenumberPriorities()` 的输入应当是"两者并列 1"，
按物理顺序应得 `veh87=1, veh88=2`（**即服务端的结果**）。

⇒ **客户端在那之前，已经有人把 `veh88` 的 priority 变成了 0**，
而唯一会写 `= 0` 的地方是 `R3RReelectControlSegment()`（`:7324`）：

```cpp
OrderList *ol = cur->GetEffectiveOrders();
Train *const holder = R3ROrderListHolderInChain(chain, ol);
if (holder == nullptr || holder == cur) return;
holder->r3r_priority = 0;      // ★ 让"持表者"排到最前
R3RRenumberPriorities(chain);
```

若客户端此刻 `veh87` 已处于借用态（`GetEffectiveOrders()` 返回 OL#5），
则 `holder` 被判定为 **veh88**（`s->orders == OL#5`），于是 `veh88.pri = 0`
⇒ 重排后 `veh88=1, veh87=2` ⇒ **正是客户端的读数**。

### 22.5 于是问题收缩为**一个先有鸡还是先有蛋**

客户端要让 `veh87` 先进入借用态，必须经过 `R3RSyncDrivingOrders()` 的 else 分支；
而 else 分支的入口条件恰恰是 `R3RGetPriorityHead() != chain`，
它又依赖 `pri` 已经不同。

⇒ **两者互为前提**，说明真正的第一因在**更早**：拖拽命令执行过程中，
某一步让两端对"谁先谁后"产生了分歧。已排除的因素：

| 因素 | 两端 | 结论 |
|---|---|---|
| 段结构（seg 4、5 都在） | 相同 | 排除 |
| ★ 标记（`fl=1000004`） | 相同 | 排除 |
| `v->orders`（`ol=4` / `ol=5`） | 各自自持、互不冲突 | 排除 |
| `unitnumber_backup` | 0 / 2（下游表现） | 非因 |

**剩下的候选**：`R3RGetSegmentHeads()` 返回的**顺序**，即**链的物理顺序**
（`chain->Next()` 遍历结果）。若两端的链序不同（例如 87→88 对 88→87），
同一组 `pri=1` 的并列就会按不同物理顺序赋号，直接产生 §22.2 的互换。

⇒ **下一步要打的是"链序"**：每个段的 `index` 按 `chain->Next()` 顺序列出。
这同样是纯只读格式化，可放进摘要（一行，如 `chain order: 88 > 87 > ... > 115`）。

### 22.6 状态

- 诊断改进已编译（`RC=0`、`error C|warning C` 0），并**实测**：
  加载两端存档分别得到 `pri!=1: 0:2 88:2` 与 `pri!=1: 0:2 87:2`，
  车辆行从 60 行增至 100 行（veh87/88 均可见）。
- 临时钩子已彻底清除（grep 计数 0，`afterload.cpp` 回到无改动）。

## 二十三、链序行加入并实测：**链序假设也被证伪**（2026-12-05）

### 23.1 新增 `chain order:` 行（KI-740）

按 `chain->Next()` 遍历顺序列出每条多段链的**段头 index**，形如 `[87>88]`。
这是 `R3RGetSegmentHeads()`（`:6199`）的真实输入顺序，也是
`R3RRenumberPriorities()` 稳定排序时"并列者"的先后依据。

### 23.2 实测读数（分别加载两端失配存档）

| | 服务端 `...202531Z.sav` | 客户端 `...202521Z.sav` |
|---|---|---|
| `pri!=1:` | `0:2 88:2` | `0:2 87:2` |
| **`chain order:`** | **`[33>0] [87>88]`** | **`[33>0] [87>88]`** |

⇒ **链的物理顺序两端完全相同**（都是 `87 → 88`）。
**§22.5 提出的"链序不同"假设被证伪。**

### 23.3 至此已被逐一排除的因素（都有一致读数）

| 因素 | 读数 | 结论 |
|---|---|---|
| 段结构 | 两端都是 seg4 + seg5 | 排除 |
| ★ 标记（终态） | `fl=1000004` 相同 | 排除（终态） |
| `v->orders` | `ol=4` / `ol=5`，各自自持 | 排除 |
| **链的物理顺序** | **`[87>88]` 相同** | **排除** |
| **`pri`** | **87=1/88=2 对 87=2/88=1** | **唯一差异** |

### 23.4 新的、且更硬的线索：`num`（`unitnumber_backup`）不一致

在 `ol`/`chain order` 都相同的前提下，回看这条长期被当作"下游表现"的读数：

```
S: veh=87 ... num=0
C: veh=87 ... num=2
```

`num != 0` **只能**由 `CmdMoveRailVehicle` 的冻结分支产生（`train_cmd.cpp:4598`）：

```cpp
if (src->IsSegmentFront()) {
    if (src->unitnumber_backup == 0 && src->unitnumber != 0) {
        src->unitnumber_backup = src->unitnumber;   // ← num = 2 就是这里写的
    }
    src->unitnumber = 0;
}
```

⇒ **客户端在拖拽过程中执行了这个分支，服务端没有。**

而该分支的判据正是 `src->IsSegmentFront()`（★）。终态 ★ 两端相同，
但**这一步读的是当时的 ★** —— 说明 **★ 在命令执行过程中两端不同，之后才收敛**。

关键时序（同一函数内）：冻结分支在 `:4598`，而 ★ 的写入
（`src->SetSegmentFront()`）在其后 `:4670` 的 `move_chain` 块里。
⇒ **同一条命令里，先读 ★（冻结）后写 ★（打标记）**。
于是两次拖拽（帧 6290 / 6293）会形成"第一次打 ★、第二次读 ★"的依赖链 ——
一旦第一次的 ★ 落点两端不同，第二次的冻结分支就会一端执行、一端不执行。

### 23.5 修正 §22.2 的一个说法

§22.2 说"两端都带 ★，段结构一致"——这只在**终态**成立。
现在有证据表明 **★ 在命令执行中曾经不同**（否则 `num` 不会一端 0 一端 2）。
所以 KI-738（把 ★ 加进校验和）**方向是对的**，只是校验和只在帧末取一次，
看不到命令执行**中途**的差异。

### 23.6 下一步（需要更强的观测，代价更高）

要看清"第一次拖拽把 ★ 打在哪里"，必须记录**命令执行过程中的 ★ 变化**，
而不是帧末快照。两个方案：

1. **在 `CmdMoveRailVehicle` 的 ★ 写入点打一行**（`src->SetSegmentFront()` 附近，
   含 `src->index` / `moved_block_tail->index` / `original_dst_head->index` /
   `moved_was_caronly` / `TrainHasEngine(src)` 等判定输入）。这需要玩家再跑一次，
   且只能看到"打了谁"，看不到"为什么两端判定不同"。
2. **先做静态推演**：这条命令的 ★ 判定输入里，有没有依赖"本地/客户端特有"的量
   （例如依赖被拖车辆的**顺序**、依赖 `original_dst_head` 是否为空 —— 而后者与
   玩家拖拽的**落点**有关）。若两端落点解释不同，那是命令参数层面的问题。

**建议先走方案 2**（零成本、不需要玩家再跑），若推不出再走方案 1。

## 二十四、时间线推翻"拖拽致病"：**同帧载入、之后只有客户端跑偏**

### 24.1 两端报告的帧号（`desync-*T202521Z.log`）

| | 载入帧 | 最后一次成功同步 | 失配帧 | 失配前命令 |
|---|---|---|---|---|
| 客户端 | **5038** | 5000 | **5100** | 无（只有 `CmdPause 0` @5039） |
| 服务端 | **5038** | — | **5447** | 无 |

拖拽命令在 **4587 / 4590** 帧 —— **早于两端的载入帧，也早于 5000 那次成功同步**。

⇒ **拖拽之后同步是通过的（5000）。** 所以"拖拽直接致病"不成立。

### 24.2 两端在同一帧（5038）载入，之后只有客户端跑偏

- 服务端载入 5038 后一直保持 `veh87 pri=1 / fol=0`（到 5447 才报失配）；
- 客户端载入 5038 后到 5100 **就已**是 `veh87 pri=2 / fol=5 / unb=2 / bor=1`；
- 这 62 tick 内**没有任何命令**。

⇒ 同一个快照、同一个二进制，两端载入后结果不同。

### 24.3 读档本身是**幂等**的（已实测）

用临时钩子在 `AfterLoadVehiclesPhase2` 前后各导出一份全车状态：

| 载入的存档 | BEFORE | AFTER |
|---|---|---|
| 服务端 `...202531Z.sav` | `87: seg4 pri1 fol0 unb0 bor0` | **完全相同** |
| 客户端 `...202521Z.sav` | `87: seg4 pri2 fol5 unb2 bor1` | **完全相同** |

⇒ **读档重建没有改动任何字段**。所以：
- 服务端的 `87=1` 是它载入时的状态；
- 客户端的 `87=2/fol=5` **也已经存在于它载入时的状态**。

### 24.4 于是矛盾点是明确的

两端从 **同一帧（5038）载入**，服务端读到 `pri=1/fol=0`，客户端读到 `pri=2/fol=5`。
若两者读的是**同一份快照**，而读档又是幂等的，则**两份"快照"内容必然不同**。

⇒ 下一步唯一有意义的问题是：**客户端 5038 帧载入的那份数据，与服务端内存里的状态是否真的相同。**
可能的分支：
1. 客户端**不是**从服务器快照载入，而是载入了本地存档（例如手动 load / 自动存档），
   其内容与服务器不同 —— 那"不同步"是**必然**结果，不是代码缺陷；
2. 是同一份快照，但载入时**进程已有旧状态**（客户端原本已在游戏中，再 load），
   残留量（OrderList 池顺序、段表）让重建走了不同分支 —— 属**读档残留**缺陷；
3. 快照传输/序列化丢字段。

**分支 1 与 2 的区别，用现有日志无法判定**（日志不记录"载入的来源"与"载入前是否已在游戏中"）。

### 24.5 需要的唯一一条新证据

在载入处记录一行：**载入来源**（本地文件 / 网络快照）、**载入前是否已有车辆**
（`Vehicle::Iterate()` 计数）、以及载入后 veh87/88 的 `pri/fol/unb`。
这一条就能把上面三个分支砍到唯一一个。

这不是探针，是读档路径上的一次性日志（`DEBUG(sl, ...)` 级别），可以留在代码里。

## 二十五、玩家澄清（2026-12-05）：拖拽是**导火索**，且**稳定复现**

玩家原话：

> 「我澄清，拖拽就算不直接导致了不同步，也是引爆它的导火索。我让地图里的所有载具停运，
> 然后再将两段合链，我数三下之后客户端控制台就开始写不同步日志，再数两下服务端开始写。
> 很多次都这样」

### 25.1 这两句话的信息量

1. **`所有载具停运`** —— 排除了"运行中列车 tick 干扰"这一整类可能。
   地图静止、只有一次合链操作，因此分叉**必然由那次合链产生**。
2. **"数三下"报客户端、"再数两下"报服务端** —— 约 3 秒 / 5 秒。
   OpenTTD 约 30 tick/s ⇒ 客户端约 **90 tick 后**首次报出，
   这与多份日志里"最后同步 +100 帧失配"的常数**吻合**。
   ⇒ **合链那一刻就已经分叉，只是要等下一次周期校验才报。**
3. **"很多次都这样"** —— **确定性复现**，不是时序竞争。

### 25.2 **撤回 §24 的「拖拽致病不成立」**

§24 我据 `Last sync 5000 > 拖拽 4590` 推出"拖拽之后同步是通过的"。
**这个推断作废**：`Last sync at` 是**同步计数/存档里记录的值**，
不是"在该帧真实完成过一次校验"的证据；而它又与"数三下就报"的实测**直接矛盾**。
⇒ **帧号矛盾时不得用它反推因果**（同一个错误我在 §17.4 已经犯过一次，这是第二次）。

**玩家的实测观察（稳定复现、可数秒数）优先级高于我对日志时间线的反推。**

### 25.3 与 §22 的硬结论完全一致

§22 已测出：**两端 `pri` 完全互换**（`87=1/88=2` 对 `87=2/88=1`），
而 `pri` **只能由命令路径改写**（`R3RReelectControlSegment` 的 `=0`、
`R3RRenumberPriorities` 的重排、`DECOUPLE`/`DEPOT-PARK`）。

⇒ **合链当场就把 pri 排反了**，之后 90 tick 后校验和报出来。
这与玩家"数三下"完全吻合，**§22 的结论因此被实测支持**。

### 25.4 于是真问题收敛为一个

`R3RRenumberPriorities()` 是**确定性稳定排序**（同输入必同输出），
而 `chain order` 实测两端相同、段结构相同。那么两端 pri 排反，
**只可能因为进入它时"段集合"或"某段的 pri"已经不同**。

§23.4 已抓到一条铁证支持"段集合曾不同"：**`unb`（`unitnumber_backup`）一端 0 一端 2**，
而它只能由 `if (src->IsSegmentFront())` 冻结分支写出
⇒ **★ 在中途一端有一端无**。

⇒ **追到 `CmdMoveRailVehicle` 打 ★ 的那段条件**：

```cpp
if (move_chain && original_dst_head != nullptr && moved_block_tail != nullptr &&
    !HasFlag(move_flags, MoveRailVehicleFlags::Virtual) &&
    (moved_was_caronly || TrainHasEngine(src))) {
    if (moved_block_real_artic) { /* 不打 ★ */ }
    else { src->SetSegmentFront(); moved_block_tail->SetSegmentBack(); }
}
```

**下一步：逐个核对这 4 个判据里有没有依赖"本地/客户端特有"或"顺序敏感"的量。**

### 25.5 静态推演：`R3RSyncChainAfterDepotEdit()` 的三步顺序里存在**自反馈**

`R3RSyncChainAfterDepotEdit()`（`:8282`）只做三步：

```cpp
R3RRenumberPriorities(chain);                    // ① 稳定重排
R3RReelectControlSegment(chain, "depot-edit");   // ② 可能把某段 pri 置 0 再重排
R3RSyncDrivingOrders(chain, false);              // ③ 按 pri 最小者决定"跟随谁"
```

而 ② 的内部（`:7310`）是：

```cpp
Train *const cur = R3RGetLowestPriority(segs);       // 当前 pri 最小者
OrderList *ol = cur->GetEffectiveOrders();           // ★ 借用态下走 follow 表
Train *const holder = R3ROrderListHolderInChain(chain, ol);   // 判据 s->orders == ol
if (holder == nullptr || holder == cur) return;
holder->r3r_priority = 0;                            // 让持表者排最前
R3RRenumberPriorities(chain);
```

**自反馈点**：`ol` 取的是 `GetEffectiveOrders()`，而它在**借用态**下返回
`r3r_follow_orders`。于是：

- 若链头此刻 **未借用** → `ol` = 链头自己的表 → `holder` = 链头 = `cur` → **return，不改**；
- 若链头此刻 **已借用**（`fol != 0`）→ `ol` = **被跟随者那张表** →
  `holder` = 被跟随者 ≠ `cur` → **`holder.pri = 0`** → 重排后**被跟随者升为第 1**，
  链头降为第 2。

⇒ 这**正好**产出实测的两端形态：
- 服务端 `87 pri=1`（未借用 ⇒ 不改）
- 客户端 `88 pri=1 / 87 pri=2`（已借用 ⇒ 88 被提到最前）

**结论：客户端的 veh87 在进入第 ② 步时，已经处于借用态（`fol=OL#5`）。**
而 `fol` 唯一可能在这之前被设上的地方，是 `ArrangeTrains()` 之后、
`R3RSyncChainAfterDepotEdit()` 之前的 DEPOT-PARK 块
（`:4555` 附近的 `R3RBeginBorrow(src_head, src->r3r_follow_orders, ...)`），
或 `R3RSyncDrivingOrders()` 在第 ③ 步之前的**另一次**调用。

⇒ **分叉点在第 ①~② 步之间，或更早的 DEPOT-PARK 块。**
下一步必须看到"每秒/每步各段的状态"，光看终态无法区分。

### 25.6 于是本轮做一个能一次定案的观测（不写文件、只在 desync 报告里输出）

在 `R3RSyncChainAfterDepotEdit()` 的**入口和出口**各记录一行"段快照"
（每个段：index / pri / borrowed / fol / ol / eff），存进一个**小的环形缓冲**
（只在内存、上限 24 条、每次 `CmdMoveRailVehicle` 产生 4 行左右）。

好处：
- 玩家**不需要改启动参数、不需要再跑额外步骤**，正常复现即可；
- 下次 desync 报告里会直接带上"合链过程中每一步两端的段状态"，
  两端一对比就知道差异是在 ① 之前、② 之中还是 ③；
- 开销可忽略（一次拖拽 4 条短字符串），不进任何判定。

## 二十六、**根因确定**：进入 `R3RSyncChainAfterDepotEdit` 时 `pri` 已不同（1 vs 3）

日志：`desync-client-*.220655Z.log` / `desync-server-*.220704Z.log`
（两份互为主备，内容一致，结论不受影响）。

### 26.1 决定性读数

两端**各自**记录的 `depot-edit` 轨迹：

| | `in`（进入时） | `out`（退出时） |
|---|---|---|
| **服务端** | `[87 **pri=1** bor=0 fol=0 ol=4] [88 pri=1 ol=5]` | `[87 pri=1] [88 **pri=2**]` |
| **客户端** | `[87 **pri=3** bor=0 fol=0 ol=4] [88 pri=1 ol=5]` | `[87 **pri=2 bor=1 fol=5**] [88 pri=1]` |

**关键：差异在进入函数之前就已经存在。**
- 服务端：`87 pri=1`；客户端：`87 pri=3`。
- 两端 `chain order` 都是 `[87>88]`（**只有两段**）。

### 26.2 为什么 `pri=3` 是决定性的

`R3RRenumberPriorities()` 对 N 个段只会赋 **1..N**。
现场是**两段**链，合法取值只有 `{1,2}`。

⇒ **客户端的 `87 pri=3` 不可能是重排的产物，它是被单独赋值留下的残留。**

而 `88 pri=1` 与 `87 pri=3` 并列，说明客户端在更早的时刻**曾经有 3 个段**
（重排给过 1/2/3），随后其中一段被拖走，留下了 `pri=3` 这个"空洞"。

⇒ **两个段的 pri 集合已经不再是 `{1,2}`，`R3RRenumberPriorities()` 的稳定排序
在两端就从不同的输入出发** ⇒ 必然排出不同的控制段。

### 26.3 因果链（完整闭环）

1. 第一次 `CmdMoveRailVehicle 88,100,1`：客户端一侧曾形成 **3 段**链，
   重排得到 1/2/3；随后拆分留下 `87=3`。
   服务端同一时刻不是这个形态（`87=1`）。
2. 第二次拖拽进入 `R3RSyncChainAfterDepotEdit(87)`：
   - 服务端 `87=1, 88=1` → 重排后 `87=1, 88=2` ⇒ `87` 是控制段 ⇒ **不借用**、不变；
   - 客户端 `87=3, 88=1` → `R3RGetPriorityHead()` 取最小 = **88** ⇒ `owner != chain`
     ⇒ 走 else 分支 ⇒ `87.borrowed=1`、`fol=88 的表`。
3. 之后 ②`R3RReelectControlSegment` 因 87 已借用，`GetEffectiveOrders()` 返回 88 的表，
   `holder` 判定为 88 ⇒ `88.pri=0` 再重排 ⇒ 终态 `88=1 / 87=2`（**与实测完全一致**）。
4. 约 90 tick 后周期校验和报出不同步。

### 26.4 所以真正的缺陷有两层

- **第一层（直接原因）**：`r3r_priority` 可以在**只剩 N 个段**时仍大于 N。
  `R3RRenumberPriorities()` 只在**被调用时**才压实编号；一旦某段被拖走而
  没有立即重排，就会留下空洞。两端对这个空洞的处理路径不同 ⇒ 控制段选举不同。
- **第二层（放大器）**：`R3RReelectControlSegment()` 用
  `cur->GetEffectiveOrders()` 找持表者，该函数在**借用态**下返回别人的表，
  于是"持表者"被判定为被跟随者，把对方的 pri 提到 0 —— **借用关系反过来改写优先级**，
  形成 §25.5 描述的自反馈。

### 26.5 修法方向（待玩家拍板）

**A. 让 `pri` 永不留空洞（推荐）**：
在 `CmdMoveRailVehicle` 的每个提交点（`DEPOT-PARK` 块之后、
`R3RSyncChainAfterDepotEdit` **入口**）先无条件调用 `R3RRenumberPriorities(chain)`。
但注意：`R3RRenumberPriorities` 本身是"按现有 pri 排序后重赋 1..N"，
**它不能修复 `{3,1}` 这种输入**——它会把 `88`(1) 排第 1、`87`(3) 排第 2，
结果仍是 `88` 当控制段。⇒ **必须先定义一个与"当前 pri 值"无关的重排依据**
（例如按链上物理顺序，或按"持表者优先"），否则重排只会把这个错误固化。

**B. 修正 `R3RReelectControlSegment` 的判据**：
用 `R3ROrderListHolderInChain()` 时不应传 `GetEffectiveOrders()`（借用态会串味），
而应传"该段自己持有的表"（`s->orders`），使"谁真正持表"与"谁在借用"解耦。

**C. 双管齐下（A+B）**：A 保证编号不空洞，B 保证借用态不再反向改写优先级。

**结论：B 是治本的点**——即使 pri 有空洞，只要"持表者判定"不把
"当前借用的表"当成"自己的表"，就不会出现"被跟随者被提为控制段"的翻转。

### 26.6 待办

- [ ] 玩家确认选 A / B / C
- [ ] 实现后需要一次联机回归（玩家的"停运全部载具 + 合链"是最快复现法）

## 二十七、修法落地：`R3RRenumberPriorities()` 拒绝陈旧优先级（KI-741）

### 27.1 修法

`R3RRenumberPriorities()` 开头增加**输入自洽性检查**：

```cpp
// 收集现有 pri，排序后必须是 {1,2,...,N}
bool compact = true;  // 逐位比对
if (!compact) {
    // 陈旧/重复/越界值不可信 ⇒ 改用链的物理顺序（segs 已是 chain->Next() 顺序）
    for (size_t i = 0; i < segs.size(); i++) segs[i]->r3r_priority = (uint16_t)(i + 1);
    return;
}
// 否则走原来的稳定排序，逐字不变
```

### 27.2 为什么这样就能修掉本次不同步

| | 修复前输入 | 修复前输出 | 修复后 |
|---|---|---|---|
| 服务端 | `{1,1}`（不紧凑） | 稳定排序 ⇒ 并列按物理序 ⇒ `87=1, 88=2` | **`87=1, 88=2`（不变）** |
| 客户端 | `{3,1}`（不紧凑） | 88 更小 ⇒ **`88=1, 87=2`（翻转）** | **`87=1, 88=2`（与服务端一致）** |

⇒ 两端从**同一输入语义**（"两段、物理顺序 87 在前"）出发，得到**相同**的控制段，
`R3RSyncDrivingOrders()` 不再一端自持 / 一端跟随 ⇒ **不产生 `bor=1 fol=5`**。

**关键：服务端行为逐字不变**（原本就与物理顺序一致），只有"输入已不自洽"的
客户端被拉回确定结果。对合法输入零语义变化。

### 27.3 验证

- 编译：`[2/3] train_cmd.cpp.obj` → `[3/3] Linking`，`RC=0`，`error C|warning C` **0**。
- 加载现有存档（`desync-server-...202531Z.sav`）运行 85 秒：进程存活、
  日志 0 字节、无 crash/assert。
- `std::sort` 在本文件已有 24 处使用，`<algorithm>` 无需新增包含。

### 27.4 仍未解释的一点（诚实记录）

`pri=3` 是在**上一次编辑**留下的：某次曾有三段、重排给过 1/2/3，
之后一段被拖走，而**没有任何一次 `R3RRenumberPriorities()` 覆盖到该链**
（`R3RSyncChainAfterDepotEdit` 只对传入的 `src_head`/`dst_head` 各重排一次，
拆出来的另一条链可能没有被传进去）。

本轮修法让"陈旧值不再影响结果"，**但空洞本身仍会产生**。
若要根治，还需在每次拖拽/拆分后对**所有**结果链各重排一次 ——
那是更大范围的改动，留作后续 KI（建议编号 KI-742，未实施）。

### 27.5 复测判据

1. `depot-edit in` 两端**逐字相同**（尤其 `pri`）；
2. `depot-edit out` 两端 `bor`/`fol` **均为 0**；
3. 不再出现任何 `pri > 段数` 的读数；
4. 无新的 desync 报告。

## 二十八、KI-741 生效但**仍有不同步**：差异转移到 seam 的 `hold`（第五次回环 06:32）

日志：`desync-client-*.223147Z.log` / `desync-server-*.223155Z.log`（均晚于 06:17 的 exe ⇒ 修复版）。

### 28.1 KI-741 确实修好了它该修的

| | `in` | `out` |
|---|---|---|
| 服务端 | `[87 pri=1] [88 pri=1]` | `[87 pri=1] [88 pri=2] bor=0 fol=0` |
| 客户端 | `[87 pri=**3**] [88 pri=1]` | `[87 pri=1] [88 pri=2] bor=0 fol=0` |

⇒ **`out` 两端完全一致**，`bor`/`fol` 都是 0，**上一轮那个"控制段翻转 / 变成跟随者"
的机制已被修掉**。客户端 `in` 仍是 `pri=3`（KI-742 的空洞仍在产生），
但它**不再影响结果**。

### 28.2 剩下的差异是**另一处**（全文逐行 diff 结果）

车辆行 **98 vs 98 全部相同**、段行相同、`pri!=1:` 相同、`chain order` 相同。
唯一实质差异：

```
S: seam follower=0 leader=33 seam_car=59 tile=15504717 tick=5213 hold=550
C: seam follower=0 leader=33 seam_car=59 tile=15504717 tick=5213 hold=390
                                                        ^^^^^^^^ 差 160
```

另有一行只在服务端出现：

```
coverage: MISSING from checksum, kind=13
```

（其余 diff 都是无害的：`depot-edit in` 的历史行、命令日志条数、
`Last sync at`、客户端编号等运行环境字段。）

### 28.3 初步判断

- `hold` 是一个**计数器**（`tick=5213` 相同、`follower/leader/seam_car` 全同），
  两端差 160 —— 像是"等待被累加的 tick 数"在某条路径上**一端加了两端没加**
  （或加了不同的次数）。
- `coverage: MISSING from checksum, kind=13` 提示**有一类状态没进校验和**，
  这正是 `hold` 能悄悄分叉 160 的原因。

### 28.4 下一步

1. 查 `seam` 表里 `hold` 字段的语义与全部自增点；
2. 查 `kind=13` 是什么（`coverage` 是既有的"校验和覆盖面"自检），
   确认 `hold` 是否就是未覆盖项之一。

**注意**：本轮不同步与 KI-741 无关（那个已修好），是**独立**的第二个缺陷。

### 28.5 更正 §28.2：`hold` 差异是**取样时刻不同**，不是分叉

- 客户端在帧 **12900**（`0x3264`）报错，服务端在帧 **13224**（`0x33A8`）报错，**相差 324 帧**；
- `hold_calls` 每 `R3R_DECOMP_PROBE_INTERVAL(=4)` tick 自增一次，
  差 160 次 ⇒ 折合 **160 × 4 = 640 tick**，而 324 帧在 `DL:16` 下正好推进约 640 tick；
- ⇒ **640 与 324 帧的推进量吻合，`hold` 的差异完全由"两份报告取的时刻不同"解释。**

**因此 §28.2 把 `hold=550/390` 列为"唯一实质差异"是错的**（这已经是我第三次
犯「跨时刻快照对比」的错误：§十一的 `tile`、§16.4、以及这次）。

**结论：在各自报错的时刻，两端 R3R 状态完全一致**（车辆行 98 行、段行、`pri!=1`、
`chain order`、`out` 轨迹全部相同）。**剩余的不同步不在 R3R 状态里。**

### 28.6 那它在哪里

`coverage: MISSING from checksum, kind=13`（`R3RDSK_DEPOT_SELF_RELEASE`）提示
**有一类会话态写进了存档却没进校验和** —— 这类状态分叉时**无声**。
但它是"覆盖面报告"，不是分叉本身。

由于：
- R3R 车辆/段/会话计数/校验和覆盖项全部相同；
- 用户已让**所有载具停运**，坐标、速度都是静止值且相同；

⇒ 剩余分叉只能在**原生模拟量**（预留状态、信号、缓存）或
**未进校验和的那类会话态**上。

### 28.7 可用的定位工具（已确认存在）

`src/core/checksum_func.hpp:47` 有 `ShouldLogUpdateStateChecksum()` +
`DEBUG_UPDATESTATECHECKSUM`，类别名 **`statecsum`**，会**逐项**打印
「日期; 帧号; 公司; 当前校验和; 文件:行号 具体分量」。
但它被 `#ifdef RANDOM_DEBUG` 包着 —— 需要确认当前构建是否定义，
未定义则要重编才有，且 `RANDOM_DEBUG` 会改变随机数行为，**不宜用于复现**。

⇒ 更稳的办法：**给 `DEPOT_SELF_RELEASE`（kind=13）补上校验和遍历**
（与 L-13/L-15 同类修法），让这类状态一旦分叉就能立刻被点名。
这是"补覆盖"而非"加探针"，符合既有口径。

## 二十九、玩家怀疑：链头 == moving front 但无 can-lead-train（2026-12-05）

玩家原话：「1953年1月的存档内，公司1存在机车推车行驶，链头等于movingfront
但没有can-lead-train的情况。这个问题和不同步有关吗」

### 29.1 代码事实（已核实）

**1. `Train::CanLeadTrain()`**（`train_cmd.cpp:24030`）依次判：
`HasCab` → 铰接件取首引擎件 `IsEngine()` → 否则 `IsEngine() || IsDualHeadRear()`。

**2. R3R 会把"引擎位"嫁接给普通车厢**：`SetSegmentTailFakeEngine()`
（`vehicle_cmd.cpp:589`）与 `MakeConsist()`（仅车厢编组）都会给车厢引擎位。
其后果在 `train_cmd.cpp:310-317` 有明确记载：
> "A wagon stays a wagon though: it has no cab, so it must not mask the
> TCF_NO_DRIVING_CAB (32 km/h) limit ... so the fake engine was silently
> exempting every R3R segment from the limit."

⇒ **所以"链头没有真正的驾驶室"在 R3R 里是常态**（假引擎车厢），
而 `CanLeadTrain()` **会返回 true**（最后一条兜底是 `IsEngine()`）。

**3. R3R 为此加了 `R3RLeadingEndHasDrivingCab()`**（`:322`）：额外排除
「`IsEngine()` 但原型是 Wagon 且无 `HasCab`」的假引擎。该函数**只用于反向**。

### 29.2 **这是真正的缺口：`TCF_NO_DRIVING_CAB` 只在"倒车"时判定**

`ConsistChanged()`（`train_cmd.cpp:639-641`）：

```cpp
if (driving_backwards && !R3RLeadingEndHasDrivingCab(this->Last())) {
    this->tcache.cached_tflags |= TCF_NO_DRIVING_CAB;
}
```

而 `GetMovingFront() = IsDrivingBackwards() ? Last() : First()`
（`vehicle_base.h:543`）。

⇒ **玩家观察到的"链头 == moving front（即非倒车）"这种情况下，
前方就是那条假引擎车厢，但上面这个 `if` 根本不会执行**
—— 列车由"没有驾驶室的车厢"领头，却**完全没有** no-cab 限制，
订单条件与限速都按"有驾驶室"处理。

**这不是推测，是代码结构上的空洞**：那个 `if` 只在 `driving_backwards` 为真时才看
"前端能不能开"，正向时**完全不检查**。

### 29.3 它确实**能**造成不同步（机制成立）

`TCF_NO_DRIVING_CAB` 不只是限速，它**改变模拟分支**：

| 位置 | 作用 |
|---|---|
| `order_cmd.cpp:5240` | 订单条件 `OrderConditionVariable::DrivingBackwards` ⇒ **决定是否跳过订单** |
| `tracerestrict.cpp:826` | 路由限制状态 ⇒ **改变寻路/预留结论** |
| `train_cmd.cpp:1627` | 32 km/h 限速 |

而 `cached_tflags` 的同步属性是**三重缺失**：

1. **不在任何校验和里** —— `R3RUpdateStateChecksum()` 无 `tcache`/`tflags` 项
   （已 grep 确认）；原生校验和只覆盖 tick/日期/资金/基础设施 + 一处寻路结论。
2. **会存档** —— 写在 `VENC` chunk（`vehicle_sl.cpp:1775`）。
3. **读档时"存档值覆盖重算值"** —— `CheckVehicleVENCProp()`（`:1888-1895`）：
   ```cpp
   if (v_prop != venc_prop) { v_prop = venc_prop; LogVehicleVENCMessage(...); }
   ```
   ⇒ 即使读档后重算出的 `cached_tflags` 是正确的，也会被**存档里的旧值覆盖**；
   而且覆盖是静默的（只进 desync msg log，不进 desync 报告）。

**⇒ 结论：这是一个「改变模拟分支 + 会存档 + 不进校验和 + 读档可被旧值覆盖」的量，
与我们已修的 KI-737/738 完全同类，是教科书式的"无声分叉"来源。**

### 29.4 但它**不是本次不同步的直接证据**

必须说清楚：本次日志里
- `grep -ci "venc|cached_tflags|driving cab"` 两份均为 **0**；
- 报告里**没有** `DumpDesyncMsgLog` 段（`LogVehicleVENCMessage` 走的是 msg log）；

⇒ **无法从现有日志判断两端 `cached_tflags` 是否真的不同。**
所以：**机制成立，但与本轮 desync 的因果关系尚未证实。**

### 29.5 下一步（廉价、决定性）

按 `fl=` 的同一套路，在 desync 摘要的车辆行再加一个 `tf=`（`tcache.cached_tflags`），
并把 `TCF_NO_DRIVING_CAB` 单列一位。这样下次复现就能直接看出：
- 两端 `tf` 是否不同；
- 若不同，是哪一位（`TCF_NO_DRIVING_CAB=0x10`）。

是否同时把 `cached_tflags` 加进**校验和**，建议分开决定：
- 摘要只读、零风险，可先做；
- 加进校验和会提高检出率，但也可能把"读档覆盖旧值"这类
  正常但可疑的差异提前暴露，需玩家拍板。

### 29.6 与"机车推车行驶"的关系

玩家描述的是「机车推车」——即列车由机车在**后面推**。这正是
`DrivingBackwards` 为真的场景，此时 `Last()` 是前端、由
`R3RLeadingEndHasDrivingCab(Last())` 判定，**这条路径是被处理过的**。

但玩家又说「链头 == moving front」——若链头是 `First()` 而 moving front 也是 `First()`，
那就**不是**倒车，与"推车"矛盾。
⇒ 两种可能，需要玩家确认：
- **(a)** 链头（`First()`）是一条假引擎车厢，列车正向行驶 ⇒ 落入 §29.2 的空洞；
- **(b)** 列车确实倒车（`Last()` 在前），但链头 `First()` 恰好没有驾驶室
  ⇒ 这是**正常**的（R3R 允许段链的尾端不是驾驶室），不是缺陷。

**必须先分清 (a)/(b)，否则会修错地方。**

### 29.7 玩家确认：**是 (a)**，并纠正我的一个理解错误

玩家原话：「链头是不能领车的假引擎真车底，链尾反而是真引擎。列车正向行驶，
movingfront等于链头等于不能领车的真车底。按你的说法就是A。」

⇒ 现场形态明确：
- `First()`（链头）= **假引擎、本质是车厢、无驾驶室**；
- `Last()`（链尾）= **真引擎**；
- **正向行驶** ⇒ `GetMovingFront() == First() == 链头 == 不能领车的那节`。

**⇒ §29.2 的空洞就是本现场：正向时前端没有驾驶室，但
`ConsistChanged()` 里那句 `if (driving_backwards && ...)` 根本不执行，
于是 `TCF_NO_DRIVING_CAB` 不会被置位。**

这是我上一轮提问时的判断偏差：我曾以为"假引擎在链头"只是段链的正常形态，
但对**正向行驶**而言，链头就是司机端，它必须有 cab —— 缺了就是缺陷，不是常态。

### 29.8 附带问题：`-c` 会让 `build/` 变成个人目录（玩家"手动启动很累"的真因）

`src/fileio.cpp:1004-1006`：
```cpp
if (!_config_file.empty()) {
    config_dir = _searchpaths[Searchpath::WorkingDir];   // ← 指定 -c 就把工作目录当配置目录
}
```

我这些轮测试都用 `-c "…\build\_t.cfg"`，于是 `build\` 被当成了个人目录，
里面出现了 `favs.cfg` / `hotkeys.cfg` / `private.cfg` / `secrets.cfg` /
`windows.cfg`（06:18）和 `save\autosave\`（06:32）—— 全是我的测试残留。

**这直接导致玩家启动内测版时，读档对话框指向 `build\save` 而不是
`C:/Users/冯洁敏/Documents/OpenTTD/save`。** 是我的操作污染了环境，不是程序本身的问题。

### 29.9 实测：`tf=` 生效，但**没有一辆车带 `TCF_NO_DRIVING_CAB`**

用玩家的 `Tredean Transport, 1953-01-04.sav` 加载后导出摘要：

- 61 辆车全部带 `tf=`；
- `tf` 取值只有 **`0` / `8` / `a`**（`8` = `TCF_SPD_RAILTYPE`，`a` = `8|2`）；
- **没有任何一辆的 `tf` 含 `0x10`**（`TCF_NO_DRIVING_CAB`）。

⇒ 玩家的"假引擎车厢领头、正向行驶"编组，**确实从头到尾没被置上 no-cab 标志**，
与 §29.2 的代码分析一致。

**但这同时说明：它不构成本次不同步的直接原因。**
因为该标志由链状态**确定性**算出，而两端链状态（段、★、pri、ol、chain order、`out` 轨迹）
已逐项确认相同 ⇒ 两端算出的 `tf` 也必然相同。

⇒ 结论：**这是一个真实的功能缺陷（列车由无驾驶室车厢领头却全速行驶），
不是本次 desync 的病因。** 两者必须分开处理。

### 29.10 待玩家拍板的三个方案

| 方案 | 内容 | 后果 |
|---|---|---|
| ① | 正向分支也调 `R3RLeadingEndHasDrivingCab(First())`，与上游语义完全对齐 | 那类编组被限到 **32 km/h**（玩法变化大） |
| ② | 只让**订单条件 / 路由限制**看到"无驾驶室"，但不加 32 km/h 限速 | 折中；需拆开 `TCF_NO_DRIVING_CAB` 的两处用途 |
| ③ | 维持现状，只用 `tf=` 观测 | 零风险，但缺陷保留 |

**②的难点**：`TCF_NO_DRIVING_CAB` 是一个标志三处用途
（订单条件 `:5240`、路由限制 `:826`、限速 `:1627`），要拆就得新增一个"逻辑无驾驶室"
标志专门给前两处用，改动面比 ① 大。

### 29.11 环境修复（玩家"手动启动很累"的真因）

`src/fileio.cpp:1004-1006`：**指定 `-c` 会把 `Searchpath::WorkingDir` 当配置目录**。
我这些轮测试全部用 `-c "…\build\_t.cfg"` ⇒ `build\` 被当成个人目录，
被写入 `favs.cfg`/`hotkeys.cfg`/`private.cfg`/`secrets.cfg`/`windows.cfg`（06:18）
与 `save\autosave\`（9 个 netsave，06:32，共 116 MB）。

**已清理**：删除上述 5 个 cfg 与 `build\save\`（`_repro.cfg` 保留，它是 9 月的旧文件）。
清理后**实测**：直接运行 `build\openttd.exe`（不带 `-c`）**不再生成** `build\save` 或 cfg 文件
⇒ 个人目录回到 `C:/Users/冯洁敏/Documents/OpenTTD`，读档对话框会指向其 `save\`。

**结论：以后启动内测版直接双击/运行 `build\openttd.exe` 即可，不要加 `-c`。**
（`-c` 仅用于我这边需要隔离配置的自动化测试，且应指向工作区外或测试后清理。）

## 三十、**零操作 + 全停 + 重连两次仍不同步**：分叉在"载入"这一侧（第七次回环 07:22）

玩家原话：「这回我把所有列车都停止了，还重新连接了两次。这两次中间没有任何人进行
任何操作，只是游戏在正常的时间流动tick。合链与否不记得了。但总之，还有一个合链之外的问题」

### 30.1 决定性读数

`desync-client-20261204T232208Z.log`：
```
Desync at:                23:22:08
In game date: 1920-02-26 (59,13), 00001CE5     ← 失配帧
Game loaded at: 1920-02-26 (58,13), (16 state ticks ago)
Last sync at:  1920-02-26 (58,13), 00001CD5     ← 载入帧
```

**`失配帧 0x1CE5 − 载入帧 0x1CD5 = 0x10 = 16`，恰好 16 帧。**
且 `Last sync at` 与 `Game loaded at` 是**同一个帧、同一个日期**。

⇒ **客户端载入后 16 tick 就失配**，这 16 tick 内**没有任何命令**、**所有列车停运**。

### 30.2 这条读数把可能性砍到只剩一类

零命令 + 全停 ⇒ 没有 `CmdMoveRailVehicle`、没有 `Couple()`、没有 tick 内的编组变化。
那么"载入后 16 tick 就不同"只能有两种解释：

**(H1) 存档没有完整还原"参与校验和"的状态。**
客户端状态 = 存档内容 + 读档重算；服务端状态 = 它自己的内存。
若某个被校验的量**不入档**（或入档后还原不回去），客户端一载入就与服务端不同，
之后无命令也不会自行收敛 ⇒ **下次定期校验必报**。
这完美解释"重连两次都不同步"、"不需要任何操作"。

**(H2) 校验和本身的计算是不确定的（假失配）。**
若 `R3RUpdateStateChecksum()` 里对 `std::unordered_map` **未排序**就遍历，
则两端虽然**状态完全相同**，求和顺序不同 ⇒ 校验和不同 ⇒ **误报**。
服务端是长跑的容器（插入历史长），客户端是刚读档重建的容器（插入历史短），
桶顺序天然不同 ⇒ **必然、可重复地误报**。

**H2 有一条强旁证**：前几轮多次出现「R3R 摘要两端逐行完全相同、却仍然报失配」。
若状态真相同而校验和不同，那就不是状态分叉，而是**校验和算法/顺序问题**。

### 30.3 下一步（先查 H2，成本最低且能一举解释历史现象）

逐个检查 `R3RUpdateStateChecksum()` 里对无序容器的遍历：
是否都做了 `keys.push_back` + `std::sort` + 按序遍历。
已知 `_r3r_depot_self_release` / `_r3r_couple_partial_reserve` 两处是**排过序的**，
但其余 13 张会话表**尚未逐一核对**。

### 30.4 **H2 否证**（诚实记录）

那 4 处"未排序"的遍历（`_r3r_decomp_seams` / `_r3r_couple_commit_fail` /
`_r3r_couple_no_target` / `_r3r_couple_wait_heals`）声明为
**`btree::btree_map`**，`_r3r_waiter_purged` 等是 **`btree::btree_set`** ——
都是**有序容器**，直接遍历即确定顺序。注释"有序容器：直接遍历即为确定顺序"是正确的。
⇒ **H2（校验和顺序不确定导致误报）不成立。**

### 30.5 **H1 成立：找到具体差异 —— `unitnumber_backup`（veh=0，1 vs 0）**

两端全文 diff（本次日志）唯一的**状态**差异：

```
S: veh=0 seg=2 pri=2 ... num=1 ... | spd=0 ... tile=15504717 st=a
C: veh=0 seg=2 pri=2 ... num=0 ... | spd=0 ... tile=15504717 st=a
                              ^^^^^ unitnumber_backup
```
（另一处 `seam ... hold=134 / 0` 是探针计数器，服务端已跑 4024 tick、客户端才 16 tick，
属时间差，非状态差 —— 与前几次同类，**不计为证据**。）

**`unitnumber_backup` 明确在校验和里**：
`R3RUpdateStateChecksum()` 内 `((uint64_t)v->unitnumber_backup << 16)`。
⇒ **它不同 ⇒ 校验和必不同 ⇒ 必然报失配。** 零命令、全停也照报，与玩家观察完全吻合。

### 30.6 为什么它会不同：**读档路径会改写它，服务端不会**

| 位置 | 行为 |
|---|---|
| `train_cmd.cpp:7429` `R3RReleaseStaleNonSegmentUnitNumbers(chain)` | 只在 `R3RRebuildCouplePriorities()` 里调用，而后者**只从 `AfterLoadVehiclesPhase2()` 进入** |
| `:4140` `R3RReleaseParkedUnitNumber()` | 把 `unitnumber_backup` **清零** |
| `:4245` 一带"取回自己的号"块 | `unitnumber = unitnumber_backup; unitnumber_backup = 0;` |
| `:4601` 拖拽冻结分支 | `unitnumber_backup = unitnumber;` |

⇒ **这些是"只在读档时执行的状态迁移"，而服务端从不重载 ⇒ 服务端永远不执行。**

- 服务端：内存里的值（`num=1`）保持不动；
- 客户端：每次载入都跑一遍迁移 ⇒ 被清零（`num=0`）；
- 迁移**没有版本门控**（不是 `IsSavegameVersionBefore(...)` 那种一次性迁移），
  所以**每一次**重连都会重跑。

⇒ **"重连两次都不同步、不需要任何操作"完全由此解释。**

### 30.7 这解释了更早的一批现象

- §21 里 `S: veh=87 num=0 / C: veh=87 num=2` —— 我当时把它当"下游表现"、
  甚至当作"★ 中途不同"的旁证。**其实它就是分叉本身**（只是方向相反）。
- 之所以之前没抓住：每次都被更显眼的 `pri`/`fol` 差异吸引，而 `num` 排在行尾。

### 30.8 修法（待拍板）

根本问题是 **"读档期状态迁移"在联机里是单边执行的**。三种做法：

**A. 给迁移加版本门控（最小改动）**
只对"旧档"执行迁移：`if (IsSavegameVersionBefore(<修复版本>))`。
新档（已由新写入路径保证干净）不迁移 ⇒ 两端一致。
**风险**：需要确认那个"修复版本"之后写出的档确实是干净的，
否则存量幽灵号会留着（占池位、车号跳号，但不影响同步）。

**B. 让迁移在服务端也执行一次**
例如在存档写出时（`Save_R3VP` 之前）同样清理，使"存档内容"与"服务端内存"一致。
**优点**：语义正确，两端天然一致。**风险**：改动面稍大。

**C. 把 `unitnumber_backup` 移出校验和**
**不推荐**：它是真实的分配状态（占着号池位），移出等于放弃检测，
下次真分叉就检不出来了。

**建议 A+B 组合**：B 保证新档一致，A 保证老档只迁移一次。

### 30.9 存档层面的铁证（两端各自写出的 .sav 逐字段对比）

用 §17 的 `R3VP` 解析器直接读 07:21 的两份存档：

| | veh=0 | veh=1 | 其余 59 辆 |
|---|---|---|---|
| client `desync-client-...232018Z.sav` | **`unb=0`** | `unb=0` | 全同 |
| server `desync-server-...232026Z.sav` | **`unb=1`** | `unb=0` | 全同 |

**61 辆车里，两端存档只有 1 个字段不同：`veh0.unitnumber_backup`（0 vs 1）。**
其余 `pri` / `seg` / `bor` / `fol` 全部一致。

⇒ 这与"零操作、全停、重连两次仍必报"完全吻合，也解释了为什么之前几轮
一直在 `pri`/`fol` 上找不到东西 —— **这次根本没有那些差异**。

### 30.10 已确认的机制

1. `unitnumber_backup` **在校验和里**（`R3RUpdateStateChecksum()`：`<< 16`）
   ⇒ 它不同，校验和必不同 ⇒ 必报失配。**这是本次零操作 desync 的直接原因。**
2. **读档路径会把 1 变成 0**（实测）：加载 `server` 那份（`unb=1`）存档后，
   摘要里 veh0 变成 `num=0`。⇒ **载入即与服务端内存不同。**
3. 服务端从不重载 ⇒ 永远保留 1；客户端每次载入都被改成 0 ⇒ **每次重连必报。**

### 30.11 修法尝试一（已做，但**没有修掉**）

给 `R3RReleaseStaleNonSegmentUnitNumbers()`（`:7429`）加上与 settle 相同的
`if (!keep_saved_segment_state)` 保护 —— 它与同函数内其余改动本应同源，
却漏了这一处。

**实测结果：仍然 `num=0` ⇒ 不是它（或不止它）改的。**
该保护本身与 `R3RRebuildCouplePriorities()` 的既有设计意图一致
（`:7401-7407` 明写"读档是状态还原，不是状态规范化"），故保留，
但**必须说明它没有解决本次问题**。

### 30.12 剩余可疑点（下一轮直接查这三个）

读档路径上能把 `unitnumber_backup` 清零的写入点，按可达性排序：

| 位置 | 函数 | 备注 |
|---|---|---|
| `:4245` | `R3RRestoreUnitNumber(head)` | `unitnumber = backup; backup = 0;` —— 最可疑 |
| `:8318` | `R3RBorrowControlTraitsLive(chain, tag)` | `chain->unitnumber_backup = 0;`，被 settle 与 depot-edit 调用 |
| `:8179` | `R3RUnitNumberParkedByOther()` | 只读判定，但同族 |

若 `keep_saved_segment_state` 实际为 **false**（需下轮打印确认），则
`R3RSettleChainSegments(chain, "load")` 会跑，上述三者全部可达 —— 这与实测吻合。
⇒ **下一步第一件事：在 `R3RRebuildCouplePriorities()` 入口打印
`keep_saved_segment_state`**，一条就够。

### 30.13 另一条更保守的选项

`unitnumber_backup` 只是"停放的车号"，真正影响界面/分配的是它的下游
`unitnumber`（已在 KI-737 进校验和）。若确认"读档规范化"是**有意设计**，
则可以把 `unitnumber_backup` **移出校验和**，改为只在校验和里收 `unitnumber`。
**代价**：失去"号备份分叉"的检出能力；**收益**：立刻消除这类误报。
不建议先做，除非上表三个点都无法收敛。

## 三十一、玩家质疑设计：`unitnumber` 还需要 backup 吗？

玩家原话：「等等，我们的unitnumber还要back_up吗」

### 31.1 取证：这个字段其实有**三份副本**

| 副本 | 位置 | 是否入档 | 是否进校验和 | 谁在用 |
|---|---|---|---|---|
| ① 段行 `row->unitnumber` | `R3SG`（段身份表） | **是** | **是** | **界面显示优先用它** |
| ② `Vehicle::unitnumber`（活字段） | `VEHS` | 是 | 是（KI-737 起） | 原生到处在用（排序、显示兜底、分配） |
| ③ `Vehicle::unitnumber_backup` | `R3VP` | **是** | **是**（ `<< 16`） | 仅在②被借走时暂存 |

界面的解析链（`src/couple_group.cpp`）：

```cpp
UnitID R3RSegmentUnitNumber(const Vehicle *v) {
    const R3RSegmentRecord *row = R3RSegmentTraitRow(v);
    if (row != nullptr && row->unitnumber != 0) return row->unitnumber;  // ← 优先段行
    return v->First()->unitnumber;                                       // ← 兜底活字段
}
```

**⇒ 段行①才是"这个段自己的号"的权威住所，界面已经优先读它。**
`unitnumber_backup` 只是"为了把控制段的号搬进活字段②"而存在的中转站。

### 31.2 它为什么存在

KI-263 / 需求贰（玩家当初的诉求）：合链后**显示的车号应当跟着持排程的控制段走**。
实现方式选了"把控制段的号写进链头的活字段②，链头自己的号停进③"。
而 `VehicleNumberSorter`（`vehicle_gui.cpp:1827`）用的是 `a->unitnumber`（活字段②），
所以为了让列表排序与显示一致，才不得不真的去改② —— 这才需要③暂存。

### 31.3 结论：**确实可以不要**，但这是一个重构，不是改一行

去掉③的完整条件：

1. **不再把控制段的号写进链头活字段②**（各段②保持自己的号不动）；
2. 显示继续走①（**已经是这样了**，`R3RSegmentUnitNumber` 优先段行）；
3. `VehicleNumberSorter`（`:1827`）改为按①解析，否则排序键与显示键不一致；
4. 号池记账（`ReleaseID`/`UseID`）按②逐段各自独立，不再有"借出/归还"；
5. 解挂时**不再需要"取回自己的号"**（`R3RRestoreUnitNumber` 等 6 处清零逻辑可删）；
6. 存档兼容：`R3VP` 的 `unitnumber_backup` 键保留（老档能读），新档不再写。

**收益**：③以及围绕它的 6 处"借/还/清零"分支全部消失
⇒ §30 这类"读档单边改写 → 校验和失配"的整类 bug 从根上没有了。
**代价**：改动面覆盖 `train_cmd.cpp` 的 Couple / Decouple / depot-edit / settle 四处，
需要一次完整联机回归。

### 31.4 **KI-744 已修复并在本地验证**（不需要玩家跑）

#### 精确定位过程（全部在本地，用玩家已有的存档）

在 `AfterLoadVehiclesPhase2` 与 `R3RRebuildCouplePriorities` 里加 4 个探点，
加载 `desync-server-...232026Z.sav`（`veh0 unb=1 unit=5`）：

```
phase2:entry      veh0 unb=1 unit=5
rebuild:entry     veh0 unb=1 unit=5
keep_saved=TRUE   veh0 unb=1 unit=5
after:Rebuild     veh0 unb=0 unit=1     ← 就在这里被改掉
```

关键结论：
1. **`keep_saved_segment_state` 是 TRUE**（因为 `unitnumber_backup != 0`
   本身就让它为真）⇒ 所有带保护的 settle 都被跳过了；
2. **`R3RRestoreUnitNumber()` 从未被调用**（加打印确认，零次）；
3. 真正改它的是 **`R3RBorrowControlTraitsLive(chain, "load")`**（`:7610`）
   内部的「脱下」分支：`unitnumber = unitnumber_backup; unitnumber_backup = 0;`
   —— **读档时把借用态撤销了**。

#### 为什么这一定是病根

- 服务端从不重载 ⇒ 保留 `unit=5 unb=1`；
- 客户端每次载入都撤销成 `unit=1 unb=0`；
- 而 **`unitnumber`（KI-737）和 `unitnumber_backup` 都在校验和里**；
- 两端各自写出的存档逐字节对比：`veh0` 行恰好只在
  `offset 11`（`unitnumber` 5 vs 1）与号备份处不同，**其余 60 辆完全相同**。

⇒ 与玩家"零操作、全停、重连两次仍必报、载入后 16 tick 就报"完全一致。

#### 修法（已落地，仅 `src/train_cmd.cpp`）

把 `R3RRebuildCouplePriorities()` 里**三处** `R3RBorrowControlTraitsLive(chain, "load")`
全部纳入与 settle 相同的 `if (!keep_saved_segment_state)` 保护：
`:7505` / `:7536` / `:7610`。
同时上一轮已把 `R3RReleaseStaleNonSegmentUnitNumbers()`（`:7429`）纳入同一保护。

口径与 `:7401-7407` 的既有设计意图完全一致：
**"读档是状态还原，不是状态规范化"** —— 存档已带 R3R 状态时，读档阶段一个字段都不许改。

#### 本地验证（两个方向都测过）

| 载入的存档 | 读档前 | 读档后 |
|---|---|---|
| server（`unb=1 unit=5`） | `1 / 5` | **`1 / 5`（保持不变）** |
| client（`unb=0 unit=1`） | `0 / 1` | **`0 / 1`（保持不变）** |

⇒ 读档不再改写，**客户端载入后与服务端内存一致** ⇒ 这条失配通道关闭。
编译 `RC=0`、`error C|warning C` 0；探点全部清除（grep 计数 0）。

### 31.5 回答玩家的问题：「重构能不能解决」

**能，但不是必需的。** 重构（去掉 `unitnumber_backup`）之所以能解决，
是因为它让"借用态"这个**读档无法原样还原的状态**从根上不存在了。

而本轮已经查明：**真正的病根不是 `unitnumber_backup` 本身，
而是"读档路径单边撤销借用态"**。把这个撤销关掉，
借用态就能原样过档 ⇒ 同样解决问题，且改动只有 3 行保护 + 1 行保护。

**重构仍是更好的长期方向**（少一份副本、少 6 处借/还分支、少一类 bug），
但它是一次涉及 Couple/Decouple/depot-edit 的行为重构，需要完整联机回归。
建议：**先用本轮的最小修复把同步稳住**，重构另行排期。

## 三十二、诚实回答：「不同步彻底修好了吗」——**没有，只能说关掉了两条已知通道**

玩家问：「意思是你已经把不同步修好了？」

**必须精确区分三次失配各自的归属**，否则会给出虚假的安心。

### 32.1 三次失配的归属

| 时间 | 场景 | 读数特征 | 归属 |
|---|---|---|---|
| 06:32 | **拖拽后**（载入 1361 tick 后失配，失配前有两条 `CmdMoveRailVehicle`） | 车辆行 **98 vs 98 逐行相同**、段行相同、`pri`/`chain order` 相同 | **仍未解释** |
| 07:22 | **零操作重连**（载入后 16 tick 失配，无命令） | `veh0 num=1 vs 0`、`unitnumber` 5 vs 1 | **KI-744，已修并本地验证** |

**⇒ 07:22 那一条已关闭；06:32 那一条仍未解释。**

### 32.2 为什么 06:32 不是 KI-744

06:32 的两份报告里，车辆行**逐行完全相同**（含 `num`）。
原因是那一轮**服务端也重载过**（`Game loaded at ... 1685 state ticks ago`），
于是"读档撤销借用态"在**两端都被执行**，结果一致 ⇒ 这条通道当时没被触发。

⇒ 06:32 的病因**在别处**，目前只知道：
- 不在 R3R 车辆/段/会话状态（逐行相同）；
- `coverage: MISSING from checksum, kind=13` 只出现在服务端（待核，但该表**确有**遍历）。

### 32.3 我在本次会话里"说过修好"的次数统计（自我记录）

- KI-741（pri 陈旧值）→ 说修好 → **06:32 仍失配**（但 `depot-edit out` 确实一致了，那条确实关了）；
- §28 曾把 `hold=550/390` 当成"唯一实质差异" → **错**（跨时刻取样，已撤回）；
- §29 曾把 `unitnumber_backup` 当成"下游表现"、甚至当作 ★ 中途不同的旁证 → **错**（它本身就是病因之一）。

**⇒ 三次"声称"里两次是错的。因此本轮不得再给出"已修好"的结论。**

### 32.4 现在能确定说什么

**能确定（有本地实测支撑）**：
- 读档不再改写 `unitnumber` / `unitnumber_backup`：加载 `1/5` 的档仍得 `1/5`，
  加载 `0/1` 的档仍得 `0/1`（两个方向都测过）；
- ⇒ **"重连后 16 tick 必失配"这条通道已关闭**（KI-744）。

**不能确定**：
- 拖拽场景（06:32 形态）是否还会失配 —— **没有任何证据表明已关闭**。

### 32.5 下一步建议

玩家不想反复测试，所以**在没有新的本地证据前不要请他跑联机**。
可做的本地工作（不需要玩家参与）：
1. 把 06:32 那一轮的两端存档（若还在）用同一套逐字节对比跑一遍，
   看是否还有"某辆车某几个字节不同"——本次能抓到 KI-744 就是靠这个方法；
2. 若存档已不存在，则先补 `coverage kind=13` 的疑点核实。

## 三十三、本地取证：**逐行原始字节对比**（可靠方法），四对存档全部归因

### 33.1 先纠正我自己的一个错误

我用字段解析器读 `R3VP` 时，得出 "veh60 `seg=5` 对 `seg=0`、`unb=255`" 的结论。
**这是错的**：那是我的字段偏移算错（`unb=255` 就是破绽 —— 该字段实际是 0）。
直接对比该行的**原始字节**：两端**完全相同**（差异位为空）。

**⇒ 又一次"没验证解析器就取数"。已在 §20.4 / §29 立过同样的规矩，这次又犯。
以后凡是要给结论的读数，必须先用"原始字节逐位对比"这种不依赖字段偏移的方法交叉验证。**

### 33.2 可靠方法与结果

方法：按 `R3VP` 的**行边界**（每行自带 `gamma(len+1)` 前缀，§17 已校准）
切出原始行，按**稀疏索引**配对，逐字节对比。**完全不依赖字段偏移。**
另外修正了块尾处理（之前误把填充算成一行，导致 96/97 的假行数）。

| 存档对 | 行数 | 相同 | 不同 | 差异车与字节位 |
|---|---|---|---|---|
| 19:02 | 98/98 | **96** | 2 | `veh87`: [4,6,7,8,20,24,31] / `veh88`: [31] |
| 19:34 | 98/98 | **96** | 2 | 同上（完全一致） |
| 20:25 | 98/98 | **96** | 2 | 同上（完全一致） |
| 23:20 | 61/61 | **60** | 1 | `veh0`: [20] |

### 33.3 对照 `R3VP` 行布局（34 字节）解读字节位

```
[0] idx   [1-4] follow_orders   [5-8] follow_owner   [9-12] orders_backup
[13-14] obi  [15-16] obii  [17-18] obit  [19-20] unitnumber_backup
[21] namelen  [22-23] group_id_backup  [24] orders_borrowed  [25] follow_pool
[26-29] pool_orders  [30-31] r3r_priority  [32-33] r3r_segment_id
```

**① 23:20 那对（零操作重连，KI-744）**：`veh0` 只有 **[20] = `unitnumber_backup`** 不同。
⇒ **与 KI-744 完全吻合**，且**只有这一个字节** —— 这是极干净的单一病因。

**② 19:02 / 19:34 / 20:25 三对**：`veh87` = **[4]=fo、[6,7,8]=fown、[20]=unb、[24]=bor、[31]=pri**，
`veh88` = **[31]=pri**。
⇒ 正是 **"借用态 + 优先级翻转"**（KI-741 修的那一类），三份存档**逐字节同形**，
说明这是个**确定性、可复现**的缺陷形态，不是偶发。

### 33.4 由此得到的重要结论

1. **每次失配都能归因到 1–2 辆车、几个字节**，没有"大面积不同"的情况
   ⇒ 说明 R3R 的状态同步总体是好的，问题集中在**状态迁移点**（读档 / 命令）。
2. **两次不同的失配 = 两条不同的通道**：
   - `pri/fo/fown/bor` 一组 ⇒ 控制段/借用态（KI-741，已修，06:32 的 `depot-edit out` 已验证一致）；
   - `unb` 单个字节 ⇒ 读档撤销借用态（KI-744，已修，本地双向验证）。
3. 三份老存档的 veh87 差异**逐字节同形**，说明 KI-741 那条路在修复前是**稳定可复现**的，
   而不是靠运气；修复它的价值是确定的。

### 33.5 仍未取证到的（诚实记录）

- **06:32 那轮（22:31）的存档没有保存**（`desync-*T223147Z.sav` 不存在），
  所以**无法确认它属于哪条通道**。
  当时日志显示"车辆行 98 vs 98 逐行相同"，与上述两条通道**都不吻合**
  （那两条都会在车辆行/存档上留下字节差异）⇒ **06:32 可能是第三条通道**，仍未定位。
- 下一步若要继续，需要一次能留下存档的复现；**但玩家已疲劳，暂不请求。**

## 三十四、KI-744 补完 + **读档幂等性双向验证通过**

### 34.1 再补两处（本轮新增）

读档重建里有两处**无条件**写 `r3r_orders_borrowed = true`（`:7486` / `:7504`），
而该字段在**校验和**里。条件虽然是"存档字段非空"，但按"读档不改状态"的总原则，
它们同样必须受 `keep_saved_segment_state` 保护：

```cpp
if (chain->orders_backup != nullptr) {
    if (!keep_saved_segment_state) chain->r3r_orders_borrowed = true;   // ← 补保护
    ...
}
if (chain->r3r_follow_orders != nullptr) {
    if (!keep_saved_segment_state) chain->r3r_orders_borrowed = true;   // ← 补保护
    ...
}
```

至此 `R3RRebuildCouplePriorities()` 里**所有**写同步状态的语句都在保护之下（共 6 处）。

### 34.2 双向幂等验证（本地，96 辆车逐字段）

在 `R3RRebuildCouplePriorities()` 的入口/出口各导出一份全车 R3R 状态
（`seg/pri/bor/unb/fo/fown`），分别加载两端存档：

**① 客户端存档（借用态）**：
```
IN  veh=87 seg=4 pri=2 bor=1 unb=2 fo=1 fown=88
OUT veh=87 seg=4 pri=2 bor=1 unb=2 fo=1 fown=88     ← 完全一致
IN  veh=88 seg=5 pri=1 bor=0 unb=3 fo=0
OUT veh=88 seg=5 pri=1 bor=0 unb=3 fo=0
```

**② 服务端存档（非借用态）**：
```
IN  veh=87 seg=4 pri=1 bor=0 unb=0 fo=0
OUT veh=87 seg=4 pri=1 bor=0 unb=0 fo=0             ← 完全一致
```

**③ 程序化比对**：96 辆车，`IN` vs `OUT` **差异 = 0 辆**（两份存档都是）。

⇒ **"读档不改变任何 R3R 同步状态"这一原则现在真正成立**，包括最棘手的借用态。

### 34.3 修复合计（本轮对 KI-744 的全部改动）

| 位置 | 改动 |
|---|---|
| `:7429` `R3RReleaseStaleNonSegmentUnitNumbers()` | 加 `if (!keep_saved_segment_state)` |
| `:7486` `r3r_orders_borrowed = true`（orders_backup 分支） | 加保护 |
| `:7505` `R3RBorrowControlTraitsLive(chain,"load")` | 加保护 |
| `:7504` `r3r_orders_borrowed = true`（follow_orders 分支） | 加保护 |
| `:7536` `R3RBorrowControlTraitsLive(chain,"load")` | 加保护 |
| `:7610` `R3RBorrowControlTraitsLive(chain,"load")` | 加保护（**主因**） |

### 34.4 现在可以确定与仍不能确定的

**可以确定**（均有本地实测）：
- 读档对 `unitnumber` / `unitnumber_backup` / `r3r_orders_borrowed` / `fo` / `pri` / `seg`
  **一个字段都不改**，96 辆车双向验证；
- ⇒ **"重连后载入若干 tick 就报失配"这条通道已关闭**。

**仍不能确定**：
- 拖拽场景（06:32 形态）是否还会失配 —— 那轮的**存档没有保存**，
  且当时日志显示"车辆行逐行相同"，与已知两条通道都不吻合 ⇒ **可能是第三条通道**。

### 34.5 方法论沉淀（本轮有效，值得以后沿用）

**逐行原始字节对比**是这个项目里最可靠的取证手段：
- 只用 `R3VP`/`VEHS` 的**行边界**（`gamma(len+1)` 前缀，已校准），**不碰字段偏移**；
- 按稀疏索引配对，逐字节 diff；
- 结果直接给出"哪辆车、哪几个字节"。

四对存档跑完的结论极其干净：**每次失配只涉及 1–2 辆车、1–7 个字节**。
⇒ R3R 的同步总体是好的，缺陷集中在**状态迁移点**。

同时这也是**对字段解析器的交叉验证**：本轮我一度用字段解析器得出
"veh60 `seg` 5 vs 0"的错误结论，用原始字节一验就露馅（实际完全相同）。
**以后凡要给结论，必须先用原始字节法交叉验证。**

## 三十五、**玩家的决定性复现条件**：拖到**前方**才不同步，拖到**后方**不会

玩家原话：

> 「我再次复现了不同步的问题。我发现，车库内拖动两段合链有：
> 将一链拖动到另一链**后方**不造成不同步，但把一链拖动到另一链**前方**就会造成不同步」

### 35.1 这句话为什么价值极高

它把"拖拽合链"这个大类**一分为二**，且两半的行为**相反**：

| 操作 | `CmdMoveRailVehicle` 的形态 | 是否不同步 |
|---|---|---|
| 一链拖到另一链**后方** | src 追加到 dst 之后（`dst` 保持链头） | **否** |
| 一链拖到另一链**前方** | src 插到 dst 之前（**链头换成 src**） | **是** |

⇒ **差异只可能来自"链头身份改变"这一件事**，而不是"合链"本身。

这与我 §22~§26 查到的 `r3r_priority` / `r3r_follow_*` 那一类**完全吻合**：
- 拖到后方：dst 仍是链头，`dst_head == src_head` 不成立但**链头没变**
  ⇒ 优先级重排的输入两端一致；
- 拖到前方：**链头由 dst 变成 src**，于是
  `R3RSyncDrivingOrders()` 里 `owner != chain` 的分支、
  `R3RRenumberPriorities()` 的物理顺序、
  `R3RBorrowControlTraitsLive()` 的借号/借名
  **全部走另一条路**。

### 35.2 这与已知的两条通道的关系

- **KI-741**（陈旧 `pri` 参与排序）：修复后 `depot-edit out` 两端一致（06:32 已验证）；
  但玩家现在报的是**仍是**一次新复现 ⇒ 说明还有**别的东西**在"拖到前方"时单边变化。
- **KI-744**（读档撤销借用态）：已本地双向验证关闭，与本次"操作即失配"无关。

⇒ **本次是第三条通道，且只在"拖到前方"时触发。**

### 35.3 第一嫌疑：`R3RMergePriorities()` 只服务 Couple，车库路径没有等价物

`R3RMergePriorities()` 的注释写得非常明确：

> "apply the couple rule 'passive list first, active list appended'.
>  Every passive segment must outrank every active one"

即**挂接（Couple）**时有"被动方在前、主动方追加"的优先级规则。
而**车库拖拽**走的是 `CmdMoveRailVehicle`，不是 `Couple()` ——
**它有没有对应的"方向敏感"处理？** 这是本轮要查的第一件事。

具体检查点：
1. `CmdMoveRailVehicle` 里 `move_chain` 分支是否区分"插到前面 / 追加到后面"；
2. `R3RSyncChainAfterDepotEdit()` 是否被**两个**结果链各调用一次
   （拖到前方时 `src` 成为新链头，`dst` 变成链中间的段）；
3. `R3RSyncSegmentIds()` / `R3RRenumberPriorities()` 用的物理顺序是否随方向变化。

### 35.4 下一步（不需要玩家再跑）

- 用玩家这次新产生的日志 + 存档做**逐行原始字节对比**（§33 已验证可靠）；
- 重点看两端**存档**里 `R3VP` 的哪些字节不同 —— 若又是 `pri`/`bor`/`unb`，
  说明是同类机制换了个触发点；若是**新字节位**，则是新机制。

## 三十六、**根因定位：`R3RSyncChainAfterDepotEdit()` 收到的是"中间段"而非链头**

### 36.1 从玩家的"前/后"条件推出唯一候选

| 操作 | `ArrangeTrains()` 之后的指针（`move_chain = true`） | 结果 |
|---|---|---|
| 拖到**后方** | `src == *src_head` ⇒ `*src_head = nullptr`；`*dst_head` **不变（仍是真链头）** | **不同步** |
| 拖到**前方** | 同上，但 dst 被推到后面 ⇒ **`*dst_head` 指向的已不是链头，而是中间段** | **不同步** |

（依据 `ArrangeTrains()` 的 `:3948` 起：只有 `src == *src_head` 时把 `src_head` 置空；
`dst_head` 仅在"同一链内移动"或"新建链"时才被改写。）

### 36.2 致命处：`R3RGetSegmentHeads()` 假定入参是链头

```cpp
static std::vector<Train *> R3RGetSegmentHeads(Train *chain)
{
	std::vector<Train *> segs;
	if (chain == nullptr) return segs;
	segs.push_back(chain);                                  // ← 把入参**无条件**当第一个段头
	for (Train *w = chain->Next(); w != nullptr; w = w->Next()) {
		if (w->IsSegmentFront()) segs.push_back(w);
	}
	return segs;
}
```

它从 `chain` **往后**遍历，**从不往前看**。于是：

- 传入真链头 ⇒ 正确；
- **传入中间段 ⇒ 前半条链的段全部丢失**，且该中间段若**不是 ★**，
  还会被当成段头（一个普通车被当作段头）。

而 `R3RRenumberPriorities()` / `R3RSettleChainSegments()` 全部以
`R3RGetSegmentHeads()` 为输入 ⇒ **它们看到的是残缺的段集合**。

### 36.3 这条链如何产生两端差异

`R3RSyncChainAfterDepotEdit(dst_head)` 操作的是"残缺段集合"：
- 只给后半段赋 1..N，**前半段保留旧值** ⇒ 优先级集合不再是紧凑的 `{1..N}`
  （即 KI-742 的"空洞"，而这里给出了它的**来源**）；
- KI-741 的"非紧凑则按物理顺序"兜底也**只在残缺集合内**重排，
  因此前半段的旧值原样留到下一次；
- 只要两端的旧值（历史）不同，**重排结果就不同** ⇒ 控制段选举不同 ⇒ 失配。

⇒ **"拖到前方"必然触发"残缺段集合"，"拖到后方"不会** —— 与玩家观察完全吻合。

### 36.4 修法（待实现）

`R3RSyncChainAfterDepotEdit()` 入口把入参归一到真链头：

```cpp
static void R3RSyncChainAfterDepotEdit(Train *chain)
{
	if (chain == nullptr) return;
	chain = chain->First();     // ← 新增：任何中间段都先回到链头
	...
}
```

`chain->First()` 返回该链的第一个车。这样：
- 传中间段 ⇒ 回到链头 ⇒ `R3RGetSegmentHeads()` 看到**完整**段集合；
- 传链头 ⇒ 不变，行为与现在一致（零影响）；
- 两次调用（`src_head`=nullptr / `dst_head`=中间段）仍都安全。

### 36.5 顺带证伪的两个方向（本轮已排除）

| 假设 | 证据 | 结论 |
|---|---|---|
| 会话表 `R3DS` 分叉 | 加载两端存档 dump：**3 行逐字节完全相同** | **否定** |
| `v->orders` / 段表 `R3SG` / `R3VP` 分叉 | 98 辆 R3VP 全同、R3SG 全同、摘要车辆行 98 行全同 | **否定** |
| `unitnumber` 分叉（KI-737） | VEHS 差异位里**没有 offset 11** | **否定** |
| VEHS 其余 126 辆全部不同 | 差异集中在 offset 76/78（x_pos/y_pos 类） | **是日期/时刻差噪音**（两端报告相差 385 帧） |

### 36.6 顺带修正一处我自己的误判

本轮一开始我用字段解析器读 `R3DS`，得出"C=155KB vs S=202KB、R3DS 大面积不同"。
后来用 `Load_R3DS` 的真实 dump 验证：**只有 3 行**。
之前的 155/202KB 是**我的 chunk 边界切错**（用 `find(b'R3VP')` 截尾，
而 R3VP 可能在 R3DS 之前出现）⇒ 把后续 chunk 的数据算进了 R3DS。

**又一次"没验证解析器就下结论"。§33.5 已立过这条规矩，这是第二次。
⇒ 从现在起：凡是要给结论的存档读数，一律优先用"代码内 dump"，而不是我自己写的解析器。**

## 三十七、KI-745 **未解决问题**（2026-12-05 19:40 复现）

玩家原话：「我注意到该行为导致的不同步问题依然存在」

日志 `desync-client-20261205T114012Z.log` / `-server-...114022Z.log`，
时间 19:40，晚于 exe 19:19 ⇒ **确系 KI-745 版本**。

⇒ **§36 的"中间段入参"假设不足以解释全部现象**，或修法与真实路径不匹配。
下一步必须看 `depot-edit trace` 里是否出现 `in-nonhead`：
- 出现 ⇒ 归一化生效了但仍有别的差异，需继续分层；
- 不出现 ⇒ **本次调用根本没走"非链头"路径**，§36 的归因错误。

### 37.1 决定性读数：**`in-nonhead` 一次都没出现**

19:40 日志的两端 `depot-edit trace` 全部是 `in head=87` / `in head=88` —— **都是真链头**。

⇒ **§36 的「中间段入参」假设错误。KI-745 修的路径根本没被走到。**
（这是我在本次会话中第 4 次归因失败。）

### 37.2 但拿到了真正的时间线

三次 `CmdMoveRailVehicle`（两端命令列表**完全相同**）：

| # | frame | 参数 | 说明 |
|---|---|---|---|
| 1 | `0x1FE0` | `88, 100, 1` | 合并 |
| 2 | `0x20F0` | `88, 1048575, 1` | 拖到空处（新建链） |
| 3 | `0x21C0` | `88, 100, 1` | 再合并 |

对应 trace 四组，**前三组两端逐字一致**：
```
1. in/out head=87 [87][88]   → 两端一致（out 87=1, 88=2）
2. in/out head=87 [87 only]  → 一致（87=1）
3. in/out head=88 [88 only]  → 一致（88: 2→1）
4. in head=87                → 客户端 **87 pri=3 / 88 pri=1**，服务端 **87=1 / 88=1**
```

⇒ **差异产生在命令2（frame 0x20F0）与命令3（frame 0x21C0）之间的 208 帧里**，
而且那时**没有任何命令**（列车停运）。

### 37.3 关键认知：`pri=3` 是**瞬态**，所以"存档一致"与"失配"并不矛盾

用两端存档（失配后写出）扫描：`veh87` 两端都是 **`pri=1, seg=4`**，`veh88` 都是 `pri=2, seg=5`，
**没有任何 `pri>2` 的车**。

⇒ **`pri=3` 在写档前已被 KI-741 的兜底拉回**，但**校验和在它存在的那段时间已经取过快照**。

**这解释了本次会话里反复出现的困惑**：
- 「日志摘要两端一致却仍失配」——差异是瞬态的，摘要取在修正之后；
- 「存档逐字节相同却仍失配」——同理。

**⇒ 今后判断"是否真分叉"必须以校验和口径（逐 tick 累计）为准，
不能以"失配后的存档/摘要"为准。这一条要写进方法论。**

### 37.4 `pri=3` 只可能来自 `R3RMergePriorities()`

`r3r_priority` 的写入点全文件只有三处（已 grep）：
`R3RMergePriorities()` 的 `+= offset`、`R3RRenumberPriorities()` 的赋值、
`R3RReelectControlSegment()` 的 `= 0`。

能凭空产生 3 的**只有** `R3RMergePriorities()`（`active.pri += passive_segs.size()`）。
而它唯一的调用点是 `Couple()`（`:12179`），紧跟一句 `R3RRenumberPriorities(v)`。

⇒ **`Couple()` 之后，`R3RRenumberPriorities(v)` 没能把 87 压实。**
这只能是"它看到的段集合不含 87"——即**入参不是真链头**（`R3RGetSegmentHeads()` 只往后遍历）。

**注意**：这与 §36 是**同一种错误**，但发生在 **Couple / DecoupleTrain** 而不是 depot-edit，
所以 KI-745 在 `R3RSyncChainAfterDepotEdit` 里加归一化**打不到这个点**。

### 37.5 KI-746：把归一化放到**根位置**

```cpp
static void R3RRenumberPriorities(Train *chain)
{
    if (chain == nullptr) return;
    if (chain->First() != chain) { _r3r_renumber_nonhead_calls++; chain = chain->First(); }
    ...
}
```

- 幂等：真链头时行为逐字不变；
- **所有**调用点一次性受益（Couple / DecoupleTrain / depot-edit / Reelect / 读档重建）；
- 新增计数器 `_r3r_renumber_nonhead_calls`，在 desync 摘要里输出
  `renumber non-head calls: N` —— **非零即证明该路径确实被走过**，为零则说明假设错。

已编译 `RC=0`，字段输出正常（读档不触发 Renumber ⇒ 本地读到 `0`，符合预期）。

### 37.6 诚实结论

**KI-745 失败；KI-746 是新的假设，未证实。**
它同时是一层无害的加固（幂等归一化），但**在没有 `renumber non-head calls > 0` 的证据前，
不能声称它修好了问题**。

## 三十八、**玩家的关键纠正：正确值是 {1,2}，两端都错了**

玩家原话：「你说"客户端 87 pri=3 / 服务端 pri=1"，但实际上我们应该要有 pri=2」

### 38.1 这句话为什么重要 —— 我一直在用错判据

两段的链，`r3r_priority` **合法取值只有 `{1,2}`**（`R3RRenumberPriorities()`
按构造只赋 `1..N`）。而 `depot-edit in` 时刻读到的两端是：

| | veh87 | veh88 | 集合 | 合法？ |
|---|---|---|---|---|
| 客户端 | **3** | 1 | `{1,3}` | ❌ **缺 2、多 3** |
| 服务端 | 1 | 1 | `{1,1}` | ❌ **重复 1、缺 2** |
| **应为** | 1 或 2 | 2 或 1 | **`{1,2}`** | ✅ |

**⇒ 两端都不合法，只是"错法不同"。**

我前面几轮一直在问"哪一端对"，这是错误的提问方式：
**这类缺陷的正确判据不是"两端是否相同"，而是"这个量本身是否满足不变量"。**
两端可以"同样非法"（那时不报失配，但模拟已经错了），
也可以"各自不同地非法"（这才是我们看到的失配）。

### 38.2 由此得到的推论

1. **`pri` 的不变量 = 链上每个段头的 `pri` 恰好构成 `{1..N}` 的一个排列。**
   违反它 = 缺陷，无论两端是否一致。
2. **`R3RMergePriorities()` 故意制造越界值**（`active.pri += passive.size()`），
   然后依赖紧随其后的 `R3RRenumberPriorities()` 一次性修复。
   这个"两阶段"设计很脆弱：**只要中间任何东西让 Renumber 少看一个段，
   非法值就被持久化**。`{1,3}`（客户端）正是漏掉被动段；`{1,1}`（服务端）
   正是漏掉被加 offset 的那段。
3. **KI-746 的归一化正好同时覆盖这两种错法**（Renumber 看到完整链 ⇒ 必然输出 `{1..N}`）。
   但**不能只靠它**：还要能**观测**不变量是否被维持。

### 38.3 因此追加一个不变量检查（比继续猜更有效）

在 desync 摘要里，对每条链逐条输出"pri 集合是否等于 `{1..N}`"：
- 合法 → 不出现或标 `ok`
- 非法 → 明确打出 `pri-invalid head=N nseg=K got={...} want=1..K`

**这样下次复现时不必再比对两端，直接看有没有 `pri-invalid` 行**，
一眼就知道不变量在哪一刻被破坏、破坏成了什么形态。

这比"两端 diff"强得多：**两端 diff 只能发现不一致，不变量检查能发现错误。**

### 38.4 **不变量检查第一次运行就逮到真实违反**

加载玩家存档后，摘要立即输出：

```
pri-invalid: head=0 nseg=1 got=[2]
```

**一条单段链（`nseg=1`）的 `pri` 是 2** —— 单段链唯一合法值就是 1。
说明它曾经是多段链、某一段被拖走后**没有任何一次 `R3RRenumberPriorities()` 覆盖到它**
（这正是 KI-742 一直查不到的"空洞来源"，现在有了第一个实证样本）。

⇒ **玩家的判据完全正确**：这类错误不需要两端对比就能发现。
两端"同样非法"时不报失配，但模拟已经错了。

### 38.5 KI-747：在 `R3RSettleChainSegments()` 收口末尾压实优先级

```cpp
R3RSkipCoupleAirRanges(chain);
R3RRenumberPriorities(chain);   // ← 新增（KI-747）
```

**为什么放在收口末尾而不是开头**：上面的 `R3RResyncSegmentFronts()` 会改写 ★ 标记，
段集合在那之前可能仍是旧的；收口末尾才是提交点的最终形态。

**为什么放在这里能解决"非法值入档"**：`settle` 是所有提交点
（couple / decouple / depot-edit / clone）的必经之路 ⇒ 压实后内存恒合法
⇒ 写档恒合法 ⇒ 客户端读档读到的就是合法值，**不需要在读档时再修**
（那会违反 KI-744 的口径）。

**确定性**：`R3RRenumberPriorities()` 是稳定排序，只依赖段集合与其当前 pri；
两端执行同一命令流 ⇒ 结果相同 ⇒ 不引入新的失配。

### 38.6 三条改动的分工（本轮累计）

| 改动 | 作用 | 状态 |
|---|---|---|
| **KI-746** `R3RRenumberPriorities()` 入口归一化 + 计数器 | 防"入参是中间段 ⇒ 段集合残缺" | 未证实（等 `renumber non-head calls` 读数） |
| **KI-747** `settle` 收口末尾压实 | 保证不变量恒成立、非法值不入档 | 已编译、已本地验证不崩溃 |
| **KI-747 检测** `pri-invalid` 摘要行 | **直接报告不变量是否被破坏** | 已实测命中 `head=0 nseg=1 got=[2]` |

### 38.7 一个重要区分（避免再次误判）

`pri-invalid` 在**读档时仍会出现**（旧档里本来就有非法值），这是**预期的**：
- 读档路径的 settle 被 `keep_saved_segment_state` 保护跳过（KI-744 口径：读档不改状态）；
- 非法值只由**命令路径**的 settle 压实。

⇒ **判断修复是否生效，要看"新写出的存档"是否还有 `pri-invalid`，而不是看读档时的报告。**

## 三十九、**玩家的新判据：控制段应该是「第二段」（88），服务端却选了第一段（87）**

玩家原话：「修复似乎还没有生效，控制段应为第二段的服务端还是显示第一段」

### 39.1 这句话把问题从"编号"升级到"选举"

结合 §38 的"应该有 pri=2"，正确终态被玩家钉死了：

| | veh87（第一段） | veh88（第二段） | 控制段 |
|---|---|---|---|
| 客户端实测 | pri=**3** | pri=1 | 88 ✅（选对了） |
| 服务端实测 | pri=**1** | pri=1 | **87 ❌（选错了）** |
| **玩家要求** | **pri=2** | **pri=1** | **88** |

⇒ **两端都不对，但错法不同**：
- 客户端：控制段选对了（88），但 87 的编号非法（3 应为 2）；
- **服务端：控制段选错了**（87 应为 88）。

**这是比"编号不紧凑"更严重的问题** —— 编号错可以由 KI-747 的压实兜住，
但**控制段选错会直接改变"谁的排程被执行"**，是语义错误，不是显示错误。

### 39.2 服务端为什么会选到 87

服务端读数是 `{87:1, 88:1}` —— **两个段 pri 都是 1**。
`R3RGetLowestPriority()` / `R3RGetPriorityHead()` 用**严格小于**比较
（`segs[i]->r3r_priority < segs[best]->r3r_priority`），
**并列时保留先遇到的**。链序是 `[87>88]`，87 先 ⇒ **87 胜出**。

⇒ **服务端的控制段错误直接来自"并列"**，而并列又来自
`R3RMergePriorities()` 制造的越界值没有被 Renumber 压实（KI-746/747 想修的正是这个）。

### 39.3 这意味着什么

1. **KI-746/747 方向是对的，但可能没打到真实的失效点**（玩家说"还没生效"）。
2. **更根本的问题**：`r3r_priority` 是**唯一的控制段判据**（最小者），
   而它允许并列、允许越界、允许空洞。**它不满足"每段唯一且紧凑"这个不变量时，
   控制段选举就是未定义的。**
3. ⇒ **正确做法不是"事后压实"，而是让"谁持排程"成为直接判据**：
   控制段 = **链上真正持有排程表的那一段**（`R3ROrderListHolderInChain`），
   `pri` 只作为同一持表者内部次序的辅助，**不参与"谁是控制段"的判定**。

### 39.4 待取证

- 先看新日志的 `pri-invalid` / `renumber non-head calls` 读数（确认 KI-746/747 是否触发）；
- 再看服务端那一组 `depot-edit` 的 in/out，确认 88 的 pri 是从几变成几；
- 然后读 `R3RGetLowestPriority()` / `R3RReelectControlSegment()` 的完整判据，
  评估"以持表者为直接判据"的可行性。

## 四十、**根因（正确版）：车库拖拽合链缺少 Couple 的"被动方优先"规则**

### 40.1 新日志读数（20:32，KI-747 版）

| | `in` | `out` |
|---|---|---|
| 客户端 | `[87 **pri=3**] [88 pri=1]` | `[87 pri=1] [88 pri=2]` |
| 服务端 | `[87 **pri=1**] [88 pri=1]` | `[87 pri=1] [88 pri=2]` |

**`renumber non-head calls: 0`** ⇒ **KI-746 的假设也被证伪**（该路径从未被走过）。

**两端 `out` 完全一致**（`87=1, 88=2`）—— 但玩家说这**本身就是错的**：
控制段应该是**第二段（88）**，服务端（以及客户端）却都选了第一段（87）。

⇒ **这正是 §38 教训的完美实例：两端一致 ≠ 正确。**

### 40.2 为什么 `out` 会是 `87=1`

`R3RRenumberPriorities()` 的排序依据是"现有 pri 从小到大"，
KI-741 在不紧凑时退化为"**物理顺序**"。而链序是 `[87>88]` ⇒ **87 永远拿到 1**。

⇒ **`pri` 的数值从来不是"谁该当控制段"的正确表达**，它只是把"物理顺序"
或"历史偶然值"翻译成数字。**控制段的语义被丢掉了。**

### 40.3 真正的语义在哪：`Couple()` 有，车库拖拽没有

`R3RMergePriorities()` 的注释写得很清楚：

> "apply the couple rule **'passive list first, active list appended'**.
>  Every passive segment must outrank every active one"

即**挂接**时：被挂接的车底（passive）整体排在挂接方（active）之前
⇒ **passive 成为控制段，它的排程继续被执行**。

而**车库拖拽合链是同一个语义，却从来没有这条规则** ——
`CmdMoveRailVehicle` 直接进 `R3RSyncChainAfterDepotEdit()`，里面只做 Renumber（物理序）。
⇒ 拖到前方时，**被拖动的 src 成了控制段，被插入的 dst 排程被顶掉**。

**这就是玩家要的"控制段应为第二段"**：dst（88）才是被动方。

### 40.4 KI-748 修法

在 `CmdMoveRailVehicle` 里补上这条规则：

1. **`ArrangeTrains()` 之前**采集两侧段头快照
   （之后两条链已合并，`original_dst_head` 变成中间段，`R3RGetSegmentHeads()` 会丢段）：
   ```cpp
   if (move_chain && original_dst_head != nullptr && original_src_head != nullptr) {
       r3r_merge_passive_segs = R3RGetSegmentHeads(original_dst_head);  // 被插入方
       r3r_merge_active_segs  = R3RGetSegmentHeads(original_src_head);  // 被拖动方
   }
   ```
   `original_dst_head == nullptr` 天然覆盖"同一链内移动"与"拖到空处新建链"，不会误触发。

2. **确认成功之后、`R3RSyncChainAfterDepotEdit()` 之前**按 passive→active 重新编号：
   ```cpp
   uint16_t n = 1;
   for (Train *s : r3r_merge_passive_segs) if (s->First() == merged) s->r3r_priority = n++;
   for (Train *s : r3r_merge_active_segs)  if (s->First() == merged) s->r3r_priority = n++;
   ```
   **不用 `R3RMergePriorities()` 的 `+=`**：那要求调用前 pri 已经紧凑
   （车库拖拽做不到），直接用会造出并列，随后 Renumber 又按物理序排回原样。

### 40.5 为什么这个修法**只影响"拖到前方"**

| 操作 | 物理序 | 改动前控制段 | 改动后控制段 |
|---|---|---|---|
| 拖到**后方** | dst, src | dst（=1） | **dst（=1）—— 不变** |
| 拖到**前方** | src, dst | **src（=1）❌** | **dst（=1）✅** |

⇒ 与"拖到后方不失同步、拖到前方才失同步"的现象完全对应：
**后方本来就是对的（碰巧与物理序一致），前方一直是错的。**

### 40.6 已编译

`[3/3] Linking`、`RC=0`、`error C|warning C` 0。
（编译期踩到两个坑：`R3RGetSegmentHeads` 定义在后 ⇒ 需文件作用域前置声明，
不能写在函数体内，`static` 函数不允许块作用域。）

## 四十一、玩家的关键怀疑：**"拖到链前面"这个操作本身传对了吗？**

玩家原话：「还是报不同步。你确定拖动到链前面的操作会正确传输吗」

### 41.1 这个怀疑必须正面回答，不能跳过

我前面所有分析都**默认**"命令参数两端相同 ⇒ 执行必然相同"，
然后只在 R3R 后处理里找差异。如果这个前提不成立，全部结论都要推翻。

**必须用数据验证三件事：**
1. 命令参数（车号/dest/move_chain）两端是否逐字相同；
2. 命令执行的**帧号**是否相同；
3. 命令执行后的**物理链序**是否相同。

### 41.2 判定标准（预先写死，避免事后找理由）

- 若三者全部相同 ⇒ **传输没问题**，差异在"同一命令内部/之间的 R3R 状态演化"；
- 若任一不同 ⇒ **传输层有问题**，必须转去查命令下发/本地预测。

### 41.3 已经看到的初步迹象（待本轮正式核对）

20:32 日志里两端 `chain order` 都是 `[87>88]`，段集合都是 `{87, 88}` ——
**这已经强烈提示物理链序一致**。若物理链序一致而只有 `pri` 不同，
那么"拖到前面"这个动作本身**是传对了的**，差异发生在 R3R 的记账里。

但**必须逐条核对帧号**才能下结论。

### 41.4 **回答玩家：命令传输是正确的 —— 有数据**

20:52 日志（KI-748 版，`desync-*T125140Z`）核对结果：

| 检查项 | 客户端 | 服务端 | 结论 |
|---|---|---|---|
| 命令参数 | `88, 100, 1` | `88, 100, 1` | **相同** |
| 执行帧 | `0x0F47` | `0x0F47` | **相同** |
| `chain order` | `[87>88]` | `[87>88]` | **相同** |
| `depot-edit in` | `[87 pri=1][88 pri=2]` | `[87 pri=1][88 pri=2]` | **相同** |
| `depot-edit out` | `[87 pri=1][88 pri=2]` | 同 | **相同** |

**客户端多出的那条 `0x0F43` 不是"多发了一条命令"**：它的标志位是
`----ms----`，解码 `src/command.cpp:141-143` 的字母表可得
`m = CLEF_MY_CMD`、**`s = CLEF_ONLY_SENDING`** —— 那是**同一条命令的"已发送"记录**，
服务端在 `0x0F47` 执行后客户端才补上 `m--n`（已执行 + 走网络）那条。
（服务端自己的 `CmdPause` 也是成对出现：`ms` 在前一帧、`m--n` 在后一帧，同一模式。）

⇒ **"拖到链前面"这个操作传输、执行、结果全部正确。玩家的怀疑方向可以排除。**

### 41.5 **KI-748 的 depot-edit 部分确实生效了**

本次 `in == out`（两端都是 `[87 pri=1][88 pri=2]` 且前后不变）——
说明 `R3RSyncChainAfterDepotEdit()` 已经**幂等且两端一致**，
KI-741/744/746/747/748 这条线上的 depot-edit 记账已经收敛。

### 41.6 但仍有不同步，而且它**藏在我没打印的地方**

全文 diff 后，**所有这些都相同**：
车辆行（含 `pri`/`seg`/`ol`/`bor`/`unb`）、段表、`pri!=1:`、`chain order`、
`depot-edit trace`、`pri-invalid`、`renumber non-head calls`。
唯一差异是 `seam ... hold=`（**取样时刻差**，两端报告帧 0x0FA0 vs 0x1111，已多次确认是假差异）。

**⇒ R3R 打印出来的状态全同，校验和却不同 ⇒ 差异在"进了校验和但摘要没打印"的那部分。**

对比两张清单（本轮实测）：

- `R3RUpdateStateChecksum()` 覆盖 16 张表；
- `R3RWriteDesyncSummary()` 打印 15 张；
- **唯一缺口 = `_r3r_loop_memo`**（KI-723 的"闭环预留失败备忘"，定义在 `:14945`，
  命中时 `ExtendTrainReservation()` 直接回放上次失败结论并改写 `new_tracks`/`enterdir`
  —— **会改变模拟结果**，而它两端分叉时**摘要里一个字都看不到**）。

**这正是"状态全同却仍失配"最可能的藏身处。**

### 41.7 已做：把 `_r3r_loop_memo` 补进摘要

（见本轮代码改动。）下次复现时，若该表两端不同，摘要会直接列出键与值。

### 41.8 另一个必须澄清的矛盾（我的 KI-748 可能方向反了）

本次 `in` 就是 `[87 pri=1][88 pri=2]` ⇒ **控制段 = 87 = 物理第一段**。
而玩家要求"**控制段应为第二段**"（= 88）。

我的 KI-748 规则是「`dst` 一侧优先」（照搬 `Couple()` 的 passive-first）。
本次 `dst=100` 属于 87 的链 ⇒ 87 拿 1 ⇒ **输出 87=1，与玩家要求相反**。

⇒ **要么我对"被动方"的映射反了，要么规则不该按位置、而该按"谁持排程表"。**
这是**产品语义**问题，必须玩家拍板，不能我再猜（本轮已猜错 5 次）。

### 41.9 **`_r3r_loop_memo` 盲区假设：已证伪**

用代码内 dump（不靠自写解析器）分别加载本次两端存档：

```
客户端: session: loop_memo=0
服务端: session: loop_memo=0
```

并且**两份存档导出的 R3R 摘要逐行完全相同**（程序化 diff 结果："两份存档的 R3R 摘要逐行相同"）。

⇒ **`_r3r_loop_memo` 不是本次分叉的原因，该假设证伪。**
（补上它的打印仍然值得保留 —— 它是唯一"进校验和却不进摘要"的表，
以后真分叉时不会再看漏；成本只是几行只读代码。）

### 41.10 **由此得到一个重要结论：R3R 状态已不是病因**

证据链（全部本轮实测）：

| 证据 | 结果 |
|---|---|
| 两端 desync 报告里的 R3R 摘要 | **逐行相同**（仅 `seam hold=` 取样差） |
| 两端存档导出的 R3R 摘要 | **逐行相同** |
| `loop_memo`（唯一未打印项） | **两端都是 0** |
| `depot-edit in/out` | **两端相同，且 in == out（幂等）** |
| `chain order` / 段集合 / `pri-invalid` | **完全相同** |

⇒ **在失配发生的那一刻，两端所有可观测的 R3R 状态都相同。**
⇒ **剩余的不同步不在 R3R 的模型里，而在原生状态（或其校验和的分量）里。**

这是本会话最重要的转折：KI-736/737/738/741/744/746/747/748 修掉了真问题
（崩溃、校验和缺口、读档改写、优先级空洞、拖拽控制段），
**但剩下的这个 desync 已经不是 R3R 记账造成的了。**

### 41.11 下一步该换工具（不再猜 R3R）

原生 `_state_checksum` 是**累计旋转**值，只回答"某帧两端是否相同"。
要定位到具体分量，需要：

1. 在**每个同步帧**（`_frame_counter % 16 == 0`）打印 `_state_checksum.state` 与帧号，
   两端各出一份序列 ⇒ **直接看出第一个分叉的帧号**（而不是只有"某次检测失败"）；
2. 然后在该帧附近，按分量（车辆/站台/城镇/公司/订单）逐类二分。

`src/core/checksum_func.hpp` 里已有 `DEBUG_UPDATESTATECHECKSUM` /
`ShouldLogUpdateStateChecksum()` 能逐项打印，但它被 `#ifdef RANDOM_DEBUG` 包着，
而 `RANDOM_DEBUG` 会改变随机数行为 ⇒ **不能直接开**。
可行做法：按上面的思路**新增一个独立的、只在联机时输出的校验和序列**，
不依赖 `RANDOM_DEBUG`。

## 四十二、**玩家纠正：不同步绝对是 R3R 造成的** —— 我 §41.10 的结论有漏洞

玩家原话：「不同步绝对是R3R造成的，因为R3R合链之后才不同步」

### 42.1 我的漏洞在哪

§41.10 我写"两端所有可观测的 R3R 状态都相同 ⇒ 分叉不在 R3R 里"。
**这个推理有一个致命前提错误：**

**我比对的是"失配之后写出的存档"，不是"失配那一刻的状态"。**

而 §37.3 我自己已经发现过这一点：
> `pri=3` 是瞬态的，在写档前已被兜底拉回。

⇒ **失配帧的状态我已经看不到了，只剩"后来收敛过的存档"。**
两次"逐行相同"只能证明**两端最终收敛到同一状态**，
**不能证明分叉过程不存在** —— 恰恰相反：如果分叉发生了又被某种路径拉回，
存档就会相同，而校验和早就留下了分叉时的快照。

**⇒ §41.10 的结论作废。玩家的判断（R3R 合链所致）与证据一致：**
合链后 208 帧内出现 `pri=3`（§37.2 已实证），说明**合链路径确实制造过非法状态**；
非法状态在校验和里被计入，随后才被压实 ⇒ 存档干净但已失配。

### 42.2 因此正确的取证方向

**不能再依赖"事后快照"，必须在每一帧上取序列。**
需要：每 N 帧把 **R3R 全状态**算成一个哈希并写盘（帧号 + 哈希），两端各一份
⇒ 两个文件**第一行不同之处 = 第一个分叉帧**。

这比"每 16 帧比一次校验和"更精确：R3R 哈希只含 R3R 字段与会话表，
一旦分叉就能立刻定位到帧，且不会与原生模拟量的分叉混淆。

### 42.3 本轮实现（KI-750，纯只读）

`R3RDbgTickTrace()`：在 `_frame_counter % R3R_DBG_TRACE_INTERVAL == 0` 时，
把下列内容混成一个 64 位哈希并追加写 `build\r3r_trace_<role>.txt`：

- 每车的 `r3r_segment_id / r3r_priority / r3r_follow_owner / r3r_orders_borrowed /
  r3r_follow_pool / unitnumber / unitnumber_backup / 三条书签 / ★⊗ 等结构位`；
- 段表的每行（`unitnumber / group_id / orders 编号 / orders_borrowed`）；
- 各会话表的规模与内容摘要。

**格式**：`frame=<帧号> hash=<16进制>`，一行一帧。
两端文件按行对齐后 diff ⇒ **第一处不同即第一个分叉帧**。

**为什么这能一击命中**：我们需要的不是"哪一端对"，而是"从哪一帧开始不同"。
有了帧号，可以：
1. 在本地用该帧前后的存档精确重放；
2. 把探针收窄到那一帧附近的 R3R 代码路径。

## 四十三、**玩家的决定性对照实验：调度合链正常，车库拖拽合链异常**（2026-12-05）

玩家原话：「车库内拖动到链前触发挂接会不同步，但是由调度命令触发的挂接
（无论是车库分支与车站分支）就不触发不同步」

### 43.1 这是整个排查里最干净的一组对照

| 入口 | 是否不同步 | 说明 |
|---|---|---|
| **车库拖拽到链前** | ❌ **会** | 走 `CmdMoveRailVehicle` → `R3RSyncChainAfterDepotEdit()` |
| **调度命令合链（库内分支）** | ✅ 不会 | 走 `Couple()` |
| **调度命令合链（站内分支）** | ✅ 不会 | 走 `Couple()` |

⇒ **两个分支的唯一差异就是"入口函数"**，与"合链"这个动作本身无关；
也与"是否在库里"无关（调度合链的库内分支同样正常）。

**⇒ `Couple()` 是"已知正确"的参照实现；`CmdMoveRailVehicle` 缺了它做的某件事。**

### 43.2 这把范围压到了极小

`Couple()` 在合并之后做的一整套提交序列（`:12160-12530` 一带）：

```cpp
R3RSettleLoadingBeforeChainEdit(v, "couple");          // ① 结算装货态
for (Train *w = v; w; w = w->Next()) w->flags.Reset(AdvanceInPlatform);  // ② 清标志
passive_segs_now = R3RGetSegmentHeads(merged_first);   // ③ 按合并后的段头重采
active_segs_now  = R3RGetSegmentHeads(v);              //    然后取差集
R3RMergePriorities(passive_segs_now, active_segs_now);// ④ 被动方优先
R3RRenumberPriorities(v);                              // ⑤ 压实
R3RReelectControlSegment(v, "couple");                 // ⑥ 按"谁持表"重选
couple_owner = R3RGetLowestPriority(passive_segs_now); // ⑦ 定命令主人
... 借用/交接 ...
R3RSettleChainSegments(v, "couple");                   // ⑧ 收口
```

而车库拖拽（`R3RSyncChainAfterDepotEdit`）做的是：
```cpp
chain = chain->First();
R3RRenumberPriorities(chain);
R3RReelectControlSegment(chain, "depot-edit");
R3RSyncDrivingOrders(chain, false);
R3RBorrowControlTraitsLive(chain, "depot-edit");
R3RSyncSegmentTraits / R3RSyncHiddenSegmentTraits
R3RRenumberPriorities(chain);      // KI-747
R3RSkipCoupleAirRanges(chain);
```
**没有 ①②③④⑦ 这些步骤。**

### 43.3 第一嫌疑：`R3RMergePriorities` 的"按合并后段头重采 + 取差集"

Couple 的 ③ 很讲究：**合并之后**重新采段头，再从 active 里**减去** passive 已含的
（`:12171-12176`）。因为折叠修正可能搬动段头身份，合并前的快照会指错对象。

而我在 KI-748 里用的是 **`ArrangeTrains()` 之前**的快照 —— 恰好是 Couple 明确
避开的那种做法。

### 43.4 第二嫌疑：`R3RSettleLoadingBeforeChainEdit` 与 `AdvanceInPlatform`

这两个直接影响"到站/装货"状态，而它们**不在 R3R 校验和里**，
却会改变下一 tick 的原生行为（是否算到达、是否继续装货）
⇒ **分叉在原生量上显现，而 R3R 摘要全同** —— 与 §41 观测到的形态吻合。

### 43.5 下一个动作

**逐行对比 `Couple()` 与 `R3RSyncChainAfterDepotEdit()` 的提交序列**，
把 Couple 有、depot-edit 没有的步骤逐条列出来，再判断哪些是"语义必需"
（而不是"碰巧不影响"）。

### 43.6 **根因候选（KI-751）：车库编辑没有做 `Couple()` 的两项清理**

逐条对比两个入口的 R3R 调用清单后，**`Couple()` 独有、车库拖拽完全没有**的是：

| 清理 | `Couple()` | 车库拖拽 |
|---|---|---|
| `R3RUnpairCoupleTargets()` | ✅ 2 次 | ❌ **0 次** |
| `R3RReleaseChainReservations()` | ✅ 2 次 | ❌ **0 次** |
| `R3RRespaceChainAfterEdit()` | ✅ 3 次 | ❌ 0 次 |
| `R3RNormaliseDepotMergeDirection()` | ✅ 2 次 | ❌ 0 次 |
| `R3RSettleLoadingBeforeChainEdit()` + 清 `AdvanceInPlatform` | ✅ | ❌ 0 次 |

**而前两项恰好动了"整个 R3R 里少数不入档、不进校验和、不进摘要"的状态：**

- `r3r_couple_target` / `r3r_couple_requester`：全仓 grep **没有任何 `NSL`/`SLE_` 注册**
  ⇒ **服务端保留活值，客户端读档后是 `Invalid`**；
- PBS 预留表：同样**不入档、不进原生校验和**。

⇒ **两端在这些"不可见状态"上本来就不同**。只要没人清，它就一直不同；
直到它改变某条判定（等挂接 / 预留放行）⇒ 行为分叉 ⇒ 坐标分叉 ⇒ 报失配，
而报告里的 R3R 字段仍然逐字相同 —— **与 §41 观测到的形态完全吻合。**

**`Couple()` 做了这两项清理，两端在 commit 点被拉回同一状态，所以调度合链从不复现。
这就是玩家对照组的意义。**

### 43.7 修法（已落地，仅 `src\train_cmd.cpp`）

在 `CmdMoveRailVehicle` 的 Execute 块内、两条结果链定形之后：

```cpp
for (Train *r3r_chain : { src_head, dst_head }) {
    Train *const r3r_head = r3r_chain->First();
    // 另一半已在同一条链里 ⇒ 这次合并已兑现该配对，清掉
    if (partner_in_same_chain(target) || partner_in_same_chain(requester))
        R3RUnpairCoupleTargets(r3r_head);
    R3RReleaseChainReservations(r3r_head, "depot-edit");
}
```

**为什么配对只在"另一半已在同链"时清**：完全无关的配对（另一半在别的链上）
必须保留，否则会误伤正在等待中的机车。这条判断让清理只作用于"本次编辑已经作废"的配对。

**编译**：`[5/5] Linking`、`RC=0`、`error C|warning C` 0。
（`R3RReleaseChainReservations` 定义在后，补了文件作用域前置声明。）

### 43.8 未同时做的（记录取舍）

架构上更彻底的修法是把这两个字段**写进 R3VP + 校验和 + 摘要**（它们会改变模拟分支
且跨 tick 存活，按本仓库自己的设计原则本该如此）。但改 `R3VP` 的字段表会触及
玩家现有存档的兼容性，风险高于收益 ⇒ **本轮先做 commit 点清理**，
若仍复现再考虑正式入档。

### 43.9 **KI-751 也失败**（2026-12-05 玩家的第 9 次复现）

玩家原话：「还是不同步」

⇒ 清理 `couple_target` / 预留**不足以**解释。这是本会话第 9 个被证伪的假设。

### 43.10 **停止猜测，改用"边界哈希"分割问题空间**

前面 9 次失败有一个共同点：**我总在猜"哪个状态不同"**，
然后凭这个猜测去改代码。每次都是"找到一对差异 → 假设成因 → 修 → 仍失败"。

**根因是我没有能力区分这两种情况：**

| 情况 | 含义 | 修法 |
|---|---|---|
| **A. 命令执行前两端就已不同** | 输入不同 ⇒ 读档/存档问题 | 查入档字段 |
| **B. 命令执行前相同、执行后不同** | 命令路径不确定性 | 查该命令内部分支 |

**这两种情况的修法完全不同，而我从来没验证过是哪一种。**

**⇒ 决定性的单次诊断：在命令边界打印全状态哈希。**

在下列位置各记一行 `frame=<> tag=<> hash=<>`：
1. `CmdMoveRailVehicle` **Execute 之前**（合链前）
2. `CmdMoveRailVehicle` **Execute 之后**（合链后）
3. `Couple()` **入口**、**出口**
4. 每 16 帧一次（兜底，抓"命令之间"的分叉）

两端各一份文件 ⇒ 第一个 hash 不同处，就是分叉发生的**确切边界**：
- 若**命令前后都相同** ⇒ 分叉在"命令之间"的 tick 演化里（原生量）；
- 若**命令前相同、命令后不同** ⇒ **该命令本身在两端产生了不同结果** ⇒ 查命令内部分支；
- 若**命令前就不同** ⇒ 读档没还原 ⇒ 回头查入档。

**这个探针不依赖任何假设**，一次复现就能把 9 次猜测的问题空间切成三块。

### 43.11 玩家的纠正：我承诺过"还报就写进存档和校验和"，却跑去搞别的探针

玩家原话：「你不是说还报不同步就写校验和吗」

**说得对，我先食言了。KI-752 就是那个承诺的兑现。**

### 43.12 KI-752：把挂接配对正式入档 + 进校验和 + 进摘要

玩家的对照实验（车库拖拽合链失同步、调度合链正常）之后，我做过 KI-751（在 commit 点清理），
但那只处理了"已经作废的配对"，**没有解决根本问题**：

| | 服务端 | 客户端（旧行为） |
|---|---|---|
| 内存/存档里的配对 | 有活值 | **读档后永远是 `Invalid`** |
| `R3RShouldWaitForCouplePair()` | 可能为 true | **恒为 false** |

⇒ 两端从载入那一刻起就不同，而且**没有任何机制能收敛**。
这比 KI-744 更严重：KI-744 至少"有值可还原"，这里**根本不存在值**。

**三处补齐（本次全部完成）：**

1. **入档**（`src\sl\couple_group_sl.cpp`）：
   ```cpp
   NSL("couple_target",    SLE_VAR(Vehicle, r3r_couple_target, SLE_UINT32)),
   NSL("couple_requester", SLE_VAR(Vehicle, r3r_couple_requester, SLE_UINT32)),
   ```
   并加进 `R3RHasParkState()`，否则只有配对状态的车不会被写进 R3VP。

2. **旧档兼容（关键：不能留残留值）**：`Load_R3VP()` 开头**先把所有 Train 的这两个字段
   显式写成 `VehicleID::Invalid()`**，再读存档。
   - 旧档没有这两个键 ⇒ `SlObjectLoadFiltered()` 不碰它们 ⇒ 读回 `Invalid`
     ⇒ **与修复前行为严格等价**；
   - 新档有键 ⇒ 随后被真实值覆盖。
   - 不赌"对象一定是新建的"（那正是本 KI 要消灭的不确定）。

3. **进校验和**（`src\train_cmd.cpp`）：
   ```cpp
   UpdateStateChecksum((idx << 40) ^ (target.base()) ^ (requester.base() << 20) ^ 0x2F);
   ```
   位布局与其它行不重叠：target 占 0..19、requester 占 20..39、idx 占 40+。

4. **进摘要**：车辆行加 `ct={} cr={}`；`R3RVehicleHasSyncState()` 加判据，
   否则"只有配对状态"的车不会出现在报告里（那等于继续看不见）。

### 43.13 验证（按既有规矩，用代码内 dump）

- 加载玩家旧存档（无这两个键）⇒ 摘要里 **`ct=1048575 cr=1048575` 全部为 Invalid**（1048575 = `INVALID_VEHICLE`），
  **没有任何非无效值** ⇒ 旧档兼容性与修复前逐字一致。
- `grep -a couple_target build\openttd.exe` / `couple_requester` **均命中** ⇒ NSL 注册生效。
- `[4/4] Linking`、`RC=0`、`error C|warning C` 0。

### 43.14 与 KI-751 的关系

KI-751（拖拽时清理已兑现的配对）**保留且仍然正确**：现在配对会入档，两端读档后值相同
⇒ 清理判断也相同 ⇒ 两端一致地清理，不会引入新的分叉。

### 43.15 复测判据（下次报告必看）

报告里每条 `veh=` 行现在都带 `ct=` / `cr=`：
- **两端 `ct`/`cr` 逐字相同** ⇒ 配对已同步，若仍失配则病因不在配对；
- **仍有不同** ⇒ 说明还有"不入档却影响分支"的状态，继续按同样方法排查。

## 四十四、**玩家的两条新观察（2026-12-05 夜）**

玩家原话：

> 「我注意到不同步日志还是照样产生。但是，我发现，服务端进行客户端的操作好像就不会
> 立刻把客户端卡出去，但是服务端把A段拖到B段前面去，**服务端显示的还是控制段为A段**」

### 44.1 第一条：命令回环正常

"服务端执行客户端的操作不会立刻把客户端卡出去" ⇒ **命令下发/执行/回环这一层是好的**。
这与 §41.4 的核对一致（命令参数、帧号、执行结果两端相同）。
⇒ **不要再去查网络层。**

### 44.2 第二条是决定性的：**服务端自己的结果就是错的**

「把 A 段拖到 B 段前面 ⇒ 服务端显示控制段还是 A 段」

按 `Couple()` 的既有语义（`R3RMergePriorities()` 注释：passive first），
**被插入的 B 段（被动方）应当成为控制段**，A 段（被拖动方）不应成为控制段。

**而服务端显示 A** ⇒ 这是**服务端本地的语义错误**，与同步无关。

**⇒ 这一条把问题从"同步"降级为"选错了控制段"：**
两端执行同一命令 ⇒ 两端都会选 A ⇒ 本来不该有 desync。
之所以仍报不同步，只可能是**客户端在别处又改了一次**（读档重建）。

**⇒ 分叉点应该是：拖拽后两端都是 A，但客户端读档后被改成了 B。**

### 44.3 由此得到一个可本地验证的预言（不依赖网络）

如果上述成立：
- **服务端存档**里 A 段 pri 应为 1、B 段为 2（控制段 = A）；
- **客户端存档**里应当相反（或至少不同）。

**这两个存档都不需要联机就能采样**（失配时两端各写一份），
可以完全在本地判定，不需要玩家再跑测试。

### 44.4 下一步必须先确认的两件事（不再猜）

1. `R3RReelectControlSegment()` 的**判据**到底是什么？
   如果它按"谁持表"选，那么**拖拽不会转移表的所有权** ⇒ 永远选 A（持表者），
   我改 pri 全部白改（这能解释为什么 KI-748 之后玩家看到的仍然是 A）。
2. 界面显示的"控制段"取自哪个函数？（若取自持表者而非 pri，则 pri 只是装饰）

**这两条决定修法方向，必须先看清再动手。**

### 44.5 从"服务端显示 A"反推出唯一可能：**B 段不在段集合里**

读 `R3RReelectControlSegment()`（`:7499-7523`）与 `R3RRenumberPriorities()` 后，
可以**纯逻辑推导**出"为什么服务端会显示 A"，不需要再猜：

车库编辑的提交序列是（`R3RSyncChainAfterDepotEdit`）：
```cpp
R3RRenumberPriorities(chain);                     // ① 按现有 pri 压实
R3RReelectControlSegment(chain, "depot-edit");    // ② 按"谁持表"重选
R3RSyncDrivingOrders(chain, false);               // ③ 移交表
```

而 `R3RReelectControlSegment()` 是**用 `R3RGetLowestPriority()` 找当前控制段**、
再把它正在跑的表交给**持表者**。也就是说 **pri 只是"当前候选"，最终由持表者决定**。

我在 KI-748 里设的是 `B=1, A=2`。若一切正常，② 会看到 `cur = B`、
`holder = B`（B 持自己的表）⇒ `holder == cur` ⇒ 直接 return，B 保持 1。

**⇒ 但玩家看到的是 A。这只有一种解释能同时满足：**

`R3RGetSegmentHeads(chain)` 在拖拽后**没有把 B 当成段头**：

```cpp
segs.push_back(chain);                       // ← 无条件把链头当第一个段头
for (Train *w = chain->Next(); w; w = w->Next())
    if (w->IsSegmentFront()) segs.push_back(w);   // ← 只认 ★
```

拖 A 到 B 前面后链头是 A，若 **B 的 ★ 丢了**，则 `segs = [A]`（只有 1 个）：

1. `R3RRenumberPriorities(A)` 只看到 A ⇒ **把 A 赋成 1**（覆盖我设的 2）；
2. B 不在集合里 ⇒ B 的 pri **保持我设的 1**；
3. 于是 **A=1、B=1 并列** ⇒ `R3RGetLowestPriority()` 取**先遇到的** = **A**（链头）；
4. ⇒ **控制段显示 A** —— **与玩家观察完全一致。**

**这同时解释了为什么调度合链正常**：`Couple()` 在 `TryTrainCouple()` 里
显式做了 `merged_first->SetSegmentFront()`（`:12493`），★ 一定存在；
而车库拖拽只在**特定分支**才设 ★（`:4681`）。

### 44.6 待核对的唯一一块：拖拽路径的 ★ 处理

需要确认 `CmdMoveRailVehicle` 在"整链拖到另一链前面"时，
**B 段（被插入方）的 ★ 是否被保留**，以及 A 段（被拖动方）是否被错误地
**夺走了段头身份**。这是本推导的最后一环。

### 44.7 **根因（KI-753）：段识别靠 ★，而拖动后没人给"被顶掉的原链头"补 ★**

三条代码事实拼在一起，构成一个**逻辑死锁**：

**① `R3RGetSegmentHeads()` 只认 ★**（`:6520` 附近，链头无条件算第一段）
```cpp
segs.push_back(chain);
for (Train *w = chain->Next(); w; w = w->Next())
    if (w->IsSegmentFront()) segs.push_back(w);
```

**② `R3RResyncSegmentFronts()` 在"全链没有 segment_id"时直接早退**
```cpp
if (!any_id) return;   /* Single segment: the head field is the whole authority. */
```

**③ `R3RSyncSegmentIds()` 本身也要先知道"有几个段"** —— 而它的输入就是 ★。

⇒ **死锁：没有 ★ ⇒ 只有 1 段 ⇒ 分配 1 个 id ⇒ `ResyncSegmentFronts` 早退
⇒ 永远补不上 ★。**

### 44.8 为什么只有"拖到前方"出错

| 操作 | 拖后链序 | 链头 | `R3RGetSegmentHeads` 看到 | 控制段 |
|---|---|---|---|---|
| 拖到**后方** | `[B, A]` | B | `[B]`，A 的 ★ 可能被 KI-169b 设上 ⇒ `[B, A]` | **B** ✅ |
| 拖到**前方** | `[A, B]` | A | `[A]`，**B 原本是单段链链头、没有 ★** ⇒ 漏掉 B | **A** ❌ |

**B 原本是单段链**（`segment_id == NONE`，链头不需要 ★）。被顶成链中段后，
它**既没有 ★，也不会被 Resync 补上**（因为全链无 id ⇒ 早退）。

⇒ `Renumber` 只看到 A ⇒ **把 A 赋成 1**（覆盖我在 KI-748 设的 2）；
B 的 pri 保持原值 1 ⇒ **A=1、B=1 并列** ⇒ `R3RGetLowestPriority()` 取先遇到的 = **A**。

**⇒ 控制段显示 A —— 与玩家观察逐字吻合。**

**而 KI-169b 的 ★/⊗ 设置只针对"被拖动的块"（`src`），
从来没有处理"被顶掉的原链头"。这就是遗漏点。**

### 44.9 修法（KI-753）

在 `CmdMoveRailVehicle` 的 Execute 块内、★/⊗ 设置之后，补一句：

> **合并后若"原 dst 链头"不再是链头（被顶到链中段），且它没有 ★，则给它补 ★。**

- 拖到**后方**：`original_dst_head` 仍是链头 ⇒ 条件不成立 ⇒ **零影响**（保持现有正确行为）；
- 拖到**前方**：`original_dst_head` 成为链中段 ⇒ 补 ★ ⇒ 段集合变成 `[A, B]`
  ⇒ `Renumber` 看到两段 ⇒ 我在 KI-748 设的 `B=1` 生效 ⇒ **控制段 = B** ✅

**这是"补上遗漏的一步"，不是"再猜一个状态"。** 它与 Couple 的行为一致
（`TryTrainCouple()` 里对 `merged_first` 显式 `SetSegmentFront()`）。

### 44.10 实现时踩到并修掉的一个自陷阱（记录下来，避免重犯）

第一版写成了：

```cpp
Train *const r3r_old_dst = original_dst_head->First();   // ❌ 错的
```

**合并之后 B 的车已经接在 A 后面，`original_dst_head->First()` 会一路走回 A（新链头）**，
于是"给 B 补 ★"实际变成"检查 A 有没有 ★" —— 而 A 已被上面 KI-169b 的块设过，
条件 `!IsSegmentFront()` 不成立 ⇒ **整段是空操作，白改**。

正确写法是用指针本身：

```cpp
Train *const r3r_old_dst = original_dst_head;            // ✅ B 链原本的链头车
if (r3r_old_dst->First() == r3r_merged_head && ...)      // 确认它还在合并后的链里
```

⇒ **教训：在"链已经重组"的代码位置，任何 `->First()` 都可能已经指向新链头；
想定位"原来那条链的某一节"，必须用指针本身。**

### 44.11 编译

`[3/3] Linking`、`RC=0`、`error C|warning C` 0。

（另修一个注释错误：块注释里嵌了 `/* ... */` 会把注释提前结束，
导致后续中文被当成代码，报 `error C2018: 不允许使用字符 U+60`。）

## 四十五、KI-753 **也失败**（第 10 次）

玩家原话：「A拖到B前面，控制段还是A」

### 45.1 先纠正我自己的一处过度推断

§44.5 我推导"B 没有 ★ ⇒ 段集合只剩 [A]"，依据是 `R3RGetSegmentHeads()` 依赖 ★。

**但历史日志里的 `depot-edit` 行是 `[87 pri=1][88 pri=2]`** ——
**88 明确出现在段列表里**，说明它**有 ★**（`R3RTraceDepotEdit()` 只打印链头与 ★ 段）。

⇒ **"B 缺 ★"这个前提与既有观测矛盾，§44.5 的推导链断裂。**
KI-753 补 ★ 因此是空改动（即便代码确实跑了，也补不到任何东西）。

**这是本会话第 10 次归因失败。**

### 45.2 关键反思：我一直没验证"这段代码到底跑没跑"

KI-748 与 KI-753 都是"我认为某处该执行却没执行"，**但我从未实测过**：

| 需要确认 | 我做过吗 |
|---|---|
| `move_chain` 是否 true | ❌ 从未 |
| `original_dst_head` 是否非空 | ❌ 从未 |
| `r3r_merge_passive_segs` 是否有元素 | ❌ 从未 |
| `s->First() == merged` 是否成立 | ❌ 从未 |
| 赋值后是否又被谁覆盖 | ❌ 从未 |

**⇒ 必须先做一次"观察"，而不是第 11 个假设。**

### 45.3 一次性的完整观测点（本轮实现）

在 `CmdMoveRailVehicle` 的 Execute 块里，KI-748 那段赋值**前后各打一行**，
把决定结果的全部输入输出一次性列出：

```
R3R-MERGE-PRE  mc=1 odh=88 osh=87 pdst=[..] asrc=[..] merged=87
R3R-MERGE-SET  s=88 first_of=87 eq=1 -> pri=1 | s=87 first_of=87 eq=1 -> pri=2
R3R-MERGE-POST head=87 [87 pri=2][88 pri=1]
```

- `mc` = `move_chain`；`odh`/`osh` = 原 dst/src 链头；
- `pdst`/`asrc` = 采到的 passive/active 段头列表（**为空就是条件没满足**）；
- `merged` = 用于比较的链头；
- 每个 `s` 的 `First()` 与 `eq`（是否等于 merged）；
- POST 是赋值后立刻重读，**证明有没有被后面的步骤覆盖**。

**判读**：
- 无 `R3R-MERGE-PRE` 行 ⇒ 这段代码根本没执行（`DoCommandFlag::Execute` 块没进，或早退）；
- `pdst=[]` ⇒ 快照条件不满足（`original_dst_head` 为 null 等）；
- `eq=0` ⇒ `First()` 比较失败（链结构与我预期不同）；
- POST 与 SET 不一致 ⇒ **被后续 `R3RRenumberPriorities()` 覆盖**（那才是真凶）。

## 四十六、**KI-754 生效了，且玩家的不对称报告锁定了真正的架构错误**

玩家原话：

> 「现在你的修复生效了，但对不同步问题仅有部分帮助：
> 服务端A拖到B前面，控制段为B，客户端一直同步。
> 客户端A拖到B前面，控制段为B，随后同步错误，然后服务端显示控制段为A」

### 46.1 两条好消息

1. **KI-754 生效**：两端的**操作方本地**都正确显示控制段 = B（不再是 A）。
2. **服务端操作时完全同步**。

### 46.2 不对称性给出的唯一解释

| 操作方 | 本地结果 | 另一端结果 | 同步 |
|---|---|---|---|
| **服务端** | B ✅ | B ✅ | **正常** |
| **客户端** | B ✅ | **A ❌** | 失败 |

⇒ **同一个命令，服务端本地执行与重放执行结果不同。**

### 46.3 根因：`TrainDepotRankDropTargetFirst()` 在 GUI 层，**不经过网络**

`TrainDepotMoveBeforeHead()`（`depot_gui.cpp:426-460`）的流程是：

```cpp
TrainDepotDetachSegment(folded);                       // ①
TrainDepotRankDropTargetFirst(target=B, active=A);     // ② ← 直接改 r3r_priority
Command<MoveRailVehicle>::Post(src=B, dst=A尾, MoveChain);  // ③
```

**② 是本地内存修改，不是命令，不会传输。**
③ 才是命令，两端都会执行。

于是：

- **客户端操作**：客户端本地先跑 ②（pri 被设成 B 优先），再执行 ③ ⇒ 命令里
  `R3RRenumberPriorities()` 看到紧凑值 ⇒ 保持 ⇒ **B** ✅
  服务端只执行 ③，**没有 ②** ⇒ 按旧 pri/物理序 ⇒ **A** ❌
- **服务端操作**：服务端本地跑 ② + ③ ⇒ B ✅；
  客户端只执行 ③……**但玩家说它是同步的**。

⇒ 说明**还有一种机制让服务端操作时两端一致**（很可能是服务端广播时两端时序不同，
或客户端重放时恰好读到同样的输入）。**不必解释这一半** ——
关键是**已经证明②不可靠**：它让"命令的结果依赖于命令之外的状态修改"。

### 46.4 这也解释了为什么 KI-748 / KI-753 都失败

`TrainDepotMoveBeforeHead()` 用的是**镜像命令**：

> 把目标链整体移到被拖块的尾部之后（`src=B, dst=A尾`）

所以命令层看到的角色是**反的**：

| | `original_src_head` | `original_dst_head` |
|---|---|---|
| 玩家意图「拖 A 到 B 前」 | **B**（落点，被动方） | **A**（被拖块，主动方） |
| 命令层默认语义 | 主动方（追加者） | **被动方**（落点） |

⇒ 我在 KI-748 里把 `original_dst_head`（= **A**）当被动方，
**恰好把"落点优先"给反了**；KI-753 补 ★ 也补错了对象。
**两次都是同一个角色映射错误 —— 而且我从没意识到命令是镜像的。**

### 46.5 正确修法（KI-755）：把语义编码进**命令参数**

必须让"这是镜像操作"这件事随命令一起传输，否则重放端无从得知。

1. `TrainDepotMoveBeforeHead()` 的 `Post` 加 `MoveRailVehicleFlags::NewHead`
   （该标志已存在、`train_cmd.cpp` 里有 `new_head` 局部变量但**从未使用** ⇒ 安全的空位；
   tbtr 只用它且 `move_chain=false`，不受影响）。
2. `CmdMoveRailVehicle()` 里当 `new_head && move_chain` 时，**passive/active 互换**：
   ```cpp
   passive_head = new_head ? original_src_head : original_dst_head;  // B
   active_head  = new_head ? original_dst_head  : original_src_head; // A
   ```
3. KI-753 补 ★ 的对象同样改为 `passive_head`
   （镜像时是 B —— 它合并后变成中间段，确实需要 ★）。
4. 紧凑赋 `1..N`（target→active）。

**正常情况（不镜像）`new_head == false` ⇒ 全部行为与现在逐字相同。**

### 46.6 实现（KI-755，两个文件）

**① `src\depot_gui.cpp` `TrainDepotMoveBeforeHead()`**：
```cpp
Command<Commands::MoveRailVehicle>::Post(..., dst_head->index, block_tail->index,
        MoveRailVehicleFlags::MoveChain | MoveRailVehicleFlags::NewHead);
```
`MoveRailVehicleFlags` 是命令参数（`CmdDataT<VehicleID, VehicleID, MoveRailVehicleFlags>`），
**随网络传输**，所以重放端也能知道"这是镜像操作"。

**② `src\train_cmd.cpp` `CmdMoveRailVehicle()`**：
```cpp
Train *const r3r_passive_head = (new_head ? original_src_head : original_dst_head);
Train *const r3r_active_head  = (new_head ? original_dst_head : original_src_head);
```
- 常规拖拽（`new_head == false`）：passive = dst 侧 ⇒ **行为与修复前逐字相同**；
- 镜像拖拽（`new_head == true`）：passive = **src** 侧 = B ⇒ 落点链 B 优先。

补 ★ 的对象同步改为 `r3r_passive_head`（镜像时是 B，合并后变成中间段，确实需要 ★）；
随后按 passive→active 紧凑赋 `1..N`。

**关键：这些都在命令内部 ⇒ 两端执行同一命令 + 同一 `NewHead` 参数 ⇒ 结果必然相同。**

### 46.7 `NewHead` 复用的安全性

- 该标志在 `train_cmd.h:16` 就存在（`1U << 2`，注释 "always reset the head state"），
  但 `train_cmd.cpp` 里读入 `new_head` 后**从未使用**（死变量）。
- 唯一另一个使用者是 `tbtr_template_vehicle_func.cpp:306`，传 `move_chain == false`。
- 我的新逻辑**全部包在 `move_chain == true` 里** ⇒ tbtr 路径完全不受影响。

### 46.8 为什么这次不同于前 10 次

| 前 10 次 | 本次（KI-755） |
|---|---|
| 猜某个字段不同 | **用玩家的不对称报告反推出"命令之外有状态修改"** |
| 改 R3R 内部记账 | **改的是架构错位：UI 层改游戏状态** |
| 无法解释"为什么另一侧正常" | 能解释：只有操作方跑了那句本地修改 |
| 修完仍可能不一致 | **逻辑搬进命令 ⇒ 两端必然一致（由 lockstep 保证）** |

而且它同时解释了 KI-748 与 KI-753 为什么都失败：
**两次都把 `original_dst_head` 当被动方，而镜像命令下它是主动方。**

### 46.9 编译

`[4/4] Linking`、`RC=0`、`error C|warning C` 0。

### 46.10 复测判据

1. **客户端**拖 A 到 B 前 ⇒ 两端控制段都是 B，且**不再失同步**；
2. **服务端**拖 A 到 B 前 ⇒ 仍正常（不应回退）；
3. **拖到后面**（不镜像）⇒ 行为与之前一致（`new_head == false`，零影响）。

## 四十七、KI-755 生效但仍有不同步 —— **回到"GUI 层本地改状态"这一类**

玩家原话：「真是太可恶了，就算控制段是谁修好了，不同步的问题还是存在」

### 47.1 现在的确定状态

- **控制段已修好**（KI-754/755）：两端都正确显示 B ⇒ 那条链闭合。
- **不同步仍在** ⇒ **是另一个独立病因**，与控制段选举无关。

### 47.2 但 KI-755 的成功给了一个**已被证明的分类**

玩家上一条报告（"客户端拖拽后服务端变 A"）证明了一件事：

> **`depot_gui.cpp` 的 GUI 层会在发送命令之前直接改游戏状态，而这些修改不经过网络。**

我已修掉其中一个（`TrainDepotRankDropTargetFirst`）。

**⇒ 同一个函数 `TrainDepotMoveBeforeHead()` 里还有另一个同类调用没有核查：**

```cpp
if (folded != nullptr) TrainDepotDetachSegment(folded);   // ← 这是本地改还是发命令？
TrainDepotRankDropTargetFirst(...);                        // ← 已修
Command<MoveRailVehicle>::Post(...);                       // ← 命令
```

**若 `TrainDepotDetachSegment()` 也是本地直接改链结构（而不是 Post 命令），
它就是完全同类的第二个 bug**：操作方先拆开、再执行合并命令；
重放方只执行合并命令，从未拆开 ⇒ 链结构起点不同。

**这与"控制段修好了但还不同步"完全吻合** —— 控制段只是众多后果之一，
链结构本身已经不同了。

### 47.3 下一步（唯一动作）

查 `TrainDepotDetachSegment()` 的实现：它是否 `Post` 命令，还是直接操作 `Train` 链。
- 若是本地直接操作 ⇒ **确定为第二个同类 bug**，按 KI-755 的方式搬进命令参数；
- 若它确实 Post 了命令 ⇒ 这一类排除，另寻他路。

### 47.4 `TrainDepotDetachSegment()` **是 Post 命令** ⇒ 该类排除

```cpp
static void TrainDepotDetachSegment(const Train *seg)
{
    ...
    if (rest != nullptr && anchor != nullptr) {
        Command<Commands::MoveRailVehicle>::Post(..., rest->index, anchor->index, MoveChain);
    }
}
```
⇒ 它确实经过网络。**这一类排除。**

### 47.5 但发现了**更严重的时序问题**：本地改值会影响"更早排队的命令"

`TrainDepotMoveBeforeHead()` 的真实执行顺序是：

```cpp
TrainDepotDetachSegment(folded);            // ① Post 命令（排队）
TrainDepotRankDropTargetFirst(target, active);  // ② 本地直接改 pri（不传）
Command<MoveRailVehicle>::Post(..., NewHead);    // ③ Post 命令（排队）
```

**`Post` 是异步排队，不是立即执行。** 所以真实执行顺序是：

```
① 拆段命令  →  ③ 合并命令
```

而 **② 的本地改值发生在 ① 执行之前**。

**⇒ ① 执行时的 pri 输入，两端不同：**

| | 进入 ① 时的 pri |
|---|---|
| **操作方（客户端）** | 已被 ② 改成紧凑的 `{1,2}` |
| **重放方（服务端）** | 还是原来的值（可能是 `{1,1}` 或 `{3,1}`） |

而 ①（拆段）内部会调 `R3RSyncChainAfterDepotEdit()` → `R3RRenumberPriorities()`：
- 客户端输入 `{1,2}` 紧凑 ⇒ **保持**；
- 服务端输入不紧凑 ⇒ **走物理顺序兜底**。

**⇒ ① 结束时两端 pri 已经不同。**

随后 ③（合并）在**不同的输入**上运行 —— 即便 KI-755 让 ③ 内部做了正确的
passive→active 赋值，它采集的段集合与顺序也已受 ① 影响。

**⇒ 这就是"控制段修好了、不同步仍在"的原因：病因在 ① 那一步，不在 ③。**

### 47.6 修法（KI-756）：**删掉 GUI 层那次本地改值**

```cpp
- TrainDepotRankDropTargetFirst(target, active);
```

理由：
1. 它**不经过网络** ⇒ 操作方独有的状态修改 ⇒ 结构性不对称；
2. 它的效果**已经被命令 ③ 内部完整实现**（KI-755 的 passive→active 紧凑赋值）；
3. 删掉后两端进入 ① 的 pri 完全一致 ⇒ ① 结果一致 ⇒ ③ 输入一致 ⇒ 全程对称；
4. 对操作方的即时反馈无损失：命令队列在同一 tick 内处理完，
   且 MP 下客户端本来就要等服务端回包。

**这是"移除不对称来源"，不是"再加一个补丁"。**

### 47.7 实现（KI-756，仅 `src\depot_gui.cpp`）

**删除** `TrainDepotMoveBeforeHead()` 里的本地改值调用，并删除已无调用者的
`TrainDepotRankDropTargetFirst()` 函数本体（52 行注释 + 实现），避免死代码。

**为什么删而不是改**：它的职责已经被命令 ③ 内部完整接管（KI-755）。
留着它必然是"操作方独有的一次状态修改"，而这正是不同步的定义。

### 47.8 这次的推理链条（与前 11 次不同）

不是"猜某个字段不同"，而是一个**可验证的因果链**：

1. 玩家报告证明：`depot_gui.cpp` 存在"发命令前本地改状态"这一类 bug（已证实）；
2. `TrainDepotMoveBeforeHead()` 里除已修的 ② 外，还有 ①（detach）也是排队命令；
3. **`Post` 异步 ⇒ ② 在 ① 之前生效 ⇒ ① 的输入两端不同**；
4. `R3RRenumberPriorities()` 对"紧凑/不紧凑"输入走**不同分支**（KI-741 引入）；
5. ⇒ ① 结束时两端已分叉，③ 再正确也无济于事。

**每一环都能在代码里指出来，且第 3 环（Post 异步）是这个 bug 的关键前提 ——
KI-214 的原注释恰恰假设了"顺序执行"，所以才把 ② 放在 ① 之后。**

### 47.9 编译

`[2/3] depot_gui.cpp.obj → [3/3] Linking`、`RC=0`、`error C|warning C` 0。

### 47.10 复测判据

1. **客户端**拖 A 到 B 前 ⇒ 不失同步（关键）；
2. **服务端**拖 A 到 B 前 ⇒ 仍正常（KI-755 的逻辑在命令里，与操作方无关）；
3. 控制段仍为 B（不应因为删除本地改值而回退 —— 命令 ③ 负责它）。

## 四十八、**KI-756 生效 —— 本次会话的收口（2026-12-05 夜）**

玩家原话：「这次修复生效了」

### 48.1 起作用的那个改动

**KI-756**（`src\depot_gui.cpp`）：删掉 `TrainDepotMoveBeforeHead()` 里
**在 `Post` 命令之前本地直接改 `r3r_priority`** 的那句
`TrainDepotRankDropTargetFirst()`，并删除已无调用者的函数本体。

### 48.2 为什么是它 —— 完整因果链

```
TrainDepotDetachSegment(folded);               // ① Post 命令，排队（异步）
TrainDepotRankDropTargetFirst(...);            // ② 本地改 pri —— 不传输
Command<MoveRailVehicle>::Post(..., NewHead);  // ③ Post 命令，排队（异步）
```

**`Post` 是异步的** ⇒ 真实执行顺序是 ① → ③，而 ② 在 ① **之前**就改了内存。

| | 进入 ①（拆段）时的 pri | ① 内 `R3RRenumberPriorities()` |
|---|---|---|
| 操作方 | 已被 ② 改成紧凑 `{1,2}` | 判定**紧凑** ⇒ **保持** |
| 重放方 | 旧值 `{1,1}`/`{3,1}` | 判定**不紧凑** ⇒ **物理序兜底** |

⇒ **① 结束时两端 pri 已分叉**，③ 再正确也救不回来。

**KI-214 的原注释写着 "must happen after the detach"，这个前提是错的** ——
detach 是排队命令，不是立即执行。**这就是 12 次失败的总根源之一。**

### 48.3 这条 bug 的性质（值得记进架构文档）

> **在 `Command::Post()` 之前直接修改游戏状态，等于制造了一个只存在于
> 操作方的不对称状态。** 联机必然分叉，且**症状与控制段无关**（pri 只是众多后果之一）。

这条规则适用于本仓库**所有** `*_gui.cpp` 里"先碰状态、再 Post 命令"的写法。

### 48.4 本次会话修好并验证的完整清单

| KI | 内容 | 状态 |
|---|---|---|
| KI-736 | 崩溃修复 | 已完成 |
| KI-737 | `unitnumber` 本体进校验和 | 已完成 |
| KI-738 | 7 个 R3R 结构位进校验和 | 已完成 |
| KI-741 | 陈旧 pri 不参与排序 | 已完成 |
| KI-744 | 读档幂等（6 处 `keep_saved_segment_state` 保护） | 已本地双向验证 |
| KI-746 | Renumber 入口归一化 | 防御性，未触发 |
| KI-747 | 提交点收口压实 + `pri-invalid` 自检 | 已完成 |
| KI-748 | 合链被动方优先（**方向错，已被 KI-755 取代**） | 已删除 |
| KI-751 | 拖拽清理配对/预留 | 保留 |
| KI-752 | `couple_target`/`couple_requester` 入档 + 校验和 + 摘要 | 已完成 |
| KI-753 | 补 ★（**映射错，已被 KI-755 修正为 passive_head**） | 已修正 |
| KI-754 | `TrainDepotRankDropTargetFirst` 改为紧凑赋值 | 已完成 |
| KI-755 | `NewHead` 标志 + 命令内角色互换 | **已生效**（控制段正确） |
| **KI-756** | **删除 GUI 层本地改值** | **已生效（不同步消失）** |

### 48.5 方法论收获（比 bug 本身更重要）

1. **不要把"两端一致"当作正确** —— 两端可以一致地错（玩家 2026-12-05 指出）。
   正确判据是**不变量**（如 `pri` 必须构成 `{1..N}`）。
2. **不要用失配后的存档推断分叉过程** —— 非法状态是**瞬态**的，
   写档前已被兜底拉回。这一天因此得出过 4 次错误结论。
3. **玩家给的对照实验价值最高** —— "服务端拖正常/客户端拖失败"
   直接把范围压到"操作方独有的状态修改"，一步命中。
4. **`Post` 之前不要碰状态** —— 见 §48.3。
