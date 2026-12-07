# R3R-v1.0.9delta 发布记录（2026-12-08）

玩家指令（原话）：「不错，你的修复生效了。我希望你把版本号更改为R3R-v1.0.9
(gamma后面的希腊字母，当然，是类似于"alpha"而非"α")，然后提交git并编译发行版，
打包（覆写到gama的压缩包）」。

⇒ 版本串 = **`R3R-v1.0.9delta`**（gamma 之后的希腊字母 δ = delta，按玩家要求用英文拼写，
纯 ASCII）。交付口径：提交 → 编译发行版 → 打包并**覆盖 gama 那个包**。

## 一、版本与标签

- 版本串：**`R3R-v1.0.9delta`**（全 ASCII，不触发上一版遇到的编码问题）。
- 标签 `R3R-v1.0.9delta` 打在**构建所用的那个提交**上，`git describe --tags` 无 `-N-g` 后缀。
- `rev.cpp` 自证：`_openttd_revision[] = "R3R-v1.0.9delta"`、
  `_openttd_revision_hash` 与标签提交一致、`_revision_modified = 0`、`_revision_tagged = 1`。

## 二、本版包含的修复（相对 v1.0.9gama）

自上一个大版本（gama）之后，共 **6 个功能提交**：

| 提交 | 内容 |
|---|---|
| `2407b1a9b3` | KI-769 解挂/挂接豁免：一端自己、一端配对伙伴的连续预留链也算自己的位 |
| `e3ef8659a0` | KI-770 `ChooseTrainTrack()` 不再谎报 `CTTRF_RESERVATION_MADE`；进格守卫失败标卡住 |
| `0f009d34e3` | KI-771 补原生"无预留不许走"的不变量闸（首版 2 tick 迟滞） |
| `99ccf25954` | KI-771 修正为**第 0 tick** 即标卡住并 `return`（玩家实测迟滞会蠕行） |
| `0c9c28d9fd` | KI-772 出口复核，不再无条件宣称挂接预留成功 |
| `e17a5039a5` | KI-773 改为在**挂接每个出口**分别核实（出口复核对挂接是死代码） |

### 关键结果（玩家 2026-12-08 确认）

- 「这次列车至少不会不按预期的移动了」 —— 订不到路时第 0 tick 停住。
- 「你的修复生效了」 —— 等待时不再在"等待空余轨道/准备起步"之间每 tick 闪烁，
  机车不再狂喷粒子（蒸汽/黑烟/电火花）。
- 同时保留：KI-763 防撞（不冲进第三方预留）、KI-764 车底链头出库、KI-765 正向无驾驶室、
  KI-766 seam 只限同向脱离。

## 三、编译

- 发布树 `build-release\`（RelWithDebInfo + `/GL`，链接 `/INCREMENTAL:NO /LTCG`）。
- `R3R_release_build.cmd` 依赖 `vcvars64.bat` → 它调 `reg.exe`，本机沙箱将其列入程序黑名单
  （`PROGRAM BLOCKED BY SECURITY POLICY`），`INCLUDE/LIB` 设不上。按既定办法手工设环境后
  直接调 ninja（未新建任何 `.cmd`）：

```
INCLUDE = SDK 10.0.26100.0 的 ucrt;um;shared;winrt + MSVC 14.51.36231 include
LIB     = SDK 10.0.26100.0 的 ucrt\x64;um\x64 + MSVC 14.51.36231 lib\x64
PATH    = MSVC bin\Hostx64\x64 + ninja
TEMP/TMP= D:\temp_ltcg
ninja -C build-release -j2 openttd.exe
```

- 结果：`[6/6] Linking CXX executable openttd.exe`、`RC=0`、0 错误 0 警告；
  `build-release\openttd.exe` **23,991,296 B**（≈24 MB ⇒ **LTCG 生效**；未生效的形态是 30 MB 级）。
- `rev.cpp` 自证：`_openttd_revision[] = "R3R-v1.0.9delta"`、
  `_openttd_revision_hash[] = "21df56990b0eea2e06c387506cbf246c8ad05eaf"`（= 标签提交）、
  `_revision_modified = 0`、`_revision_tagged = 1`。

## 四、发布版自证

- 二进制版本区 `R3R-v1.0.9delta\0` 且该区域**无非 ASCII 字节**（实测 `nonascii: False`）。
- 探针全清（`R3R_debug.log` / `CPL-SCAN` / `FOLDCHK` / `LOCO-MOVE` / `RESV-NOBOOK` /
  `DISP-POOL` 均 0 命中）。
- 资源 `FileVersion` / `ProductVersion` = `R3R-v1.0.9delta`。
- 解压实跑：包内 `openttd.exe -D` 首行
  `Starting dedicated server, version R3R-v1.0.9delta`，无 `No available language packs`。

## 五、打包

- 以 **gama 包为基底逐条目重写**（它已完整包含 142 个条目）：
  只替换 `openttd.exe` 与 `lang\*.lng`（66 个，取自 `build-release\lang\`），
  其余条目（含玩家自加的 `R3R教程.pptx`）原样保留。
- 包内根目录随版本改名：`OpenTTD-R3R-v1.0.9gama\` → `OpenTTD-R3R-v1.0.9delta\`。
- 新包：**`R3R-v1.0.9delta-win64-2026-12-08.zip`**
  **17,421,390 B** / `sha256 bf30f6dcce8ad6acee73dc7415cb2a0c9767e2ed2fea55ec92888016e493bd00`。
  - **142 条目**、`testzip()` = None、66 个 `lng`、包内根目录 `OpenTTD-R3R-v1.0.9delta\`、
    包内 `openttd.exe` 与构建树**逐字节相同**、`R3R教程.pptx` 保留。
  - 解压实跑：`Starting dedicated server, version R3R-v1.0.9delta`，
    无 `No available language packs`（KI-722 未复发）。
- 按玩家「覆写到 gama 的压缩包」的口径：**`R3R-v1.0.9gama-win64-2026-12-07.zip` 已删除**，
  工作区只留本包。回退旧版用标签 `R3R-v1.0.9gama` 重编即可。

## 六、未做

- `git push`（含标签）——本轮未推送。
- 双端联机实测：只在单机/专用服务器启动层面验证了版本与语言包。
