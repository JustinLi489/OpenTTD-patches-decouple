# R3R 移动闭塞 M4 落地 —— 第 558 轮（2026-12-08）

> 状态：**已实现 + 已编译（`[3/3] Linking`，NINJA_RC=0，0 错误）。这是移动闭塞第一个改变列车行为的一步。**
> 内容：M4 = 移动闭塞 walk（距离判据 + 桥隧计长 + D8 部分预留 + D4 按轨迹挑岔道）。
> 前序：`..._round551~554` 设计、`..._m1_round555`、`..._m2_round556`、`..._m3_round557`。
> KI：`R3R_KNOWN_ISSUES.md`「第 558 轮」· KI-776 追加 M4。

---

## 1. 玩家本轮口径

> 「继续M4吧」

承接上一轮我对 M4 的界定：距离判据 + `tiles_skipped` 计长 +「≥1 格即成功」+ 按轨迹挑向。

---

## 2. 一处结构调整（先说，因为它是编译错误的来源）

M2 的 `R3RMovingBlockState` / `_r3r_moving_block` / `HasMovingBlockStartOnTrackdir()` /
`R3RMovingBlockUpdate()` 原本定义在 `ExtendTrainReservation()` **之后**（它们当时没有消费者，
放哪都行）。M4 的 walk 要调用前两个，所以整块上移到 `ExtendTrainReservation()` 之前
（现 `:15188-15252`）。第一次编译报 `error C3861: "R3RRoutePlanNext": 找不到标识符`，
补上 `train_cmd.cpp:4998` 的前置 extern 后通过。

## 3. M4 改了什么（只 `src/train_cmd.cpp`）

### 3.1 能力闸门与预算（`:15382-15413`）

```
r3r_mb_capable = TBM_REALISTIC && v->lookahead != nullptr && !dry_run && !OT_GOTO_COUPLE
```

四条都要：

| 条件 | 理由 |
|---|---|
| 真实制动 | D5 口径；且非真实制动没有连续制动距离 |
| `lookahead != nullptr` | 没有前瞻就无法把"已铺到哪里"折算成"还差多少"，预算无从谈起 |
| `!dry_run` | dry_run 是挂接寻路的试算，走它自己的语义（v2 §5.8：区间内不处理挂接） |
| 非挂接订单 | 同上 |

**预算**：

- 车**已在区间**：`budget = brake(cur_speed) + M − (reservation_end_position − current_position)`
  ——折算成"还差多少"，而不是又铺一整个制动距离。若每次续订都铺满一个制动距离，
  终点会以"每次一整段"的速度无限往前爬。
- 车**尚未进区间**、walk 途中遇到入口灯：从入口格起算 `budget = brake + M`，
  已走距离清零。这正是玩家口径 4 的原话（「在区间入口灯所在格往后方 extend 一个
  刹车距离 + 安全余量」）。
- **`budget <= 0` 时直接返回 `origin` 且 `okay=true`，一格都不铺**（`:15411`）。
  若允许"预算为 0 也铺一格"，每 tick 一次的续订会把终点以 1 格/tick 蹭出去，最终又变成长预留。

`M` 暂为常量 **2 格**（`R3R_MB_MARGIN_TILES`）；M6 才做成设置项。
选 2 而不选 0 的理由：余量为 0 时终点恰好等于制动距离，离散化误差会让车速被自己压住
（设计稿 v1 §6 T-1 的"全程爬行"）。

### 3.2 距离判据（`:15602-15616`）

```
r3r_mb_walked += (ft.tiles_skipped + 1) * TILE_SIZE;
if (r3r_mb_walked >= r3r_mb_budget) { 订上当前格 → return PBSTileInfo(tile, cur_td, true); }
```

**桥隧计长**是这一段的要点：`CFollowTrackRail::Follow()` 跨桥/隧道时把 `new_tile` 直接
跳到对岸、`tiles_skipped` 记中间跳过几格 ⇒ 必须按 `tiles_skipped + 1` 计。
否则一座 20 格的桥在距离账上只算 1 格，后车会提前把"刹车距离"算完，追到桥上才发现订不上。

停手时**把当前格也订上**（它是列车的停车点），与既有 `IsSafeWaitingPosition` 成功出口同理，
并同样调用 `TraceRestrictExecuteResEndSlot`。

### 3.3 D8：部分预留（`:15611-15614` 与 `:15676-15693`）

