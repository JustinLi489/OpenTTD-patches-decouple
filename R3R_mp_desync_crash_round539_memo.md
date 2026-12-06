# R3R 联机崩溃 + 不同步 取证备忘（第 539 轮，2026-12-06）

> 本文件是本轮唯一可信状态载体。对话只是过程；结论以本文件 + `R3R_KNOWN_ISSUES.md` 为准。
> 时间：本机为 UTC+8；日志内时间戳均为 UTC，下文两者都标注。

## 一、输入文件

玩家报告：「今天执行联机测试的时候，产出了一些不同步日志和崩溃日志」。

| 文件（`%USERPROFILE%\Documents\OpenTTD\`） | 本机 mtime | 大小 | 内容 |
|---|---|---|---|
| `crash-20261206T043321Z.log` | 12:33 | 73,228 B | 崩溃 1（UTC 04:33:21） |
| `crash-20261206T043321Z.sav` | 12:33 | 10,088,288 B | 急存档（崩溃前） |
| `crash-20261206T104240Z.log` | 18:42 | 28,627 B | 崩溃 2（UTC 10:42:40） |
| `crash-20261206T104240Z.sav` | 18:43 | 10,083,432 B | 急存档（崩溃前 1 tick） |
| `crash.dmp` | 18:42 | 3,277,761 B | 崩溃 2 转储 |
| `desync-server-20261206T015835Z.log` | 09:58 | 144,646 B / 1359 行 | 不同步（含服务端 + 客户端两份报告） |

共同版本：`R3R-v1.0.9`，Build date `Dec 6 2026 01:16:16`，
`Defines: ... R3R_PROBES_DEFAULT=0 R3R_PROBES=1`（Release 包，探针默认关）。

---

## 二、崩溃（两份，同一根因假设）

### 2.1 现场

两份日志的崩溃点、故障指令、寄存器形态**完全一致**：

- Exception `C0000005`，Fault type `0 (read)`，`Message: <none>`。
- 栈顶：
  - `[00] IsSafeWaitingPosition + 40 (src\pbs.cpp:2571)`
  - `[01] ChooseTrainTrack + 4785 (src\train_cmd.cpp:17045)`
  - `[02] TryLongReserveChooseTrainTrack + 1458 (src\train_cmd.cpp:16060)`
  - `[03] TryLongReserveChooseTrainTrackFromReservationEnd + 276 (src\train_cmd.cpp:16079)`
  - `[04] R3RTryPathReserveCore + 1898 (src\train_cmd.cpp:18047)`
  - `[05a] TrainLocoHandler + 2692 (src\train_cmd.cpp:22857)` — 崩溃 2
  - `[05b] R3REnsureCouplePair + 1888 (src\train_cmd.cpp:13193)` — 崩溃 1（再上溯 `TrainLocoHandler + 1745` :22574）
- `Within context`（两份相同）：
  `veh: 194: (Train 26 (ZHS_琴澳线_区间普通1 03), ... trk: 0x02, [tile: 33DF12B (4395 x 6639), type: 50 (Station), ...])`
- 崩溃 2 另有 `Last sync record type: VEH_EFFECT`；崩溃 2 的游戏是联机客户端
  （栈里有 `NetworkGameLoop`），崩溃 1 是本地/单机 GameLoop。

### 2.2 寄存器级判读（关键）

故障地址 = `0000014300005038`；`RSI = 0000014300005040`；
`RBX = 00000000FFFFFFFF`；`RDI = 00000000033E712A`。

RIP 处机器码 `0F B6 3C DE` = `movzx edi, byte ptr [rsi + rbx*8]`。
以 `rbx = 0xFFFFFFFF = -1` 代入：`rsi - 8 = 0x...5038`，**与故障地址逐位吻合**。

⇒ 代码取的是 `_m[0xFFFFFFFF]`，即 **`tile == INVALID_TILE` 被传进 `IsSafeWaitingPosition()`**，
`IsRailDepotTile(tile)` → `GetTileType(tile)` → `_m[tile].type` 读到 `_m` 数组首元素前 8 字节。
`pbs.cpp:2571` 正是函数第一条语句 `if (IsRailDepotTile(tile)) return true;`。

结论：不是野指针、不是 UAF，是**调用方把 INVALID_TILE 当有效格传入**。

### 2.3 代码根因（已定位到行）

`ChooseTrainTrack()` 内 `res_dest` 的三条出口：

1. `train_cmd.cpp:16420`：`ExtendTrainReservation()` 返回 `INVALID_TILE` 时，
   非车库挂接订单会因 `r3r_couple_stuck_retry` 为真而**不返回**，继续走挂接寻路
   （KI-457 的有意放行）。
2. `train_cmd.cpp:16996`：

```cpp
if (res_dest.tile == INVALID_TILE && (!consist->current_order.IsType(OT_GOTO_COUPLE) || r3r_couple_depot)) {
    /* Try to find any safe destination. */
    ...
}
```

   该守卫在 **`OT_GOTO_COUPLE` 且非车库挂接** 时恒假：
   既不进兜底、**也不返回**，直接下落到 `:17033 check_destination_seen()` / `:17045`。
3. `train_cmd.cpp:17045`：

```cpp
while (!IsSafeWaitingPosition(consist, res_dest.tile, res_dest.trackdir, true, _settings_game.pf.forbid_90_deg)) {
```

   `res_dest.tile == INVALID_TILE` 时第一次求值即崩。

嵌套关系（对应栈 [02][03]）：`:17179` 在预留延伸循环体里调用
`TryLongReserveChooseTrainTrack()` → `:16060` 又**递归**调用 `ChooseTrainTrack()`。
内层调用重新执行 `ExtendTrainReservation()`，挂接订单拿到 `INVALID_TILE`、挂接寻路又未成功，
于是再次落到 `:17045`。崩溃 1 的入口 `R3REnsureCouplePair` 也是同一函数的另一调用者
（`:13193 → R3RTryPathReserveCore :18044/:18047`），与崩溃 2 共用这条路径。

### 2.4 修法（待落地）

最小修法：在 `:17031`（`check_destination_seen(res_dest.tile)` 之前）补一条硬守卫：

```cpp
if (res_dest.tile == INVALID_TILE) return { best_track, result_flags };
```

- 对非车库挂接：等价于 R-535-A 注释里写的「落到函数末尾返回挂接分支给出的 best_track」，
  **语义不变**，只是把"漏掉的返回"补上。
- 对普通订单 / 车库挂接：`:16996` 的兜底已经执行完，`res_dest` 仍无效时同样应返回，
  不应进入安全位延伸循环。行为等价，只是不再崩。
- 不建议只改 `IsSafeWaitingPosition()` 加 `if (tile == INVALID_TILE) return false;`：
  那会让循环在无效格上反复 `TileAddByDiagDir(INVALID_TILE, ...)` 继续算，
  把崩溃换成未知行为。调用点守卫才是根位置。

### 2.5 复现与验证路径

- 崩溃 2 的急存档 `crash-20261206T104240Z.sav` 生成于崩溃前 1 state tick，
  日志写明 `Game loaded at: 1921-06-18 (45, 12), (1 state ticks ago)`：
  **载入该存档再跑 1 tick 应可确定复现**。
- 修完后的判据：同一存档跑过该 tick 不再崩；`build\openttd.exe` 更新；
  日志里不再出现 `IsSafeWaitingPosition` 栈帧。

### 2.6 疑点（REG-539-A，待验证）

- 崩溃 1（R3REnsureCouplePair → TryPathReserveCore）与崩溃 2（TrainLocoHandler 直呼）同点同车，
  但相隔 6 小时、两个不同会话。说明这不是一次偶发：**只要挂接订单 + `res_dest` 无效 + 挂接寻路失败**
  就会必崩。为什么前几版没暴露 → 待查 `:16996` 守卫与 R-535-A 的引入时间（怀疑是该改动把
  "无效就进兜底"改成"挂接不吃兜底"时漏了 return）。

---

## 三、不同步（09:58 本机 / 01:58 UTC）

### 3.1 报告结构

单个文件里依次是：

- `*** OpenTTD Multiplayer Server Desync Report ***`（行 1–813）
  - `Desync subframe mismatch: 00011E37, FRAME_DONE, state checksum`（行 4）
  - `Client #3, "冻鱼"`（行 53），加入于 `frame: 00010664`
  - 命令日志 256 条 / 特殊事件 0 条 / gamelog
  - `R3R state:`（行 651 起）
- `*** OpenTTD Multiplayer Client Desync Report ***`（行 815–1359）
  - `Flags: S`（行 818）
  - 游戏时间 `1920-08-28 (28, 7) 00011E54`；`Game loaded at ... 2026-12-06 01:55:55`
    （5862 state ticks ago）；`Last sync at 00011DF0`
  - `Graphics set: OpenGFX (7393)`（服务端是 `OpenGFX (7938)`）、
    `Music set: Radio Monochrome Volume 1. (0.0.6)`
  - `R3R state:`（行 1207 起）

### 3.2 两份 R3R 转储逐行 diff（已做）

命令：`sed -n '651,771p'` vs `sed -n '1207,1317p'` 后 `diff`。差异只有三类：

1. **服务端多 10 行 `depot-edit in/out` 轨迹**（head=33 / 0 / 606 / 60 那几组），
   客户端没有；两端从 `depot-edit in head=60 ...` 起的尾部完全一致。
2. `veh=218`：服务端 `tile=53604691`，客户端 `tile=53604692`（差 1 = 同排 x+1）。
3. `veh=345`：服务端 `tile=53309828`，客户端 `tile=53318020`（差 8192 = 同一 x 的 y+1）。

其余全部字段（`pri/seg/ct/cr/fol/bak/bkr/bki/bkt/pool/own/grp/num/borrowed/ol/eff/ord/dest/real/impl/tt/spd`、
`seg id=1..7`、`session` 计数、`seam/wait_heals/couple_enter/pair_*` 明细）**逐字相同**。
`pri!=1: 268:2` 两端也相同。

### 3.3 判读

- 两份转储**不是同一帧**：服务端检测帧 `0x11E37`，客户端报告帧 `0x11E54`（相差 29 帧）。
  因此 veh=218/345 的 1 格差异**可能只是采样时刻不同**（两者 `spd=100`，都在跑），
  **不能直接当作分叉证据**。这一点必须写清楚，避免重复第 538 轮"用失配后的存档推断分叉过程"的误判。
- 唯一结构上不同的 `depot-edit` 轨迹：需要确认它是**每条命令两端都会写**的轨迹，
  还是只写在"本地发起方"。见 3.4 的待取证项；若两端都应写，则说明客户端少执行了
  若干次车库编辑（或轨迹被裁剪），这才是真线索。
- R3R 状态本身（优先级、段表、订单索引、借用态）两端一致 ⇒ 本次不同步**不是**
  KI-736/737/738/741/744/751/752/754/755/756 那一族"R3R 状态分叉"的直接复发。

### 3.4 待取证 / 待确认

- **U-539-1**：`depot-edit in/out head=` 是谁写的、写在哪一层（`CmdMoveRailVehicle` 内？
  GUI 层？），以及是否两端都写。定位方法：`grep -n "depot-edit"` 于 `src/`。
- **U-539-2**：客户端 `Graphics set: OpenGFX (7393)` 与服务端 `(7938)` 不同。
  基础图形集版本差不参与 state checksum，但会影响 NewGRF 检查/缓存；需确认客户端是否
  混用了旧版 baseset（也可能只是本地配置不同，与联机无关）。
- **U-539-3**：客户端 `Game loaded at ... 01:55:55`（中途加入，5862 tick 前）而服务端
  01:25:32 开局。分叉发生在"客户端加入后的 6099 帧内"，应优先查**中途加入路径**
  （`R3R` 的读档/重同步：`R3RSyncChainAfterDepotEdit`、`R3RFixupAfterLoad`、
  `couple_group_sl` 的 R3VP 字段）是否在客户端漏做。
- **U-539-4**：需要客户端侧的 `desync-client-*.sav`（本次目录里没有当天文件）；
  若客户端是远端玩家，需请其提供 `Documents\OpenTTD\desync-client-20261206T0158*.sav/.log`。
- **U-539-5**：两份崩溃与不同步是否同源？崩溃车 194 在 4395,6639；不同步涉 218/345。
  目前**没有证据**把它们并案，按两条独立 KI 记录。

---

## 四、本轮待办

1. [ ] 落地 2.4 的 `:17031` 守卫（只改 `src\train_cmd.cpp`，不碰 `.h`）。
2. [ ] 用 `crash-20261206T104240Z.sav` 复现并验证修复。
3. [ ] 查 `depot-edit` 轨迹的写入层（U-539-1），决定不同步是否继续深挖。
4. [ ] 向玩家索取客户端 desync 存档/日志（U-539-4）。
5. [ ] 结论回填 `R3R_KNOWN_ISSUES.md`（KI-757 崩溃 / KI-758 不同步）。


---

## 五、修复落地与 A/B 复现尝试（负结果，2026-12-06 19:16）

### 5.1 代码

`src\train_cmd.cpp:17051`（`check_destination_seen()` 之前）：

```cpp
if (res_dest.tile == INVALID_TILE) return { best_track, result_flags };
```

附带完整注释块（引用两份崩溃日志、寄存器证据、`:16996` 守卫、`:16420` KI-457 放行、
`:17179 → :16060` 递归入口）。未碰任何 `.h`。

### 5.2 构建

- `R3R_fullbuild.cmd inc` 本次**失败**：`EXIT_CODE=1`，报
  `ottdres.rc(13): C1083 无法打开 windows.h` 与 `yvals.h(22): C1083 无法打开 crtdbg.h`
  ⇒ 已知的 vcvars64 失效（沙箱拦 `reg.exe`，`INCLUDE/LIB` 没设上）。
- 改用手工环境直接调 ninja（未新建脚本）：

```
INCLUDE=C://Program Files (x86)\Windows Kits\10\Include\10.0.26100.0\{ucrt,um,shared,winrt};<MSVC>\include
LIB=C://Program Files (x86)\Windows Kits\10\Lib\10.0.26100.0\{ucrt\x64,um\x64};<MSVC>\lib\x64
PATH=<MSVC>\bin\Hostx64\x64;D://gcc new\mingw64\bin
ninja.exe -C build openttd.exe
```

- 结果：`[2/3] train_cmd.cpp.obj → [3/3] Linking`，`RC=0`；
  `build\openttd.exe` 19:16:53 / **53,368,320 B**；`read_lints` 0 条；
  修复版另存 `build\openttd_fixed_539.exe`（19:08:45 同尺寸）。
- 注意：`rev.cpp` 被重新生成，版本串为 `R3R-v1.0.9-1-g8b9da74b3-m`（内测树，属正常）。

### 5.3 A/B 复现（**失败：急存档不能复现**）

对 `crash-20261206T104240Z.sav`（崩溃前 1 state tick）做对照：

| 组 | 代码 | 运行方式 | 结果 |
|---|---|---|---|
| A | 临时 `if (false && ...)` 去掉守卫 | `openttd.exe -D -g <sav>` | 专用服务器窗口存活 ≥90 s，CPU 9 → 16.7 s，**不崩**，无新 crash 日志 |
| B | 恢复守卫 | 同上 45 s / 无窗口 null 驱动 45 s | 同样不崩 |

结论：**该急存档复现不了这次崩溃**。可能原因（待验证）：
1. 崩溃处理器写急存档时，状态已是"崩溃那一 tick 已部分推进"的形态，重放会走不同分支；
2. 崩溃依赖客户端网络上下文（崩溃 2 的栈里有 `NetworkGameLoop`，`Within context` 是客户端）；
3. 崩溃那次 tick 依赖未入档的瞬时态（如堆上表顺序、会话计数）。
⇒ **不要再拿这个存档反复尝试**（本次已耗 3 次构建/D 组运行）。真实复测只能靠联机实机。

---

## 六、不同步判读收窄（本轮结论）

1. `depot-edit` 轨迹差异**已解释**：`R3RTraceDepotEdit()` 是每端独立的内存环形缓冲（上限 64 行），
   只在命令执行时追加。客户端 `Game loaded ... 01:55:55` **中途加入**，服务端多出的 10 行是加入**之前**
   的车库编辑（head=33/0/606 那几组）⇒ 属正常，不是分叉证据。
2. 两份 R3R 转储**采样帧不同**（服务端报告帧 `0x11E37`，客户端报告帧 `0x11E54`），
   veh=218/345 的一格差同样**不能**作为分叉证据（两车 `spd=100`，正在跑）。
3. 因此本次 desync 的 R3R 摘要**没有可判读的差异**。要定位必须在同一帧比对：
   需要客户端（冻鱼）侧的 `desync-client-*.sav` / `.log`（本机目录里没有当天文件）。
4. 旁证待确认：客户端 `Graphics set: OpenGFX (7393)` vs 服务端 `(7938)`。
   基础图形集版本不进 state checksum，但可能是安装/打包差异，先记录不改判定。

**下一步（需玩家配合）**：向 冻鱼 索取 `%USERPROFILE%\Documents\OpenTTD\desync-client-20261206T0158*.sav`
与同名 `.log`；拿到后在同一台机器用同一 exe 分别载入两端存档，对比**同一帧**的 R3R 摘要。
