# R3R 第 536 轮 · 三份联机 desync 日志的根因与修复

- 日期：2026-12-02
- 触发：玩家「C:\Docs\OpenTTD 文件夹里面，有三份联机不同步的服务端报错日志，均由 R3R 联机产生，请你检查它们，并修复对应的问题」
- 实际位置：`C:\Users\冯洁敏\Documents\OpenTTD\desync-server-20261128T{193504,193955,194137}Z.log`（`C:\Docs` 不存在，三份日志 + 同名 `.sav` 都在用户的 OpenTTD 个人目录里）
- 本轮性质：**取证 + 改代码**（只改 `.cpp`，不碰 `src\*.h`）
- 代码基线：工作树 HEAD `dceb999381`（第 535 轮 R-535-A）

---

## 一、三份日志的共同形态（先给事实）

| # | 文件 | 失配帧 | 游戏日期 | 客户端 | 客户端载入时刻 | CheckCaches |
|---|---|---|---|---|---|---|
| 1 | `desync-server-20261128T193504Z.log` | `00016570 FRAME_DONE, state checksum` | 2029-12-03 | Client #12 | 2026-11-28 18:55:40（存活 62427 tick） | `Order destination refcount map mismatch` |
| 2 | `desync-server-20261128T193955Z.log` | `00018FD4 FRAME_DONE, state checksum` | 2030-04-26 | Client #13 | 19:35:13（存活 10434 tick） | 同上 |
| 3 | `desync-server-20261128T194137Z.log` | `00019E81 FRAME_DONE, state checksum` | 2030-06-14 | Client #14 | 19:40:03（存活 3477 tick） | 同上 |

- 三份日志的版本段完全一致：`R3R-v1.0.7`、`Build date: Nov 27 2026 23:53:26`、
  `R3R_PROBES_DEFAULT=0 R3R_PROBES=1` ⇒ 这是**发行版 v1.0.7（含第 526 轮的
  KI-697 校验和 + desync 摘要）**产出的，不是更早的构建。
- 三份都是 `state checksum` 不符（不是 `seed`），即 `_random` 一致、只有
  `_state_checksum` 分叉。而 `_state_checksum` 在 R3R 里的增量正是
  `R3RUpdateStateChecksum()`（`src\train_cmd.cpp:18383`，调用点 `src\openttd.cpp:1690`）。
- **两端都**在 CheckCaches 段报 `Order destination refcount map mismatch`：
  - 日志 1：`desync-server-20261128T193504Z.log:665`（服务端自身）、`:1335`（客户端报告）
  - 日志 2：`:670`、`:1163`
  - 日志 3：`:672`、`:1133`
  ⇒ 这不是"某一端坏了"，而是**增量引用计数与重建结果在两端系统性不一致**。

## 二、决定性证据：段行里出现"不可能存在"的订单表编号

同一份日志 1 里，服务端与客户端对**同一条段行**打印了不同编号：

```
desync-server-20261128T193504Z.log:671   （Server 段）
  seg id=1 orders=93    real=0 impl=0 tt=0 num=5 grp=65534 borrowed=1
desync-server-20261128T193504Z.log:1341  （Client 段）
  seg id=1 orders=65257 real=0 impl=0 tt=0 num=5 grp=65534 borrowed=1
```

`orders=` 的打印口径是 `rec->orders->index.base() + 1`（`src\train_cmd.cpp:18592`），
而 OrderList 池的编号上限是 **64000**：

- `src\order_type.h:23` `struct OrderListIDTag : public PoolIDTraits<uint16_t, 64000, 0xFFFF> {};`
- `src\core\pool_type.hpp:119` `static constexpr size_t MAX_SIZE = Tindex::End().base();`
  （`GetNew()` 在 `index >= MAX_SIZE` 时直接 `PoolOutOfRangeError`）

⇒ `index.base() = 65256 >= 64000` **不可能是任何存活 OrderList 的编号**。
⇒ 客户端那条段行的 `rec->orders` 指向的是**已经 `free()` 掉的内存**，
`->index` 读到的是被复用/残留的字节（服务端读到 93 只说明它那块已释放内存
恰好还留着旧值 92 —— `free()` 不清零）。

