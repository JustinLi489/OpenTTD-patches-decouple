# R3R 第 572 轮：现象 2 的修复 + 现象 1 的出口探针

日期：2026-12-09
状态：**行为改动已全部回退，只保留探针**（玩家 2026-12-09 要求）。
第 572 轮的两条行为修复（豁免闸门、写入白名单）都已被证伪/有副作用：
前者让**正常挂接全部失败**。详见 §8。

## §1 玩家澄清（原话，2026-12-09）

> 1，veh87于(1083,1447)解挂后，往(1082,1438)脱离，走普通寻路，注意到预留曾短暂在(1084,1443)这个
> 不安全位截止，因为通往下一个安全位即目的地的路径被占用。
> 2，veh0于(1084,1462)尽头式路点转头后，往(1084,1454~1447)的站台到发线挂接（根据配对列车推断），
> 走挂接寻路。通往下一个安全位即目的地的路径被占用，于是它清除了(1084,1458-1459)的别人的有主的
> 由普通寻路发出的预留。

⇒ 两个独立缺陷：
- **现象 1**：单机车脱离后，预留停在**不安全位**并卡住（不下令、不重算）。
- **现象 2**：挂接订单的机车清掉别人的有主预留（日志已逐字对上：
  `R3RRESV-FOREIGN-CLEAR phase=extend-backout actor=0 tile=1084,1459 track=1 owner=84`）。

## §2 现象 1 的代码考古（回答"原生何时引入"）

| 提交 | 日期 | 内容 |
|---|---|---|
| `10d8fb6456`（svn r13952, michi_cc） | **2008-08-02** | PBS 预留体系；含 `TryReserveSafeTrack()` 与 "we are probably lost" 兜底 |
| `e9b62103e4`（svn r13954, michi_cc） | **2008-08-02** | 路径终点可能落在**非安全位**，于是按后续订单继续延伸 —— 即今天 `while (!IsSafeWaitingPosition(...))` 循环 |

- 上游 `upstream/master`（2026-12-05）逐字仍在：`src/train_cmd.cpp:2893` 延伸循环、`:2919`
  `TryReserveSafeTrack(consist, res_dest.tile, res_dest.trackdir, true)`。
- R3R 对这段**没动**：`TryReserveSafeTrack()` 本体未改；`YapfTrainFindNearestSafeTile()` 只多了
  出参 `found_path`；安全位判据 `FindSafePositionProc()` 一字未改。
⇒ **"预留可以停在非安全位"是 2008-08-02 由 michi_cc 引进的原生行为，不是 R3R 造的。**

**但"停住之后永久卡住"有 R3R 的份**：第 539/546 轮把兜底改成
`res_dest.tile == INVALID_TILE` 时若一格未订即 `FreeTrainTrackReservation()` +
（`mark_stuck` 或 `cur_speed != 0`）`MarkTrainAsStuck()`（`train_cmd.cpp:17788-17794`）。
对一台刚解挂、无后续订单缓冲的单机车，一旦在岔道这种非安全位被钉住就再无推力重算。
第 354 轮曾以 `RESV-TERM ... tail=1 safe=0 tcount>=2` 记录过该形态（G-5），当时按
"原生允许"搁置。

## §3 现象 2 的修复（KI-790）

### 3.1 两条规则

1. **豁免只给挂接寻路器。** `TryReserveRailTrack()` 的四处 "air 豁免"（plain rail / 站台 /
   道口 / 桥隧，`src/pbs.cpp:492/499/545/564/569/590/600`）现在都要求
   `r3r_couple_pf_reserving` 为真；该标志只由 `YapfTrainCoupleChooseTrack()`
   （挂接寻路真实入口）与回退路径 `FindNearestCoupleTrain()` 置位。
   普通行驶预留一律回到原生语义：**别人的位就是墙，停在墙前**。
   `IsWaitingPositionFree()` 里的同源判据**不加**闸门（挂接寻路必须能把伙伴的格当终点）。
2. **回滚只释放本次真正写下的位。** `ExtendTrainReservationImpl()` 新增 `r3r_written_bits`，
   订一格记一格；失败时**逆序释放记录**，不再沿几何路径遍历。
   `CYapfReserveTrack::UnreserveSingleTrack()` 的站台段逐格跳过 air 格、普通轨按 `(tile,td)` 跳过。

### 3.2 为什么第 571 轮的白名单不够

第 571 轮只做"回滚时跳过 air 格"，但回滚仍沿**几何路径**走。`1084,1459` 既不在本次订过的格里，
也不是 air 格 —— 它是几何路径"路过"的别人的位。所以判据必须是"本次写过"，不是"本次没跳过"。

## §4 现象 1 的探针（只读）

`ExtendTrainReservation()` 拆成外壳 + `ExtendTrainReservationImpl()`，每个 return 前打标签，
外壳统一写一行：

```
R3RRESV-EXT-EXIT veh= ord= why= origin=x,y ret=x,y ok= safe= free= spd= stuck= tick=
```

| 字段 | 含义 |
|---|---|
| `why=` | 出口标签：`loop-memo` / `mb-budget-ok` / `stn-bounded` / **`choice`** / `closed-loop` / `mb-couple-kept` / `mb-end` / `mb-gap` / `mb-partial` / `safe` / `end-of-line` / 回滚时取 `r3r_backout_reason`（`follow-fail`/`choice-reserved`/`oneway-signal`/`90deg-turn`/`reserve-fail`/`safe-not-free`/`wait-at-pbs`…） |
| `safe=` | 对终点**独立重算** `IsSafeWaitingPosition()`（不参与判定） |
| `free=` | 同上，`IsWaitingPositionFree()` |
| `ok=` | 上报给上层的 `PBSTileInfo::okay` |
| `spd=` / `stuck=` | 返回瞬间的速度与 Stuck 位 |

