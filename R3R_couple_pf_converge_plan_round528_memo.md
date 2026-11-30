# R3R 挂接寻路收敛方案（第 528 轮）

- 日期：2026-11-29
- 状态：**方案已获玩家认可，本文件为落地依据**
- 依据：玩家 2026-11-29 口径（原文见 §1）；分析见 `R3R_couple_pf_vs_native_round527_memo.md` §14
- 原则：**挂接寻路 = 原生铁路寻路 + 一个"目的地格按定义不安全"的 destination predicate；除该 predicate 外，其余一切与普通寻路逐字相同。**

---

## 1. 玩家口径（原文，不可改写）

> 「D1 已经用快照把动态格固定为静态了，如果不是只能说明你工作没做好。D2，你的意思是挂接寻路还要负责列车挂接作业？这不行，我们要让挂接寻路担当的职责是单一的"代替普通寻路把列车带进不安全的站台"，因此效果应该是"除了目的地不安全之外其它跟普通寻路一模一样"。我澄清构想，挂接寻路的成功判据也是把列车带到某格，挂接订单的成功判据才是成功挂接耦合。D3，在我 D2 的构想下，你能否重新描述矛盾？D4，同 D3」

由此确定的三条边界：

| 编号 | 边界 | 含义 |
|---|---|---|
| B-1 | **寻路职责唯一** | 把列车带到某格。贴合、合链、像素距离一律属订单层，不进寻路 |
| B-2 | **唯一合法差异 = 目的地 predicate** | 其余（起点、follower、成本、预留、失败语义）必须与普通寻路相同 |
| B-3 | **快照必须成立** | 配对锁不成立时**不进挂接寻路**；不存在"第二条真相" |

---

## 2. 三个改动（P0 / M1 / M2）

### P0 — 删除目的地动态回退链

**问题**：`PfDetectDestination()` 在快照失效时回落到"反查预留 → 扫平台 → 四道闸门"的动态链，导致同一次寻路里"谁是车底"有两个来源（配对锁 vs 预留归属），冲突时判据漂移。

**改动**：`src\pathfinder\yapf\yapf_destrail.hpp` 的 `CYapfDestinationTrainRailT::PfDetectDestination(TileIndex, Trackdir)`

- 保留：会合点精确判据、快照同排判据（`R3RStaticIsSameLine` + `snap_rej`）；
- 删除：`HasReservedTracks` → `GetTrainForReservation` → 站台双向扫描 → `R3RCoupleAllowed` / `TrainFitStation` / `R3RIsCoupleTarget` / `R3RSameParkingLine` / car-only / WAIT_COUPLE 这一整段（约 170 行）；
- 结尾直接 `return false;`（快照不成立 ⇒ 不可达 ⇒ 车原地等）。

**影响面**：只对非车库型挂接生效（`train_cmd.cpp:15742` 的 `!r3r_couple_depot` 闸门）；车库型挂接走普通寻路，不经过本类。
**预期表现**：配对锁未建立时 `found=0` + 原地等，而不是"沿动态扫描猜一个车底开过去"。

### M1 — 预留边界参数化：`min(安全位, 目的地)`

**问题**：回溯层用 `FindSafeCouplePositionProc()` 逐格 `TryReserveRailTrack()` 试订再撤销，把原生成本模型里的**软成本**（`yapf_costrail.hpp:192-205` 的 `rail_pbs_station_penalty` / `rail_pbs_cross_penalty`）硬化成**硬否决**。于是 A* 说"可走"、回溯说"不存在"，同一问题两个答案 —— 这是"预留成功却走错岔道 / 自锁 / 一格订不出"整族的根因。

**改动**：`src\pathfinder\yapf\yapf_rail.cpp`

删除（全部为硬判可达性的部件）：

| 位置 | 内容 | 行数 |
|---|---|---|
| `:259-436` | `FindSafeCouplePositionProc()` | ~178 |
| `:850-858` | `CheckSafePositionOnNode()`（已无调用点，仅注释提及） | ~9 |
| `:875-890` | `CheckSafePositionOnNodeTo()` | ~16 |

挂接回溯改为原生形态：

- `:1582-1583` 删 `r3r_truncated` / `r3r_trunc_tile`；
- `:1603-1612` 删 `r3r_goal_node` 计算（只为截断服务）；
- `:1618-1638` 删目标节点跳过 + 逐节点探测 + 截断记录，只保留 `pPrev = pNode; pNode = pNode->parent; ++r3r_hops;`；
- `:1641-1645` 删"一格可走都没有"截断早退；
- `:1663` 删 `if (r3r_truncated) tg = r3r_trunc_tile;`；
- `:1899-1913` 删截断安全位收尾块。

新增（唯一的"参数化"动作，替代上述全部）：

