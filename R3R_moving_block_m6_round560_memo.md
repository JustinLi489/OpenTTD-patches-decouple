# R3R 移动闭塞 M6 —— 第 560 轮（2026-12-08）

> 状态：**已实现 + 已全量重编**（991 步、`[991/991] Linking`、`NINJA_RC=0`、0 错误、
> `stale obj = 0`），**游戏内复测待做**。
> 内容：M6 = 安全余量设置项（D6）+ 既有答案本入档（D13）+ 校验和覆盖补齐。
> 前序：`..._round551~554` 设计、`..._m1_round555` ~ `..._m5_round559`。
> KI：`R3R_KNOWN_ISSUES.md`「第 560 轮」· KI-776 追加 M6 / KI-778（混合对象事故，已解决）。

---

## 1. 玩家口径

> 「继续M6吧」

M6 按计划是两件事：**D6 余量设置项** 与 **D13 既有答案本入档**（前提是先做 G-6 验证）。

## 2. D6：安全余量设置项

| 文件 | 改动 |
|---|---|
| `src/settings_type.h` | `VehicleSettings` 加 `uint8_t r3r_moving_block_margin`（紧跟 `train_braking_model`） |
| `src/table/settings/game_settings.ini` | 新增 `[SDT_VAR] vehicle.r3r_moving_block_margin`：`SLE_UINT8`、`def=2`、`min=0`、`max=16`、`interval=1`、`flags=SettingFlag::Patch`、`cat=SC_EXPERT`、`strval=STR_JUST_INT` |
| `src/lang/english.txt` / `simplified_chinese.txt` | `STR_CONFIG_SETTING_R3R_MOVING_BLOCK_MARGIN(_HELPTEXT)` 各一条 |
| `src/train_cmd.cpp` | 常量 `R3R_MB_MARGIN_TILES = 2` → `r3r_mb_margin_tiles = min(16, _settings_game.vehicle.r3r_moving_block_margin)` |

`SettingFlag::Patch` 是硬要求：它必须进 `_settings_game`（随存档走），否则联机两端取值不同 → desync。

帮助文本按第 554 轮的要求写清了两条约束的关系（"预留 = 制动距离 + 本值；另有 1 格间隔规则，故本值为 0 时也不会相接"）。

## 3. D13：既有答案本入档

### 3.1 `yapf_rail.cpp` 新增接口

| 函数 | 用途 |
|---|---|
| `R3RAnswerCount` / `R3RAnswerAt` | 存档端按序号遍历（`std::advance`，O(n) —— 存档是低频事件，可接受） |
| `R3RAnswerCollectKeys` | 校验和端用（O(n log n)，每 tick 都跑，不能用上面那个） |
| `R3RAnswerGetOrigin/GetDest/StepCount/StepAt` | 读侧取值 |
| `R3RAnswerLoadBegin/LoadOrigin/LoadDest/LoadStep/LoadFinalise` | 读档重建 |
| `R3RAnswerClear` | **新增的清空入口**（见 3.3） |

### 3.2 存档格式（kind 19）

三种行，靠 `b` 区分：

```
头行     b = 0xFFFFFFFF，a = origin 轨向，tile = origin 格
目的地行 b = 0xFFFFFFFE，tile = 订单目的地
步行     a = 步号（从 0 连续），b = 轨向，tile = 该步所在格
```

每车按"头行 → 目的地行 → 步行 0..n-1"连续写。
与 kind 18（L1）**刻意用两套 kind**：两者失效判据与生命周期不同（P-4）。
老版本读到 kind 19 走 `default:` 忽略，不升 SLV。

**D14 口径**：只写 `Train::lookahead != nullptr` 的使用中车辆。

**读档完整性**：`R3RAnswerLoadStep` 校验步号 == 当前长度，跳号即 `R3RAnswerDrop("load-gap")`
整条丢弃；`Finalise()` 再丢不足两步的。宁可不抄，不可抄半截。

### 3.3 一个新发现的隐患（顺手修掉）

`_r3r_answer_*` 这一组表**此前没有任何清空入口**。它靠"抄的时候订不上就丢"自我纠错，
所以同进程换档时残留行只会白抄一次 —— 在 M6 之前无害。