判读：`safe=0` 的行就是"停在非安全位"的那一次，`why=` 直接指出是哪条出口；
`spd=0 stuck=1` 说明它当场被钉住。

## §5 构建自证

- `ninja -C build -j 2 openttd`（只改了三个 .cpp，未碰任何 `.h`）：
  `[5/5] Linking CXX executable openttd.exe`，**exit 0**。
- obj：`pbs.cpp` 18:47:07、`yapf_rail.cpp` 18:47:07、`train_cmd.cpp` 18:47:25；
  源码 18:25:27 / 18:25:40 / 18:46:18 —— 全部早于对应 obj。
- `build\openttd.exe` **2026-12-09 18:49:18，53 430 272 B**。
- exe 字面量：`R3RRESV-EXT-EXIT` 1、`R3RRESV-WHOLE-CLEAR` 1、`R3RRESV-FOREIGN-CLEAR` 1、
  `R3RRESV-AIR` 1。
- `read_lints` 三文件 0 诊断。
- `build\R3R_incbuild.done` = `EXIT_CODE=0` + `NOTE=`（环境仍需手工补 `INCLUDE`/`LIB`：
  沙箱内 `vcvars64` 缺 Windows SDK）。
- 发布树 `build-release` 未编。

## §6 复测判据

**现象 2**
1. `R3RRESV-AIR kind=pair-*` 只在挂接寻路时出现，普通行驶（`phase=controller` / `yapf-resv`
   的普通单）应为 0 —— 注意两段共用 phase 名，判据以 `why`/车辆订单为准。
2. `R3RRESV-FOREIGN-CLEAR` 与 `R3RRESV-WHOLE-CLEAR` 中 `owner`/`stand` 是他人的行 = 0。
3. 挂接仍能完成（不能因为收紧豁免而挂不上）。

**现象 1**

4. `R3RRESV-EXT-EXIT` 里 `safe=0` 的行应能定位到具体 `why=`；按标签决定下一条修法。
5. 单机车解挂后被卡住的次数应归零；若仍有，用同一条日志定位。

## §7 未做

- 现象 1 的**修法**未定（本轮只取证）：候选是"非安全位终点必须保留已订部分并允许下一 tick
  从该点续算，禁止 MarkTrainAsStuck 把单机车钉死"，但需要先看 `why=` 是哪条出口。
- 发布树未编；改动未提交（等问题结案一并提交）。

---

## §8 回退记录（第 572 轮续，KI-792）

### 8.1 玩家的裁决（原话）

> 你现象2怎么还引入回归啊，现在正常挂接的列车都挂不上了。如果你还是不能给出一个确定的答案，
> 就快把现象2的"修复"回退掉，然后改成探针

### 8.2 为什么闸门是错的（我的判断错误）

第 572 轮把"伙伴/自己的位当空气"这条豁免的闸门收紧成"只有挂接寻路器能用"，
理由是日志里 249 条 `pair-stn` 都来自 `phase=yapf-resv`。**这个推理有两处错**：

1. **`phase` 分不出谁在跑。** `CYapfReserveTrack::TryReservePath()` 内部有自己的
   `R3RResvPhaseGuard("yapf-resv")`，它会**覆盖**外层的 `yapf-couple`。所以挂接寻路器
   调进来之后打印的也是 `yapf-resv`。我把"所有订路都叫 yapf-resv"误读成了
   "这些订路都不是挂接寻路"。
2. **豁免在挂接流程里有多个入口。** 除了 `YapfTrainCoupleChooseTrack()`，还有
   `ExtendTrainReservation()` 的挂接分支、`DoTrainCouplePathfind()`、
   `R3RReservePathSequence()` 等。我只在两个入口置位标志，其余入口全部失去豁免
   ⇒ 挂接寻路订不上伙伴的站台位 ⇒ **正常挂接全部挂不上**。

结论：**在不知道"谁在用这条豁免"之前，不该按 phase 收紧它。**

### 8.3 现在的状态（已编）

| 项目 | 状态 |
|---|---|
| 写入侧 air 豁免闸门 | **已回退**（`r3r_couple_pf_reserving` 不再参与任何判定） |
| `ExtendTrainReservation` 的写入白名单回滚 | **已回退**到几何路径遍历（仅保留第 571 轮的"跳过 air 格"） |
| `FreeTrainTrackReservation` 的整格位归属守卫（第 571 轮） | **保留**（日志显示它有效：`WHOLE-CLEAR` 已归零） |
| `r3r_couple_pf_reserving` | **保留但只读**，只给探针写 `cpf=` 字段 |
| 探针 | `R3RRESV-AIR`（新增 `cpf=`）、`R3RRESV-WHOLE-CLEAR`、`R3RRESV-FOREIGN-CLEAR`、`R3RRESV-EXT-EXIT` |

### 8.4 构建自证

- `ninja -C build -j 2 openttd`：`[4/4] Linking`，exit 0。
- `pbs.cpp` 18:55:24、`train_cmd.cpp` 18:55:29 的 obj 晚于源码 18:54:51 / 18:54:36；
  `yapf_rail.cpp` 未改动（obj 18:47:07 早于其源码，内容一致）。
- `build\openttd.exe` **2026-12-09 18:58:38，53 435 392 B**。
- 字面量：`R3RRESV-EXT-EXIT`/`WHOLE-CLEAR`/`FOREIGN-CLEAR`/`AIR`/`cpf=` 各 1。
- `read_lints` 0 诊断。

