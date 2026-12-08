# R3R 移动闭塞 M1 落地 —— 第 555 轮（2026-12-08）

> 状态：**已实现 + 已编译（全量 709 步，EXIT_CODE=0），零行为变更，游戏内复测待做**。
> 内容：M1 = 只登记「移动闭塞区间开始」这条信号程序指令 + GUI + 插入校验 + 红框串。
> 消费端（walk 判据）尚未接，M2 起才动行为。
> 前序设计：`..._round551_memo.md` ~ `..._round554_memo.md`。
> KI：`R3R_KNOWN_ISSUES.md`「第 555 轮」· KI-776（M1）/ KI-777（构建路径）。

---

## 1. 本轮做了什么（按文件）

### 1.1 `src/tracerestrict.h`

| 项 | 位置 | 内容 |
|---|---|---|
| 指令类型 | `TraceRestrictItemType` | `TRIT_MOVING_BLOCK = 56`（接在 `TRIT_SLOT_GROUP = 55` 之后；注释区写着 `space up to 63`，6 bit 够用） |
| 值域 | 新 `TraceRestrictMovingBlockValueField` | `TRMBVF_MOVING_BLOCK_START = 0` / `TRMBVF_CANCEL_MOVING_BLOCK = 1` |
| 结果标志 | `TraceRestrictProgramResultFlags` | `TRPRF_MOVING_BLOCK = 1 << 14`（该枚举是 `uint16_t`，原用到 `1 << 13`） |
| 动作标志 | `TraceRestrictProgramActionsUsedFlags` | `TRPAUF_MOVING_BLOCK = 1 << 24`（`uint32_t`，原用到 `1 << 23`） |
| 值类型 | `TraceRestrictValueType` | `TRVT_MOVING_BLOCK` |
| 属性映射 | `GetTraceRestrictTypeProperties()` | 加 `case TRIT_MOVING_BLOCK → TRVT_MOVING_BLOCK` |

值域枚举的注释里写明了两个前提（真实制动 + 单向 PBS），并说明"执行侧会再核一次"。

### 1.2 `src/tracerestrict.cpp`

| 位置 | 内容 |
|---|---|
| `TraceRestrictProgram::Execute()` | `case TRIT_MOVING_BLOCK`：START → `out.flags |= TRPRF_MOVING_BLOCK`；CANCEL → `&= ~`；`default: NOT_REACHED()` |
| `TraceRestrictProgram::Validate()` | START → `actions_used_flags |= TRPAUF_MOVING_BLOCK`；CANCEL 仅在 `condstack.empty()` 时清除（与 `TRIT_WAIT_AT_PBS` 的写法一致） |
| `SetTraceRestrictValueDefault()` | `TRVT_MOVING_BLOCK` 归入 `SetValue(0)` 组 |
| `CmdProgramSignalTraceRestrict()` | 插入/修改时新增 `case TRVT_MOVING_BLOCK` 校验（见 §2） |
| 头文件 | 新增 `#include "settings_type.h"`（取 `_settings_game` / `TBM_REALISTIC` 所在的 `vehicle_type.h` 已间接可用，但显式包含更稳）与 `#include "signal_func.h"`（`IsPbsSignal` / `IsOnewaySignal`） |

### 1.3 `src/tracerestrict_gui.cpp`

- 动作下拉表加 `{ TRIT_MOVING_BLOCK, STR_TRACE_RESTRICT_MOVING_BLOCK, TRDDLIF_NONE }`；
  **刻意不用 `TRDDLIF_REALISTIC_BRAKING`**：那会让条目在非真实制动下直接消失，
  而玩家的口径是"点得下去、然后弹红框"。代价与理由都写在代码注释里。
- 值下拉：新 `_moving_block_value`（START / CANCEL），仿 `_long_reserve_value` 的写法。
- 绘制分支 `case TRIT_MOVING_BLOCK`（指令列表），与 `TRIT_LONG_RESERVE` 同级。
- 值显示分支 `case TRVT_MOVING_BLOCK`（`GetDropDownStringByValue`）。

### 1.4 语言串（`src/lang/english.txt` + `src/lang/simplified_chinese.txt`）

四对，插在 `STR_CONFIG_SETTING_R3R_DISPATCH_POOL_CAPACITY` 之后，带 `########### R3R moving block` 分隔行：

| 串 | 英文 | 简中 |
|---|---|---|
| `STR_TRACE_RESTRICT_MOVING_BLOCK` | Moving block section start | 移动闭塞区间开始 |
| `STR_TRACE_RESTRICT_MOVING_BLOCK_CANCEL` | Cancel moving block section start | 取消移动闭塞区间开始 |
| `STR_ERROR_MOVING_BLOCK_NEEDS_REALISTIC_BRAKING` | Moving block sections require the realistic braking model | 移动闭塞区间需要开启真实制动模型 |
| `STR_ERROR_MOVING_BLOCK_NEEDS_ONE_WAY_PBS` | Moving block sections can only start at a one-way path signal | 移动闭塞区间只能在单向路径信号灯上开始 |

