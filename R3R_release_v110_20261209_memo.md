# R3R-v1.1.0 发布记录（2026-12-09）

玩家指令（原话）：「不错，我对目前的进度很满意，我希望你提交变更，然后编译发行版，
版本号为R3R-v1.1.0」。

⇒ 三步交付：**提交变更 → 打标签 → 编译发行版**。版本串 `R3R-v1.1.0`（纯 ASCII）。

---

## 一、提交（4 笔，工作树已清空）

| 提交 | 内容 |
|---|---|
| `d0c42c74a9` | `R3R: add moving block sections` —— M1~M6 全部主体（指令、区间状态、L1 轨迹、按制动距离铺预留、1 格间隔、余量设置）+ 移动闭塞相关语言串 |
| `be2a815abc` | `R3R: let a coupling locomotive pass a tunnel/bridge it already booked` —— KI-784，`pbs.cpp` 补 `TunnelBridge` 自持豁免 |
| `7e6f272ba9` | `R3R: show the moving block state in the train details window` —— 任务 2，`train_gui.cpp` 性能页两行 |
| `aed4342bd4` | `docs: record the moving block rounds 555-567` —— KI 条目 + 14 份备忘 |

- 标签 **`R3R-v1.1.0`**（annotated）打在 `aed4342bd4730eae19aad4fb4a84eaa96513b980`，
  `git describe --tags --exact-match` 无 `-N-g` 后缀。
- 未执行 `git push`（含标签）——历史惯例，等玩家明确要求。

## 二、发行版编译

### 2.1 为什么必须全量

本轮改了 `src/settings_type.h` 与 `src/tracerestrict.h`（含**结构体布局变化**：
`VehicleSettings` 新增字段），按 KI-15（本树 ninja 头文件依赖表失效）必须全量，
否则旧 obj 用错偏移量 ⇒ 内存错乱级问题。

### 2.2 实际步骤

1. `ninja -C build-release -t clean` → 清理 **1245 个**产物（633 个 `.obj` 归零，
   `build.ninja` 保留）。
2. 绕过 `R3R_release_fullbuild.cmd`（它经 `vcvars64.bat` 调 `reg.exe`，本机沙箱列入黑名单），
   手工设 `INCLUDE` / `LIB` / `PATH`（含 SDK `bin\x64` 供 `rc.exe`）后直接调 ninja：
   `ninja -C build-release -j2 openttd.exe`。
3. 编译前内存检查：**Free RAM 1.51 GB**（脚本告警阈值为 1.2 GB，勉强通过）。
   `-j2` 是硬性要求（KI-24：8 GB 机器上 `-j4` 会让 `cl.exe` 被换出、构建冻结）。

### 2.3 结果

| 判据 | 值 |
|---|---|
| ninja | **`NINJA_RC=0`** |
| 步数 | **991/991**，末行 `[991/991] Linking CXX executable openttd.exe` |
| 错误 / 警告 | **0 / 0** |
| `build-release\openttd.exe` | **2026-12-09 02:20:14**，**24 016 384 B**（≈24 MB ⇒ **LTCG 生效**；未生效是 30 MB 级） |
| 用时 | 44 分 29 秒 |

## 三、版本自证

- `build-release/generated/rev.cpp`：
  - `_openttd_revision[] = "R3R-v1.1.0"`
  - `_openttd_revision_hash[] = "aed4342bd4730eae19aad4fb4a84eaa96513b980"`（= 标签提交 = HEAD）
  - `_revision_modified = 0`、`_revision_tagged = 1`
- 二进制内 `R3R-v1.1.0` 命中 **1** 次、`R3R-v1.0.9` 命中 **0** 次；
  版本区首 12 字节**无非 ASCII**（`R3R-v1.1.0\0`）。
- 资源 `FileVersion` / `ProductVersion` 均为 **`R3R-v1.1.0`**。
- 运行自证：`openttd.exe -D` 首行
  **`Starting dedicated server, version R3R-v1.1.0`**，无 `No available language packs`。

## 四、语言包

- `build-release/lang/` 共 **66** 个 `.lng`。
- 版本一致：`strings.h` 的 `LANGUAGE_PACK_VERSION = 0x24E3B35B`，
  `english.lng` / `simplified_chinese.lng` 头 8 字节均为 `4C 41 4E 47 5B B3 E3 24`（同一版本）。
- 新串已入库：`english.lng` 命中 "Moving block section" ×2、简中命中「移动闭塞区间」×2。

## 五、探针状态

