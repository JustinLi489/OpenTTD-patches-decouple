# R3R 移动闭塞 M3 落地 —— 第 557 轮（2026-12-08）

> 状态：**已实现 + 已编译（`[4/4] Linking`，NINJA_RC=0，0 错误），行为仍为零变更**。
> 内容：M3 = L1 轨迹层（"虚预留"）落地 + `R3RDSK_ROUTE_PLAN=18` 入档 + 非链头修剪 +
> `-d desync=2` 的 `MB-STATE` 单行输出（玩家本轮授权）。
> 前序：`..._round551~554` 设计稿、`..._m1_round555`、`..._m2_round556`。
> KI：`R3R_KNOWN_ISSUES.md`「第 557 轮」· KI-776 追加 M3。

---

## 1. 玩家本轮口径

> 「继续M3吧，还有，我授权你加一条只在 -d desync=2 下输出的 Debug() 行」

- 继续 M3。
- 授权**一条** `-d desync=2` 的 `Debug()` 行。
  （我第一版写成了 `MB-ENTRY` / `MB-EXIT` 两条，不符授权，已合并为一条 `MB-STATE`。）

---

## 2. L1 是什么、为什么必须独立于既有答案本

第 553 轮 §1.3 定案：把"路径规划"与"预留声明"拆两层。本轮的 L1 就是前者。

| | L0 既有答案本 | **L1 轨迹层（本轮）** |
|---|---|---|
| 回答什么 | "整条预留该铺成什么样" | "**下一步该走哪根轨**" |
| 订位失败的含义 | **答案已失效**，整条丢弃 | **正常状态**（前车压着），轨迹仍然有效 |
| 岔路 | 抄到岔路即 `break`（决策点留给 A*） | 岔路是**轨迹的一部分**（D4 允许区间内岔道） |
| 联机 | `_networking` 下整体禁用（KI-695） | **照常写入**（只是查询，真订位仍走两端都跑的 `TryReserveRailTrackdir`） |
| 入档 | 待做（D13 排在 L1 之后） | **本轮已入档**（`R3RDSK_ROUTE_PLAN=18`） |

**"订不上"的语义相反**是两者不能合并的根本原因（P-4）。混在一张 `std::map` 里
等于让固定闭塞替移动闭塞背风险。

## 3. 改动（两个 `.cpp`，未碰任何 `.h`）

### 3.1 `src/pathfinder/yapf/yapf_rail.cpp`（L1 本体，`:161-330`）

存储（紧跟在 L0 的 `_r3r_answer_step` 之后）：

```
static std::map<uint32_t, TileIndex>                  _r3r_route_dest;   // 订单目的地
static std::map<uint32_t, std::vector<R3RAnswerStep>> _r3r_route_steps;  // 逐格 (tile, td)
static std::vector<uint32_t> _r3r_route_index;                          // 排序车号缓存
static bool _r3r_route_index_dirty = true;
```

复用 L0 的 `R3RAnswerStep`，不新建结构体。

接口（全部非 static，`train_cmd.cpp` 侧手写 extern —— 沿用本文件既有的跨文件做法，
见 `yapf_rail.cpp:59-71` 的说明，**刻意不改 `.h`**）：

| 函数 | 用途 |
|---|---|
| `R3RRoutePlanCommit(veh, dest)` | 主寻路成功后**复制**一份 `_r3r_answer_build` |
| `R3RRoutePlanNext(v, tile, td, *next_td)` | **M4 的唯一入口**：origin 定位 + 换单校验 + 返回下一步轨向 |
| `R3RRoutePlanDrop(veh, reason)` | 卖车/解挂/掉头/离开区间 |
| `R3RRoutePlanClear()` | 会话态清空 |
| `Count` / `At` / `GetDest` / `StepCount` / `StepAt` | 存档端按序号遍历 |
| `LoadDest` / `LoadStep` / `Finalise` | 读档端 |

**提交点**（`yapf_rail.cpp:2227`）：与 L0 同一个 `TryReservePath` 成功分支，但
**必须排在 `R3RAnswerCommit()` 之前** —— 后者会 `swap` 走（联机时直接 `clear`）
`_r3r_answer_build`，之后就没有可复制的序列了。这一点已写进代码注释。

**读档完整性**：`LoadStep` 校验步号必须等于当前 `steps.size()`；跳号即判"半截答案"，
把该车从 `_r3r_route_dest` 里摘掉，后续行一律跳过 ⇒ 整条丢弃回落 A*（G-7 的落地）。
`Finalise()` 再丢掉不足两步的车（无法回答"下一步"）。

### 3.2 `src/train_cmd.cpp`

| 位置 | 改动 |
|---|---|
| `:4997-5004` | `R3RDropAnswerChain()` 里每节车同时 `R3RRoutePlanDrop` |
| `:18926` | `R3RDSK_ROUTE_PLAN = 18` + `R3R_ROUTE_PLAN_HEADER = 0xFFFFFFFF` |
| `:18978-18986` | 9 条手写 extern |
| `:19019` | `R3RSessionStateReset()` 里 `R3RRoutePlanClear()` |
| `:19126-19131` | `R3RPruneNonHeadSessionRows()` 里按 `not_head` 修剪 |
| `:19391-19413` | `Save_R3DS()` 写 kind 18 |
| `:19546-19551` | `Load_R3DS()` 读 kind 18 |
| `:19563` | `Load_R3DS()` 末尾 `R3RRoutePlanFinalise()` |
| `:20433` | desync 摘要 `session: route_plan=N` |
| `:15971-15996` | `R3RMovingBlockUpdate()` 合并为单条 `MB-STATE` Debug |
| include | 新增 `#include "debug.h"` |

