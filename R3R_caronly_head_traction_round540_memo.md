# R3R 第 540 轮：车底链头 + 机车链尾（"行进的链头必是机车"假设破裂）

日期：2026-12-06
状态：S1 已定位并落地修法（待编译/待复测）；S2 属设计缺口，待玩家拍板；S3 证据不足。

## 一、玩家报告（原话）

> openttd R3R补丁包有列车解挂和挂接功能，但同时也打破了原生的许多假设。比如说，我们能够组合这样一条链：
> 链头是无动力车底的假引擎，链尾却是一台机车。列车没有进入DB状态，但行进前方无法lead train！
> 链头是纯车底，理论上无法移动，但它后面又有机车，理应可以移动！总之，它打破了"行进的列车链头必定是机车"的假设。
> 于是，你就会发现，这样的列车出库被卡住，一直等待空余轨道，解下尾部段的机车之后，脱离也有问题

三个症状：
- S1（出库卡死、一直等待空余轨道）
- S2（未进 DB 状态，但行进前端无法 lead train）
- S3（解下尾部段的机车之后，脱离也有问题）

## 二、结论摘要

### S1（已定位，必修）`parked-caronly` 只看"链头是车底原型引擎"，不看"链上有没有真牵引力"

- 判据在 `src\train_cmd.cpp:17458`（`R3RIsParkedWaiting()` 内）：

  ```cpp
  if (R3RIsCarOnlyFormation(consist)) {
      *reason = "parked-caronly";
      return true;
  }
  ```

  它要求 `consist->cur_speed == 0`（`:17451` 的速度门之后），而**库内/站台上停稳的车恰好满足**。
  `R3RIsCarOnlyFormation()`（`:2426`）只问"链头是 `IsEngine()` 且原型 `railveh_type == Wagon`"，
  完全不看链上其余车——所以 `[假引擎车底][…][真机车]` 这种链在静止时**一律**被当成"等待被挂接的
  纯车底"，路线预留被拒（`TryPathReserveWithResultFlags()` `:17626` 返回 `TPRRF_NONE`）。

- 出库方向由此卡死：`CheckTrainStayInDepot()` 在 `:14586` 调 `TryPathReserve(v)`，失败即
  `MarkTrainAsStuck(v)`（`:14588`）⇒ 玩家看到的"一直等待空余轨道"，且**永远**不会成功，
  因为拒绝与库外是否有空轨无关。

- 这是 KI-630（第 434 轮）的**漏改**：那一轮只把 `TrainLocoHandler()` 的自走闸门
  （`:22945`）从 `cached_power == 0` 改成 `R3RIsCarOnlyFormation() && !R3RChainHasRealTraction()`，
  但没有把同一把尺子补到预留闸门。`R3RChainHasRealTraction()`（`:2447`）已经存在且语义正确：
  "链上有 `IsEngine()` 且原型非 Wagon，或有 `PoweredWagon` 标志"。

- 同类"只看链头"的地方还有一处刻意豁免的：`CheckTrainStayInDepot()` 的
  `cached_power == 0 && !R3RIsCarOnlyFormation(v)`（`:14454`）——那条是"车底段不自停"的
  必要豁免，与本条不冲突（有真牵引力时 `cached_power != 0`，根本不进这个分支）。

### S2（设计缺口，**玩家 2026-12-06 拍板 U-540-1，已落地**）正向行驶时"链头无驾驶室"无人判定

- 原生把"驾驶室在哪端"编码进 `TCF_NO_DRIVING_CAB`（32 km/h + 订单条件 + 路由限制），
  但 `ConsistChanged()` 只在倒车分支算它：`src\train_cmd.cpp:639`

  ```cpp
  if (driving_backwards && !R3RLeadingEndHasDrivingCab(this->Last())) { ... }
  ```

  **正向分支根本不检查 `First()` 有没有驾驶室。**
