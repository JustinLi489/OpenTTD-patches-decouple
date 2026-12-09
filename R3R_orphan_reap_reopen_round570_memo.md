# R3R 第 570 轮：KI-786 复查未通过 —— 回归仍在（重新定性中）

日期：2026-12-09
状态：**重新打开（未改码、未构建）。上一轮的"整删回收无主位"已提交（`1fa195ccf9`），但玩家复测仍有问题。**

## §1 玩家报告（原话）

> 我注意到问题依然没有解决，刚才的"问题已解决"是我的误判

即：第 569 轮删除 `R3RReapOrphanReservationBits()` 之后，**"普通寻路预留冲进别人独占路径 /
双方预留紊乱"仍可观察到**。⇒ 第 568 轮锁定的 R-1 即使成立，也**不是唯一成因**，或者不是主因。

## §2 已经排除的（不必再查）

| 嫌疑 | 结论 | 依据 |
|---|---|---|
| R-2 移动闭塞 | 已排除 | 玩家 2026-12-09 明确"现场不存在移动闭塞" ⇒ `train_cmd.cpp:15530` 闸门恒假 |
| R-3 挂接豁免（partner-air / self-air） | 已排除（普通订单） | `pbs.cpp:336` / `:2193` 都要求链头 `current_order` 是 `OT_GOTO_COUPLE` |
| R-1 孤儿位回收 | **已整删**（第 569 轮） | 源码三件已移除并提交；exe 内 `orphan_seen` 字面量命中 0 |
| 绕过冲突检查的裸写入 | 无 | `SetTrackReservation()` 只在 `rail_map.h:263/278`（`TryReserveTrack`/`UnreserveTrack`）与 `rail_cmd.cpp:1112`、`road_cmd.cpp:891`（拆轨/拆路时裁剪）被调用；`SetRailStationReservation()` 只被 `pbs.cpp:206/519/651`、`station_cmd.cpp` 建拆站路径、`waypoint_cmd.cpp:341` 使用 |

## §3 剩下的、能在**普通寻路**里清掉别人位的路径（逐条带锚点）

关键前提：`TryReserveTrack()`（`rail_map.h:255`）对已订/交叉位一律返回 false，
所以"铺进别人独占路径"只可能是**先清掉再订上**两步，或者清掉的位置让别人的链断掉。

### S-1（首要）`ExtendTrainReservation()` 的 "stale-own-bit" 定向释放
`train_cmd.cpp:15786-15793`：

```text
} else if (r3r_blame_track != INVALID_TRACK && r3r_backout_ledger == (int)r3r_own_key &&
        R3RReleaseReservationChecked(r3r_own_key, ft.new_tile, r3r_blame_track, "stale-own-bit") &&
        !HasReservedTracks(ft.new_tile, TrackdirBitsToTrackBits(TrackdirReachesTrackdirs(ft.old_td)))) {
    /* The bit is gone: the tile is free again, so treat it as an ordinary choice ... */
} else {
    break;
}
```

- **没有任何订单类型闸门**（与上面 `r3r_goal_pair` 的 `OT_GOTO_COUPLE` 判据不同），
  普通列车走的就是这条。
- `r3r_backout_ledger` 来自 `GetTrainForReservation(ft.new_tile, r3r_blame_track)`（`:15748`），
  即"沿预留走到尽头看谁站在那儿"的**推断**归属。判成"是我们自己的"就释放。
- 一旦推断错（把别人的位判成自己的），动作是：清掉该位 → 把该格当作普通 choice 交回寻路器
  → 寻路器当场把这格订进来。**这正好复现玩家描述的两种表象**：
  "别人的预留被清" 与 "预留铺进别人独占的路径"。
- 已知该推断不可靠：`pbs.cpp:2019-2047`（REG-359-E）成篇讨论 `GetTrainForReservation()` 的
  "先命中先返回/首试方向优先"缺陷；`pbs.cpp:1937-1960`（KI-210）也说"沿预留走到尽头"的答案
  只在"整条链属于同一份预订"时才可信。
- 真实制动下预留长达数十格、终点无车 ⇒ 走到尽头更可能撞上**邻车的车体**而非本车 ⇒ `ledger`
  指向谁都可能。

