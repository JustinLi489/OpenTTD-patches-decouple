# R3R 挂接寻路无法通过桥隧 —— 第 566 轮（2026-12-08）

> 状态：**根因已修正（玩家澄清后重新定位），已修复并编译**。
> 输入：玩家实机验证（KI-783 版 `build\openttd.exe` @ 2026-12-08 17:41:41）。
> 关联：第 368 轮（REG-359-L 加 "self 豁免" 时漏掉 TunnelBridge）、
> `R3RReservationHeldBySelf()` / `R3RReservationHeldByCouplePartner()`（均在 `pbs.cpp`）。
> KI：`R3R_KNOWN_ISSUES.md`「第 566 轮」· KI-784。

---

## 0. ⚠ 玩家澄清（推翻了本备忘先前版本的根因）

> 「我澄清，任务1里面，**等挂列车并不在桥隧上面**，但是挂接的路径需要穿过桥隧」

这句话直接否掉了"桥隧的整段位由配对伙伴订着"这个假设 —— 伙伴根本不在桥上。
⇒ §5.1（旧版）的"沿预留找不到伙伴"那条链**不成立**，我据此加的
`R3RReservationHeldByCouplePartner` 补丁**不是本次的病因**（保留无害，但不是修复）。
真正的根因见 §5.2。

**教训（记下来防再犯）**：上一轮我把"代码注释里写着 couple path waits at the mouth"
当成了根因证据 —— 那只是第 503 轮对**另一个**场景（伙伴确实停在隧道里）的描述。
**注释描述的是作者当时的担忧，不是当前现场的事实依据。** 现场必须以玩家描述 + 代码判据双向对齐。

---

## 1. 玩家报告（原话）

> 「任务1，让挂接寻路能够顺利通过桥梁和隧道。目前前往挂接的车走到桥隧前面会速度降为0，
> 然后不动了，似乎还会在"速度0"和"等待空余轨道"之间变更。」

- 这是**「任务 1」**（任务 2 = 列车详情栏显示移动闭塞属性，等任务 1 验收后再做，需全量编译）。
- 具体现象三条：
  ① 前往挂接的车（`OT_GOTO_COUPLE`）**走到桥隧前面**停住；
  ② **速度降为 0 后不动**；
  ③ 在「速度 0」（普通等待）与「等待空余轨道」（`VehicleRailFlag::Stuck`）之间**反复变更**。

## 2. 立刻可判定的推论

③ 是最有价值的线索：**「等待空余轨道」= `MarkTrainAsStuck()` 被调用**，
而它只在预留**失败**（`res_dest.tile == INVALID_TILE`）时触发。
所以现象是"**每隔几个 tick 预留失败一次、又成功一次**"的振荡，而不是稳定失败。

② 停在桥隧**前面**（而不是桥上/隧道口内）说明：
- 列车手里的预留终止于桥隧前那一格（安全等待位置），
- 而**跨过桥隧的那一步订不上**。

## 3. 猜测根因（**全部已证伪或已改写** —— 见 §5.2 的最终根因）

> 本节保留原始猜测链，只作为"当时怎么想的"的记录。
> 实际根因是 §5.2 的"`R3RReservationHeldBySelf()` 漏了 TunnelBridge 分支"。

### G-34（首要）：桥隧是**整格/整段**预留，挂接要求"全程贯通"两条约束冲突

- 桥隧的预留不是逐轨位，而是**整段一次性**：
  `SetTunnelReservation()` / `TryReserveRailBridgeHead()`（`ExtendTrainReservation` 里
  有 `CheckLongReservePbsTunnelBridgeOnTrackdir()` 专门处理"跨过带信号隧桥"）。
- 挂接订单要求**全程贯通到会合点**（`r3r_couple_want_full_path`，第 530 轮 KI-710 的现场）。
- 若桥隧那一段的整段位订不上（或被判定为"未订满"），则：
  - `ExtendTrainReservation` 走到桥隧前就 break（预留在桥前收尾）⇒ 列车停住；
  - 而挂接分支因"没拿到全程"回滚 ⇒ `INVALID_TILE` ⇒ `MarkTrainAsStuck` ⇒ 闪"等待空余轨道"；
  - 下一 tick 重试，可能又"成功"铺到桥前 ⇒ 闪回"速度 0"。
  ⇒ **与现象 ②③ 完全吻合。**

### G-35（次要）：`tiles_skipped` 与"整段预留"的账不一致