但一旦它随存档走，残留就变成"**存档里没有、内存里却有**"的行：读档后第一次抄写可能抄到
上一局的路径。所以本轮新增 `R3RAnswerClear()` 并接进 `R3RSessionStateReset()`
（读档前调用，与其它会话态表同一时机）。

### 3.4 G-6 仍未验证 —— KI-695 不解除

D13 口径是"**先做 G-6 验证，通过后才解除 KI-695 联机禁用**"。本轮只做数据通路，不解除：

答案本的正确性建立在"A\* 在同一地图上给出确定唯一解"之上。若存在同代价多解，
"服务端抄缓存、客户端重算"本来就可能不一致。入档让两端读**同一份快照**，
只保证"读档那一刻相同"，不保证"之后各自继续演进仍然相同"。

**G-6 验证方法**（仍未做）：单机开 `yapfdesync` 双跑，比对同一 origin 连续两次 A\* 的
逐格序列是否完全相同。通过之前不要动 `yapf_rail.cpp` 里那道 `_networking` 早退。

## 4. ⚠ 构建事故：混合对象（**已解决**）

### 4.1 发生了什么

第一次 `ninja -j2 openttd` 只跑了 **82 步**就 `NINJA_RC=0`、`[82/82] Linking`。
但 `settings_type.h` 改了 `VehicleSettings` 的**结构体布局**（新增字段，
其后所有字段偏移全部后移）。

按 KI-15（本树 ninja 的头文件依赖跟踪已失效，`deps=msvc` 报 0 deps），
**只有直接改动的两个 `.cpp` 被重编**，其余 600 多个 `.obj` 仍是旧布局编译的。
它们读写 `train_braking_model` 之后的字段时会用错偏移 —— 这是**内存错乱**级别的问题，
不亚于崩溃。

⇒ 该次的 `build\openttd.exe` **已作废**，不可用于任何测试。

### 4.2 实际采用的解决路径

