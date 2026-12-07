# R3R 移动闭塞设计稿 v2 —— 第 552 轮（2026-12-08）

> 状态：**纯设计，零源码改动、零构建**。
> 上一版：`R3R_moving_block_design_round551_memo.md`（v1，三档设施 + D1~D6 提问）。
> 本文回答 v1 的 D1~D6，并把玩家的 7 条口径逐条落到具体代码锚点。
> KI 条目：`R3R_KNOWN_ISSUES.md`「第 552 轮」· KI-775 状态更新。

---

## 0. 玩家本轮口径（原话要点，按编号保留）

1. 用「可编程信号灯」功能，在**单向路径信号灯**内设置命令「移动闭塞区间开始」；非单向 PBS 的任何信号灯
   均无法设置。设置之后，**执行前往挂接命令的列车无法通过**（D1 = B 变体）。
2. 移动闭塞必须复用 R3R 的**答案本**机制，避免每次移动调用都触发全量 YAPF。列车确认进入区间时为
   自己抄一份答案本、足够行驶出区间，预留沿答案本延伸；离开移动闭塞状态时销毁答案本。
   并且**有答案本之后，区间内的岔道也允许**，R3R 仅保证玩家列车不会因此撞毁。
3. 移动闭塞只在**真实制动**开启时可用：未开启时点击该指令 → 红框「需要真实制动开启」并拒绝操作
   （D5 = 仅支持真实制动）。
4. 列车尝试通过（预留置绿）入口灯时，从入口灯格向**前方** extend 一个「刹车距离 + 安全余量」，
   机理与长预留类似；若 extend 不到这个长度，则本次 extend 退化为普通固定闭塞的预留铺设。
5. 进入移动闭塞、且预留铺到**之后的第一个信号灯之后**，调用 YAPF 尝试把它置绿；置绿成功则再调一次
   固定闭塞的 extend。
6. 移动前端**经过**入口信号灯 → 进入状态；之后的**第一次经过其它信号灯** → 离开状态。
   速度怎么调「你看着办」。
7. 桥隧要不要特殊处理（长直道上出现一座桥很合理）。
8. **D2** = 接受「仅入口设置，出口自然取消状态」。**D3/D4** = 不想让信号灯去检测地图几何，
   倾向于**给车库与车站打补丁**。**D6** = 余量做成可设置项，最小 0 格、最大 16 格。

---

## 1. 逐条判定表（先看这张）

| # | 玩家口径 | 判定 | 关键锚点 / 代价 |
|---|---|---|---|
| 1 | 单向 PBS 信号内设「区间开始」 | **可行，且位置比预想的更顺** | 存进**信号程序**（trace restrict program），不占地图位、不升存档版本 |
| 2 | 复用答案本，区间内允许岔道 | **可行，但要改一处硬编码** | `R3RAnswerReplay()` 里"遇岔路就收手"（`yapf_rail.cpp:969-972`）要按状态放行 |
| 3 | 仅真实制动 + 红框拒绝 | **可行，两道闸** | 插入时命令报错 + 运行时失效 |
| 4 | 入口 extend 刹车距离+M，不足则退化 | **可行，且退化几乎是免费的** | 移动闭塞判据只是"提前停手"，失败路径原样不动 |
| 5 | 出口第一个信号：YAPF 置绿 + 一次固定 extend | **原生就是这么干的**，不需要新逻辑 | 预留穿过信号时 `UpdateSignalsOnSegment()` 自动置绿 |
| 6 | 过入口进入 / 过其它信号离开；速度怎么调 | **速度完全原生**，一行都不用写 | `train_cmd.cpp:1759-1772` 已把预留终点当"0 速目标" |
| 7 | 桥隧 | **一半很简单、一半必须设限** | 普通桥隧 = 一个预留位（原子块）；带信号模拟的桥隧 = 另一套闭塞 |
| D3/D4 | 车站/车库打补丁、岔道放行 | **可行**，但"打补丁"的真实形态是"原子块" | 站台/库是整格位，无法逐格跟车 |
| D6 | 余量 0~16 格可设 | **可行**，1 个 `SDT_VAR` | 必须进 `_settings_game`（否则联机 desync） |