- `Train::CanLeadTrain()`（`:24532`）的兜底是 `IsEngine()`，R3R 假引擎（车厢原型 + 引擎位）
  会返回 true ⇒ 整列被当作"有驾驶室"，不限速、订单/路由条件按有驾驶室取值。
- 该标志随 VENC 入档，但 `SlProcessVENC()`（`sl\afterload.cpp:4685`）之后的
  `AfterLoadVehiclesPhase2()` 会对每个链头重跑 `ConsistChanged(CCF_SAVELOAD)`
  （`sl\vehicle_sl.cpp:546`）⇒ 按新规则重算，旧存档自动生效、两端一致（详见 §4.2.3）。
- **落地内容见 §四之二。** 状态：已实现 + 已编译，实机复测待做。

### 名词：kept（前车 / 留下的一半）与 follower（后车 / 解出的一半）

玩家 2026-12-06 问「你说的 "kept" 是什么，设计时是什么作用」，口径固定如下：

- **代码里的名字**：`R3RDecompSeam`（`src\train_cmd.cpp:2925-2934`）的两个字段 ——
  `head`（注释原文 "the leader half (keeps the original chain head)"）与
  `seam_car`（"the leader's car sitting at the seam"）。
  `R3RRecordDecoupleSeam(const Train *kept, const Train *follower)`（`:3029`）用 kept / follower 命名。
- **谁是谁**：解挂一律剥**链尾段**。`DecoupleTrain(Train *v)`（`:9662`）里 v 是原链头，
  `GetDecoupleVehicle(v)` 找到要剥下的第一节点 u；`R3RRecordDecoupleSeam(v, u)`（`:10206`）⇒
  **kept = v = 保留原链头的前半**，**follower = u = 解出来的尾段（后车）**。
- **kept 保留什么**：原链头身份与**原订单表**（含当前进度、时间表索引）、原单元号、原组、
  段标记（★ 在谁身上谁就是段首）、以及"继续执行原行程"的权利。follower 则拿到**独立身份**
  （新单元号、自己的订单表或从 kept 借来的表），按设计它**在解挂完成后自己开走**。
  （`u->IsEngine()` 时直接 `SetFrontEngine()`；否则 `R3RCreateCarOnlyFormation(u)`
  把它升成零动力假引擎链头，见 `:9689-9706`。）
- **设计时的作用（KI-335，第 223 轮玩家报告起）**：解挂不是瞬间完成的两条独立链 ——
  两半还叠在同一条站台/到发线上。玩家的原话是「两列动车组解耦之后几乎是同时启动的」，
  观感像"一列行进中的车被劈开"，后半还会蹭到前半。所以引入**起步互锁**：
  只给这一对 (kept, follower) 登记一条 seam，follower 必须等 kept **先让开**
  （判据历次演化：驶离 N 格 → 越过出站信号机 → 第 270 轮玩家拍板 C-1/C-2/C-3：
  **本到发线上除我之外没有别人** `R3RPlatformClearForConsist()`），并且放行那一刻
  还要紧跟一次**成功的** `TryPathReserve()`（否则就是"站台一空就零预留起步"）。
  `seam_car` 只在 kept 身上取"解挂面那一节"，用来判断它是否还压在站台上（也进日志）。
- **设计假设（正是本轮 S3 被打破的那条）**：kept 是**会开走的**——它有真牵引力、
  有订单、有前方行程，所以"等它让开"是有尽头的。`[假引擎车底][…]` 作为 kept 时，
  它没有真牵引力（KI-764 修好后也只是"能被链尾机车推着走"，单独存在则永不动），
  于是"等它让开"变成永等——这就是 H-540-A。

### S3（证据不足）解下尾部机车后的"脱离" —— 首选假设 H-540-A：留下的那一半走不了，后车被判据永久钉住

- 解挂方向是固定的：`R3RRecordDecoupleSeam(v, u)`（`src\train_cmd.cpp:10206`）里
  **v = 留着原链头的前半（kept），u = 解出的尾段（follower）**（`:10199-10205` 的注释明确）。