### S-2 `FreeTrainTrackReservation(consist, origin, orig_td)` 的 origin 变体
`train_cmd.cpp:15012` 起的 R3R 签名（上游只有 `FreeTrainTrackReservation(const Train *)`）。
被 `ExtendTrainReservation` 的十来处失败出口调用（`:17297/:17517/:17619/:17656/:17691/...`）。
释放前只有一道 `TracksOverlap()` 保守闸（`:15054`），逐格释放时用
`GetTrainForReservation()` 判"看起来是否仍是本链"（`:15126-15131`，KI-479）—— **又是同一类推断**。
推断答成 nullptr（无主）就照放 ⇒ 如果某格其实是别人的、只是那一瞬间走不到主人，
就会被清掉。

### S-3 air 豁免"答成功但不写入" + 回滚再解除
`pbs.cpp:459-474/511-535/549-565` 的 partner/self 豁免返回 `true` 却**不写地图**；
若同一次 `TryReservePath` 在后面某格失败，回滚调用 `UnreserveSingleTrack()`
（`yapf_rail.cpp:705-718`，**不做归属检查**）会把前面那些"空气格"逐个 `UnreserveRailTrack()` ——
清掉的正是别人（伙伴/自己另一段）真实持有的位。
闸门是 `OT_GOTO_COUPLE`，故**只能解释"订单里有前往挂接"那一例**，不能解释另一例。

### S-4（低）站台整格位的无冲突写入
`SetRailStationPlatformReservation(..., true)` 在 `train_cmd.cpp:5982`（掉头后）、
`station_cmd.cpp:1564/1566`（建拆站恢复）被无冲突检查地调用。全是上游路径，
只有当站台上同时有两列车时才可能覆盖，与"普通寻路铺进别人路径"的形态不符。

## §4 还需要的事实（决定下一条查哪）

- Q-1 复测用的是哪一个二进制：本次编译的 `build\openttd.exe`（2026-12-09 08:41:18，
  53 411 840 B），还是 v1.1.0 发行包？**若是 v1.1.0 包，问题必然仍在**（包内不含本次删除）。
- Q-2 "冲进别人独占路径"的那一列，订单里有没有"前往挂接"？（决定 S-3 是否在场）
- Q-3 现场在哪：岔道/站台/直线？两列车是同向排队还是对向/交会？
- Q-4 是**读档后立刻**出现，还是运行一段时间后出现？（决定是否与 `origin` 变体的释放时机有关）

## §4.1 玩家答复（2026-12-09）

| 问题 | 答复 |
|---|---|
| Q-1 哪个二进制 | **build\openttd.exe（08:41）** —— 即已含第 569 轮删除的那一版 ⇒ 回归确实不止 R-1 一条路径 |
| Q-2 有无"前往挂接" | **"按理说主动冲突方订单里都有'前往挂接'"** ⇒ **air 豁免（pair/self）的闸门是开着的** |
| Q-3 地形 | **站台 / 咽喉** |
| Q-4 时机 | **运行一段时间后**（不是读档即现） |

⇒ 嫌疑排序更新：**S-3 升为首要**，S-1 次之。

### §4.2 为什么 S-3 现在是首要（推理，待日志确认）

1. 主动冲突方带着"前往挂接"订单 ⇒ `TryReserveRailTrack()` 的两条 exempt 分支
   （`pbs.cpp:459-474`、`:528-541`）**会**被调用；它们 `return true` 但**一个 bit 都不写**。
2. 上层 `TryReservePath()`（`yapf_rail.cpp:1158-1175`）把 `return true` 当作"这格订好了"，
   继续往后订；后面某格真订不上时，`atomic` 分支与 `undo_reservation()` 都会调用
   `UnreserveSingleTrack()`（`yapf_rail.cpp:705-718`），而它**不做任何归属检查**，
   逐格 `UnreserveRailTrack()` —— 于是前面那些"空气格"被**真的清掉**。
3. 那些"空气格"是谁的？`R3RReservationHeldBySelf()` 第 545 轮 (KI-769) 的判据是
   「两端只允许本链/伙伴/无人，且至少一端是本链」；`R3RReservationHeldByCouplePartner()`
   的判据是「两个方向第一个碰到的车体都是伙伴」。两者都是**沿预留链的推断**，
   在真实制动下（长预留、尽头无车）极易把"第三列车的位"判成本链/伙伴的位。