### 8.5 下一步（取证，不再猜）

`cpf=` 字段就是为这件事加的：同一条 `R3RRESV-AIR`，

- `cpf=1` ⇒ 是**挂接寻路器本身**在用（`YapfTrainCoupleChooseTrack` / `FindNearestCoupleTrain` 内部）；
- `cpf=0` ⇒ 是**前往挂接的机车的普通行驶预留**在用（`ChooseTrainTrack` → `ExtendTrainReservation`、
  `YapfTrainChooseTrack` 等）。

拿到这份分布之后，"现象 2 到底该收紧哪一侧"才有确定答案：
若 1084,1459 那类清位全都落在 `cpf=0` 的豁免之后的回滚里，收紧才成立，且必须
**逐入口**接线（不是按 phase 猜）；若落在 `cpf=1`，则问题在挂接寻路器本身，方向完全不同。

---

## §9 崩溃修正（第 572 轮续二，KI-793）：探针在 `follow_track.hpp:143` 断言

### 9.1 崩溃点

`src/pathfinder/follow_track.hpp:143` 是 `CFollowTrackT::Follow()` 开头的 `dbg_assert_tile`：
校验 `old_td` 在 `old_tile` 上确实存在。断言触发 ⇒ 有调用把**不配对的 (格, 轨向)** 喂进 `Follow()`。

### 9.2 责任在我

`ExtendTrainReservation()` 有两个出口故意返回 `PBSTileInfo(ft.new_tile, ft.old_td, ...)`
（`train_cmd.cpp:15763` 的 `stn-bounded`、`:15884` 的 `choice`）——**新格配旧格的轨向**。
那是上游给上层"从这一格重新算路"的约定，本身**不是**合法的 (格, 轨向) 组合。

我的 `R3RProbeExtExit()` 第一版直接拿它去重算：
```cpp
IsSafeWaitingPosition(v, ret.tile, ret.trackdir, ...)   // 内部 ft.Follow() ⇒ 断言
```
⇒ 必崩。**这是我的探针 bug，不是游戏逻辑的问题。**

### 9.3 修法

探针先判"这一对是否合法"，不合法就只记 `pair=0`、不调用任何走 `Follow()` 的函数：

```cpp
const bool td_ok = valid && ret.trackdir != INVALID_TRACKDIR &&
        (GetTileTrackdirBits(ret.tile, TransportType::Rail, 0) & TrackdirToTrackdirBits(ret.trackdir)) != TRACKDIR_BIT_NONE;
const bool safe = td_ok && IsSafeWaitingPosition(...);
const bool free = safe && IsWaitingPositionFree(...);
```

新增字段 `pair=`：`1` = (格, 轨向) 合法、`safe/free` 有意义；`0` = 上游那种"新格+旧轨向"
的约定出口，`safe/free` 一律记 0（不是"不安全"，只是不可判定）。
同时给 `origin=` 也加了 `IsValidTile` 守卫。

### 9.4 构建自证

- `ninja -C build -j 2 openttd`：`[3/3] Linking`，exit 0。
- `src/train_cmd.cpp` 19:03:39 → obj 19:04:28；`build\openttd.exe` **2026-12-09 19:05:40，53 435 392 B**。
- exe 字面量 `pair=` 命中 1。
- 行为侧：与 §8 相同（KI-790 的行为改动已全部回退，只剩第 571 轮的"回滚跳过 air 格 +
  整格位归属守卫"），本轮只动探针。

### 9.5 复测时怎么读 `pair=`

- `why=choice` / `stn-bounded` 且 `pair=0`：正常，这两个出口本来就用"新格+旧轨向"。
- `pair=1` 且 `safe=0`：**真正的"停在非安全位"**，这才是现象 1 要抓的行。
- 若仍出现 `follow_track.hpp` 断言，说明还有别的调用在喂不配对的组合，请把崩溃日志给我
  （需要调用栈定位到具体探针）。

---

## §10 第二次实测日志判读（build\R3R_debug.log，2026-12-09 19:08，572 行）

### 10.1 总量

| 标签 | 数量 |
|---|---|
| `R3RRESV-AIR` | 290（`cpf=1` 240、`cpf=0` 50） |
| `R3RRESV-EXT-EXIT` | 187（`why=reserve-fail` 110、`choice` 77） |
| `R3RRESV-FOREIGN-CLEAR` | 95 |
| `R3RRESV-WHOLE-CLEAR` | **0** |

### 10.2 决定性发现：`cpf=` 把我上一轮的方向彻底否掉了

`cpf x kind`：

```
240  cpf=1  pair-stn     ← 全部在【挂接寻路器内部】
 35  cpf=0  self
  9  cpf=0  pair-stn
  6  cpf=0  self-stn
```

**249 条 `pair-stn` 里 240 条是 `cpf=1` —— 也就是挂接寻路器自己在用这条豁免。**
我第 572 轮把它按 `phase=yapf-resv` 归为"普通行驶滥用"，方向完全错了；
这正好解释了为什么一收紧闸门**正常挂接全部失败**（我掐掉的正是挂接必需的那部分）。
⇒ 这条豁免**不能**按调用者收紧。现象 2 必须另找成因。

### 10.3 现象 1 在日志里很清楚，但它不是"回滚"的问题

`veh=84 ord=1`（`OT_GOTO_STATION`）从 tick 58026 起，连续数百 tick：

```
EXT-EXIT veh=84 ord=1 why=choice origin=1077,1469 ret=1080,1463 ok=0 pair=0 safe=0 free=0 spd=35 → … → 0 stuck=0 → 1
```