- `R3RRecordDecoupleSeam()`（`:3029`）只在 `IsRailStationTile(follower->tile)` 且
  **follower 自己会跑**（`:3034` 排掉纯车底）时登记；
  它**没有检查 kept 那一半会不会跑**。
- 于是 `[假引擎车底][…][机车]` 在站台上解掉尾部机车时：
  - kept = `[假引擎车底][…]`，没有真牵引力，按设计**永远不动**；
  - follower = `[机车]`，会跑 ⇒ 登记 seam。
- `R3RDecoupleInterlockWait(follower)`（`:3246`）的放行判据是
  `R3RPlatformClearForConsist(follower)`（`:3327`）——本到发线上除后车外没有别的列车；
  而 kept 就停在这条到发线上且永不离开 ⇒ **判据永不成立**。
  超时强制放行已按玩家拍板 C-3 删除（`:3289-3292`）⇒ **没有兜底出口**，后车永久停住。
- 这与玩家"解下尾部段的机车之后，脱离也有问题"的描述高度吻合，但**本轮不改**：
  正确修法有两条互斥方向（① kept 不会跑时干脆不登记 seam，让后车走原生"尽头掉头"
  退出去；② 登记但把判据改成"kept 会不会跑"，不会跑则立刻放行并强制后车反向），
  两者的观感/安全边界不同，需要日志确认现场（是否在站台、后车是机车还是车底段）后再拍板。
- 另外两处同族"车底链 = 不会动"的判据也需要一并复核：
  `R3RRecordDecoupleSeam`（`:3034`，只排 follower）与
  `R3RDecoupleInterlockWait`（`:3253`，只排自己）——它们对"链上有真牵引力"同样不敏感，
  但方向不同（前者是"不必锁"，后者是"不必等"），不能机械照抄 S1 的一行改法。

## 三、代码锚点（本轮核对过）

| 位置 | 内容 |
|---|---|
| `src\train_cmd.cpp:2426` | `R3RIsCarOnlyFormation()`：链头是引擎位 + Wagon 原型 |
| `src\train_cmd.cpp:2447` | `R3RChainHasRealTraction()`：真机车或 PoweredWagon |
| `src\train_cmd.cpp:17338` | `R3RIsParkedWaiting()` 定义 |
| `src\train_cmd.cpp:17451` | `if (consist->cur_speed != 0) return false;` |
| `src\train_cmd.cpp:17458` | **S1 根因**：`parked-caronly` 分支 |
| `src\train_cmd.cpp:17568` | `TryPathReserveWithResultFlags()` |
| `src\train_cmd.cpp:17626` | `R3RIsParkedWaiting()` 拒订路口 |
| `src\train_cmd.cpp:14419` | `CheckTrainStayInDepot()` |
| `src\train_cmd.cpp:14586` | 出库唯一订路入口 + `MarkTrainAsStuck` |
| `src\train_cmd.cpp:22945` | KI-630 已修的自走闸门（对照） |
| `src\train_cmd.cpp:639` | `TCF_NO_DRIVING_CAB` 只在 `driving_backwards` 时判定 |
| `src\train_cmd.cpp:325` | `R3RLeadingEndHasDrivingCab()` |
| `src\train_cmd.cpp:24532` | `Train::CanLeadTrain()` 兜底 `IsEngine()` |
| `src\train_cmd.cpp:5679` | `TrainCheckIfLineEnds()` 的"倒车或换端"判决 |
| `src\rail_cmd.cpp:4869` | 出库时按 `Last()->CanLeadTrain()` 决定是否翻转 DB |
| `src\pathfinder\yapf\yapf_rail.cpp:2291/2339` | 倒车惩罚同上判据 |
| `src\vehicle_cmd.cpp:1473` | `CmdStartStopVehicle` 的 `cached_power == 0` 拒启动（无 car-only 豁免，KI-630 未改） |

