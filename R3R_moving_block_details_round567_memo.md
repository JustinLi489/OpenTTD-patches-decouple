# R3R 任务 2：列车详情面板显示移动闭塞属性 —— 第 567 轮（2026-12-08）

> 状态：**已实现 + 已编译**（331 步、`[331/331] Linking`、`NINJA_RC=0`、0 错误 /
> `build\openttd.exe` @ 2026-12-08 01:23:57），游戏内复测待做。
> 输入：玩家「不错，你的修复生效了。现在我希望你继续任务2」（任务 1 = KI-784 已验收）。
> 关联：KI-781/782（授权曲线 `R3RMBRefSpeed`）、M6（余量设置项）。
> KI：`R3R_KNOWN_ISSUES.md`「第 567 轮」· KI-785。

---

## 1. 玩家口径（原话）

> 「不错，你的修复生效了。现在我希望你继续任务2」

任务 2 的原始要求（第 566 轮玩家原话，逐字保留）：

> 「任务2，可能需要全量编译，等我验收了任务1再执行。在列车详情状态栏里面显示列车移动闭塞的
> 各种属性，包括"处于移动闭塞区间""允许最高运行速度"」

⇒ 最小可用集 = 两项：**处于移动闭塞区间**、**允许最高运行速度**。

## 2. 实现

### 2.1 `src/train_cmd.cpp`：两个非 static 查询函数（`:15280` 附近）

```cpp
bool R3RIsInMovingBlockSection(const Train *v)      // _r3r_moving_block 里有没有这车
int  R3RGetMovingBlockAllowedSpeed(const Train *v)  // R3RMBRefSpeed(v)，内部速度单位
```

- 放在 `R3RMovingBlockNeedsExtend()` 之后 —— 那时 `_r3r_moving_block` 与 `R3RMBRefSpeed()`
  都已可见。
- **非 static**，供 `train_gui.cpp` 手写 extern。**刻意不加 `train.h`**：
  本树 ninja 头文件依赖表已失效（KI-15），改 `.h` 会强制全量；而这两个查询不需要改签名。
  本文件对 `vehicle_gui.cpp` 的既有做法也是这样（`vehicle_gui.cpp:3350` 手写
  `extern int GetTrainDetailsWndVScroll(...)`）。
- **为什么复用 `R3RMBRefSpeed()` 而不是在面板里重算**：前几轮（KI-780/781/782）正是因为
  预算公式在多处各写一份才反复出错。面板显示的数必须与 walk 用的是**同一个函数**。

### 2.2 `src/train_gui.cpp`：详情面板性能页加两行（`:785` 附近）

位置：`TDW_TAB_PERF` 分支，`train_acceleration_model != Original` 那个块之后。

```cpp
if (_settings_game.vehicle.train_braking_model == TBM_REALISTIC) {
    const bool r3r_mb_active = R3RIsInMovingBlockSection(v);
    // 行1：移动闭塞区间：是/否
    // 行2：移动闭塞允许速度：{VELOCITY} 或 -
}
```

三条设计决定：

1. **只在 `TBM_REALISTIC` 下显示**。其余制动模型里「移动闭塞区间开始」指令根本无法插入
   （M1 的插入校验），显示"否"只会让人以为功能坏了。
2. **行数固定为 2**（区间外第二行显示 `-`），而不是"区间内才多一行"。
   因为 `GetTrainDetailsWndVScroll()` 与这里必须**逐行对应**，条件一旦不一致，
   滚动条总行数就会与实际绘制对不上（内容上下错位）。
3. **`{VELOCITY}` 直接吃内部速度单位**，所以 `R3RMBRefSpeed()` 的返回值不用换算
   （与 `STR_VEHICLE_DETAILS_TRAIN_MAX_SPEED` 用 `cached_max_speed` 是同一套约定）。

### 2.3 `src/train_gui.cpp`：`GetTrainDetailsWndVScroll()` 同步（`:620` 附近）

```cpp
if (_settings_game.vehicle.train_braking_model == TBM_REALISTIC) num += 2;
```

与 2.2 的条件**逐字一致**（注释里互相指向）。

### 2.4 语言串：**追加到文件末尾**

`src/lang/english.txt` / `simplified_chinese.txt` 各加 4 条：

