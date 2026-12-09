# R3R-v1.1.1 发行记录

日期：2026-12-09
标签：`R3R-v1.1.1` → `c3302ec5bc`
产物：`R3R-v1.1.1-win64-2026-12-09.zip`（16 367 071 B，142 条目）

## §1 本次发行包含的改动

相对 `R3R-v1.1.0`（`aed4342bd4`）：

| 提交 | 内容 |
|---|---|
| `846e32acd0` | 原生优先阀门 `R3R_PATHFINDING_NATIVE`；授权答案本、授权移动闭塞 |
| `2611ed5c6c` | **修复现象 2**：挂接试算（`dry_run`）不再执行几何回滚，从而不再清掉别人的位；等价分支接回原生；删除多余分叉 |
| `663e5db34c` | 文档（第 574~577 轮备忘与 KI） |
| `c3302ec5bc` | **删除探针代码** |

## §2 探针删除的范围（重要，供以后查证）

删掉的是第 570~577 轮调查期间**直接 `fopen("R3R_debug.log","a")`** 的那批探针。
它们绕过了 `-DR3R_PROBES_DEFAULT=0`，发行版会在用户 exe 旁持续写日志，所以必须移除：

- `train_cmd.cpp`：`R3RProbeLogLine()`、`R3RProbeExtExit()`、`R3RProbeExtTrace`、
  `EXT-EXIT` / `BACKOUT-CLEAR` 两行，以及只为它们服务的记录量
  （`r3r_written_bits`、`r3r_walk_steps`、`r3r_fail_tile/td`、`r3r_backout_reason`、
  `r3r_backout_owner*`、`r3r_backout_need_bits`、`r3r_backout_resv_bits`、`r3r_set` lambda）。
- `pbs.cpp`：`R3RProbeLog()`、`R3RProbeForeignClear()`、`R3RProbeAir()`、
  `R3RProbeWholeClear()` 及其调用点；失去唯一使用者的 `R3RResvPhaseName()`；
  `UnreserveRailTrack()` 里只为触发探针而存在的空 `if / else if`。
- `yapf_rail.cpp`：`R3RProbeYapfClear()`、`r3r_written_path`、`R3RIsWrittenTile()`，
  以及两处 `R3RCouplePfScope` 与 `r3r_couple_pf_reserving` 标志。

### 2.1 刻意保留的三项（它们**不是**探针）

| 保留项 | 为什么不能删 |
|---|---|
| `R3RResvPhaseGuard` / `r3r_resv_actor` | 挂接 air 豁免 `R3RReservationHeldByCouplePartner()` / `R3RReservationHeldBySelf()` 读它判"这一位归谁"，守卫是唯一写入者。删掉会改变行为 |
| `r3r_backout_ledger` | `ExtendTrainReservationImpl()` 的 stale-own-bit `else if` 会拿它和当前 actor 比较，是**行为判据** |
| `r3r_air_bits` | 第 571 轮"回滚不得释放只 air 通过的格"这条行为的依据 |

⇒ 因此 `R3RResvPhaseGuard` 里那句 `r3r_resv_phase = ...` 仍在（相位字符串本身已无人读），
保留是因为它和 actor 同属一个守卫对象，拆分风险的收益为零。这一点刻意记录在此，
避免以后有人误以为漏删。

## §3 发行构建口径

- 树：`build-release`（RelWithDebInfo + 强制 `/O2 /Ob2` + LTCG）
- 定义：`-DR3R_PROBES=1 -DR3R_PROBES_DEFAULT=0`（探针编译期存在、运行期关闭）
- 只改了 `.cpp`（未碰任何 `.h`），故走增量：`[7/7] Linking`，exit 0
  （含 `find_version`、`rev.cpp`、`ottdres.rc`、3 个 `.cpp`、链接）
- `build-release/openttd.exe` **2026-12-09 23:01:31，24 011 776 B**
- 版本串（`build-release/generated/rev.cpp` 与 exe 内均核对）：
  `R3R-v1.1.1`，`_openttd_revision_modified = 0`（工作树干净，无 `-m` 后缀）
- 提交哈希内嵌：`c3302ec5bc9395ba67655f444f6c3138f584daae`

### 3.1 探针确实不在发行版里

对 `build-release/openttd.exe` 逐串扫描，命中数全为 0：

```
R3RRESV-EXT-EXIT     0
R3RRESV-BACKOUT-CLEAR 0
R3RRESV-AIR          0
R3RRESV-YAPF-CLEAR   0
R3R_debug.log        0
R3RProbe             0
```

## §4 打包

- 暂存目录：`build/dist/OpenTTD-R3R-v1.1.1/`
- 压缩包：`R3R-v1.1.1-win64-2026-12-09.zip`，16 367 071 B，**142 条目**
  （136 文件 + 6 目录条目），顶层 `OpenTTD-R3R-v1.1.1/`
- 内容与 `R3R-v1.1.0` 逐文件比对：135 个文件完全一致，
  唯一差异是 `R3R教程.pptx` 在上一版清单里的显示编码
- 包内 `openttd.exe` md5 = `3c53283b1e0c77a97b5fbfb60171cadc`，与
  `build-release/openttd.exe` 一致

### 4.1 打包工具的两个坑（记下来免得重踩）

1. `Compress-Archive`（PS 5.1）生成的条目用**反斜杠**，与历史包不一致 ⇒ 弃用。
2. GNU tar 的 `-a` 对 `.zip` 不生效，会写出**未压缩的 tar**（46.9 MB，正是总字节数）
   ⇒ 弃用。
3. 正解：`7z a -tzip -mx=9`。产物 142 条目、正斜杠、16.4 MB。

## §5 与上一版的差异摘要（给玩家看）

- **现象 2 修复**：前往挂接的机车不再把等待车底的预留清掉两格。
- 普通订单的寻路、预留、释放、站台预订**逐字回到 JGRPP 0.73.5**；
  只有挂接订单与已授权的移动闭塞区间走 R3R 版。
- 发行版不再在工作目录写 `R3R_debug.log`。