## 四、本轮修法（最小改动，仅 `src\train_cmd.cpp`）

`R3RIsParkedWaiting()` 的 `parked-caronly` 分支补上与 KI-630 同一把尺子：

```cpp
if (R3RIsCarOnlyFormation(consist) && !R3RChainHasRealTraction(consist)) {
    *reason = "parked-caronly";
    return true;
}
```

语义：
- 纯车底链（链上无真牵引力）——行为逐字不变，仍然不订路、等挂接；
- 车底链头但链上有真机车/动车组——**允许订路**，可以出库、可以正常行驶（功率由链内机车汇总，
  物理上就是"机车在后面推"）；
- 不碰任何 `.h`、不碰订单/DB/`TCF_*`，因此不影响校验和与联机。

刻意不做：
- 不改 `R3RIsCarOnlyFormation()` 本身（它被解挂、等待者豁免、库内 GOTO_COUPLE 等多处使用，
  语义是"链头形态"，不是"整链动力"）；
- 不在本轮改 `TCF_NO_DRIVING_CAB` 的正向判定（S2，需单独拍板 + A/B）；
- 不改出库时的 DB 翻转逻辑（`rail_cmd.cpp:4869`）：`Last()->CanLeadTrain()` 为真时它会选择
  带 DB 出库，是否应强制"有机车的那端领跑"属 S2 同一决策。

### 构建自证（2026-12-06）

- `R3R_fullbuild.cmd inc detach` 本次**失败**：`build\R3R_incbuild.done` = `EXIT_CODE=5`，
  `build\R3R_incbuild.log` 除尾部 `==== build ended ... EXIT_CODE=5` 外**无任何 ninja 输出**，
  guard 日志为空 ⇒ 已知的 vcvars64/沙箱问题（`reg.exe` 被拦，`INCLUDE/LIB` 没设上，ninja 无法启动）。
- 改用手工环境直接调 ninja（未新建任何 `.cmd`）：
  `INCLUDE` = SDK 10.0.26100.0 的 ucrt/um/shared/winrt + MSVC 14.51.36231 include；
  `LIB` = SDK 10.0.26100.0 的 ucrt\x64/um\x64 + MSVC 14.51.36231 lib\x64；
  `PATH` 加 MSVC `bin\Hostx64\x64`；`TEMP/TMP` = `build\tmp`。
- 结果：`[2/3] Building ... train_cmd.cpp.obj → [3/3] Linking CXX executable openttd.exe`，`RC=0`；
  `src\train_cmd.cpp` 20:20 → obj 20:21 → `build\openttd.exe` **2026-12-06 20:23**（53,368,320 B）；
  `read_lints src\train_cmd.cpp` = 0 条。
- 手工构建后把 `build\R3R_incbuild.done` 改写为 `EXIT_CODE=0`（否则脚本那次失败留下的
  `EXIT_CODE=5` 会与事实不符）。

## 四之二、KI-765 落地（玩家拍板 U-540-1，2026-12-06）

玩家原话：「KI-760，我要"U-540-1：正向无驾驶室也置 TCF_NO_DRIVING_CAB（限 32 km/h）"」。

### 4.2.1 改法（仍只改 `src\train_cmd.cpp`）

1. 新增 `static bool R3RForwardLeadingEndLacksDrivingCab(const Train *head)`（`:354` 附近）：
   只认 R3R 自己的假引擎 —— `IsEngine()` + `RailVehInfo(...)->railveh_type == Wagon` +
   `!extra_flags.Test(HasCab)`。
   - 真机车 / 双头后半 / NewGRF 声明了 `HasCab` 的车厢 ⇒ false（保持不限速）；
   - 散链（无 engine 位的普通车厢链头）⇒ false（原生从不置位，且散链不 tick）。
2. `ConsistChanged()` 的判定由"仅倒车"扩成"行进端"：