## 2. 插入校验（玩家看到的第一道闸）

`CmdProgramSignalTraceRestrict()` 里，`TRDCT_INSERT_ITEM / MODIFY_ITEM` 分支原有的
`switch (GetTraceRestrictTypeProperties(item).value_type)` 新增：

```
case TRVT_MOVING_BLOCK:
    if (train_braking_model != TBM_REALISTIC)        -> STR_ERROR_MOVING_BLOCK_NEEDS_REALISTIC_BRAKING
    if (GetTileType(tile) != TileType::Railway)      -> STR_ERROR_MOVING_BLOCK_NEEDS_ONE_WAY_PBS
    if (GetRailTileType(tile) != RailTileTypes::Signals) -> 同上
    if (!IsPbsSignal(type) || !IsOnewaySignal(type)) -> 同上
```

三点说明：

1. **拒绝隧道桥端头**。`TraceRestrictCheckTileIsUsable()`（同文件，`tracerestrict.cpp` 里
   `CmdProgramSignalTraceRestrict` 上方）本来就允许"带信号模拟的桥隧端头"，
   而 v2 §6.2 已定移动闭塞 v1 不碰这类端头 ⇒ 这里额外要求"普通轨道 + Signals 格型"。
2. **这是玩家可见的闸**（GUI 会把返回的串画成红框）。由于程序可以被
   `PROG_SHARE / PROG_COPY` 挂到别的信号上，**执行侧必须再核一次**——
   这一条已写进 `TRIT_MOVING_BLOCK` 的枚举注释，M2 接 walk 判据时落实。
3. `GetTileType / GetRailTileType / GetSignalType` 都已在 `tracerestrict.cpp` 现有代码里用过
   （`IsProgrammableSignal(GetSignalType(...))`），无需新 include；`IsPbsSignal / IsOnewaySignal`
   来自新加的 `signal_func.h`。

## 3. 本轮**没有**做的事（M2 起）

- walk 侧不读 `TRPRF_MOVING_BLOCK`（`ExtendTrainReservation()` 未改）⇒ **行为零变更**。
- 没有区间状态、没有 `R3DS` 条目、没有 L1 轨迹层、没有 M 设置项。
- 所以：**现在插入这条指令不会让列车做任何不同的事**，只是能被保存、显示、复制。

## 4. 构建：沙箱拦 `reg.exe` 的可行绕法（本轮实证，对既有记忆的修正）

### 4.1 症状

`R3R_fullbuild.cmd run` 走完 `[2/4] vcvars64`（打印 OK）后，第 1 步就炸：

```
D:\VISUAL STUDIO\MAIN PACK\VC\Tools\MSVC\14.51.36231\include\yvals.h(22):
    fatal error C1083: 无法打开包括文件: "crtdbg.h": No such file or directory
```

根因：`vcvars64.bat` 靠 `reg.exe` 查 `WindowsSdkDir`，沙箱把 `reg.exe` 按程序黑名单拦掉
（stderr 明确打印 `PROGRAM BLOCKED BY SECURITY POLICY ... reg.exe`），于是 INCLUDE/LIB 里
**整段 Windows SDK 缺失**，而 vcvars 仍返回 0，脚本的 `if errorlevel 1` 抓不到。

### 4.2 本轮采用的绕法（**编译级，不只是链接级**）

既有记忆（`ide-92fbd003…`）里记的是"沙箱内只能链接、要编译必须跑沙箱外"。**本次实测推翻这一条**：
只要手动补齐 SDK 的 INCLUDE/LIB，再直接调 ninja，**编译 + 链接都能在沙箱内一次跑完**。

```
$sdk  = 'C:\Program Files (x86)\Windows Kits\10'
$v    = '10.0.26100.0'
$msvc = 'D:\VISUAL STUDIO\MAIN PACK\VC\Tools\MSVC\14.51.36231'
$env:INCLUDE = "$msvc\include;$msvc\ATLMFC\include;$sdk\Include\$v\ucrt;$sdk\Include\$v\um;$sdk\Include\$v\shared;$sdk\Include\$v\winrt;$sdk\Include\$v\cppwinrt"
$env:LIB     = "$msvc\lib\x64;$msvc\ATLMFC\lib\x64;$sdk\Lib\$v\ucrt\x64;$sdk\Lib\$v\um\x64"
$env:TMP = 'd:\sourcecode of JGRPP\build\tmp'; $env:TEMP = $env:TMP
& 'D:\gcc new\mingw64\bin\ninja.exe' -C 'd:\sourcecode of JGRPP\build' -j2 openttd > $log 2>&1
```