两条出口，语义都是**保留已订部分 + `okay=true`**：

1. 预算到量但那一格订不上（前车压着）→ 退到"最后一格成功预订的格"；
2. 主循环 `TryReserveRailTrackdir` 失败 → 同上；**只有 `r3r_mb_booked == 0`
   （一格都没订到）才走原来的失败路径**（回滚 + `INVALID_TILE` ⇒ `MarkTrainAsStuck`）。

**为什么必须是 `okay=true` 而不是 `okay=false`**（这条是整个 M4 最关键的判断）：

| 返回值 | 上层的处理（`ChooseTrainTrack`） |
|---|---|
| `INVALID_TILE` | `MarkTrainAsStuck()` —— 界面切成"等待空余轨道"、机车喷粒子（第 549 轮 KI-774 的形态） |
| `okay == false` | "路径有效但不是安全停点" → 交给 A* 重算 |
| **`okay == true`** | **"预留有效，到此为止"** → `CTTRF_RESERVATION_MADE` + `FillTrainReservationLookAhead` + 收工 |

移动闭塞的部分预留正属于第三种：它就是"有效预留，只是短"。

**降速一行代码都没写**：`FillTrainReservationLookAhead` 之后，`GetCurrentMaxSpeedInfoInternal()`
把 `reservation_end_position` 当 0 速目标喂 `LimitSpeedFromLookAhead()`，反推出
"在这段距离内停得住的速度"。D8 想要的"只订 10 格 ⇒ 降到速度 B 使 10 格 = brake(B) + M"
是这条既有链路的自然结果。

### 3.4 D4：区间内岔道（`:15447-15464`）

原来的岔道分支是"遇到岔道就收手，把决策交给 A*"（`okay=false`）。移动闭塞区间内必须自己
决定走哪根轨，否则每遇一次岔道就退回全量寻路 —— 正是 D2 要避免的。

```
if (mb 模式 && !target_seen && 多于一条轨) {
    if (R3RRoutePlanNext(v, ft.old_tile, ft.old_td, &next) && HasTrackdir(ft.new_td_bits, next))
        ft.new_td_bits = TrackdirToTrackdirBits(next);   // 收窄成单条，跳出岔道分支
}
```

三道保险：①区间状态已建立；②本格不是站台/库/路点（那些仍是区间边界）；
③轨迹确实回答了"下一步"且该轨向在本格可达。任一不满足就**原样落回**既有分支
（`okay=false` 交给 A*），行为与该功能不存在时一致。

走向取自 L1 轨迹（`R3RRoutePlanNext`），**不是** `FindFirstTrackdir()` —— 后者取位序最低那条，
与轨迹方向无关，正是 KI-349 系列"预留铺 A、列车按 B 走"的成因。

### 3.5 进入区间的识别（`:15584-15599`）

walk 每走一格调一次 `HasMovingBlockStartOnTrackdir(v, tile, cur_td)`。命中即开模式、
预算从该格起算。用 `!r3r_mb_mode` 守卫，免得同一段里第二盏入口灯又把预算重置。

`cur_td` 的约定与 `TrainMovedChangeSignal()`（M2 的状态机）一致：都是"在本格上朝行进方向的
轨向"，也就是"正在通过这盏灯"的那一侧。

## 4. 本轮仍然没有做的事

- **C2 间隔约束（D12）没做**：本轮的"停在前车跟前"是**紧邻**（间隔 0 格，预留位不重叠、
  不会撞，但没有缓冲）。D12 要求的"至少 1 格间隔"排在 M5。
- **D10 挂接车在入口前停住**没做 —— 本轮的闸门是"挂接订单整体不进移动闭塞"，
  挂接车仍按固定闭塞走，经过入口灯不会被拦。M5 补。
- **M 设置项**（D6）没做，暂为常量 2 格。
- 既有答案本入档（D13）、区间可视化（M6）未做。
- **没有新增任何 Debug 行**：你上一轮授权的是"一条"，M3 已用掉（`MB-STATE`）。
  本轮的行为变化靠 `-d desync=2` 的 `MB-STATE` + desync 摘要里的 `moving_block=` / `route_plan=`
  间接观察。若你觉得需要更多探针，明确授权条数我再加。

## 5. 构建自证

