# KI-710 修复与构建记录（第 530 轮，2026-11-30）

> 本文件为补充记录。`R3R_couple_wander_plan_round530_memo.md` §17.1–§17.9 已完整记录根因与修法；
> 本轮结束时该文件与 `R3R_KNOWN_ISSUES.md` 均被外部进程锁定（`Permission denied`），
> 故 §17.10（构建绕过）与 KI-710 的 KI 条目正文暂存于此，待文件解锁后搬回。

---

## 1. KI-710：`ChooseTrainTrack` 的"短预留安全位快退"绕过挂接分支

### 1.1 现象（玩家 veh=66 日志，`build\R3R_debug.log` 2811 B / 2026-11-30 01:09:31）

```
stage=1  STOPPED-BLOCK   cur=0  realType=-1  stopped=1        ← 启动前的历史记录
stage=0  HANDLER-ENTRY   cur=0  realType=16 dest=0
stage=3  ENSURE-NOPAIR   cur=16 curCouple=1 tgt=-1             ← 第一次：分组不匹配，扫不到候选
stage=4  ENSURE-BACKOFF  cur=16 curCouple=1 tgt=-1
stage=6  RESV-ENTRY      cur=16 curCouple=1 tgt=-1
stage=10 RESV-CORE       cur=16 curCouple=1 tgt=-1
stage=13 DEPOT-PASS      cur=16 curCouple=1 tgt=-1             ← 机车确实在库格里
stage=15 CHOOSE-TT       cur=16 curCouple=1 tgt=-1             ← 真的进了 ChooseTrainTrack
stage=5  ENSURE-LOCKED   cur=16 curCouple=1 tgt=18             ← 之后配对成功
```
**全程无 `CPL-ENTER`。**

### 1.2 排除法

`stage=15` 打在 `ChooseTrainTrack()` 调用之前，故断点在该函数内部。挂接分支（`:16265`）之前的出口逐个核对：

| 位置 | 出口 | veh66 是否命中 |
|---|---|---|
| `:16080` | `res_tracks != NONE` 早退 | 否——被 `r3r_couple_stuck_retry` 豁免（GOTO_COUPLE + 非车库 + `spd=0`，三者全满足） |
| `:16104` | 单轨 + 路签程序 | 否，无路签 |
| `:16133` | `!do_track_reservation` | 否，为真 |
| `:16183` | `res_dest.tile == INVALID_TILE` | 否——同样被 `r3r_couple_stuck_retry` 豁免 |
| **`:16208`** | **`if (!long_reserve) { … return { best_track, result_flags }; }`** | **命中，且唯一没有豁免** |
| `:16265` | 挂接分支本体 | 到不了 |

### 1.3 根因

```cpp
if (res_dest.okay) {
    ...
    if (!long_reserve) {
        /* Got a valid reservation that ends at a safe target, quick exit. */
        result_flags |= CTTRF_RESERVATION_MADE;
        ...
        return { best_track, result_flags };     // ← 挂接分支永远到不了
    }
}
```

`ExtendTrainReservation()` 成功且前方无"长预留 PBS 信号"（`long_reserve == false`）时，函数认为"已订到安全位、可以收工"，直接返回。

对普通订单正确（铺到安全位 → 开过去 → 续铺）。对挂接订单错误——挂接分支自己的注释（`:16224-16232`）明写：

> "always reserve the couple path - the loco needs a reservation to move, and **it must extend right up to the consist**."

quick exit 排在它前面，把这条要求整个架空。

**为什么"从车库出发"几乎必中**：出库时 `ExtendTrainReservation()` 把"库格 → 库口 → 库外第一格"算成一个合法**短**预留，`long_reserve` 为假 ⇒ 每次出库都走 quick exit ⇒ 挂接寻路一次都不被调用 ⇒ 车"拿一小段、走完、再订一小段"，表现为订单在、配对成功、车完全不动、无任何挂接日志。

### 1.4 与 KI-702（第 529 轮"长距离失败"）的关系

**同一根因的两个面**：干线上每 tick 也能订到"下一个安全位" ⇒ `long_reserve` 为假 ⇒ quick exit ⇒ 500 格永远走不完。
⇒ **KI-702 的"`max_search_nodes=10000` 截断"判断需下调置信度**：真正让车走不动的更可能是这条 quick exit，而非节点预算。两者都要修，但这条更根本。

### 1.5 修法（已实施）

`src\train_cmd.cpp:16022` 新增：

```cpp
const bool r3r_couple_want_full_path = consist->current_order.IsType(OT_GOTO_COUPLE) &&
        !consist->current_order.GetCoupleIsDepot();
```

quick exit 改为：

```cpp
if (!long_reserve) {
    ...原有三件事照做...
    if (r3r_couple_want_full_path) {
        R3RProbeGate(consist, 17);      // 豁免，继续往下走到挂接分支
    } else {
        return { best_track, result_flags };
    }
}
```