---

## 2. 口径 1：设施到底做在哪（一个重要发现）

### 2.1 真实制动下"可编程信号灯"(Prog) 根本不能建

- `SignalType::Prog` = 可编程**预告**信号，`IsProgrammableSignal()` 只认它（`signal_func.h:111-114`）。
- 但它被列在 `IsSignalTypeUnsuitableForRealisticBraking()`（`signal_func.h:129-133`），而
  `rail_cmd.cpp:1567`（建造）/ `:1944`、`:2030`（改型）在真实制动下**直接 CMD_ERROR**；
  `rail_gui.cpp:259` 还会把落点信号类型**自动改回 `PathOneWay`**。

⇒ **玩家想要的"在单向路径信号里设一条指令"，在真实制动下不是"也可以"，而是"只能这样"** ——
Prog 预告信号在真实制动下压根不存在。这一条把 D1 的不确定性消掉了。

### 2.2 该用的面板是「信号程序」（trace restrict），不是「可编程预告信号」面板

`rail_gui.cpp:288-306` 有两个入口，行为不同：

| 工具按钮 | 判据 | 能作用的信号 |
|---|---|---|
| `_trace_restrict_button`（信号程序 / 信号限制） | 只需是普通轨道上的信号 | **任意信号**，含 `PathOneWay`、含带信号模拟的桥隧端头 |
| `_program_signal_button`（可编程预告信号） | `IsPresignalProgrammable()` | 只有 `Prog`（真实制动下建不出来） |

所以「移动闭塞区间开始」应作为**信号程序的一条指令**发布，玩家在 `PathOneWay` 信号上用
「信号程序」按钮打开面板即可看到它。

### 2.3 指令怎么存：新增一条 `TRIT_`，零地图位、零存档版本

程序结构 `TraceRestrictProgram`（`tracerestrict.h:964-1031`）是三段独立的池对象，按
`(tile, track)` 映射，容量 256000 条（`tracerestrict_id_type.h:20`）。它已经有"长预留"这条
几乎同构的指令可以照抄：

- `TRIT_LONG_RESERVE = 4`（`tracerestrict.h:162`）+ 值域 `TraceRestrictLongReserveValueField`
  （`:320-326`：`LONG_RESERVE` / `CANCEL` / `UNLESS_STOPPING`）+ 动作标志 `TRPAUF_LONG_RESERVE = 1<<2`
  （`:818`）+ 结果标志 `TRPRF_LONG_RESERVE = 1<<2`（`:796`）+ 执行分支（`tracerestrict.cpp:968-982`）
  + GUI 条目（`tracerestrict_gui.cpp:637`、`:1998-2001`）。

新增一条的最小改动面（全部已核对存在空位）：

| 项 | 位置 | 现状 | 建议 |
|---|---|---|---|
| 指令类型 | `tracerestrict.h:157-207` | 用到 0..55，注释写 `space up to 63` | `TRIT_MOVING_BLOCK = 56` |
| 值域 | 同文件 `TraceRestrictValueType`（`:1050-1084`） | 可加新枚举 | `TRVT_MOVING_BLOCK`（可带 0/1/cancel，先只做 0/1） |
| 动作标志 | `tracerestrict.h:810-836` | 用到 `1<<23`，是 `uint32_t` | `TRPAUF_MOVING_BLOCK = 1<<24` |
| 结果标志 | `tracerestrict.h:780-800` | 用到 `1<<2` 附近 | `TRPRF_MOVING_BLOCK` |
| 校验 | `TraceRestrictProgram::Validate()`（`tracerestrict.h:999`） | 只按指令自洽 | 加"动作标志累计"即可，不涉及信号类型 |
| GUI | `tracerestrict_gui.cpp:637` 一类表 | — | 加一条，插入位置放在长预留之前 |

**收益**：指令随程序走 → 自动进存档（`sl/tracerestrict_sl.cpp`）、自动走联机命令、自动被
"复制/共享程序"覆盖，**不需要新地图位、不需要升存档版本、不需要新 `SignalType`**。
这比 v1 里"在 `m1` 里找空位"的方案干净得多。