- 发行树配置 `R3R_PROBES_DEFAULT=0`（探针 OFF）。
- 二进制内 `R3R_debug.log` 命中 **0**（探针文件通道完全关闭）。
- `mb-couple-blocked` / `mb-budget-blocked` 命中 **0**。
- **`MB-STATE veh=` 命中 1**：这是玩家第 557 轮**明确授权**的那一条 `Debug(desync, 2, ...)`，
  受 `-d desync=2` 控制、默认不输出，**不属于按开关启用的 R3R 探针**，保留是正确的。

## 六、本版内容（相对 v1.0.9delta）

### 新功能：移动闭塞区间

- 单向路径信号可挂「移动闭塞区间开始」指令（仅真实制动模型，插入时校验四条）。
- 区间内按「制动距离 + 安全余量」铺预留，长度基准为
  `min(线路允许最高速, 当前速度 + max(32, 当前速度/4))` 的制动距离，
  速度与预留长度互相驱动（向上棘轮）。
- 与前车预留**至少保留 1 格**间隔（独立于安全余量）。
- 车站/库/路点为区间边界；区间内允许岔道，走向由轨迹层固定。
- 挂接车把区间入口视为「既不安全、也不能通过」。
- 专家设置：**移动闭塞安全余量 0~16 格**（默认 2，`SettingFlag::Patch` 随存档走）。
- 列车详情 → 性能页：**移动闭塞区间 是/否**、**移动闭塞允许速度**。

### 修复

| KI | 内容 |
|---|---|
| KI-779 | 区间内预留完全不延伸：续订链路的唯一出口被"长预留信号"条件挡住 |
| KI-780 | 只铺三四格被自己压速：直轨格距离按 16 而非 8 计 + 用当前速度算制动距离形成自锁 |
| KI-781 | 预留长度变成与速度脱钩的常量（仍是固定闭塞思维）→ 改为向上棘轮 |
| KI-782 | 速度在 80~90 间浮动 + 授权上升极慢：续订触发用 `==` 精确相等，跨步与无信号场景下永不成立 |
| KI-783 | 联机假失步：M6 把联机下被禁用的答案本/轨迹缓存写进了只在联机统计的状态校验和 |
| KI-784 | 前往挂接的列车卡在桥隧前、在"速度0/等待空余轨道"间闪烁：`TunnelBridge` 缺自持豁免 |

### 已知限制（诚实清单）

- 联机下区间内遇岔道退回 A\*（与"该功能不存在"一致），换来不再失步。
- 双向/对头未支持，区间入口强制单向。
- 预留撞上下一个信号/站台/库/带信号隧桥即停。
- **G-6（A\* 确定性）仍未验证**，因此 KI-695 的联机答案本禁用继续有效。

## 七、打包

玩家追加指令（原话）：「我需要你打包」。

- **方法**：以上一版 `R3R-v1.0.9delta-win64-2026-12-08.zip` 为基底**逐条目重写**
  （它已完整包含 142 个条目），只替换两样：
  - `openttd.exe` ← `build-release\openttd.exe`
  - `lang\*.lng` × 66 ← `build-release\lang\`
  其余条目（`baseset` 24、`ai` 18、`game` 16、`scripts` 10、`R3R教程.pptx`、各类 md）原样保留。
- **包内根目录随版本改名**：`OpenTTD-R3R-v1.0.9delta\` → `OpenTTD-R3R-v1.1.0\`。
- 新包：**`R3R-v1.1.0-win64-2026-12-09.zip`**
  - 大小 **17,450,261 B**
  - `sha256 5de7fe46a694aa9587c85e1bb88e9a7466fe163cb9b51bb3f16cebe20f879300`

### 校验结果

| 判据 | 值 |
|---|---|
| 条目数 | **142**（与上一版一致） |
| `testzip()` | **None**（无损坏） |
| 包内根目录 | **`OpenTTD-R3R-v1.1.0`**（唯一根） |
| 包内 `openttd.exe` 与构建树 | **逐字节相同**，sha256 `c8c986c7aa50bfbc…` |
| 包内 66 个 `.lng` 与 `build-release\lang\` | **0 处不一致** |
| 语言文件清单 | 与上一版完全一致（无新增/缺失） |
| `R3R教程.pptx` | **保留** |
| 包内 exe 版本串 | 含 `R3R-v1.1.0`、**不含** `R3R-v1.0.9` |
| 解压实跑 | `Starting dedicated server, version R3R-v1.1.0`，**无 `No available language packs`** |

- zip 被 `.gitignore` 的 `/*.zip` 忽略，故不入库（与历次发布一致）。
- 未删除上一版 `R3R-v1.0.9delta-win64-2026-12-08.zip` —— 本次玩家未要求"覆写"，
  故两个版本并存。

## 八、未做

- `git push`（含标签）。
- 发行版的双端联机实测：只做了单机/专用服务器启动层面的版本与语言包验证。