```cpp
/* 预留边界 = min(安全位, 目的地)。不判可达性，可达性归 follower 与 TryReserveRailTrack。 */
reserved = this->R3RReservePathSequence(r3r_resv_path, r3r_booked);
```

即：把预留交给既有的逐格预订（它本来就在第一个订不上的格停、保留已订格 = 原生粒度），**不再预判**。

`_r3r_couple_path_blocked` 语义收敛为：`booked == 0` 时置位（一格都订不上 ⇒ 被挡 ⇒ 不降级普通寻路）。
**保留不动**：`R3RReservePathSequence()` 内的站台硬边界（KI-684 A）、无主位回收（KI-690）、首段补脚下格（KI-692）、部分预留保留（KI-563）。

### M2 — 站台跳格终点参数化：`min(平台末端, 目的地)`

**问题**：跳格终点被原生硬编码为平台末端（`follow_track.hpp:417-428`），挂接目的地是单格 ⇒ 该格从不成为节点 ⇒ 现在用 `platform_leap = false` 把整段优化关掉，连锁出节点暴涨与一串补丁。

**改动**：`src\pathfinder\yapf\yapf_rail.cpp` 的 `CYapfFollowCoupleRailT::PfFollowNode()`

```cpp
TrackFollower F(v, Yapf().GetCompatibleRailTypes());
const TileIndex leap_dest = Yapf().R3RStaticMeetTile();
const TileIndex from = old_node.GetLastTile();
const Trackdir from_td = old_node.GetLastTrackdir();
if (F.Follow(from, from_td)) {
    if (F.is_station && F.tiles_skipped > 0 &&
            R3RSkippedStationStretchContains(from, F.new_tile, F.exitdir, F.tiles_skipped, leap_dest)) {
        /* 目的地落在被跳过的站台段内：重走单格，等价于 min(平台末端, 目的地) */
        F.platform_leap = false;
        if (!F.Follow(from, from_td)) return;
    }
    Yapf().AddMultipleNodes(&old_node, F);
}
```

并删除 `:1374` 的 `F.platform_leap = false;`（恢复原生跳格）。
**不修改 `follow_track.hpp`**：用"先跳、若跨过目的地则退回单格重走"实现同一语义，避免改变模板布局（否则强制全量重编）。

---

## 3. 落地顺序与验收

| 步 | 内容 | 构建口径 | 验收判据 |
|---|---|---|---|
| **第 1 步** | P0 + M1 | 删 `yapf_rail.cpp.obj` / `couple_group.cpp.obj` / `train_cmd.cpp.obj` 后直接 ninja（`yapf_destrail.hpp` 已改，但只删函数体、不改类型布局） | ①编译 0 错 0 警 ②`build\openttd.exe` mtime 晚于全部改动源码 ③日志中 `FSCP` / `CPL-SAFE-FAIL` / `CPL-SAFE-TRUNC` 三条探针字面量从 exe 消失（部件已删） |
| **第 2 步** | M2 | 同上（仅 `yapf_rail.cpp`） | ①`CPL-SAFE-STOP` 类截断探针不再出现 ②站台挂接能停到会合点格 |
| **第 3 步** | 游戏内复测 | 无 | 见 §4 |

**每步独立可回退**：三步互不依赖对方的代码存在（M1 不依赖 P0，M2 不依赖 M1 的删除），任一步出问题可单独 revert。

---

## 4. 游戏内复测判据（玩家侧）

1. **正常挂接成立**：机车开到会合点格并停住 → `COUPLE-OK` 出现。
2. **不再走错股道**：不出现"预留铺在平行排（y=±1/±2）"或"预留从站台一边穿到另一边"。
3. **被挡时原地等而非乱走**：路径被第三方占时 `CPL-RET why=cpl-moving-keep` 或原地等待，不出现 `LOCO-MOVE` 沿错误方向离开。
4. **配对锁未建立时不进挂接寻路**：应表现为 `CPL-PATHFOUND found=0` + 原地等，且**不出现**"对着一列不是配对目标的列车开过去"。
5. **原生行为未回归**：普通到站/到库/路点列车逐字不变（挂接寻路只对 `OT_GOTO_COUPLE` 且非车库型生效）。

---

## 5. 风险与回退