- `origin` **一直不动**（1077,1469）⇒ 预留一个 tick 都没推进；
- `ret=1080,1463`、`free=0` ⇒ 它想停/走的那一位**被别人预留着**；
- `spd` 从 35 一路衰减到 0，然后 `stuck=1` 每 20 tick 重复一次，再也不动。

`veh=87 ord=6`（`OT_GOTO_WAYPOINT`）的现场与玩家描述逐字吻合：

```
EXT-EXIT veh=87 ord=6 why=choice origin=1084,1443 ret=1084,1442 ok=0 pair=1 safe=0 free=0 spd=0 stuck=1 tick=58049
```

`origin=1084,1443`（玩家说"在 1084,1443 这个不安全位截止"）＋ `safe=0` 独立复核一致。
⇒ 现象 1 的形态是 **"被别人的预留挡住 → 停在非安全位 → 卡死"**，不是回滚清位造成的。

### 10.4 现象 2 仍然发生，但成因还没锁定

日志最后一行：

```
R3RRESV-FOREIGN-CLEAR phase=extend-backout actor=0 tile=1084,1459 track=1 owner=84 stand=-1 ord=16 tick=58609
```

`WHOLE-CLEAR` 为 0 ⇒ 第 571 轮的整格位归属守卫仍然有效（站台/桥隧没被清）。
剩下的 95 条全部是**普通轨**，而且 `owner=` 是**推断**（沿预留链走到尽头问谁站着），
`stand=-1` 说明格上没有车。**这一类读数无法区分"清的是 84 的真位"和"清的是自己的位、
只是链的尽头撞上了 84"**（KI-210/KI-359 的老问题）。

### 10.5 因此下一轮只加两条判据，不碰行为

1. **`R3RRESV-BACKOUT-CLEAR ... wrote=0/1`**（`ExtendTrainReservationImpl` 的回滚处）：
   `wrote=1` = 清的是本次调用自己写的位（正常回滚）；`wrote=0` = **清的是自己没写过的位**
   （现象 2 的确证）。这是**唯一**能绕开归属推断的判据 —— 不猜主人，只看"我写过没有"。
2. **`R3RRESV-EXT-EXIT ... blk=<车号>`**：终点那一轨被谁占着。
   它直接回答现象 1 的"挡住它的是谁"，从而判断是不是两列车互相等（死锁）。

两条都是纯只读，不改任何判定。

### 10.6 构建自证

- `ninja -C build -j 2 openttd`：`[3/3] Linking`，exit 0。
- `src/train_cmd.cpp` 19:10:19 → obj 19:11:04；`build\openttd.exe` **2026-12-09 19:12:08，53 435 392 B**。
- 字面量：`R3RRESV-BACKOUT-CLEAR`、`wrote=`、`blk=` 各 1。
- 行为：与回退版一致（KI-790 的行为改动仍未回归），本轮**只加探针**。

---

## §11 第三次实测判读（build\R3R_debug.log，19:16，1267 行）

### 11.1 总量

| 标签 | 数量 |
|---|---|
| `R3RRESV-BACKOUT-CLEAR` | 666（**全部 `wrote=1`**） |
| `R3RRESV-AIR` | 317 |
| `R3RRESV-EXT-EXIT` | 187 |
| `R3RRESV-FOREIGN-CLEAR` | 97 |
| `R3RRESV-WHOLE-CLEAR` | 0 |

### 11.2 结论一（确定）：`ExtendTrainReservation` 的回滚**没有**清别人的位

666 条 `BACKOUT-CLEAR` **全部 `wrote=1`** —— 清掉的每一格都是本次调用自己刚写的。
⇒ 现象 2 里"挂接机车回滚时清别人的位"这条路径**排除**。

旁证：3 条 `FOREIGN-CLEAR phase=extend-backout` 与 `BACKOUT-CLEAR wrote=1` 完全重合
（同 tick 同 tile 同 track：`1084,1459` / `1084,1458`，tick 58609 / 58909 / 58929）。
veh0 那次 `walked=4 wrote_n=4`，自己写了 4 格又自己清 4 格。
`FOREIGN-CLEAR` 的 `owner=84` 是**沿链推断的假警报**（写完自己那几格后，链向东走撞上 84 的车体）。

### 11.3 结论二（确定）：`owner=` 这个字段不可信，必须换成 `wrote=`

`FOREIGN-CLEAR` 的 97 条里：

| phase | 数量 | 说明 |
|---|---|---|
| `yapf-resv` | 58 | `CYapfReserveTrack::UnreserveSingleTrack()` 的回滚 |
| `controller` | 36 | `FreeTrainTrackReservation()` 的前行释放 |
| `extend-backout` | 3 | **已证明是假警报**（§11.2） |

`yapf-resv` 与 `controller` 这两条路径**还没有 `wrote=` 判据**，所以那 94 条仍无法定性。
⇒ 本轮给 YAPF 回滚补上同一把尺子（§12）。

### 11.4 结论三：现象 1 的形态再次确认，但 `blk=` 用错了轨向

`veh=84 ord=1` 从 tick 58026 起 `origin=1077,1469` 一直不动、`ret=1080,1463` `free=0`、
`spd` 35→0→`stuck=1` 每 20 tick 重复：**被占 ⇒ 停在非安全位 ⇒ 卡死**。
`veh=87 ord=6 origin=1084,1443 safe=0 stuck=1` 与玩家描述逐字一致。