4. 结果就是玩家看到的：预留被"铺进"别人独占的路（其实没写，只是**以为**写了并向里延伸），
   接着回滚把别人的位清掉 ⇒ 双方都乱。站台/咽喉正是这种"多车长预留首尾相接"的几何。

## §5 下一步（取证计划，待 Q-1~Q-4 后执行）

1. **单点探针（最省事、覆盖最全）**：在 `pbs.cpp` 的 `UnreserveRailTrack()` 入口加一行只读日志，
   记录 `phase=`（`R3RResvPhaseName()` 已有）、`actor=`（`r3r_resv_actor`）、`tile=`、`track=`、
   `wasres=`（本来有没有位）、`owner=`（清之前 `GetTrainForReservation` 的答案）、
   `stand=`（该格有没有车）、`mine=`（owner 是否就是 actor 的链）。
   这是**所有释放的唯一汇合点**，一次就能回答"谁清了谁的位、在哪个 phase"。
   日志通道用 `Debug(desync, 2, ...)`（第 557 轮 MB-STATE 已用同一通道，玩家已授权）。
   **只改 `pbs.cpp`，不动任何 `.h`，增量重编 4 步。**
2. 若日志显示 `phase=extend-backout|choose-track` 且 `mine=0` ⇒ 命中 S-1/S-2，按锚点收紧判据。
3. 若显示 `phase=yapf-resv` ⇒ 命中 S-3 的回滚路径。

## §6 已落地的取证探针（第 570 轮，只改 `src/pbs.cpp`，零判定改动）

两行日志，追加写入**工作目录下的 `R3R_debug.log`**（与历次探针同一约定），
**不需要任何 `-d` 启动参数** —— 走 `Debug(desync, ...)` 会踩到 `R3RAnswerReplay()`
在 `desync >= 2` 时关闭答案本的副作用，那就不是同一条代码路径了。

1. `R3RRESV-AIR kind=<pair|self|pair-stn|self-stn|pair-cr|pair-tb|self-tb> phase= actor= tile=x,y track= owner= ord= tick=`
   —— 打在 `TryReserveRailTrack()` 每一条 "air 豁免 `return true`" 之前（共 7 处）。
2. `R3RRESV-FOREIGN-CLEAR phase= actor= tile=x,y track= owner= stand= ord= tick=`
   —— 打在 `UnreserveRailTrack()` 的最前面，**只在"这一位确实不属于 actor"时输出**
   （有主且不是本链；或无主但格上站着别的车）。正常释放不产生任何日志。

判读：
- `R3RRESV-AIR` 出现在某 `tile/track`，随后同一 `tile/track` 出现 `R3RRESV-FOREIGN-CLEAR`
  ⇒ **确认 S-3**：豁免答成功但没写，回滚把别人的位清了。
- 只有 `FOREIGN-CLEAR` 而前面没有 `AIR`，且 `phase=extend-backout|choose-track`、
  `ord=16`（`OT_GOTO_COUPLE`）⇒ 命中 S-1（stale-own-bit）或 S-2（origin 变体释放）。
- `phase=yapf-resv|yapf-answer` 且 owner 是第三方 ⇒ 回滚端 `UnreserveSingleTrack()` 的问题。

### §6.1 构建自证

- 只用 `pbs.cpp` 一个文件 ⇒ `ninja -C build -j 2 openttd`：`[2/3] pbs.cpp.obj` → `[3/3] Linking`，exit 0。
- 过程中修掉三个编译坑（都不是逻辑问题）：①我上一次编辑误删了墓碑注释的开头 `/**`，
  导致 `error C3872`；②`snprintf` 被 `safeguards.h` 换成 `SAFEGUARD_DO_NOT_USE_THIS_METHOD`；
  ③`seprintf` 在本文件不可见 ⇒ 最终用 `fmt::format`（`debug.h` 已引入 `core/format.hpp`）。
- `build\openttd.exe` **2026-12-09 09:19:09，53 411 840 B**；版本串 `R3R-v1.1.0-4-g8c9985d45-m`。
- exe 字面量：`R3RRESV-FOREIGN-CLEAR` 1、`R3RRESV-AIR` 1、`R3R_debug.log` 1。
- 环境同第 569 轮：沙箱内 `vcvars64` 缺 Windows SDK，需手工补 `INCLUDE`/`LIB` 后再跑 ninja。
- **未提交**：按"一个问题结案前不反复提交"的口径，探针随本轮修复一起提交。