这正是"desync"的直接来源：`R3RUpdateStateChecksum()` 对
`rec->orders` / `v->r3r_follow_orders` / `v->orders_backup` / `v->r3r_pool_orders`
**无条件 `->index.base()`**（`src\train_cmd.cpp:18404-18406`、`:18418`、
`:18569-18571`、`:18592`）。两个进程的堆内容不同（客户端是后加入的、分配历史不同），
把"同一个悬空指针的两种残留字节"掺进校验和 ⇒ **凭空报一次 desync 并把客户端踢掉**。

判据链上还有一个旁证：日志 1 客户端最后一条命令在帧 `000161CA`
（`desync-server-20261128T193504Z.log:893`），失配帧是 `00016570`，中间 **900+ 帧没有任何命令**
⇒ 分叉不是命令触发的，而是纯模拟过程里某个"读已释放内存"的时刻被校验和撞上。

## 三、根因：段行 / 调度池挂起指针不在订单表的生命周期视野内

`OrderList::FreeChain()`（`src\order_cmd.cpp:675`）在 `keep_orderlist == false`
且没有任何**车辆**再引用时 `delete this`（`:741`）。它用来判断"还有人用吗"的
`R3RFindOrderListReferrer()`（`:651`）只扫三类车辆指针：

```cpp
if (w->orders == ol || w->orders_backup == ol) return w;      // 真主人
if (follower == nullptr && w->r3r_follow_orders == ol) ...    // 跟随者
```

**它不扫**：

1. `R3RSegmentRecord::orders`（`src\couple_group.h:562`，段身份表里"该段自己的日程"）。
   而 `R3RSyncSegmentTraits()`（`src\train_cmd.cpp:6515`）每个提交点都会写
   `row->orders = ctrl->GetEffectiveOrders()`，于是"某段自己的表"很可能**只剩这一行**在指。
2. `Vehicle::r3r_pool_orders`（第 429 轮新增的"池层挂起表"，`src\vehicle_base.h`）。

于是出现这样的序列（确定性，两端都会发生）：

1. 某张表 L 的最后一批车辆离手 → `FreeChain(false)` → 看不到段行 → `delete this`；
2. 段行 `row->orders` 变成悬空指针（内容不再可信）；
3. `R3RUpdateStateChecksum()` 每 tick 读它 ⇒ 两端堆残留不同 ⇒ 假 desync。

`Save_R3SG()`（`src\sl\couple_group_sl.cpp:344`）早就在**存档时**做"死指针清空"
（KI-647），但那只是把问题挪到"存档那一刻"；运行期每 tick 的校验和没有这层保护。

## 四、第二个真实缺陷：目的地引用计数表的重建口径与增量口径不一致

`IntialiseOrderDestinationRefcountMap()`（`src\order_cmd.cpp:89`）是这样重建的：

```cpp
for (const Vehicle *v : Vehicle::IterateFrontOnly()) {
    if (v != v->FirstShared()) continue;
    for (const Order *order : v->Orders()) { ... 计数 ... }
}
```

而 `Vehicle::Orders()` 走的是 `GetEffectiveOrders()`（`src\vehicle_base.h:1409`），
即"实际在跑的表"（含 `r3r_follow_orders`）。增量口径（`RegisterOrderDestination` /
`UnregisterOrderDestination`，`:608`/`:731`/`:913`/`:942`/`:4590`）却是**按表**计一次的：

- 跟随者 F 跑 L、主人 O 也跑 L ⇒ 重建把 L 的每条订单**数两遍**，增量只有一遍 ⇒ `重建 > 增量`；
- `orders_backup` 里的停放表由 `OrderList::Create(..., d)`（`src\couple_group.cpp:1346`）
  构造，`Initialize(d)` 已经登记过；重建只数 `GetEffectiveOrders()`，**数不到停放表**
  ⇒ `增量 > 重建`；
- 只被段行指着的表（见第三节）同样登记过、重建数不到。

两种方向都出现了，所以 `CheckCaches` 在两端、在每一次 desync 报告里都会喊
`Order destination refcount map mismatch`。它至少把**唯一的诊断信息位**污染掉了：
真正的分叉被这句误导性的提示盖住。更糟的是它会让服务端与中途加入客户端的表
**不是同一张**（服务端靠增量累积、客户端读档重建），见 §10。

## 五、修法（本轮落地，三处，只改 `.cpp`）