1. **`ninja -C build -t clean`** —— 清理 1264 个产物（含 626 个 `.obj`、语言包、生成表、baseset 元数据）。
   用 ninja 自带的 clean 而不是手工删文件，原因有两个：
   - 它只删自己生成的产物，范围精确、可解释；
   - 本环境的 PowerShell `Remove-Item` 有「批量删除保护」，逐个删 626 个文件会被直接拦下
     （`SAFE_DELETE_BULK_GUARD_ERROR`），且管道输入不被接受（只认显式 `-Path`）。
   清理后核对：`.obj` 归零、`src\` 与 `build\build.ninja` 均完好。
2. **全量重编**：补齐 SDK 的 `INCLUDE`/`LIB` 后直接调 ninja（绕开 `vcvars64` 的 `reg.exe` 问题，
   见第 555 轮 KI-777），**991 步**，用时 42 分 51 秒。

步数从以往的 709 涨到 991：clean 把语言包、生成表、baseset 元数据也清了，需要全部重新生成。
这对 KI-16 的语言包一致性是好事（版本号与 `.lng` 一起重生）。

### 4.3 构建自证（最终）

| 判据 | 值 |
|---|---|
| ninja | `NINJA_RC=0` |
| 步数 | **991/991**，末行 `[991/991] Linking CXX executable openttd.exe` |
| 错误 | **0**（`error C*` / `fatal error` / `FAILED:` 全空） |
| `build\openttd.exe` | **2026-12-08 08:35:33**，**53 436 928 B** |
| 陈旧对象 | **stale obj count = 0**（newest src `train_cmd.cpp` 07:31:44 < oldest obj `alloc_func.cpp.obj` 07:53:52） |
| `.obj` 总数 | 626 |
| 语言包 | `strings.h` 与 `english.lng`/`simplified_chinese.lng` 版本一致 = **0xF117BD8**（头 8 字节 `4C 41 4E 47 D8 7B 11 0F`） |
| 新串 | `english.lng` 命中 "Moving block safety margin"、简中命中「移动闭塞安全余量」各 1 |
| 设置注册 | `build\generated\table\settings.h:590` = `SDT_VAR(..., vehicle.r3r_moving_block_margin, SLE_UINT8, Patch, 2, 0, 16, 1, ..., SC_EXPERT, ...)` |
| exe 字面量 | `session: answer_book=` / `session: route_plan=` / `mb-couple-blocked` / `mb-gap` / `MB-STATE veh=` 各命中 1 |
| `read_lints` | 0 诊断 |

日志 `build\R3R_m6_full.log`（UTF-16）、清理日志 `build\R3R_m6_clean.log`。

### 4.4 C 盘空间（玩家本轮报告）

玩家原话：「我C盘满了，我现在又把回收站里面6个G的空间腾出来了」。

实测：**C 盘剩余 1.1 GB**（116.7 GB 已用），D 盘剩余 309.2 GB。
本工程的 `build\`、`vcpkg_installed`、`TMP/TEMP` 全部在 **D 盘**，所以 C 盘紧张
不直接阻塞编译；但 MSVC 仍可能往 `C:\Users\<user>\AppData\Local\Temp` 写中间文件，
1.1 GB 偏紧，值得留意。若后续出现莫名的 C1083/LNK 错误，先怀疑 C 盘。

## 5. 顺带修掉的一个 M3 遗留缺口

M6 在补 kind 19 的校验和覆盖时发现：**kind 18（L1 轨迹层）从 M3 起就只写进了存档，
既没有进 `R3RUpdateStateChecksum()` 的 kind 位集，也没有实际遍历**。

这正是第 537 轮续（L-11）那段注释警告的第二种漏法 —— "写进了 R3DS 却忘了进校验和 ⇒
分叉**无声**"。按 L-11 的设计，`Save_R3DS()` 末尾的体检会在联机时把它报成
`R3R-SC-COVERAGE missing kind=18`。

本轮一并补上：kind 18/19 都进位集，并各写了**实际遍历**（不是只补位）：

- L1：每车取 `起点? 不 —— 目的地 + 步数 + 首步 + 末步`，三个标记 `0x19/0x1A/0x1B`；
- L0：每车取 `origin + 目的地/步数 + 末步`，三个标记 `0x1C/0x1D/0x1E`。

**为什么只取首尾而不取全部步**：全部步是 O(步数) 的内存访问，而每 tick 都跑；
首尾 + 步数已能捕捉"路径换了 / 长度变了 / 起终点不同"这几类实际分叉。
同长度、同起终、仅中间不同的情况极少，且一旦发生必然在下一 tick 影响预留、
由坐标校验和接住。

## 6. 复测判据（待构建完成后）

### D6（设置项）

1. 专家设置里能看到「移动闭塞安全余量」，范围 0~16、默认 2，单位显示为格；
2. 改成 4 后，区间内列车的预留终点应比设为 2 时**再远约 2 格**；
3. 改成 0 后，列车仍应有至少 1 格间隔（D12 独立生效），且**不应出现全程爬行**
   —— 若出现，说明 0 值确实踩到了设计稿 v1 §6 T-1 的陷阱，需要在帮助文本里加警示；
4. 联机：两端设置值不同时不能不同步（`SettingFlag::Patch` 保证随存档走）。

### D13（答案本入档）

5. 存读档后 `session: answer_book=N` 与存前一致；
6. 读档后列车**不出现"开向旧目的地"**（`R3RAnswerReplay` 的 dest 比对应挡住）；
7. 读档后若地图已被改动，第一次抄写失败属预期（白抄一次，回落 A\*），功能正确；
8. **KI-695 仍生效**：联机下答案本照旧整体禁用（G-6 未验证，本轮不动）。

### 回归

9. 全量重编后，M1~M5 的全部判据重跑一遍（混合对象时期的任何结论都不作数）。

## 7. 疑点 / 猜测登记

- **P-17（已确认并修复）**：kind 18 自 M3 起缺少校验和覆盖，属 L-11 描述的"无声分叉"漏法。
  本轮补上实际遍历（§5）。
- **P-18（本轮事故，已确认）**：改 `settings_type.h` 后只跑了 82 步就链接成功，
  产物为**混合对象**。这与 KI-15 完全一致：本树 ninja 的头文件依赖跟踪失效，
  改结构体布局必须全量。**任何"步数远小于 700 却说成功"的构建都必须怀疑**。
- **建议新增判据（自动化）**：构建脚本应在链接成功后核对
  `步数 >= 600 || 只改了 .cpp`，否则报警。现阶段靠人工看步数。
- 猜测 **G-18**（待验证）：若 D6 的余量设为 0 后出现"区间内列车反复在
  `brake` 距离上抖动"，第一嫌疑是离散化误差吃掉了全部余量（T-1），
  而不是预算计算写错。区分方法：把余量改回 2，抖动若消失即证实。