第一版 `blk=` 用 `ret.trackdir` 去查预留，而两个约定出口返回的是"新格 + 旧格轨向"，
那个轨向在新格上不存在 ⇒ 全部 `blk=-1`。本轮改为扫该格**所有**被预留的轨，
取第一个不属于本链的主人。

## §12 本轮新增（只读，不改行为）

1. `R3RRESV-YAPF-CLEAR veh= ord= tile= track= wrote=0/1 owner= tick=`
   —— `CYapfReserveTrack::UnreserveSingleTrack()` 每次真正清位前一行。
   `wrote=1` = 清自己刚写的（正常）；**`wrote=0` = 清自己没写的**（现象 2 确证）。
2. `R3RRESV-EXT-EXIT ... blk=<车号>` 改为扫全格预留轨，找非本链的主人。

### 12.1 构建自证

- `yapf_rail.cpp` 19:18:49 → obj 19:19:30；`train_cmd.cpp` 19:21:11 → obj 19:21:30。
- `build\openttd.exe` **2026-12-09 19:23:26，53 445 120 B**；`[3/3] Linking`，exit 0。
- 字面量：`R3RRESV-YAPF-CLEAR` 1、`blk=` 1。
- 行为与 v1.1.0 的差异仍只有第 571 轮两项（回滚跳过 air 格、整格位归属守卫）。

### 12.2 下一轮判读规则

- `YAPF-CLEAR wrote=0` 的行 = 现象 2 的确证点，按 `phase`/`tile` 定位到具体调用；
- `YAPF-CLEAR` 全 `wrote=1` ⇒ YAPF 回滚也清白，剩下的只有 `controller`（36 条）那条路径，
  届时给 `FreeTrainTrackReservation()` 加同一判据；
- `EXT-EXIT` 里 `safe=0` 且 `blk=<车号>` 若构成 A→B、B→A ⇒ 两车互等（死锁），
  修法应落在"预留不得停在道岔/不安全位"，而不是继续查清位。

---

## §13 第四次实测判读（build\R3R_debug.log，19:26，1337 行）

### 13.1 总量

| 标签 | 数量 |
|---|---|
| `BACKOUT-CLEAR` | 634（全 `wrote=1`） |
| `AIR` | 290 |
| `EXT-EXIT` | 187 |
| `FOREIGN-CLEAR` | 97 |
| **`YAPF-CLEAR`** | **129（全 `wrote=1`）** |

### 13.2 确定结论：YAPF 回滚也清白

129 条 `YAPF-CLEAR` **全部 `wrote=1`** —— `CYapfReserveTrack::UnreserveSingleTrack()` 清掉的
每一格也都是本次自己写的。加上上一轮 666/666 的 `BACKOUT-CLEAR`，
**两条回滚路径都不清别人的位**。

⇒ 现象 2 的"清别人预留"这条假设**正式排除**。剩下 `controller` 那 36 条
（`FreeTrainTrackReservation` 前行释放）从 `stand=` 读数看也全是"自己站在格上清自己的位"：
`actor=0 owner=57 stand=0`（12 条，veh0 自己站着）、`actor=0 owner=84 stand=85`（2 条，格上站着 85）。

### 13.3 现象 2 的真实形态：**每 20 tick 写两格又收回**

`1084,1458/1459` 的全部事件（整份日志）：

```
BACKOUT-CLEAR veh=0 ord=16 tile=1084,1459 track=1 wrote=1 walked=4 wrote_n=4   ← 每 20 tick 一次
FOREIGN-CLEAR phase=extend-backout actor=0 tile=1084,1459 track=1 owner=84      ← 唯一 1 条
BACKOUT-CLEAR veh=0 ord=16 tile=1084,1458 track=1 wrote=1 walked=4 wrote_n=4   ← 每 20 tick 一次
（tick 58609 → 58889，共 15 轮以上，无任何 84 的写入/AIR 记录）
```

- **这两格从来没有 84 的预订记录**（没有 `AIR`、没有 `BACKOUT`、没有 `YAPF-CLEAR` 属于 84）；
- veh0 每 20 tick 真的**写下**这两格（`wrote=1`），然后失败、回滚，清掉自己这两格；
- `owner=84` 是沿链推断的假读数（见 §11.3），**该格上并没有 84 的位**。

⇒ 玩家观察到的"清除了别人的预留"，实际是 **veh0 每 20 tick 把自己的两格写进去又收回来**，
视觉上像"钻进别人的走廊又清空"。**没有任何别人的预留被清掉。**

### 13.4 真正的缺陷：`free=0` 永远成立 ⇒ 写两格、失败、重来

`EXT-EXIT ret=1080,1463` 的 72 条**全部 `free=0`**，而 `blk` 全 `-1`。
`blk=-1` 有两种含义，必须分开：
1. 该格没有预留（正常，说明挡路在别处）；
2. **该格有预留，但沿链查不到主人**（无主位/幽灵预留）—— 这一种会把车永久挡住。

本轮新增 `res=`（该格预留位掩码）与 `none=1`（有预留但查不到主人）来区分这两者。
这是本轮的**唯一**目的：确认 1080,1463 / 1084,14xx 上是否残留无主位。
若确有，则第 569 轮删掉自动回收的代价就在这里显形 —— 孤儿位永久残留、挡住车，
而玩家手动拆轨并不可行（这些格是咽喉区，且在持续产生）。

### 13.5 构建自证

- `ninja -C build -j 2 openttd`：`[3/3] Linking`，exit 0。
- `src/train_cmd.cpp` 19:28:12 → obj 19:28:53；`build\openttd.exe` **2026-12-09 19:29:45，53 445 120 B**。
- 字面量 `res=` / `none=` / `R3RRESV-EXT-EXIT` 各 1；`read_lints` 0。
- 行为与 v1.1.0 的差异仍只有第 571 轮两项。