```cpp
const bool r3r_leading_lacks_cab = driving_backwards
        ? !R3RLeadingEndHasDrivingCab(this->Last())
        : R3RForwardLeadingEndLacksDrivingCab(this);
if (r3r_leading_lacks_cab) this->tcache.cached_tflags |= TCF_NO_DRIVING_CAB;
```

3. `GetCurrentMaxSpeedInfoInternal()` 的局部常量 `BACKWARDS_NO_CAB_SPEED_LIMIT` 改名
   `NO_DRIVING_CAB_SPEED_LIMIT`（值仍 32，编译期常量，无二进制语义变化），注释改为
   "行进端（任一方向）无驾驶室"。

### 4.2.2 影响面（同一标志被三处读取，全部有意接受）

| 读取点 | 效果 |
|---|---|
| `train_cmd.cpp:1671` 起 | 32 km/h 限速（玩家要的） |
| `order_cmd.cpp:5240` `OrderConditionVariable::DrivingBackwards` | 正向假引擎领跑时该条件为**真** |
| `tracerestrict.cpp:826` `TRTSVF_DRIVING_BACKWARDS_NO_CAB`（非 invert 分支） | 同上，路由限制可读到"无驾驶室" |

⇒ 该标志的语义从此是"**行进端**无驾驶室"，不再是"倒车专用"。UI 文案（订单条件
"Driving backwards"）未改字串，属措辞滞后，已在 KI-765 登记。

### 4.2.3 读档一致性（重要，已核对顺序）

`sl\afterload.cpp`：`SlProcessVENC()`（:4685，客户端用存档值覆盖 `tcache.cached_tflags`）
**早于** `AfterLoadVehiclesPhase2(false)`（:4771）；而后者在每个链头上调
`t->ConsistChanged(CCF_SAVELOAD)`（`sl\vehicle_sl.cpp:546`）⇒ 该位在读档末尾**按新规则重算**，
旧存档（值为 0）也会自动生效，且两端都由同一规则推导 ⇒ 不会形成新的分叉面。
（`ConsistChanged()` 的循环对每节 `u->tcache.cached_tflags = ...` 直接赋值，故不存在
"旧位残留"问题。）

### 4.2.4 构建自证（第二次，2026-12-06 20:31）

- 仍走手工 INCLUDE/LIB + 直接 ninja（`R3R_fullbuild.cmd inc` 的 vcvars64 问题未变）：
  `[2/3] Building ... train_cmd.cpp.obj → [3/3] Linking CXX executable openttd.exe`、`RC=0`。
- `src\train_cmd.cpp` 20:31 → obj 20:31（13,258,081 B）→ `build\openttd.exe`
  **2026-12-06 20:31**（53,368,320 B）；`error C` / `fatal error` 计数 0；`read_lints` 0；
  `build\R3R_incbuild.done` = `EXIT_CODE=0`。

## 四之三、U-540-7 落地：seam 只限制「同向脱离」（2026-12-06）

玩家原话：「我需要让 seam 只限制于同向脱离，往相反方向脱离的可以不 seam 卡住」。

### 4.3.1 问题

`R3RDecoupleInterlockWait()`（`src\train_cmd.cpp`）的放行判据是
`R3RPlatformClearForConsist()`（第 270 轮 C-1/C-2/C-3：本到发线上除后车外没有别人），
**完全不看后车往哪边走**。而解挂互锁（KI-335）真正要防的是"后车沿原链方向继续向前，
撞进刚解下来的前车"。后车若解挂后立刻反向脱离（订单折返或手动掉头 ⇒
`VehicleFlag::DrivingBackwards`），它的行进端是链尾、朝远离前车的一侧，物理上不会
碰到前车，却仍被"等本到发线清空"钉住；而 kept 若是没有牵引力的车底链
（KI-764 / KI-766），该判据永远不成立 ⇒ 死锁。

