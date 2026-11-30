# R3R 发布准备：探针代码物理删除（第 531 轮，2026-11-30）

## §1 口径（玩家原话）

> 「关于挂接预留的问题可以暂时搁置，请你把源码提交git，确保当前进度的可回退性。然后物理删除探针代码，准备执行发行版的编译」

三步：①先提交、留回退点；②把探针从源码里**物理删除**（不是用宏隔离）；③为发行版编译做准备。
不做任何行为改动。

## §2 回退点

| 项 | 值 |
| --- | --- |
| 提交 | `18c74b7c63` R3R rounds 527-531: couple pathfinding converged to the native kernel |
| 标签 | **`r3r-pre-probe-strip-2026-11-30`** |
| 内容 | 第 527–531 轮全部行为改动 + `CPL-PICK` / `CPL-PICK-BEST` / `CPL-TGT` 探针 + 8 份备忘 |

⇒ 任何一步都可以 `git checkout r3r-pre-probe-strip-2026-11-30 -- src/` 原样取回。

## §3 删除结果

| 项目 | 结果 |
| --- | --- |
| 改动文件 | 4 个：`train_cmd.cpp`、`yapf_rail.cpp`、`yapf_destrail.hpp`、`couple_group.cpp` |
| 行数 | **−710 行**（+16 行为注释订正与结构简化） |
| 探针符号残留 | `R3RProbe* / R3RDbgWrite / R3RFopenDbg / R3RDbgOn / R3RDbgEdge / R3RPerf* / R3R_PROBE* / R3REDGE` 全局 **0** |
| 日志写盘 | `fopen` / `fprintf` 在这 4 个文件中 **0** 处 |
| 探针专用头文件 | `src/r3r_perf.h`、`src/r3r_resv_probes.h` 早前已不存在 |
| 探针专用 include | `yapf_rail.cpp` 的 `<unordered_map>`（CPL-TGT 去重）、`<cstdlib>`（`R3R_DBG`）、`train_cmd.cpp` 的 `<filesystem>`（日志路径探测）已删 |
| 语法校验 | `cl /Zs`（只做语义分析，不生成代码）：`train_cmd.cpp` **EXIT=0、0 error**；`yapf_rail.cpp`（含 `yapf_destrail.hpp`）**EXIT=0、0 error** |
| exe | **未重编**（按玩家口径，发行版由玩家执行） |

## §4 删除内容逐项

1. **整体删除的 13 个探针函数**（全在 `train_cmd.cpp`）：`R3RProbeLogPath`、`R3RProbeWrite`、`R3RProbeBanner`、`R3RProbeGate`、`R3RProbeOpenFile`、`R3RProbeMeetStage`、`R3RProbeCoupleEnter`、`R3RProbeMeet`、`R3RProbeMeetCalc`、`R3RProbeSeg`、`R3RProbeCoupleResvEnd`、`R3RProbeCouplePick`、`R3RProbeCouplePickBest`。
2. **`yapf_rail.cpp` 的 `R3RProbeCoupleTarget`（CPL-TGT）** 与 `FindSafePositionOnSafePositionNodes()` 里**只为它服务的**第一趟遍历（`r3r_hit_meet` / `r3r_node_count` 计数循环）一并删除。
3. **`yapf_destrail.hpp` 的 5 条手写前向声明**（第 530 轮为绕开全量重编而写在头文件里）及其全部调用点。
4. **19 处 `R3RProbeGate` 调用**（stage=0…17 的入口/闸门追踪）。
5. **仅探针使用的局部变量**：`r3r_pick_resv`、`r3r_pick_own`（CPL-PICK 的"过滤前位图 / 归属位"）。
6. **8 处孤立探针注释块**（`R3R 探针（item 3）…`、`第 230 轮 / KI-339` 快照说明）——它们描述的代码早已不存在，留着会让人以为还有日志可看。
7. `couple_group.cpp` 里指向已删边沿标签的注释引用（`R3REDGE_COUPLEGATE`）。

## §5 保留项（是行为，不是探针）

| 项 | 为什么保留 |
| --- | --- |
| `r3r_resv_phase / r3r_resv_actor / R3RResvPhaseGuard` | 预留仲裁读 actor 决定争用格归谁，是真实状态 |
| `R3RCoupleScanResult` / `_r3r_couple_scan_state` / `_r3r_couple_skipped_tick` | 8 tick 空搜索节流的记账，`R3RCoupleSearchSkipped()` 靠它区分"跳过"与"没目标" |
| `R3RCheckChainFold / R3RCheckChainFoldedDirection` | "绝不提交折叠链"的判定 |
| `CMakeLists.txt` 的 `R3R_PROBES_DEFAULT` / `R3R_PROBES` 块 | `R3R_release_build.cmd` 的 [5c]/[5d] 硬闸门用 `findstr` 检查 `build-release\build.ninja` 必须含这两个 define，删掉会让发布脚本自锁。现在源码里已无 `#if R3R_PROBES`，二者成为惰性宏 |
| 注释里的 `build\R3R_debug.log:NNN` 现场引用 | 它们是**为什么这么写**的证据（例如 KI-718 的 96/96 `nl=1`），删掉会让后续轮次重新踩同一坑 |

## §6 脚本化删除踩到的两个坑（记录备查）

1. **按行号批量删除必须"从下往上"**。第一次执行时编辑表里 21003（下界）排在 21012（上界）之前，先删小行号把后面的行整体上移，结果删错了 4 行、且真正要删的那一行留下。发现方式=删完立刻 `grep R3RProbe`，仍有 1 条命中。已改为 `sorted(edits, key=lambda e: -e[0])` 重跑。
2. **`if (owned) { 探针赋值; } else { 行为; }` 不能机械删行**。把探针赋值删掉后剩下 `if (owned) { } else { 行为 }`，我误改成 `if (!owned) { } else { 行为 }`，**逻辑被反转**（owned 为真时反而去清空 res_tracks）。已订正为 `if (!owned) { 行为 }`。这类"探针是 if 分支的唯一语句"的形态，必须整块重写而不是删行。
3. 文件行尾不统一：`train_cmd.cpp` 是 LF，`yapf_*` 是 CRLF。文本替换脚本必须先归一化再写回，否则匹配全 miss（本轮 `yapf_destrail.hpp` 第一次替换就因此全部落空）。

## §7 发行版编译（玩家执行）

源码已为发行版就绪。探针删除后内测树与发布树的源码**完全相同**，区别只在构建参数。
按既有工具：`R3R_release_build.cmd`（它会传 `-DR3R_PROBES_DEFAULT=0`，并在链接后做硬闸门校验）。

自证建议：
```
findstr /m /c:"CPL-PICK" build-release\openttd.exe      # 应无输出
findstr /m /c:"R3R_debug.log" build-release\openttd.exe # 应无输出
```