### 3.3 存档格式（kind 18）

两种行，靠 `b` 区分：

```
头行：key = 链头, a = 0, b = 0xFFFFFFFF（哨兵）, tile = 订单目的地
步行：key = 链头, a = 步号（从 0 连续）, b = 轨向, tile = 该步所在格
```

每车"头行 → 步行 0..n-1"连续写，同一车号的行必然相邻。
老版本读到 `kind=18` 由 `default:` 忽略，**不升 SLV**。

**D14 口径的落地**：只写"使用中"的车 —— 判据是 `Train::lookahead != nullptr`
（正在行驶/正在订预留）。静止车、库内车、无订单车不写，避免 42 555 辆车把空载存档撑大。

### 3.4 唯一的运行时输出（玩家授权）

```
Debug(desync, 2, "MB-STATE veh={} state={} signal={},{} td={}", ...)
```

- 只在 `-d desync=2` 打开时打印（`Debug` 宏自带等级判断）。
- `state=1` 进入区间、`state=0` 离开。
- 位置：`R3RMovingBlockUpdate()` 末尾，**状态真的变了才打**（经过同一盏入口灯、
  或根本不在区间里经过非信号格，都不打）。
- exe 自证：`grep -ac "MB-STATE veh=" build\openttd.exe` = **1**。

## 4. 本轮仍然没有做的事

- `ExtendTrainReservation()` / `IsSafeWaitingPosition()` **一行未动**。
- `R3RRoutePlanNext()` **没有调用者**（M4 才接 walk）。
- 没有 `brake(v)+M` 判据、没有"≥1 格即成功"、没有 C2 间隔、没有 M 设置项。
- 既有答案本入档（D13）排在 L1 之后，本轮未动。

⇒ 玩家可见的变化：`-d desync=2` 时能看到 `MB-STATE`；desync 报告多一行
`session: route_plan=N`；存档体积会随在跑列车的轨迹长度增长。
**列车跑法、速度、预留、信号全部不变。**

## 5. 构建自证

| 判据 | 值 |
|---|---|
| ninja | `NINJA_RC=0` |
| 日志（UTF-16 解码） | `[2/4] yapf_rail.cpp.obj` → `[3/4] train_cmd.cpp.obj` → `[4/4] Linking CXX executable openttd.exe` |
| 错误 | 0 |
| `src/pathfinder/yapf/yapf_rail.cpp` | 07:04:44 → obj 07:06:36 |
| `src/train_cmd.cpp` | 07:05:42 → obj 07:06:40 |
| `build\openttd.exe` | **2026-12-08 07:08:44**，53 417 984 B |
| 字面量 | `MB-STATE veh=` 命中 1 处 |
| `read_lints` | 0 诊断 |

只改 `.cpp`（新增的 `#include "debug.h"` 也是 `.cpp` 内），增量合法，用时 3 分 22 秒。
日志 `build\R3R_m3_build.log`。

## 6. 复测判据（M3）

1. `-d desync=2` 启动，让列车开过挂了「移动闭塞区间开始」的单向路径信号 →
   日志出现 `MB-STATE veh=N state=1 signal=x,y td=K`；
2. 再开过下一盏信号 → 出现 `MB-STATE veh=N state=0 signal=...`；
3. **列车跑法/速度/预留显示/灯色与改动前逐字相同（M3 硬判据）**；
4. 存读档：在跑列车的轨迹随档往返，`session: route_plan=N` 读档前后一致；
5. 若某车的轨迹行被手工破坏（步号跳号），读档后该车 `route_plan` 计数减少、
   且不出现崩溃（回落 A*）；
6. 卖车 / 解挂 / 车库内重排后，被删车的轨迹不残留（`route_plan` 计数随之下降）。

## 7. 疑点 / 猜测登记

- **P-10（已知，M4 前需处理）**：`R3RRoutePlanNext()` 用 `v->dest_tile` 做换单校验，
  与 L0 同判据。但 L1 的生命周期比 L0 长（L0 订不上就丢，L1 不丢），所以"车停在原地
  等前车、期间玩家改了订单"这种场景下，L1 会保留一条指向旧目的地的轨迹直到下次 A* 提交。
  `Next()` 里的 dest 校验能挡住误用，但**轨迹本身会占存档体积**。
  M4 接消费端时建议同时加"目的地在轨迹末尾之外就 drop"的判据。
- **P-11（待验证）**：存档体积实测。按 42 555 辆车、平均 50 步估算上限约 900 KB，
  但 D14 只写 `lookahead != nullptr` 的车，实际应远小于此。待玩家用实际存档核对；
  若超出预期，第一嫌疑是 `lookahead` 在静止车上并非 `nullptr`（那样 D14 的过滤器失效）。
- 猜测 G-12（待验证）：若 `route_plan` 计数在空载存档里异常大，除 P-11 外，
  另一嫌疑是 `R3RRoutePlanCommit()` 在 `_networking` 下也写入（本轮的刻意选择），
  而联机时车辆数本来就多 —— 这属预期，不是 bug。