---

## §14 第五次实测判读（build\R3R_debug.log，19:33，1396 行）

### 14.1 总量与确定结论

| 标签 | 数量 | `wrote=` |
|---|---|---|
| `BACKOUT-CLEAR` | 666 | 全 1 |
| `YAPF-CLEAR` | 129 | 全 1 |
| `AIR` | 317 | — |
| `EXT-EXIT` | 187 | — |
| `FOREIGN-CLEAR` | 97 | — |

**累计 795 次回滚清位，795 次 `wrote=1`** ⇒ 回滚从不碰别人的位，**现象 2 的"清别人预留"彻底排除**。

### 14.2 但 `EXT-EXIT` 的读数暴露了我自己的两个探针 bug

187 条 `free=0` 的行**全部 `res=0 none=0 blk=-1`**。两个问题：

1. **`free` 被 `safe` 短路**：我写的是 `const bool free = safe && IsWaitingPositionFree(...)`，
   `safe=0` 时 `free` 恒 0，这个字段完全是废的。
2. **`blk=` 只查终点格**：`res=0` 说明终点格根本没有预留，
   真正挡路的在**更前方那一格**，而我没有记录"哪一格被拒绝"。

⇒ 两处都已修正（本轮），并新增 `fail=x,y` / `failres=` / `failown=` / `failnone=`
记录 `TryReserveRailTrackdir()` **失败的那一格**及其归属。

### 14.3 已知的几何事实（来自本轮日志）

- `RET=1080,1463` 的 72 条：`safe=0`、`res=0`（该格无预留）⇒ 停在岔道前。
  y=1462/1463/1464 三列车（veh 0 / 87 / 84）在 x=1074 处**汇入同一条 y=1463**，
  是典型的梯线合流。
- `veh=84 ord=1` 自 tick 58026 起 `origin=1077,1469` 不动、`spd` 35→0→`stuck=1` 每 20 tick 重复。
- `1084,1458/1459` 两格：整份日志只有 veh0 自己的 `BACKOUT-CLEAR wrote=1`（每 20 tick 一轮）
  **与 1 条 `FOREIGN-CLEAR owner=84`**，**没有任何 84 的写入记录** ⇒ 84 从未持有那两格。

### 14.4 剩下的问题只有一个

"某格订不上 ⇒ 停在非安全位 ⇒ 每 20 tick 重试一次且永久失败"。
要回答"谁挡住的"，必须看 `fail=` 那一格。本轮探针已就绪。

### 14.5 构建自证

- `[3/3] Linking`，exit 0；`train_cmd.cpp` 19:36:02 → obj 19:36:20；
  `build\openttd.exe` **2026-12-09 19:38:31，53 447 680 B**。
- 字面量 `failown=` 1；`read_lints` 0。
- 过程中修掉两个我自己引入的编译错误：结构体 `R3RProbeExtTrace` 定义在探针函数之后（前置）、
  `INVALID_TD` 应为 `INVALID_TRACKDIR`；并撤销了一处误插入（把记录语句打进
  `AdvanceLookAheadPosition` 的站台裁剪循环，已还原）。

---

## §15 第六次实测判读（build\R3R_debug.log，19:41，1295 行）—— 三条定论

### 15.1 定论一：**没有任何无主位**（`failnone=0` 全部 187 条）

`fail=` 有效的 187 条里，按 `failres / failown / failnone` 分类：

| failres | failown | failnone | 条数 | 含义 |
|---|---|---|---|---|
| 0 | -1 | 0 | 77 | 失败格无预留（失败来自信号/90°/订单，非预留冲突） |
| 1 | 0 | 0 | 50 | 被 **veh 0** 的预留挡住 |
| 8 | 0 | 0 | 25 | 被 **veh 0** 的预留挡住（8 = TRACK_BIT 的上/左组合） |
| 8 | 57 | 0 | 14 | 被 veh 57 挡住 |
| 1 | 87 | 0 | 11 | 被 veh 87 挡住 |
| 8 | 3 | 0 | 7 | 被 veh 3 挡住 |
| 1 | 84 | 0 | 3 | 被 veh 84 挡住 |

**`failnone=1` 一次都没出现** ⇒ 每一个"挡路位"都能沿链找到一辆活车。
⇒ **第 569 轮删除"回收无主位"没有留下幽灵位**，这条假设排除。

### 15.2 定论二：现象 2「清掉别人的有主预留」**不成立**

- 累计 795 次回滚清位（`BACKOUT-CLEAR` 666 + `YAPF-CLEAR` 129），**795 次 `wrote=1`**；
- `1084,1458/1459` 两格在整份日志里**没有 veh 84 的任何写入记录**（无 AIR、无 BACKOUT、无 YAPF），
  只有 veh0 自己的写入-回收循环（每 20 tick 一轮）与 1 条假警报 `FOREIGN-CLEAR owner=84`；
- `FOREIGN-CLEAR` 的 `owner=` 是沿链推断，`stand=-1`（格上没车），已被多轮证据证明不可用于定性。

⇒ 玩家看到的"清空别人的预留"＝**本车把两格写进自己名下、失败、再收回自己这两格**，
视觉上与"清空"同形，但地图上没有任何别人的位被改动。

### 15.3 定论三：现象 1 的形态已精确到一格，且**不是被别的车挡住**

`veh=87` 的最后两条（`free` 已修正为独立计算）：