---

## §7 现场日志判读（build\R3R_debug.log，2026-12-09 09:25，415 行）

### 7.1 总量

| 事件 | 数量 |
|---|---|
| `R3RRESV-AIR` | 318（`pair-stn` 264、`self` 45、`self-stn` 9） |
| `R3RRESV-FOREIGN-CLEAR` | 97 |

清位按 phase：`yapf-resv` 58、`controller` 36、`extend-backout` 3。
**97 条全部 `ord=16`（`OT_GOTO_COUPLE`）**；另外 2 条 `ord=6` 是 AIR，不是清位。

⇒ 加害方**永远是"前往挂接"的机车**（它的**普通行驶预留**，不是挂接寻路器本身）。
这与玩家"一例订单里有前往挂接但不在执行"的观察一致：**订单是挂接，跑的是普通寻路**。

### 7.2 最刺眼的一段：20 tick 一次的定时循环

`actor=87` 每 20 tick 重复同一组（`build\R3R_debug.log:46-65`、`:66-85`、`:86-105` …，共 8 轮以上）：

```
R3RRESV-AIR kind=pair-stn phase=yapf-resv actor=87 tile=1078,1469..1476 track=1 owner=-1 ...
R3RRESV-FOREIGN-CLEAR phase=yapf-resv actor=87 tile=1078,1467 track=1 owner=3 stand=-1 ...
R3RRESV-FOREIGN-CLEAR phase=yapf-resv actor=87 tile=1078,1468 track=1 owner=3 stand=-1 ...
```

解读：87 的**挂接寻路**（`phase=yapf-resv` = `TryReservePath`）连续 8 格把
`1078,1469..1476`（整段站台）当成"伙伴的 air"通过，随后整批失败、回滚，
**回滚把 1078,1467/1468 上属于 3 的位清掉了**。下一 tick 重来，20 tick 一轮，永不成功
⇒ 玩家看到的"预留反复冲进别人路径 / 双方一起乱"。

`actor=0` 在 55934~56210 的同一走廊（`1081,1461 → 1079,1468`）也是同一形态
（`:10-31`、`:34-45`），只是 owner=57。

### 7.3 根因（静态可证，且与上游对照）

上游 `UnreserveSingleTrack()` 的站台分支是**无条件清整段平台**：

```cpp
if (IsRailStationTile(tile)) {
    while ((tile != res_fail_tile || td != res_fail_td) && IsCompatibleTrainStationTile(tile, start)) {
        SetRailStationReservation(tile, false);   // 整格位，一整段平台一起清
        tile = TileAdd(tile, diff);
    }
}
```

上游之所以无害：`ReserveSingleTrack()` 在第一个被占的站台格**就失败**，
该格即 `res_fail_tile`，回滚**到它就停**，永远不会"越过"别人的平台。

R3R 的 pair/self air 豁免把 `TryReserveRailTrack()` 的 "这格被伙伴/自己占着" 变成
`return true`（**不写地图**），于是路径**继续往平台深处走**；一旦后面某格真失败，
回滚会把这些**根本没写过**的 air 格当成"我订的"逐个释放 ——
站台格一释放就是 `SetRailStationReservation(false)`，**整段平台位归零**。

同样的"释放自己没写过的位"也发生在：
- `ExtendTrainReservation()` 的 back-out（`train_cmd.cpp:16033-16046`，`UnreserveRailTrackdir` 无归属检查）
  ⇒ 日志里 `phase=controller` 36 条、`phase=extend-backout` 3 条；
- `FreeTrainTrackReservation()` 的前行释放（`train_cmd.cpp:15067-15131`），站台/桥隧分支没有归属检查。

⇒ **一句话：air 豁免只该影响"能不能通过"，绝不能影响"能不能清"。现在两者混在一起。**

### 7.4 为什么这解释了"双方都紊乱"

被清的是伙伴（或第三列车）正在使用的位：
- 伙伴的整段平台位被清 → 它自己的预留链断成两截 → 它的寻路/刹车/续铺全乱；
- 加害方这一 tick 以为自己通过了平台，下一 tick 重来，又清一次；
- 于是两边都在"重铺→被清→重铺"的循环里，20 tick 一周期。