M4 把移动闭塞的距离累加改成 `(对角?16:8) + tiles_skipped*16`。
但 `ExtendTrainReservation` 里跨桥隧时 `Follow()` 把 `new_tile` 直接跳到对岸，
**`tile` 与 `new_tile` 之间那一段的整段位**是否已在该次调用里订下、订的时机与其他分支是否一致，
需要核实。若"距离算过了、位没订"，就会出现"以为订了、其实没订"的振荡。

### G-36（待验证）：D10 的挂接拦截误伤

M5 加的 D10 是"挂接车遇到**移动闭塞入口灯**不能通过"。若玩家的桥隧前恰好挂着
「移动闭塞区间开始」指令（或 `PROG_SHARE` 到了那盏灯上），D10 会**正确地**拦下它
—— 但那不是玩家想要的"通过桥隧"。需要核实现场桥隧前是否有该指令。

> 这条必须先排除：如果是 D10 生效，那不是 bug，而是"该入口不能通过"的设计；
> 但玩家描述的是"走到桥隧前面"，需要确认桥隧本身是不是区间入口。

### G-37（待验证）：桥隧两端的预留归属查询失败

`R3RMovingBlockBlockedByOther()`（M5/D12）对**非普通轨道**（桥/隧/道口/库）
走的是 `HasReservedTracks()`，且没有"本链自己的位"分流。
若桥隧口的整段位由**本车自己**持有，该判据会把"自己的位"判成"别人的" ⇒ 误退格/误阻止。

## 4. 取证清单

1. `ExtendTrainReservation()` 里桥隧分支的完整逻辑（`CheckLongReservePbsTunnelBridgeOnTrackdir`
   的返回、`tiles_skipped` 的处理、整段位订下的位置）。
2. 挂接分支 `r3r_couple_want_full_path` / KI-710 的"不许在 partial 收工"与桥隧的交互。
3. `R3RMovingBlockBlockedByOther()` 对桥隧格的判定是否会把本车自己的整段位判成"被占"。
4. 现场：桥隧前那格/那盏灯上是否挂了「移动闭塞区间开始」（排除 D10）。

## 5. 取证结果

### 5.1 ~~旧根因（已证伪，保留以记教训）~~

~~桥隧整段位由配对伙伴订着、伙伴停在另一侧、入口格没车 ⇒ 判不出归属 ⇒ 冲突。~~
**玩家澄清「等挂列车并不在桥隧上面」⇒ 此假设不成立。**
我据此刻在 `R3RReservationHeldByCouplePartner()` 里加的"入口格没车就沿预留找车体"补丁
**不是本次病因**（保留无害：它覆盖"伙伴真的停在隧道里"那个另一场景，但那不是这次的现象）。

**教训**：我当时把 `pbs.cpp:530-533` 的注释
（第 503 轮写的 "the couple path waits at the mouth"）当成了根因证据 ——
那只是作者对**另一个**场景的担忧，不是本次现场的事实。**注释是历史，不是证据。**

### 5.2 真根因：`R3RReservationHeldBySelf()` **漏了 TunnelBridge 分支**

决定性证据（代码结构对比）：

| `TryReserveRailTrack()` 的分支 | 伙伴豁免 | **本链自持豁免** |
|---|---|---|
| `TileType::Railway`（plain rail） | 有（第 345 轮） | **有**（第 368 轮, REG-359-L） |
| `TileType::Station` | 有 | **有** |
| **`TileType::TunnelBridge`** | 有（第 503 轮） | **❌ 没有** |

而 `R3RReservationHeldBySelf()` 本身也只写了 `Railway` 和 `Station` 两个 `case`，
其余走 `default: return false`。

**成因链（与玩家澄清完全吻合）**：

1. 挂接车自己的**行驶预留**一路铺到桥隧入口，并按"整段位"规则把桥隧订了下来
   （`SetTunnelReservation()` / `TryReserveRailBridgeHead()`）。
   —— 注意：**订位的是挂接车自己**，与等挂列车无关。
2. 挂接寻路要求**全程贯通**（`r3r_couple_want_full_path`），要再订同一条桥隧：
   - `IsTunnel && !HasTunnelReservation` → 假（已被自己订）
   - `IsBridge && TryReserveRailBridgeHead` → 返回 false（已被自己订）
   - `R3RReservationHeldByCouplePartner()` → false（伙伴不在桥上，符合玩家澄清）
   - `R3RReservationHeldBySelf()` → **该分支根本不存在** ⇒ 落到 `break` ⇒ 返回 false
3. ⇒ 预订失败 ⇒ 拿不到"穿过桥隧"的贯通路径 ⇒ `MarkTrainAsStuck()` ⇒ 显示「等待空余轨道」；
4. 隔几个 tick 探到"桥前是安全位、预留成功"会清掉 Stuck ⇒ 显示「速度 0」
   ⇒ **两者交替闪烁**，且车停在桥隧**前面**不动。