### 2.4 两个必须堵的洞

- **洞 A：程序可共享**。`TRMDCT_PROG_SHARE / PROG_COPY`（`tracerestrict_cmd.h:43-52`）允许把一个程序
  挂到另一盏灯上 ⇒ 玩家能绕过"插入时校验"把该指令带到非单向 PBS 信号上。
  **对策**：①插入/修改时校验（下面 D1 的实现）；②**执行时再校验一次**——
  `prog->Execute()` 的调用方必须复核 `IsPbsSignal(type) && IsOnewaySignal(type)`
  （`signal_func.h:105-120`），否则按"无此标志"处理。执行时复核是唯一可靠的一道。
- **洞 B：插入命令本身不区分信号类型**。`CmdProgramSignalTraceRestrict()`（`tracerestrict.cpp:2629`）
  只调 `TraceRestrictCheckTileIsUsable()`（`:2373-2397`：普通轨道信号 **或** 带信号模拟的桥隧端头，
  两者都算合法）。所以校验必须加在插入分支里（`:2653-2685` 那个 `switch` 里已有按值域校验的先例）。

### 2.5 口径 3 的红框（两道闸）

- **闸 1（玩家看得见）**：插入时若 `_settings_game.vehicle.train_braking_model != TBM_REALISTIC`
  → `CommandCost(STR_ERROR_MOVING_BLOCK_NEEDS_REALISTIC_BRAKING)`。GUI 会把它画成红框报错。
  需要在 `src/lang/english.txt` + `src/lang/simplified_chinese.txt` 各加一条串（**这会重生成
  `LANGUAGE_PACK_VERSION`，按 KI-16 必须全量重编**）。
- **闸 2（存档/改设置兜底）**：真实制动是 `SettingFlag::Patch` 的存档设置
  （`game_settings.ini:311-319`），玩家可以事后关掉。⇒ 运行时执行该指令时也要判一次；
  不满足就**当它不存在**（退化为普通 PBS），绝不"半生效"。

---

## 3. 口径 2：答案本怎么接（含一处必须改的硬编码）

### 3.1 现有答案本是什么形状

- 表：`std::map<VehicleID, std::vector<R3RAnswerStep>> _r3r_answer_steps`（`yapf_rail.cpp:114-127`），
  另有 origin / dest / 命中计数三张平行表。
- 写入：`R3RAnswerCommit()`（`:161-178`），只在**主寻路**成功后提交，`size() < 2` 丢弃。
- 读取：`R3RAnswerReplay()`（`:908-991`），逐格 `ReserveSingleTrack()` 复刻预留，
  **订不上即视为答案失效**（不需要额外失效通知）。
- 两道硬性禁用：`_networking`（KI-695，联机两端都不用）与 desync/yapfdesync 调试（`:913`）。
- 挂接订单不读不写（`:922`、R-531-B 口径）。

### 3.2 玩家要的"抄一份足够行驶出区间"，其实不需要新抄

答案本原本就存"到订单目的地的整条剩余路径"，而目的地几乎总在区间之外 ⇒ **它天然覆盖整个区间**。
真正缺的只有两件事：

1. **别在区间内遇岔路就收手**。`R3RAnswerReplay()` 现在是：
   ```
   if (plain && KillFirstBit(GetTrackBits(steps[i].tile)) != TRACK_BIT_NONE) { hit_choice = true; break; }
   ```
   （`yapf_rail.cpp:969-972`）——把"岔路之后走向是决策，不作数"当成铁律。
   移动闭塞下这正是"区间内允许岔道"的唯一阻碍。改成"带区间状态时继续抄"。
   **安全性由逐格预留保证**：抄错/被占 → `ReserveSingleTrack()` 失败 → 本次抄写中止。
2. **抄写要走同一个方向**。`ExtendTrainReservation()` 的 walk 现在用 `FindFirstTrackdir(ft.new_td_bits)`
   （`train_cmd.cpp:15400`）挑下一格走向；区间内必须改成"答案本说哪根就哪根"，否则岔道上会出现
   "预留铺 A、列车按 B 走"。
   ⇒ 需要从 `train_cmd.cpp` 查答案本（跨文件）。本文件已有同类先例：
   `R3RNoteSelfLock()` 那套"数据 static、接口非 static、调用方手写 extern"（见 `yapf_rail.cpp:59-71` 注释），
   照抄即可，**不用碰 `src/*.h`**。