### 7.5 探针的已知盲区（避免误读）

1. `R3RRESV-FOREIGN-CLEAR` 目前**只覆盖 plain rail**（站台/桥隧/道口被 `IsPlainRail` 挡住），
   所以 §7.2 那 8 格站台的"清"根本不在日志里 —— 日志只露出了相邻的两格普通轨。
2. `owner=` 是 `GetTrainForReservation()` 的**推断**答案：本车自己的位若与伙伴的车底首尾相接，
   也会答成伙伴。因此 `owner=3` 不能单独证明"清的是 3 的位"；
   判据应改成"这一位是不是**本次调用写下的**"（见 §8）。

---

## §8 修复（第 571 轮）：**只释放本次调用真正写下的位**

### 8.1 原则

air 豁免只该回答"**能不能通过**"，绝不该回答"**能不能清**"。
落到代码上就是一条可精确判定的规则：

> 订之前这一位就已经被订着（`TryReserveTrack()` 对已订位返回 false）⇒ 本次**没有写地图**，
> 只是一次 air 通过 ⇒ 回滚/释放时**必须跳过它**。

不依赖任何"沿预留链推断归属"，因此不会再出现第 568 轮那种"判据错一位就清掉活位"。

### 8.2 三处改动

| 文件 | 位置 | 改动 |
|---|---|---|
| `src/pathfinder/yapf/yapf_rail.cpp` | `CYapfReserveTrack` 新增成员 `r3r_air_path` + `R3RIsAirTile()` / `R3RIsAirStationTile()` | 订路时记录"订之前已订着"的格；`TryReservePath` / `R3RAnswerReplay` / `R3RReservePathSequence` 入口清空 |
| 同上 | `ReserveRailStationPlatform()`、`ReserveSingleTrack()` | 订之前记 `HasStationReservation()` / `HasReservedTracks()`，成功且原本已订 ⇒ 记入 air 表 |
| 同上 | `UnreserveSingleTrack()` | 站台段逐格跳过 air 格（原来无条件 `SetRailStationReservation(false)`），普通轨按 `(tile, td)` 跳过 |
| `src/train_cmd.cpp` | `ExtendTrainReservation()` | 新增局部 `r3r_air_bits`；back-out 循环跳过 air 格（原来无条件 `UnreserveRailTrackdir()`） |
| `src/train_cmd.cpp` | `FreeTrainTrackReservation()` | 整格位（站台/路点/桥隧/道口）释放加归属守卫：站台位问到的车主是别人 ⇒ 不清 |

### 8.3 为什么上游不需要这个补丁

上游 `ReserveSingleTrack()` 在第一个被占的站台格就失败，该格即 `res_fail_tile`，
回滚**到它就停**，永远不会越过别人的平台；上游也没有 air 豁免。
R3R 的豁免让路径继续往里走，才使"回滚范围"第一次覆盖到"没写过的位"。

### 8.4 构建自证

- `ninja -C build -j 2 openttd`：`[5/5] Linking`，exit 0（改动 `pbs.cpp` / `yapf_rail.cpp` / `train_cmd.cpp`）。
- obj 09:29:15 / 09:29:16 / 09:29:28，源码 09:28:25 / 09:28:36 / 09:28:43。
- `build\openttd.exe` **2026-12-09 09:34:23，53 430 272 B**。
- 探针保留（新增 `R3RRESV-WHOLE-CLEAR` 覆盖站台/路点/桥隧/道口），供复测对账。
- `read_lints` 三文件 0 诊断；环境仍需手工补 `INCLUDE`/`LIB`。

### 8.5 复测判据

1. `R3RRESV-WHOLE-CLEAR` 里 `kind=station` 且 `owner`/`stand` 是别人的行**应为 0**
   （修复前这一半是盲区，但正是破坏力最大的一半）。
2. `actor=87/84/0` 那种"每 20 tick 清一遍 1078,1467/1468、1077,1467/1468"的循环应消失；
   挂接应能正常推进到会合点。
3. 被挂接的伙伴/后方列车**自己的整段平台预留不再被抹掉**（视觉上平台预留不再闪断）。
4. 普通列车（无挂接订单）行为逐字不变。