### R-536-A：表被销毁时摘掉所有 R3R 侧引用

- `src\couple_group.cpp` 新增 `void R3RForgetOrderList(const OrderList *ol)`：
  把 `_r3r_segments` 里 `orders == ol` 的行置空；把车辆上的
  `orders_backup / r3r_follow_orders / r3r_pool_orders` 指向它的摘掉
  （跟随指针摘掉时同步清 `r3r_follow_owner / r3r_follow_pool / r3r_orders_borrowed`，
  与 `Save_R3VP()` 的处理同构）。
- `src\order_cmd.cpp` 的 `OrderList::FreeChain()` 在 `delete this` **之前**调用它
  （`if (!CleaningPool())`）。声明只写在 `order_cmd.cpp` 里，不动任何 `.h`。
- 语义选择：**清引用**而不是"让行继续持有表"。理由与 KI-647 相同 —— 只被段行指着的表
  已经没有任何车辆在跑，日程本来就不可恢复；留着它只会让 `first_shared` 永远指着一台
  可能已回收的车，风险更大。

### R-536-B：校验和 / 摘要只取"存活表"的编号

- `src\train_cmd.cpp` 新增 `R3RCollectLiveOrderLists()` + `R3ROrderListIndexOrZero()`：
  每次调用先按索引收集一次池内存活表（升序），再用 `binary_search` 判存活，
  只有存活才取 `index.base()`；已死指针一律记 0。
- `R3RUpdateStateChecksum()` 与 `R3RWriteDesyncSummary()` 全部改用它。
- 这不是"掩盖分叉"：一端存活（编号 93）另一端已死（0）仍然算不同，真分叉照报；
  只有"两端都已经死了、只剩堆残留字节不同"这种**非状态**差异被忽略。

### R-536-C：引用计数表重建改成"按表"

- `src\order_cmd.cpp` 的 `IntialiseOrderDestinationRefcountMap()` 改为遍历
  `OrderList::Iterate()`：跳过 `GetFirstSharedVehicle() == nullptr` 的无主排程
  （它们从未登记，见 `OrderList::Initialize(nullptr)` 的注释），其余每张表用
  `first_shared` 的 `owner/type` 计一次 —— 与 `RegisterOrderDestination()` 的口径逐字一致。

## 六、复测判据

1. **不再有"假 desync"**：同样的联机玩法跑同样时长，`Documents\OpenTTD` 里不再出现
   新的 `desync-*.log`；若真的分叉，日志应仍然产出（R-536-B 只过滤"两端都死"的值）。
2. **段行编号永远可解释**：新日志的 `R3R state:` 段里，任何 `seg id=… orders=N`
   必须满足 `N == 0 || N <= 64000`；出现 `orders=65257` 这种超界值即 R-536-B 没生效。
3. **CheckCaches 不再喊 refcount mismatch**：新 desync 报告（或人为制造的
   inconsistency 报告）里不应再出现 `Order destination refcount map mismatch`；
   若仍出现，说明还有第三条登记/注销不对齐的路径。
4. **日程不丢**：耦合/解挂/车库拖拽后段行仍然带表；只有当表真的无人持有时才归 0。

## 七、未确认项（登记，勿当结论）

- U-536-1：日志 2/3 的 `veh=17 borrowed=1 fol=3 own=20` 与另一端的 `borrowed=0`
  之差，可能是"两端各晚 6 帧写报告"造成的正常过渡（客户端报告 `00018FE0`/`00019E90`，
  服务端 `00018FE6`/`00019E96`）。本轮**没有**把它当作独立缺陷。
- U-536-2：日志 1 的 `orders=65257` 究竟是"两端都悬空、堆残留不同"还是"仅客户端销毁了表"，
  现有日志无法区分（没有堆快照）。R-536-B 对两种情形都安全。
- U-536-3：`r3r_pool_orders` 是否真的出现过悬空，日志里 `pool=0` 全部为空，本轮按同族处理。
- U-536-4：`OrderList::FreeChain()` 的 `keep_orderlist == true` 分支（保留空壳）不摘引用 ——
  空壳仍存活，指针有效，属于设计内行为，未改。

## 八、构建与自证