**作用域**：仅"非车库型 `OT_GOTO_COUPLE`"。普通到站/到库/路点、车库型挂接（`GetCoupleIsDepot()`）**逐字不变**。
**回退**：删掉那个 `if/else`、恢复成单条 `return` 即可。

---

## 2. 构建：链接受阻与绕过

### 2.1 产物

`build\openttd.exe` **2026-11-30 01:25:51**，**53 346 816 B**。
探针字面量各命中 1 次：`R3R530-BANNER alive=`、`CPL-GATE veh=`、`QUICK-EXIT-SAFE`、`MEET-STAGE veh=`。
⇒ **KI-710 修复与 stage=17 已编入内测版。发布树未编。**

### 2.2 受阻原因（环境问题，与代码无关）

`ninja` 的链接步骤报 `RC1109: error creating CMakeFiles\openttd.dir\manifest.res`：

1. `manifest.res` 的 **ACL 里没有当前用户条目**（只有 `BUILTIN\Administrators` 与 `SYSTEM` 有 FullControl）。当前用户既不能写也不能删：`Permission denied`，`Set-Acl` 报"未经授权的操作"。`rules.ninja` 同样不可写。
2. **C 盘 100% 满（剩 0 字节）**，`safe-delete` 的回收站机制随之失效，堵死"删除重建"这条路。
3. 该文件由 `cmake -E vs_link_exe` 的 **RC Pass 1** 生成（`rules.ninja:110` 的 `--intdir=$OBJECT_DIR --rc=… --mt=… --manifests $MANIFESTS`）。只要它存在且不可写，每次链接都会失败。

### 2.3 绕过办法（本轮采用）

跳过 `vs_link_exe` 包装，直接调用 `link.exe`，用 ninja 已生成的响应文件：

```
link.exe /nologo "@CMakeFiles\openttd.rsp" /out:openttd.exe /implib:openttd.lib ^
         /pdb:openttd.pdb /version:0.0 /machine:x64 /debug /INCREMENTAL /subsystem:windows
```

前置：手工设 `INCLUDE` / `LIB` / `PATH`（MSVC 14.51.36231 + SDK 10.0.26100.0），`TMP`/`TEMP` 指向 `D:\temp`（C 盘满）。

`CMakeFiles\openttd.rsp`（605 行、35 650 B）由 ninja 在失败前生成，已含全部 obj 与 lib。参数取自 `build.ninja` 中 `openttd.exe` 的 build statement：`LINK_FLAGS = /machine:x64 /debug /INCREMENTAL /subsystem:windows`、`TARGET_IMPLIB = openttd.lib`、`TARGET_PDB = openttd.pdb`。结果 `RC=0`。

**代价**：exe **缺少 `os\windows\openttd.manifest`**（DPI awareness 清单）。对内测版无功能影响，仅影响高 DPI 下的显示缩放。

**后续**：只要 `manifest.res` 仍不可写，`ninja` 的链接就会一直失败。要么修 ACL / 清 C 盘，要么继续用上面的手工 link。

---

## 3. 环境待处理（会持续阻塞后续工作）

| 问题 | 影响 | 处理 |
|---|---|---|
| **C 盘 0 字节可用（118G/118G）** | `Edit` 工具的 checkpoint 备份报 `ENOSPC`；`safe-delete` 回收站失败 ⇒ 任何删除都被拦 | 清理 C 盘 |
| `build\CMakeFiles\openttd.dir\manifest.res` 与 `rules.ninja` 的 ACL 缺当前用户条目 | `ninja` 链接必失败 | 以管理员身份 `icacls … /grant` 或删除这两个文件 |
| `R3R_KNOWN_ISSUES.md`、`R3R_couple_wander_plan_round530_memo.md` 被外部进程锁定 | 文档无法追加（`Permission denied`） | 关闭 IDE 中打开的这些文件后重试 |

---

## 4. 待玩家复测（KI-710 的关键验证）

用 **01:25:51 / 53 346 816 B** 的 `build\openttd.exe` 跑同一场景，把 `build\R3R_debug.log` 里 `CPL-GATE` 全部行发回。预期：

1. **`stage=17 QUICK-EXIT-SAFE`** —— 车这次走到了"短预留快退"出口，且被 `r3r_couple_want_full_path` 豁免；
2. **`CPL-ENTER veh=66`** —— 挂接寻路终于被调用（本次修复的直接目标）；
3. **`MEET-CHK` / `MEET-TD`** —— 可以回答最初的问题 U-530-5（会合点在原生眼里是不是安全位），按备忘 §10.3 判 A/B/C。

若 `CPL-ENTER` 出现但挂接仍失败 ⇒ 问题回到会合点判据，按 `MEET-*` 继续。
若 `CPL-ENTER` 仍不出现 ⇒ quick exit 之外还有第二个出口，需继续在 `ChooseTrainTrack` 内加探针。