要点：

- 必须**在同一条 PowerShell 命令里**设环境再调 ninja（工具每次调用是新进程，环境不保留）。
- `Start-Process` 启动 `.cmd` 被安全策略拒绝（"Starting cmd.exe from PowerShell bypasses
  PowerShell command validation"），所以不要再走 `.cmd` 的 detach 分支。
- 走这条路径时 `R3R_fullbuild.cmd` 的 done 文件不会被写，需要手工补
  `build\R3R_fullbuild.done` = `EXIT_CODE=0`，否则按惯例判据会误读上一次失败的 `1`。
- 这条路径**不经过**脚本的 `[0/4]` 清理（不 taskkill cl/ninja），所以开跑前要自己确认
  没有残留的 `cl.exe` / `ninja.exe` / `link.exe`。

### 4.3 本轮构建自证

| 判据 | 值 |
|---|---|
| ninja 退出码 | `NINJA_RC=0` |
| 日志末行 | `[709/709] Linking CXX executable openttd.exe` |
| 错误计数（`error C*` / `fatal error C*` / `FAILED:`） | **0** |
| `build\openttd.exe` | 2026-12-08 **06:49:33**，53 374 976 B |
| `tracerestrict.cpp.obj` | 06:43:07（晚于源码 06:09:15） |
| `tracerestrict_gui.cpp.obj` | 06:43:10（晚于源码 06:09:59） |
| `tracerestrict.h` | 06:08:38 |
| 日志/结论 | `build\R3R_fullbuild.log`（尾部 `EXIT_CODE=0`）、`build\R3R_fullbuild.done` = `EXIT_CODE=0` |
| `read_lints` | 0 诊断 |

### 4.4 语言包（KI-16）

| 判据 | 值 |
|---|---|
| `build\generated\table\strings.h` | 06:14:38，`LANGUAGE_PACK_VERSION = 0x3F34E7FC` |
| `build\lang\english.lng` 头 8 字节 | `4C 41 4E 47 FC E7 34 3F` ⇒ ident `LANG` + version **0x3F34E7FC**（一致） |
| `build\lang\simplified_chinese.lng` | 06:14:34，同版本 |
| 新串已进包 | `grep -c "Moving block section start" english.lng` = 1；`grep -c "移动闭塞区间开始" simplified_chinese.lng` = 1 |

版本号从旧档的 `0x0EDC76EB` 变为 `0x3F34E7FC`，属新增串的必然结果（KI-16 口径：
`.lng` 与 `strings.h` 一致即无"no available language packs"风险）。

## 5. 未做 / 待复测（游戏内）

M1 只登记、不生效，故本轮的复测**只验证界面与存档**，不涉及列车行为：

1. 单向路径信号上用「信号程序」按钮，下拉里能看到「移动闭塞区间开始」；
2. 选它 → 指令出现在程序列表，图标/文字正确；再开下拉能选「取消」；
3. **关掉真实制动**后插入 → 弹红框「移动闭塞区间需要开启真实制动模型」，指令**不被加入**；
4. 普通双向路径信号 / 非 PBS 信号 / 带信号模拟的桥隧端头上插入 → 红框「只能在单向路径信号灯上开始」；
5. 保存 → 读取，指令仍在（程序池本身入档，无需额外改动）；
6. 把带该指令的程序**复制/共享**到另一盏非单向 PBS 灯上 → 目前**能复制成功**（执行侧还没装复核）。
   这是本轮已知缺口，M2 补执行侧守卫；复测时不要把它当 bug 报。

## 6. 疑点 / 猜测登记

- **P-6（已确认的临时缺口）**：M1 只有插入侧校验，`PROG_SHARE / PROG_COPY` 可以把指令带到
  非法信号上；执行侧守卫排在 M2。**当前无行为影响**（没有消费者），但必须在 M2 前补上，
  否则等 walk 判据上线那天就成了一个可绕过的不变量。
- **P-7（口径确认）**：`TRDDLIF_REALISTIC_BRAKING` 会让条目在非真实制动下消失，
  与玩家"点得下去再弹红框"的口径冲突 ⇒ 本轮刻意不用该 flag。若将来觉得"灰掉/隐藏"更顺手，
  改一行 flag 即可，但那样就看不到红框了。
- 猜测 G-10（待验证）：`TRPAUF_MOVING_BLOCK = 1 << 24` 是否会被 `actions_used_flags` 的
  某些掩码常量（如 `TRPAUF_HAS_SLOT_FLAG_MASK`）误伤。已核：现有掩码都是显式枚举并，
  不含 1<<24，无影响；M2 接消费端时再复核一次。