```
EXT-EXIT veh=87 ord=6 why=choice origin=1083,1447 ret=1084,1442 ok=0 pair=1 safe=0 free=1 spd=2  stuck=0 tick=58029
EXT-EXIT veh=87 ord=6 why=choice origin=1084,1443 ret=1084,1442 ok=0 pair=1 safe=0 free=1 spd=0  stuck=1 tick=58049
```

- `ret=1084,1442`、**`free=1`** ⇒ 那一格**完全空闲，没人占**；
- `safe=0` ⇒ 它**不是安全等待位**（下一格是岔道且无信号）；
- `ok=0` ⇒ 延伸层如实上报"路径到此有效，但终点不安全"，把余下交给 A*；
- 随后 `spd` 归 0、`stuck=1`。

⇒ **现象 1 与"别人占着"无关**：前方一路畅通，只是"没有可停的安全位"，
于是停在一个不安全位置并被判 Stuck。这与玩家 2026-12-09 的原话
「通往下一个安全位即目的地的路径被占用」在**机制上不同**（那是 84 的形态：`res=0` 且 `free=0`，
挡路在**下一格**——`IsWaitingPositionFree()` 会检查终点之后那一格是否被别人预留）。

两列车各是一种：
| 车 | ret 的 safe | ret 的 free | 结论 |
|---|---|---|---|
| veh 87 | 0 | **1** | 前方空闲，但**找不到安全位** |
| veh 84 | 0 | 0（且 res=0） | 终点格空，但**下一格被别人预留** |

### 15.4 时间线（谁挡谁）

```
55549-56251  req=84 → by=0   (1076/1077,1463)      ← veh0 占着 y=1463 干线
56252-56270  req=0  → by=87  (1079,1463)           ← 0 反被 87 挡
56291-56771  req=84 → by=0   (1079,1463)
56811-56931  req=84 → by=3   (1079,1463)
57103-57127  req=87 → by=84  (1079,1463)
```

同一格 `1079,1463` 的"主人"在 0 → 87 → 3 → 84 之间变化 ⇒ **归属推断在多车长预留首尾相接时不稳定**
（KI-210/KI-359 的老问题），**但每一方都能查到一辆活车，不存在无主位**。

### 15.5 结论与下一步

现象 2 已排除，不需要再修；现象 1 的真实缺口是：
**"延伸层找不到安全位 ⇒ 交给 A* ⇒ A* 也订不到安全位 ⇒ Stuck"** 这条链上，
到底哪一步失败、为什么失败，`EXT-EXIT` 看不到（它只覆盖延伸层）。
⇒ 下一轮（最后一个探针）在 `ChooseTrainTrack()` 的决策点记录：
`res_dest`、`okay`、`result_flags`、是否调用 `TryReserveSafeTrack()` 及其成败、是否 `MarkTrainAsStuck()`。
这条路走通后，现象 1 的修法就是确定的。

---

## §16 判读纠正（玩家 2026-12-09，原话）

> 我对你的判读十分不满。这两件事都是实打实的缺陷，一个是预留不安全并导致列车卡住，
> 另一个也是预留不安全并埋下隐患

### 16.1 我错在哪

我把"现象 2 有没有清掉别人的位"当成了要回答的问题，并因为 `wrote=1` 而宣布"现象 2 不成立"。
**这是问错了问题。** 玩家指出的是：**两个现象的共同缺陷是"预留终止在不安全位"**。
"有没有清别人"只是这条缺陷的一种可能后果；它不成立，不代表缺陷不成立。

§15.3 的读数本来就已经证明了这个缺陷，我却把它读成"两种不同形态"就收尾了：

| 车 | ret | `safe` | 说明 |
|---|---|---|---|
| veh 87 | `1084,1442` | **0** | 预留终点是岔道，不是安全等待位 ⇒ 车停在 `1084,1443` 后**卡死** |
| veh 0 | 4 格后全撤 | **0** | 每 20 tick 把 4 格写进 `1084,1458..1461` 再撤 ⇒ 反复侵入他车走廊，**埋隐患** |

⇒ 一句话：**`safe=0` 就是缺陷本身**。两例都成立。

### 16.2 机制（代码锚点）

1. **为什么终点会不安全**：`ExtendTrainReservationImpl()` 的循环里，"安全位"检查
   （`IsSafeWaitingPosition`，`train_cmd.cpp:15942` 一带）只在**踏上新格之后**才做；
   而"岔道/目标"检查在**踏上去之前**。于是遇到岔道时函数直接
   `return PBSTileInfo(ft.new_tile, ft.old_td, false)`（`why=choice`，`:15884`），
   **最后一个真正订下的格 = 上一步那个"没通过安全检查"的格** ⇒ 预留终点必然不安全。
2. **为什么卡死**：`ChooseTrainTrack()` 看到 `!res_dest.okay` 且非挂接订单 ⇒
   `MarkTrainAsStuck()` + `FreeTrainTrackReservation()`（`:17851-17856`）。
   速度归零后进 `j < adv_spd` 停驶分支，而该分支**不会再次订路**
   （KI-348 已记录：`train_cmd.cpp:24522` 一带动车分支永不调 `TrainController`）。
   于是"无预留 ⇒ 无速度 ⇒ 不重算 ⇒ 永远无预留"，自锁。
3. **为什么反复侵入**：挂接订单的 4 格是 `ExtendTrainReservationImpl()` 自己 walk 出来的，
   失败时整段 back-out（`BACKOUT-CLEAR`），下一轮扫描周期（20 tick）从同一 origin 再来一次。

### 16.3 两条修法（尚未实施）