| 风险 | 触发条件 | 处置 |
|---|---|---|
| R-528-1 P0 让某些现场永久 `found=0` | 配对锁建立晚于挂接寻路 | 观察 `CPL-PATHFOUND found=0` 是否伴随配对锁缺失；若锁长期不建立，问题在配对锁而非本改动 |
| R-528-2 M1 后预留越过车底 | `r3r_resv_path` 不再被探测裁剪 | 已有 `r3r_drive_end`（会合点）作为 `rp()` 停止条件，理论不越界；用判据 4.2 复核 |
| R-528-3 M1 后"部分预留"语义变化 | 第一格订不上 | `R3RReservePathSequence` 的 KI-563 A 分支未动，保持"保留已订格" |
| R-528-4 M2 跳格 clamp 判错 | `R3RSkippedStationStretchContains` 判定失败 | 退回 `platform_leap=false`（单行 revert） |
| **R-528-5 KI-562 保护随探针一并消失** | 多链头格不再阻塞挂接寻路（该判据原本住在 `FindSafeCouplePositionProc` 里） | 这是**有意**的：阻塞判定不属于寻路职责。若复测出现"两车体坐标重合"，正确修法在订单层的到点闸门（`R3RCanCoupleNow` / `GetCouplePosition` 的像素判据），而不是把可达性预判搬回回溯层 |

---

## 6. 不做的事（明确排除）

- 不动 `follow_track.hpp`（避免模板布局变化 → 全量重编）。
- 不动挂接订单层：`GetCouplePosition()` 像素贴合判据、`Couple()` / `ArrangeTrains()` / `CheckTrainAttachment()` 逐字保留（B-1）。
- 不动 `R3RReservePathSequence()` 内的既有四项补丁（M1 只删"预判"，不删"预订"）。
- 不动 `ExtendTrainReservation()` 的站台边界闸（KI-684 B），它属于原生预留机制，不在本次范围。
- 不新增日志标签（本次是删除，不是观测）。

---

## 7. 本文件与其它文档的关系

- 分析依据：`R3R_couple_pf_vs_native_round527_memo.md` §14（§13 已作废，勿引用）
- 参考实现：`R3R_yps_reference_couple_pf_round527_memo.md`
- 索引：`R3R_KNOWN_ISSUES.md` 末尾「第 528 轮」

---

## 8. 落地进度（2026-11-29）

| 步 | 状态 | 说明 |
|---|---|---|
| **P0** 删动态回退链 | **已落地** | `yapf_destrail.hpp` 的 `PfDetectDestination()` 现在只剩"会合点精确判据 + 快照同排判据 + `return false`"。删掉约 146 行（`HasReservedTracks` → `GetTrainForReservation` → 站台双向扫 → 四道闸门 → car-only/WAIT_COUPLE）。 |
| **M1** 预留边界参数化 | **已落地** | 删除 `FindSafeCouplePositionProc()`（约 180 行）、`CheckSafePositionOnNode()`、`CheckSafePositionOnNodeTo()`；挂接回溯退化为原生形态（只找起点节点）；截断状态量 `r3r_truncated` / `r3r_trunc_tile` / `r3r_drive_end` / `r3r_goal_node` 与 KI-690/KI-691 两块补丁一并删除；`_r3r_couple_path_blocked` 改为"`R3RReservePathSequence` 一格都没订上"时置位。 |
| **M2** 跳格终点参数化 | **未开始** | 等 M1 游戏内复测通过后再做（会改变 `r3r_resv_path` 的粒度，必须单独一轮）。 |

**净变化**：`yapf_rail.cpp` 由 2632 行降至 2368 行，`yapf_destrail.hpp` 由 855 行降至 728 行 —— 共减约 390 行，未新增任何运行期分支。

**构建自证（内测树）**：
- 编译 1：删 `yapf_rail.cpp.obj` / `couple_group.cpp.obj` / `train_cmd.cpp.obj` 后直调 ninja ⇒ `[5/5] Linking CXX executable openttd.exe`，`RC=0`，0 警告 0 错误；
- 编译 2（改 `couple_group.cpp` 两处过时注释后）：`[3/3] Linking`，`RC=0`，0 警告；
- `build\openttd.exe` **13:23:24**，晚于全部改动源码（`yapf_destrail.hpp` 13:17:16 / `yapf_rail.cpp` 13:18:47 / `couple_group.cpp` 13:22:57）；大小 53 302 784 B。
- 发布树（`build-release`）**未编**，按既有口径等玩家明确要求。
- 注：本内测树探针已被编译期关闭（`CPL-PATHFOUND` 等标签在 exe 内不出现），故**不能**用"exe 里搜不到 `FSCP` / `CPL-SAFE-TRUNC`"来证明删除 —— 已改用源码检索确认仅剩注释。

**R-528-1（P0 可能造成永久 found=0）已排除**：配对锁由独立的全图扫描建立（`train_cmd.cpp` 的 `R3RPairCoupleTargets()` 调用点），且在锁建立的那一刻**主动补订一次路线**（`train_cmd.cpp:12658-12669` 的"踢它一脚"，注释明写"配对一建立就在这里替这台车订一次路线"），不依赖寻路结果。所以"先有配对、再进挂接寻路"没有循环依赖。

**待玩家复测**：见 §4 五条判据。