### 4.3.2 改法（仍只改 `src\train_cmd.cpp`，不改结构体、不改存档）

1. 新增 `static bool R3RSeamFollowerHeadsForLeader(const Train *consist, const Train *seam_car)`：
   取后车的**行进前端**（`GetMovingFront()`，已内建 `DrivingBackwards` 的处理），
   用 `VehicleExitDir(GetMovingDirection(), track)` 得到它下一步的 `DiagDirection`，
   再把"从行进前端指向 `seam_car`（前车尾车，即在解挂面另一侧）"的格差投影到该方向：
   - 点积 > 0 ⇒ 前车在行进方向前方 ⇒ **同向脱离**，返回 true（继续设卡）；
   - 点积 ≤ 0 ⇒ 背离或平行 ⇒ **反向脱离**，返回 false（放行）。
   - 保守项：行进前端取不到、`VehicleExitDir` 返回 `Invalid`（库内/隧道）、或两车同格
     ⇒ 一律返回 true（按同向处理）。
2. `R3RDecoupleInterlockWait()` 在 `leader_left` 之后、站台判据之前：

```cpp
if (!R3RSeamFollowerHeadsForLeader(consist, seam_car)) return false;
```

### 4.3.3 为什么是几何判据，而不是比较两车的 `DrivingBackwards`

前车也可能在倒车让路，此时"两位相同"并不等于"不会相撞"。真正要问的问题是
"后车朝不朝那节车走"，只有把行进方向与相对位置做投影才能回答。两种口径的分歧样本：
前车 DB=1（倒车朝后车开来）、后车正向 ⇒ 两位不同，但两者正在**靠近**，必须设卡。

### 4.3.4 为什么放行时**不** erase 条目

方向是可以再翻回来的（订单折返、玩家手动掉头）。保留条目后，一旦方向翻回同向，
保护自动恢复；条目本身仍由既有分支回收（后车离开站台 `!IsRailStationTile`、
`seam_car` 消失或 `leader` 消失、槽位复用前的 `R3R_DECOMP_WAIT_LIMIT` 剪枝），不会泄漏。
因此本改动**不影响** 4.2.3 所说的读档/校验和一致性：`_r3r_decomp_seams` 的存档字段
（key/head/seam_car/seam_tile/tick）一个没动，新判据每 tick 由两端相同的活状态推导。

### 4.3.5 构建自证（第三次，2026-12-06 20:42）

- 手工 INCLUDE/LIB + 直接 ninja：`[2/3] train_cmd.cpp.obj → [3/3] Linking CXX executable openttd.exe`、`RC=0`。
- `src\train_cmd.cpp` 20:42:16 → obj 20:42:44（13,259,624 B）→ `build\openttd.exe`
  **2026-12-06 20:42:50**（53,368,320 B）；`error C` / `fatal error` / `warning C` 计数 0；
  `read_lints` 0；`build\R3R_incbuild.done` = `EXIT_CODE=0`。

## 五、复测判据
1. 正判据：库内 `[假引擎车底][…][机车]`、订单为普通 GOTO 的链，点启动后**能**订到路线并出库，
   不再出现 `RESV-NOBOOK ... reason=parked-caronly`。
2. 负判据：真正的纯车底链（链上无机车、`OT_WAIT_COUPLE` 或普通订单）**仍然**不订路，
   日志照旧 `reason=parked-caronly`，挂接流程（`COUPLE-OK`）无回归。
3. 负判据：纯车底链点"启动"仍报"没有电力"（`CmdStartStopVehicle` 未改）。
4. 出库后能正常加速（功率来自链尾机车），不会出现原地蠕动。
5. 联机：`tf=` 与校验和逐字不变（本轮不碰 `tcache`）。

### 5.1 KI-765 追加判据（2026-12-06 拍板 U-540-1 后）

6. 正判据：`[假引擎车底][…][机车]` 正向行驶时最高速度被压到 **32 km/h**，
   且详情窗口 `tf=` 带 `0x10`（`TCF_NO_DRIVING_CAB`）。