**修法 A（对应现象 1，卡死）**：停驶分支里给"已 Stuck 且速度 0"的车加**周期重试**，
用现成的 `R3RMarkForceReplan()`（`train_cmd.cpp:5735`）+ `TryPathReserve()`
（`:5990` 已有同款调用），每 N tick 一次，成功即 `flags.Reset(VehicleRailFlag::Stuck)`。
这是打破"无预留 ⇒ 无速度 ⇒ 不重算"自锁的最小手段，不动任何判定。

**修法 B（对应现象 2，终点不安全）**：把"预留终点必须是安全位"落成硬约束 ——
`ExtendTrainReservationImpl()` 在拿到 `why=choice` / 失败出口时，**把预订回退到本次 walk
经过的最后一个安全位**，并以它作为终点返回（`okay=true`）。
当前实现连"最后一个安全位"都没有记录（因为一到安全位就直接 return 了，
根本没机会记），所以要新增一个 `r3r_last_safe_tile/td` 游标。

两条都改在原生共用路径上（B 尤其），风险不低；本轮**先不实施**，等玩家拍板。

---

## §17 代码考古：2008 年那批 PBS 提交里"不安全位"到底是什么定位

### 17.1 原话与时间

| 提交 | 时间 | 作者 | 说明（逐字） |
|---|---|---|---|
| `10d8fb6456` | 2008-08-02 22:53 | ruby7ium 提交 / michi_cc 作 | `-Add [YAPP]: Trains now reserve paths trough PBS signals.` |
| `e9b62103e4` | 2008-08-02 22:54 | 同上 | `-Codechange [YAPP]: On reserving a path that ends at the destination, **the path could end at a non-safe tile**. In this case, **extend the reservation based on the next vehicle orders**.` |
| `4339948b1f` | 2008-08-02 22:55 | 同上 | `-Codechange [YAPP]: Try to extend a train reservation as far as possible and only call into the pathfinder on track choices.` |

（YAPP = Yet Another Pathfinder Project，michi_cc 的 PBS + YAPF 工程；这批提交是同一晚连续落地的。）

### 17.2 关键：那句话描述的是**要修的 bug**，不是设计意图

r13954 的 diff 全部是"新增 87 行延伸逻辑"，没有任何"允许不安全位"的代码或注释。
它做的事是：

1. 发现 `res_dest`（寻路器给出的目的地）**本身可能不是安全等待位** ——
   站台中间、路点、岔道都可能是目的地；
2. 于是沿**后续订单**继续往前算（`GetNextTrainOrder()` + `DoTrainPathfind()`），
   把预留延伸到"下一个真正的安全位"；
3. 一直延伸不到，才落到兜底 `TryReserveSafeTrack()`。

⇒ **设计目标是"预留永远终止于安全位"**，r13954 正是为达成它而写的。
我 §16 把它读成"原生允许停在不安全位"，这个措辞是错的，此处订正。

### 17.3 兜底 `TryReserveSafeTrack()` 也不是"允许不安全"

它的函数注释逐字写着：

> `Try to reserve any path to a safe tile, ignoring the vehicle's destination.`
> `Safe tiles are tiles in front of a signal, depots and station tiles at end of line.`

调用点注释是 `No possible reservation target found, we are probably lost.`
⇒ 它是"订单已经用尽/目的地不可达时的最后手段"，**目标仍是最近的安全格**，
只是不再考虑订单指向哪里。不是"随便停"。

### 17.4 那为什么还会出现不安全终点？——`okay=false` 的语义

r13959 引入的 `ExtendTrainReservation()` 在两类出口返回 `okay=false`：

```cpp
return PBSTileInfo(ft.m_new_tile, ft.m_old_td, false);   // 遇到岔道/目标，交给寻路器
```

注意返回的是 **`new_tile` + `old_td`**（新格配旧轨向）——这是"**从这一格继续**"的口令，
不是"预留到此为止"。语义是：

> "我沿轨道确定性走了这么远；这里出现分支/目标，接下来的走向是决策，
>  交给寻路器（A*）去算并**由它把预留在安全位上收尾**。"

⇒ 所以 `safe=0` 出现在 `EXT-EXIT` 里**本身不是缺陷**，它是交接点。
真正的缺陷是：**交接之后寻路器没能把预留铺到安全位，而车也没有按原生口径"等待并重试"**。

### 17.5 原生的"等待并重试"机制（这才是 2008 设计的一部分）

`TrainLocoHandler()` 的 `Handle stuck trains` 块（上游 `train_cmd.cpp:4086` 一带，本树 `:24324`）：

```cpp
if (!mode && consist->flags.Test(VehicleRailFlag::Stuck)) {
    ++consist->wait_counter;
    bool turn_around = wait_counter % (wait_for_pbs_path * DAY_TICKS) == 0 && reverse_at_signals;
    if (!turn_around && wait_counter % path_backoff_interval != 0 && force_proceed == TFP_NONE) return true;
    if (!TryPathReserve(consist)) { ... 继续等/按设置掉头 ... }
}
```

⇒ 时间线：`path_backoff_interval`（默认 8 tick）重试一次；累计 `wait_for_pbs_path`
（天）后按 `reverse_at_signals` 掉头；再等一轮仍不行就发"列车卡住"新闻。
**"订不到安全预留"在原生的处置是"周期性重试 + 可能掉头"，不是永久冻结。**

### 17.6 由此得到的焦点

现象 1 的 veh 87 在 tick 58049 之后 **740 tick 零事件**，说明上面那个重试块**根本没为它运行**。
这才是要继续查的那一个点，而且是个窄问题：
是 `Stuck` 被别处清掉了，还是 `TryPathReserve` 在建路之前就早退了。
（本轮只做考古，未改码、未编译。）