⇒ 这是第 368 轮给 plain rail / station 补 "self 豁免" 时**漏掉的格型**，与移动闭塞无关
（挂接走的是固定闭塞路径）。

### 5.3 为什么不能用"沿预留反走找车体"来实现这条豁免

桥隧是**整段位**（隧道一个布尔、桥一组 track bit），且桥隧**前面那几格是本车自己订的**。
从桥隧格朝来向反走，无论桥隧实际由**谁**订，都会先遇到本车 ⇒ 会把"对岸前车订的桥隧"
误判成自己的 ⇒ 撞车风险。

因此只认一个强信号：**本车的预留末端正是这条桥隧**（或其对岸格）。
若桥隧被别人订着，本车的预留根本不可能以它结尾。

## 6. 实际改动（`src/pbs.cpp`，两处，未碰任何 `.h`）

### 6.1 `R3RReservationHeldBySelf()` 新增 `case TileType::TunnelBridge`（`:2257` 附近）

```cpp
case TileType::TunnelBridge: {
    if (GetTunnelBridgeTransportType(tile) != TransportType::Rail) return false;
    if (!HasAcrossTunnelBridgeReservation(tile)) return false;
    /* 桥隧格上有车：那位就是订阅者 */
    const Vehicle *const on_tile = GetFirstVehicleOnTile(tile, VehicleType::Train);
    if (on_tile != nullptr) return static_cast<const Train *>(on_tile)->First() == head;
    if (head->lookahead == nullptr) return false;
    const TileIndex end = head->lookahead->reservation_end_tile;
    return end == tile || end == GetOtherTunnelBridgeEnd(tile);
}
```

### 6.2 `TryReserveRailTrack()` 的 TunnelBridge 分支补一条豁免（`:556-564`）

```cpp
if (R3RReservationHeldByCouplePartner(tile)) return true;   // 既有（第 503 轮）
if (R3RReservationHeldBySelf(tile, track)) return true;     // ← 本轮新增
```

与 `Railway` / `Station` 两个分支的既有写法**完全同构**。

## 7. 复测判据

1. 前往挂接的列车能**顺利通过**桥隧，不再在桥前停住；
2. 停住期间不再在「速度 0」与「等待空余轨道」之间闪烁；
3. 挂接仍能正常完成（到达会合点并挂上）；
4. 非挂接列车过桥隧的行为逐字不变（含 D12 间隔、D10 入口拦截）；
5. **无关列车占着桥隧时，挂接车仍必须等待** —— 这是新豁免的边界：
   若别人订着桥隧，本车的预留不会以它结尾 ⇒ `reservation_end_tile != tile` ⇒ 仍判冲突 ✔
6. 移动闭塞区间的表现不变（单机已验收的预期不能退化）。

## 8. 构建自证

| 判据 | 值 |
|---|---|
| ninja | `NINJA_RC=0` |
| 日志 | `[2/3] pbs.cpp.obj` → `[3/3] Linking CXX executable openttd.exe` |
| 错误 | 0 |
| `src/pbs.cpp` | 00:45:03 → obj **00:46:00** |
| `build\openttd.exe` | **2026-12-08 00:49:21** |
| 用时 | 4 分 27 秒（只改 `.cpp`，增量合法） |

日志 `build\R3R_ki784b.log`。

## 9. 任务 2 备忘（**未执行**，等任务 1 验收）

> 玩家原话：「任务2，可能需要全量编译，等我验收了任务1再执行。在列车详情状态栏里面显示
> 列车移动闭塞的各种属性，包括"处于移动闭塞区间""允许最高运行速度"」

- **入口**：`src/train_gui.cpp` 的列车详情面板（`VehicleDetailsWindow`）。
- **要显示的两项**：
  1. **「处于移动闭塞区间」** —— `_r3r_moving_block.count(v->index) != 0`；
  2. **「允许最高运行速度」（当前值）** —— `R3RMBRefSpeed(v)`，可选加 `cur_speed` /
     `cached_max_track_speed` 作对照。
- **为什么要全量**：`_r3r_moving_block` 是 `train_cmd.cpp` 的 `static`，
  `R3RMBRefSpeed()` 是那里的 `static inline`。要在 `train_gui.cpp` 用，就得提升为
  跨 TU 可见 ⇒ **改 `train.h` ⇒ 本树依赖表失效 ⇒ 必须全量**。
- **建议**：改 `.h` 时把公式**收敛成单一函数**，别让面板自己重算 —— 否则将来调授权曲线
  必然两处漂移（这几轮反复踩的同一个坑）。