- 改动面：`src\order_cmd.cpp`（重建口径 + FreeChain 挂钩 + 前置声明）、
  `src\couple_group.cpp`（`R3RForgetOrderList`）、`src\train_cmd.cpp`（存活校验）。
  **未触碰任何 `src\*.h`** ⇒ 增量编译安全（护栏判 incremental is safe）。
- 构建：沙箱内 `vcvars64.bat` 仍被拦（`reg.exe`），按既有口径手动设
  `INCLUDE/LIB/PATH` 后直调 ninja：
  `[4/7] couple_group.cpp.obj` → `[5/7] order_cmd.cpp.obj` → `[6/7] train_cmd.cpp.obj`
  → `[7/7] Linking CXX executable openttd.exe`，`RC=0`；
  日志里 `warning C` / `error C` 计数 **0**。
- 时间戳：三个 `.cpp` 02:43 → 三个 `.obj` 02:45 → `build\openttd.exe` **02:46**
  （53 268 480 B），晚于源码。
- `ReadLints`：三个文件 0 条。
- **git**（本轮由玩家要求「提交以确保可回退」）：
  | 项 | 值 |
  | --- | --- |
  | 分支 | `feature/decouple`（沿用既有） |
  | 提交 1 | `d6012cdf79` R3R: stop destroyed order lists from leaving dangling R3R references (round 536)（5 文件） |
  | 提交 2 | `ef91868895` docs: record the round 532 decouple-before-loading memo（1 文件，补交上一轮遗留备忘） |
  | 版本标签 | `R3R-v1.0.8`（annotated，指向 `ef91868895`，即发行二进制所用的提交） |
  | push | **未执行**（沿用既有口径：玩家确认后再推） |


## 九、运行期对照（旧构建 / 新构建，同一份 desync 存档）—— 未能完成

计划：用 `build-release\openttd.exe`（2026-11-30，`f264b614b0`，KI-721 之前的重建口径）
与 `build\openttd.exe`（本轮）分别以 `-D -d desync=1 -g <desync.sav>` 跑同一份存档，
让 `CheckCaches()` 的周期模式（每 500 state tick）把
`Order destination refcount map mismatch` 打到 `save\autosave\commands-out.log`，
做 A/B 对照。

结果：**卡在读档后的暂停**，两次都无法进入状态循环。