### 3.3 离开区间销毁答案本：可以做，但建议"只清区间态"

玩家要求"离开移动闭塞状态时销毁答案本"。风险在于：销毁 = 下一次移动立刻掉进一次全量 A*，
且发生在列车正高速冲出区间的那一刻（最不该卡的时机）。

建议折中（**待拍板 D-11**）：
- 方案 a（玩家原意）：离开即 `R3RAnswerDrop()`。
- 方案 b（建议）：离开时**只清"区间模式"标志**，答案本按原规则（换单/订不上/链结构变化）自然失效。
  理由：答案本本来就有完整失效判据，强行销毁只是白送一次 A*。
- 方案 c：离开时标记"下次提交前先跑一次 A* 校准"，两全，但多一个状态。

### 3.4 区间状态本身必须进 `R3DS`（这条是硬要求）

区间状态是"本车是否处于移动闭塞"的 per-train 布尔，**会改变模拟结果**。第 537 轮 KI-723/KI-725
的教训很明确：凡会影响结果、又不在存档里的会话态，必导致读档/中途加入 desync。
⇒ 新增一个 `R3RDSK_MOVING_BLOCK` 稀疏块条目（参照 `R3RDSK_LOOP_MEMO = 16` 的做法）。

### 3.5 置位/清零点（口径 6 的落点）

- **置位**：移动前端经过入口信号。落点 = `TrainMovedChangeSignal(consist, gp.new_tile, enterdir, true)`
  （`train_cmd.cpp:21950`，闸 1 已在 `:18703-18730` 判 `UpdateSignalsOnSegment(...) == SigSegState::Path`）。
- **清零**：之后第一次经过**其它**信号（同一个调用点，判 `!== 入口信号`）。
- **另需一处**：进入状态之前，列车要先"尝试通过入口灯"（口径 4），那时前端还没过灯。
  所以 walk 侧也要一个判据：走到入口信号且准备订穿它 → 本 tick 起按区间模式铺。
  两处判据合成一个布尔即可（推荐用"预留已穿过入口信号"作为状态的真源，`TrainMovedChangeSignal`
  只做一致性校正，避免出现"铺了区间预留但状态还是 false"的窗口）。

---

## 4. 口径 4/5：入口 extend 与出口

### 4.1 口径 4 的落地形态（很省事）

`ExtendTrainReservation()`（`train_cmd.cpp:15166`）主循环里，唯一的"提前收手"点是：

```
if (IsSafeWaitingPosition(v, tile, cur_td, true, _settings_game.pf.forbid_90_deg)) { ... return PBSTileInfo(tile, cur_td, true); }
```
（`:15424-15434`）

移动闭塞要加的，只是**在它前面多一个收手条件**：

```
铺垫距离（自移动前端起算） >= 制动距离(cur_speed) + M 格  →  okay=true，就地收手
```

- 距离来源：`GetRealisticBrakingDistanceForSpeed(stats, cur_speed, 0, 0)`（`:1432-1449`），
  单位是"位置单位"，**1 格 = `TILE_SIZE` = 16**（对照 `pbs.h:156-160` 的 `TILE_SIZE * tiles`）。
- "往前方"：玩家原文写"往后方 extend"，按上下文理解为"往区间内部（列车前方）"，本稿按此实现。
- **"extend 不到就退化为普通固定闭塞"几乎是免费的**：因为移动闭塞只是一个"提前收手"的条件，
  不成立时 walk 继续按原规则走到 `IsSafeWaitingPosition` —— 也就是原逻辑原样跑完。
  **不需要"先试移动闭塞、失败重试固定闭塞"这种双跑**（双跑会重复写位）。
- 上限：一次 walk 最多顶到 brake+M，但 brake 距离随速度增长（300 km/h 级车辆可能上百格）。
  建议再加一个硬上限 `R3R_MB_MAX_WALK = 256` 格，超出就按 256 铺、下一 tick 继续。