```
STR_VEHICLE_DETAILS_R3R_MB_SECTION_YES         移动闭塞区间：是
STR_VEHICLE_DETAILS_R3R_MB_SECTION_NO          移动闭塞区间：否
STR_VEHICLE_DETAILS_R3R_MB_ALLOWED_SPEED       移动闭塞允许速度：{VELOCITY}
STR_VEHICLE_DETAILS_R3R_MB_ALLOWED_SPEED_NA    移动闭塞允许速度：-
```

**为什么必须追加到文件末尾**：strgen 按**文件顺序**编号。第 560 轮（M6）我把
`########### R3R moving block` 段插在**第 1925 行**（文件共 6393 行），
那一次让后面 4400 多条串的 ID 全部移位 —— 幸好当轮是全量重编（991 步），所以自洽。
本次若再插在中间，**旧 obj 里硬编码的 StringID 会全部错位**（显示成别的文本或断言）。
追加到末尾则已有 ID 一个都不动。

## 3. 一个必须记下的实测结论：改 lang ≈ 全量

本次只改了 2 个 `.cpp` + 2 个 `lang/*.txt`，但 ninja 的实际计划是 **331 步**
（正常增量是 3 步）。原因：`strings.h` 是生成物，改了 lang 就会重新生成它，
而它被大量 `.cpp` include，ninja 通过 CMake 的显式依赖把它们全部重编。

⇒ **以后凡是动 `lang/*.txt`，直接按全量预算时间（25~40 分钟），不要指望增量。**
这条与 KI-15（`*.h` 依赖表失效必须全量）性质不同：lang 走的是**另一条**（CMake 自定义
命令的显式依赖）路径，结果是"意外地接近全量"，而不是"漏编"。

**附带的好处**：一次 331 步的重编意味着绝大多数 obj 都是用新 `strings.h` 编的；
即便有漏网的（依赖表失效所致），因为新串**追加在末尾**、已有 ID 一个都没动，
漏网 obj 里的旧 ID 仍然指向正确的字符串 ⇒ **两条保险叠加，本次不存在 ID 错位风险**。

## 3.1 构建自证

| 判据 | 值 |
|---|---|
| ninja | `NINJA_RC=0` |
| 步数 | **331/331**，末行 `[331/331] Linking CXX executable openttd.exe` |
| 错误 | **0** |
| `src/train_cmd.cpp` | 00:58:48 |
| `src/train_gui.cpp` | 00:59:38 → obj **01:16:57** |
| `src/lang/english.txt` | 00:59:13 |
| `build\openttd.exe` | **2026-12-08 01:23:57** |
| 语言包版本 | `strings.h` = **0x24E3B35B**；`english.lng` / `simplified_chinese.lng` 头 8 字节均为 `4C 41 4E 47 5B B3 E3 24`（一致） |
| 新串 | `english.lng` 命中 "Moving block section" ×2；`simplified_chinese.lng` 命中「移动闭塞区间」×2 |
| 新 ID | `STR_VEHICLE_DETAILS_R3R_MB_SECTION_YES`=0x8883、`_NO`=0x8884、`_ALLOWED_SPEED`=0x8885、`_ALLOWED_SPEED_NA`=0x8886 |
| 用时 | 24 分 48 秒 |

日志 `build\R3R_task2.log`。

## 4. 复测判据

1. 打开任一列车详情 → 「性能」页，真实制动下应多出两行：
   - `移动闭塞区间：是/否`
   - `移动闭塞允许速度：N km/h`（区间内）或 `-`（区间外）
2. **区间内**：让列车经过「移动闭塞区间开始」灯，第一行变「是」，第二行显示一个
   **随加速上升**的速度值（应当接近但略高于当前速度，上限是线路最高速）。
3. **区间外**：第一行「否」、第二行 `-`。
4. **滚动条不错位**：性能页内容超出可视高度时，滚动到底部应能看到最后一行完整，
   不应出现"滚到底还有一行看不到"或"内容上下跳一格"。
5. 非真实制动下不显示这两行（且性能页行数与改动前相同）。
6. 其余标签页（总容量 / 编组）逐字不变。

## 5. 未做（可后续追加）

- 区间**入口格坐标**、当前**余量 M**、**剩余预留长度**：玩家说"各种属性"，
  本轮按最小可用集只给了两项。这些都能从既有数据算出，追加不影响架构。
- 中/英之外的语言：只加了 english + simplified_chinese（本树既有惯例）。