- 实测日志（`build\save\autosave\commands-out.log`，`-c` 指向临时配置，个人目录随之落在 `build\`）：
  ```
  [2026-12-02 02:59:39] load: ...\desync-server-20261128T193504Z.sav
  [2026-12-02 02:59:42] cmd: date{000b5026; 1b; 00}; company: ff; ... cmd: 055; <0100> (CmdPause)
  ```
  即**存档自带的暂停状态被恢复**（desync 存档是服务端踢人后写的，那时服务端已暂停），
  `CheckCaches()` 的周期模式依赖 `_state_ticks` 前进，暂停后永不触发。
- 已排除的两个猜测：①`min_active_clients`（临时配置里改成 0 仍暂停，且日志里没有
  "游戏暂停 (玩家数)" 那条 msg）；②`pause_on_newgame`（改成 false 仍暂停）。
- 放弃原因：无头模式下拿不到控制台（dedicated 的 stdin 是真实控制台句柄，管道输入无效），
  无法 `unpause`；为一次对照去改存档二进制或开 GUI 窗口都不划算。
- **替代验证**：编译通过（`RC=0`、0 warning/0 error、三个 obj 与 exe 时间戳晚于源码）+
  `ReadLints` 0 条 + 代码级复核（§3 §4 的调用链全部对得上）。
  运行期 A/B 留给玩家在实机上确认，判据见 §六。

## 十、为什么 KI-721 不只是"日志难看"

`_order_destination_refcount_map` 不是纯装饰：`HasStationInUse()`
（`src\station_cmd.cpp:4233`，被 `waypoint_cmd.cpp:584` 的拆浮标路径使用）与站台窗口的
"多少车订了这里"都读它。

- 服务端：这张表从开局起靠增量维护，带着全部历史偏差；
- 中途加入的客户端：读档时由 `IntialiseOrderDestinationRefcountMap()` **重建**。
  旧口径（按车辆有效表）漏掉停放表 / 只被段行指着的表，多算跟随表 ⇒ 两端的表
  **不是同一张**，同一个站台/浮标在两端可能得到不同的"是否被使用"。
  若玩家此时拆浮标，一端允许、一端拒绝 ⇒ 又是一次 desync。
  这是本轮修 KI-721 的第二个理由（第一个是它把 desync 报告的唯一诊断位污染掉）。
  该路径在本局是否真的被踩到，日志无法证明，登记为 U-536-5。

## 十一、未确认项（补充）

- U-536-5：`HasStationInUse()` 因两端表不同而分叉是否在 2026-11-28 的三次 desync 中真实发生，
  现有日志无法判定（没有浮标拆除命令的记录）。KI-721 的修复对这条路径是**必要**的，
  但它是否就是那三次的分叉点，未证。


## 十二、发行版编译与打包（R3R-v1.0.8）

- **构建树**：`build-release\`（RelWithDebInfo，`R3R_PROBES_DEFAULT=0`）。
  本次为**全量**（335 步）：上一版 `build-release` 停在 2026-11-30 的
  `f264b614b0`，之后有第 535 轮的 `dceb999381`（挂接预留收尾）与本轮三处改动。
- **环境**：沙箱内 `vcvars64.bat` 仍被拦（`reg.exe`），按既有口径手动设
  `INCLUDE` / `LIB` / `PATH` 后直调
  `ninja -C build-release -j 4 openttd`。
- **结果**：`[335/335] Linking CXX executable openttd.exe`，`RC=0`；
  日志（`build\_r3r_release_build.log`）里 `warning C` / `error C` 计数 **0**。
- **产物**：`build-release\openttd.exe` **2026-12-02 03:28:56**，**23 950 336 B**
  （上一版 2026-11-30 为 23 941 632 B；v1.0.7 的 30 500 864 B 是探针剥离前的体积）。
  SHA-256（exe）= `88971c1699d371a9c968e18e604e7a985054b120f4c38a02b4f3c96e1474ce08`。
- **版本串自证**（`build-release\generated\rev.cpp`）：
  `_openttd_revision[] = "R3R-v1.0.8"`、`_openttd_release_version[] = "0.73.5"`、
  `_openttd_revision_tagged = 1`、`_openttd_revision_modified = 0`、
  `_openttd_revision_hash = "ef918688958dbf7d1de212aa26ac7860b0cd068c"`（= 标签提交）。
  运行时自证：`openttd.exe -D` 首行 `Starting dedicated server, version R3R-v1.0.8`。
- **探针已剥离**（exe 字面量计数）：`R3R_debug.log` 0、`CPL-SCAN` 0、`FOLDCHK` 0、
  `LOCO-MOVE` 0；`R3R state:` 1（第 526 轮的 desync 摘要，属于发行版应有的诊断）。
- **打包**：`R3R-v1.0.8-win64-2026-12-02.zip`

  | 项 | 值 |
  | --- | --- |
  | 大小 | **17 402 633 B** |
  | SHA-256 | `33ddccb2923a507d788f79bc5a1be3cc95299de7dfb04ae0bed0b77c0f6c9621` |
  | 条目 | **142**（与 v1.0.7 包**逐条同名、同序**，已用 `namelist()` 全等比对） |
  | 顶层目录 | `R3R-OpenTTD-0.73.5-win64\` |
  | 完整性 | `ZipFile.testzip()` = `None` |
  | 与旧包唯一差异 | `openttd.exe`：30 500 864 B → **23 950 336 B**（时间戳 2026-12-02 03:28:56） |

  打包方式沿用既有口径：**以 v1.0.7 包为基底**逐条复制，只替换 `openttd.exe`，
  从而保留玩家自己放进包里的 `R3R教程.pptx`、`lang/`、`scripts/` 等与上一版逐字一致。
  旧包已备份为 `build-release\R3R-v1.0.7-win64-2026-11-27.prev.zip`。

## 十三、提交后状态

- 标签 `R3R-v1.0.8` 固定在 `ef91868895`（= 发行二进制的 `_openttd_revision_hash`），
  本文件与 KI 条目的数字回填发生在其**之后**，按既有口径**不再移动标签**。
  因此当前 HEAD 是 `R3R-v1.0.8` 之后的一个 docs 提交：若再编一次（不带新标签），
  `git describe` 会给出 `R3R-v1.0.8-1-g…`，这是正常现象，不要据此认为版本号错了。
- 内测树 `build\openttd.exe` 本轮**未重编**（源码在 commit 前已编过，字节同源）；
  它带的是内测版版本串，与发行包无关。
- 未做：`git push`（含 tag）、GitHub release 资产替换，等玩家确认。

## 十四、打包事故与修正（语言包版本不匹配）

- **玩家报告（原话）**：「我注意到发行版的exe点开还是会跳"no available language packs(invalid versions?)"，你会不会是用的新版的exe和旧版的lang文件？」
  ⇒ **判断完全正确，是我的打包错误。**
- **机制**：`LanguagePackHeader::IsValid()`（`src\strings.cpp:2602`）要求
  `.lng` 头里的 `version` 严格等于编译进 exe 的 `LANGUAGE_PACK_VERSION`
  （该常量由 `src\strgen\strgen.cpp:378` 写入 `generated\table\strings.h`，
  取值为字符串表数据的哈希）。不等即整份语言包被丢弃；全部丢弃后
  `InitializeLanguagePacks()`（`src\strings.cpp:2847`）走
  `UserError("No available language packs (invalid versions?)")` ⇒ `_exit(1)`。
- **为什么版本变了**：`src\lang\english.txt` 最近一次改动是第 535 轮的
  `dceb999381`（"let a couple reservation end next to its own waiting consist"），
  字符串表哈希随之从 `0x1B9ECBB6`（v1.0.7 时期）变成 **`0x35CE8996`**。
  v1.0.7 包里那 66 个 `.lng` 是 `0x1B9ECBB6`，与新 exe 不匹配。
- **我错在哪**：打包沿用"以旧包为基底、只换 openttd.exe"的口径，而这条口径的
  前提是"其余文件与本次构建逐字一致"——对 `lang/` 不成立。**v1.0.7 的 lang 对
  v1.0.7 的 exe 是对的，对本轮 exe 就是错的。**
- **修正**：把包内 `lang\*.lng` 全部替换为本次构建产物
  `build-release\lang\*.lng`（66 个，`%08X` 版本全部为 `0x35CE8996`）。
  文件名集合与包内完全一致（66↔66，无增减），`baseset\` 经 sha256 逐文件比对与
  `build-release\baseset\` **完全相同**（23/23），无需处理。
- **验证（两条独立证据）**：
  1. **静态判据**：按 `IsValid()` 的逻辑（ident `0x474E414C` + version）扫描——
     新包 66/66 通过，旧包 66/66 被拒。
  2. **运行对照**：把两个包各解压到独立目录，用独立配置目录跑
     `openttd.exe -D -c <临时cfg>`——新包正常运行（15 秒后被我 `timeout` 杀掉，
     rc=124，输出停在 `Starting dedicated server, version R3R-v1.0.8`）；
     旧包在打印同一行后**立即 `_exit(1)`**（rc=1，两次复现），
     正是 `UserError()` 的路径（`src\openttd.cpp:167`，GUI 下弹的即是那句话）。
- **包信息（修正后）**：
  | 项 | 值 |
  | --- | --- |
  | 文件 | `R3R-v1.0.8-win64-2026-12-02.zip` |
  | 大小 | **17 402 002 B** |
  | SHA-256 | `c3567a6380e1d65a311d9d8199406ada4fca1646cd1fe73f0151df6b5295f892` |
  | 条目 | 142（`testzip()` = None） |
  | 顶层目录 | `OpenTTD-R3R-v1.0.8\`（磁盘上的包在 03:33 被重命名过，本轮按现状保留） |
  | exe | 未变，`88971c1699…` / 23 950 336 B |
  | 错版备份 | `build-release\R3R-v1.0.8-win64-2026-12-02.stale-lang.zip`（17 406 121 B） |
- **不受影响的部分**：`openttd.exe` 一个字节没动 ⇒ 标签 `R3R-v1.0.8` 与二进制的对应
  关系仍然成立，**不需要重编、不需要移动标签**。
- **教训（写进流程）**：以旧包为基底重打包时，凡"由构建生成的资源"都必须从本次
  构建树取，不能沿用旧包——目前确认属于这一类的是 `lang\*.lng` 与 `baseset\` 下的
  生成物（本局 baseset 恰好一致，但下次不一定）。只读的手写资源（`README.md`、
  `changelog.md`、`scripts\`、玩家自备的 `R3R教程.pptx`）才可以沿用。