### 4.2 口径 5：出口信号不需要"新逻辑"

- 预留一旦穿过某盏 PBS 信号，信号状态由 `UpdateSignalsOnSegment()`（`train_cmd.cpp:18711`、
  `:21950`）与 aspect 刷新共同维护，**原生就会置绿**。没有"置绿"这个独立动作可写。
- 玩家说的"置绿成功则调用一次固定闭塞的 extend"，对应的是：区间 walk 停在出口信号之前
  → 下一次 `ExtendTrainReservation()` 从信号格继续、按**固定闭塞**规则订穿它。
  换句话说：**区间内 = 移动闭塞 walk；区间边界 = 自动回到固定闭塞 walk**，边界是"信号"这个
  天然分界，不需要额外代码。
- 唯一要补的是"**区间在这些情况下结束**"，见 §6。

---

## 5. 口径 6：速度怎么调 —— 完全原生，一行都不用写

`Train::GetCurrentMaxSpeedInfoInternal()`（`train_cmd.cpp:1759-1786`）：

```
if (this->UsingRealisticBraking()) {
    if (this->lookahead != nullptr) {
        ...
        LimitSpeedFromLookAhead(max_speed, stats, current_position,
                                reservation_end_position, 0, ...);   // ← 预留终点就是"0 速目标"
        for (item : lookahead->items) ApplyLookAheadItem(...);
    } else {
        advisory_max_speed = std::min(advisory_max_speed, 30);       // ← 没有 lookahead 会被压到 30
    }
}
```

- `LimitSpeedFromLookAhead()`（`:1514-1540`）用 `distance + current_position > position` 判越界，
  越界就按 `GetRealisticBrakingSpeedForDistance()`（`:1451-1511`）**反推**当前允许速度。
- 也就是说：**"预留终点"在原生代码里本来就是"必须停住的地方"**（调试面板也这么读：
  `newgrf_debug_data.h:300-302` 对 `reservation_end_position` 反解 0 速）。
  ⇒ 移动闭塞把预留终点放到"刹车距离+M 之外"，速度自然跟着走，**不需要任何速度代码**。
- **必须遵守的一条底线**：区间内**绝不能**让 `lookahead` 变 `nullptr`（`:1784` 的 30 上限会把车压到
  30 km/h，且 `AdvanceLookAheadPosition()` 的 `current_position > reservation_end_position + 8`
  分支会直接 `reset()`，见 `:1611-1615`）。这条正好是 v1 陷阱 T-1 的加强版。

---

## 6. 口径 7：桥隧（"一半很简单"）

### 6.1 普通（无信号模拟）桥隧：简单，而且不用写代码

- 隧道预留 = **1 个位**（`_m[t].m5` bit4，`tunnel_map.h:75-91`）；桥梁 = 桥头位
  （`TryReserveRailBridgeHead`，`pbs.cpp:526-531`）。
- 也就是说整条桥/隧在预留模型里**只有一个位，内部不可分**。
- 距离怎么算：`CFollowTrackRail::Follow()` 跨桥隧时 `new_tile` 是**对岸头**、
  `tiles_skipped` = 长度-1（`train_cmd.cpp:15507-15514` 的注释已经写死这个事实）。
  ⇒ 移动闭塞的"已铺距离"累加时，必须用 **`(tiles_skipped + 1) * TILE_SIZE`**，
  否则一座 20 格的桥在距离账上只算 1 格，后车会提前把"刹车距离"算完 ⇒ 追到桥上才发现订不上。
  **这是唯一的改动点，约 2 行。**
- 安全性不用管：桥隧位是排他的，后车在入口就会被挡住（`TryReserveRailTrackdir` 失败）。

### 6.2 带信号模拟的桥隧：必须设限

- 它内部本身就是另一套闭塞：`tunnel_bridge_reserved_tiles` 计数、
  `GetAvailableFreeTilesInSignalledTunnelBridge()`、出口信号状态、`CheckLongReservePbsTunnelBridgeOnTrackdir()`
  （`train_cmd.cpp:15907-15930`）、"预留穿到出口"的特判（`:16125-16156`）。