| 判据 | 值 |
|---|---|
| 首次尝试 | **失败**：`train_cmd.cpp(15456): error C3861: "R3RRoutePlanNext": 找不到标识符` |
| 修法 | 在 `:4998` 补前置 extern（`ExtendTrainReservation` 定义在前，而原有那组 extern 在后） |
| 二次编译 | `NINJA_RC=0` |
| 日志 | `[2/3] train_cmd.cpp.obj` → `[3/3] Linking CXX executable openttd.exe` |
| 错误 | 0 |
| 时间戳链 | `src/train_cmd.cpp` 07:15:33 → obj 07:15:57 → `build\openttd.exe` **2026-12-08 07:17:01**（53 417 984 B） |
| 字面量 | 新增的 `mb-budget-blocked` 命中 1（M3 版本没有这个串 ⇒ 确实是新构建，尽管文件大小与 M3 相同） |
| `read_lints` | 0 诊断 |

日志 `build\R3R_m4_build.log`。

## 6. 复测判据（M4）—— 这是第一轮能看见列车行为变化的测试

前置：**真实制动**开启；单向路径信号挂「移动闭塞区间开始」；区间内无岔道、无库、无站台。

1. **进入**：列车过入口灯后，界面上的预留（显示预留开启时）应只铺到车前方约
   `制动距离 + 2 格`，而不是一路铺到下一个信号；`-d desync=2` 下能看到 `MB-STATE ... state=1`。
2. **不再爬行（关键）**：列车在区间内应**维持线路速度**，不应出现持续 30 km/h 或走走停停。
   若出现，按 §7 的 G-13/G-14 判读。
3. **跟车**：前车停在区间内时，后车应停在**前车车尾紧邻处**（本轮无 1 格缓冲，见 §4），
   并且**平滑刹停**（不是瞬停、不是来回蠕行）。
4. **不误判卡住**：跟车等待期间 `Stuck` 应为 0、无粒子、界面文字不闪。
5. **前车走后自动跟上**：后车在下一 tick 应继续铺预留并加速，不需要玩家干预。
6. **区间内岔道**：预留与列车实际走行应逐格一致（不再出现"铺 A 走 B"）。
7. **区间外行为逐字不变**：所有没经过入口灯的列车，预留长度、速度、信号灯色与改动前相同。
8. **非真实制动**：指令本就无法插入（M1 红框），不存在移动闭塞路径。

## 7. 疑点 / 猜测登记

- **P-12（已知限制）**：部分预留/预算到量这两条出口**没有**走
  `restricted_signal_state.TraceRestrictExecuteResEndSlot()` 之外的槽位流程 —— 具体说，
  若区间出口恰好落在带 slot 动作的受限信号上，`PBS_RES_END_SLOT` 类动作可能不触发。
  本轮刻意不处理（区间内应无信号，D2/§4.4），M5 复核。
- **P-13（已知限制）**：`_r3r_moving_block` 的键取 `v->index`（链头），而 M2 的写入端
  取的是 `TrainMovedChangeSignal(first, ...)` 的 `first`。两者在正常情形下同一节车；
  若将来出现"分裂链"使二者不同，区间状态会读不到。判据：日志 `MB-STATE veh=N` 的 N
  与 `ExtendTrainReservation` 里的 `v->index` 应一致。
- 猜测 **G-13**（待验证）：若出现"区间内全程 30 km/h"，第一嫌疑不是距离判据，
  而是 `AdvanceLookAheadPosition()`（`:1611-1615`）的 `current_position > reservation_end_position + 8`
  把 lookahead 丢弃了。佐证方式：日志里是否出现预留终点停滞、速度掉到 30。
  既有 REG-386-E 的守卫（`next_extend_position > reservation_end_position - 8` 时改为
  `current_position`，即每 tick 都续订）本应防住它 —— 若没防住，说明续订没跟上列车车速。
- 猜测 **G-14**（待验证）：若出现"预留长度远大于 brake + 2 格"，第一嫌疑是
  `budget` 折算用了 `lookahead->current_position`，而该位置在 `AdvanceLookAheadPosition()`
  的重基（`:1617-1631`）里被减过 —— 虽然两端同一坐标系，但若在两次调用之间发生过重基，
  差值仍然成立；真正可疑的是 `cached_zpos` 陈旧导致 `brake` 偏差。
- 猜测 **G-15**（待验证）：若出现"两车对头卡死"，属 D4 放行岔道的已知代价
  （设计稿 v2 §7），不是本轮的 bug。