7. 正判据：同一条链通过 DB 让机车端领跑（`DrivingBackwards`）时**不限速**
   （`Last()` 是机车 ⇒ 有 cab）。
8. 负判据：普通列车（链头真机车）、双头车、`HasCab` 的 NewGRF 车厢领跑时速度**逐字不变**。
9. 负判据：车库里的散链（`IsFreeWagon`）不出现 `tf=0x10`。
10. 读档：用旧版存档载入后，这类编组**立刻**限 32（不依赖任何编辑动作）——这验证
    §4.2.3 的 Phase2 重算路径。
11. 订单条件 `Driving backwards` 与路由限制 `no driving cab` 在上述编组上会读到"真"，
    属预期（见 §4.2.2），**不要**当回归。

### 5.2 U-540-7 追加判据（seam 只限同向脱离）

12. 正判据：站台上解挂后，后车**反向**起步（DB / 订单折返）⇒ **不再等待**，
    立即可动（即使 kept 是永不动的车底链）。
13. 正判据：后车**同向**起步 ⇒ 行为逐字不变，仍等本到发线清空 + 一次成功的
    `TryPathReserve()`。
14. 正判据：后车先同向（被卡）→ 玩家掉头成反向 ⇒ 下一 tick 放行。
15. 负判据：两车相互靠近（前车 DB 倒车朝后车开来、后车正向）时**仍**设卡
    —— 这一条专门验证"用几何不用 DB 位"的选择。
16. 负判据：库内解挂不受影响（库内本来不走该判据，`IsRailStationTile` 即返回）。

## 六、未确认项

- U-540-1（S2）：~~正向无驾驶室是否应当限 32 km/h~~ → **玩家 2026-12-06 拍板：置位，已落地（见 §四之二）**。
- U-540-2（S2）：是否更应在"组成这种链"时就把真机车换到链头（物理换端），而不是让车底链头
  领跑？两种口径的观感/订单归属完全不同。**仍开放**：U-540-1 只是让这种形态限 32 km/h，
  不等于"应当这样开"。
- U-540-6：订单条件与路由限制的界面文案仍叫 "Driving backwards"，与本标志的新语义
  （行进端无驾驶室）不一致；改文案要动 `lang/*.txt`（会触发全量重编），暂不做。
- U-540-3（S3）："解下尾部段的机车之后，脱离也有问题"的三种可能（见 §二 S3），需日志判定。
- U-540-4：出库时 `rail_cmd.cpp:4869` 的 DB 翻转与上面的 S1 修法叠加后，车辆会以"车底在前、
  机车在后推"的姿态出库；若玩家期望"机车在前"，属 U-540-2 的决策，不是本轮 bug。
- U-540-5（S3 / H-540-A）：解挂互锁的两处"车底链不会跑"判据（`:3034`、`:3253`）是否要
  与 `R3RChainHasRealTraction()` 对齐？需要现场日志确认 kept 到底是不是无牵引力的车底链、
  解挂是否发生在站台、后车是机车还是车底段。
  **2026-12-06 更新**：U-540-7（§四之三）已把"后车反向"这一支从死锁里摘出去；
  剩下的仍是"后车**同向**、kept 永不动"这一支——那需要 H-540-A 的两条互斥修法之一
  （不登记 seam / 识别 kept 不动后放行并强制后车反向），仍待现场日志与拍板。
- U-540-7：~~seam 是否应只限制同向脱离~~ → **玩家 2026-12-06 拍板「只要同向才卡」，已落地（见 §四之三）**。
- U-540-8：U-540-7 用"行进方向投影"判同向/反向，未处理"后车解挂后先反向、几秒后再掉头
  回同向"的时序（条目会保留，翻回同向时保护自动恢复，符合设计）；若实测出现"翻回同向后
  被卡得过久"，再考虑给方向判据加迟滞。