- **v1 口径**：区间在带信号模拟的桥隧**入口处结束**（视为第二个边界）；且**不允许把入口指令放在
  这类端头上**（虽然 `TraceRestrictCheckTileIsUsable` 允许，我们要额外拒）。
  理由：两套闭塞叠加的语义无法在一轮内验证干净，而它又是 desync 高发区。

### 6.3 一句话回答玩家

"长直道上出现一座桥"这件事：**普通桥隧完全无痛，只要把它的长度算进距离**；
只有**带信号模拟**的桥隧必须当边界，而那种桥隧本来就是"自带闭塞"的东西，把它当区间出口是自然的。

---

## 7. D3/D4：车站、车库、岔道（"打补丁"的真实形态）

玩家说不想让信号灯去检测地图几何。同意 —— 而且**不需要检测**：这三类东西在代码里都有
"整格位"语义，天然就是"原子块"，不需要几何校验。

| 物件 | 代码事实 | 区间内表现（v1） |
|---|---|---|
| 站台 / 路点 | 整格预留位 `SetRailStationReservation()`（`pbs.cpp:505-514`），一格只能一车 | 当作**长度 = 格数**的原子块；后车在站台前停下（无法跟车进站，因为站台内没有逐格位） |
| 车库 | 整格预留 `SetDepotReservation()`（`pbs.cpp:459-464`）；库内 `TRACK_BIT_DEPOT` 会让 lookahead 走完全不同的路径 | **区间在库门口结束**；列车进库按原生逻辑 |
| 岔道 | 每格每轨向独立位，`TracksOverlap()` 防止交叉位冲突（`rail_map.h:259-264`） | **允许**；走向由答案本固定（§3.2 第 2 条），不是 `FindFirstTrackdir` |
| 区间内第二个入口 | 程序指令只挂在灯上 | 不做特殊处理：区间就是"入口 → 下一个信号"这一段 |

**必须写进文档的代价**：岔道放行后，两列车可以从不同方向进入同一区间，
预留位保证**不撞**，但**可能对头死锁**（各自订到相邻格、谁都不放）。这正是玩家
"R3R 仅保证玩家的列车不会因此撞毁"的口径，行为上要能接受。

---

## 8. D6：余量 M 的设置项

- 位置：`src/table/settings/game_settings.ini`，照抄 `[SDT_VAR]` 写法（该文件已有 R3R 先例：
  `order.r3r_dispatch_pool_capacity`，`:115-125`）。
- 建议：`var = vehicle.r3r_moving_block_margin`，`type = CLE_UINT8`/`SLE_UINT8`，
  `min = 0`、`max = 16`、`def = 2`、`interval = 1`，`cat = SC_EXPERT`，
  `flags = SettingFlag::Patch`（**必须在 `_settings_game` 里**，否则联机两端不一致 → desync）。
- 连带：`STR_CONFIG_SETTING_R3R_MOVING_BLOCK_MARGIN(_HELPTEXT)` 两条串，
  英文 + 简中各一份 ⇒ **语言包版本重生成 + 全量重编**（KI-16）。
- 单位：格。内部换算 `M * TILE_SIZE`。

---

## 9. 待拍板（按编号答）

- **D-7 联机**：答案本在 `_networking` 下被整体禁用（KI-695），移动闭塞若依赖它，
  联机时就退化为"每次 extend 走一次 A*"。三种口径：
  (a) 联机不支持移动闭塞（区间信号在联机下退化为普通 PBS）；
  (b) 联机照跑、接受性能开销（两端都走 A*，各端内部自洽）；
  (c) 把区间答案本放进存档/`R3DS`（正确但工作量大）。
  **建议 b**（理由：`_networking` 禁用答案本是为了"搜出来的序列逐格一致"，而全量 A* 在两端都跑时
  本来就是一致的；真正危险的是"一端抄缓存、一端重算"）。
- **D-8 失败时是否保留已订部分**：今天 extend 失败会**整段回滚**（`train_cmd.cpp:15477-15533`）。
  移动闭塞下若走 10 格、第 11 格被挡，回滚意味着列车比实际需要提前 10 格停。
  建议**保留**（每一格都是本车订的、本车会走过并释放，不留孤儿位）。
- **D-9 一次 walk 的硬上限**：建议 256 格（超长列车/超高速时一次铺不完就下一 tick 续）。
- **D-10 挂接车"无法通过"的行为**：字面实现 = 把它当永久红灯 ⇒ 若线路只有这一条，挂接车会
  永久卡住。确认这是想要的效果（相当于"禁止挂接车驶入此段"的硬过滤），而不是"通过但退出区间模式"。
- **D-11 离开区间时答案本**：a 玩家原意（销毁）／b 建议（只清区间态）／c 标记下次校准。

---

## 10. 疑点与猜测（按长期规则登记）

- **疑点 P-2（已确认，非猜测）**：程序可共享 ⇒ 只靠"插入时校验"能被绕过，**执行时必须复核信号类型**。
- 疑点 P-3（待验证）：`ExtendTrainReservation()` 在区间内改成"按答案本挑 trackdir"后，
  与 `ChooseTrainTrack()` 的 `res_tracks` 早退（`train_cmd.cpp:16217`、`:16282` 那段注释）会不会打架 ——
  后者会在"下一格已有本车预留"时直接 `FindFirstTrack(tracks)`，可能把车引到答案本之外的分支。
- 猜测 G-3（待验证）：若出现"区间内列车反复 30 km/h 蠕动"，第一嫌疑是 `lookahead` 被
  `AdvanceLookAheadPosition()`（`:1611-1615`）的 `+8` 判据丢弃，而不是移动闭塞判据本身。
- 猜测 G-4（待验证）：若出现"区间内两车对头卡死"，属 D4 放行岔道的已知代价，不是预留 bug；
  判据是两端各自预留连续、且没有第三方占位。
- 猜测 G-5（待验证）：若联机出现"一端走区间、一端不走"，第一嫌疑是区间状态没进 `R3DS`（§3.4）。

---

## 11. 落地顺序（M1~M6，前两步不动行为）

| 步 | 内容 | 改行为 |
|---|---|---|
| M1 | 加 `TRIT_MOVING_BLOCK` + GUI 条目 + 插入校验（真制/单向 PBS）+ 红框串 | 否（指令无人消费） |
| M2 | 执行侧读取：walk 里识别入口信号，打探针 `MB-ENTRY veh= tile= dist= spd= brake= margin=` | 否 |
| M3 | 区间状态（含 `R3DS` 条目）+ 置位/清零 + 探针 `MB-STATE` | 否（只读） |
| M4 | 移动闭塞 walk：距离判据 + `tiles_skipped` 计长 + 答案本按格挑向 + 岔路放行 | 是（仅 `TBM_REALISTIC` + 有指令） |
| M5 | 失败保留已订（D-8）+ 出口边界（信号/带信号隧桥/库）+ 挂接车拦截 | 是 |
| M6 | 设置项 M + 可视化（区间段高亮/预留终点线） | 是 |

**M1~M3 先做**：它们能在不动行为的前提下，把"入口识别/区间状态/答案本命中率"全部量出来，
再决定 M4 的判据要不要调。这也符合本项目"先只读后行为"的既有节奏。

---

## 12. 复测判据（M4 之后）

1. 区间内跟车最小间隔 ≈ `brake(当前速度) + M` 格，且**不出现全程 30 km/h 或全程爬行**；
2. 前车停住 → 后车平滑停在它尾部 `M` 格后；前车起步 → 后车跟上，**日志无 `extend-backout` 刷屏**；
3. 区间内岔道上：预留与列车实际走行**逐格一致**（对策见 §3.2 第 2 条），不出现"铺 A 走 B"；
4. 区间内每 tick **不出现全量 A\***（用现有 yapf 计数桶验证），只有边界一次；
5. 桥隧：一座 20 格桥被算作 20 格（`MB-WALK skipped=` 探针对账）；
6. 关闭真实制动 → 区间信号失效、行为与改动前逐字相同；挂接车在入口前停住；
7. 区间外行为、原生共享排程、挂接链路**逐字不变**；
8. 读档 / 联机中途加入：区间状态一致（`R3DS` 生效），无 desync。
